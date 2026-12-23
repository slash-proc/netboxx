#include "core/search.hpp"

#include <algorithm>
#include <format>

#include "core/ip.hpp"

namespace nbx {
namespace {

std::string like(const std::string& s) {
    std::string out;
    for (char c : s) out += (c == '%' || c == '_' || c == '\\' ? "\\" : "") + std::string(1, c);
    return out;
}

// SQL for a field as text, or "". Empty and zero are no values.
std::string text_sql(const Catalog& cat, const Entry& e, string_view name) {
    if (e.key == "extras.imageattachment" && name == "filename")  // without the folder and "site_24_" in front
        return "replace(substr(o.image, instr(o.image, '/') + 1), (SELECT model FROM django_content_type WHERE id = o.object_type_id) || '_' || o.object_id || '_', '')";
    const Field* f = find_field(*e.model, name);
    if (!f) return "";
    const std::string column = std::format("o.\"{}\"", f->column);
    if (!f->target.empty()) return std::format("(SELECT name FROM \"{}\" WHERE id = {})", cat.at(f->target).model->table, column);
    if (f->type == Type::IpAddress || f->type == Type::IpNetwork) return "ip_text(" + column + ")";
    if (f->type == Type::Integer || f->type == Type::Decimal) return "CAST(nullif(" + column + ", 0) AS TEXT)";
    return column;
}

struct Candidate { std::string field, sql, match; int weight; };

}  // namespace

std::vector<SearchHit> search_everything(Store& s, const SearchWish& wish) {
    std::vector<SearchHit> hits;
    if (wish.text.find_first_not_of(" \t\r\n") == std::string::npos) return hits;
    const bool regex = wish.lookup == "iregex", partial = wish.lookup == "icontains", exact = wish.lookup == "iexact", words_only = wish.lookup == "istartswith" || wish.lookup == "iendswith";
    if (!regex && !partial && !exact && !words_only) throw BadRequest("Select a valid choice. " + wish.lookup + " is not one of the available choices.");
    const std::string pattern = regex ? regex_value(wish.text) : (exact || wish.lookup == "istartswith" ? "" : "%") + like(wish.text) + (exact || wish.lookup == "iendswith" ? "" : "%");
    std::optional<Json> ip;
    if (partial || exact)
        if (const auto a = wish.text.find_first_not_of(" \t"), b = wish.text.find_last_not_of(" \t"); (ip = ip_parse(wish.text.substr(a, b - a + 1)))) {
            const auto length = ip->get_binary().back();
            ip = ip_range(*ip).first, ip->get_binary().back() = length;  // the network, as NetBox does
        }

    std::map<std::int64_t, std::vector<Json>> custom;
    for (const Json& f : s.db.query("SELECT t.contenttype_id AS of, f.name, f.type, f.search_weight AS weight FROM extras_customfield f JOIN extras_customfield_object_types t ON t.customfield_id = f.id "
                                    "WHERE f.search_weight > 0 AND f.status = 'active' AND f.type IN ('text', 'longtext', 'integer', 'decimal', 'date', 'url')")) custom[f["of"]].push_back(f);

    for (const SearchIndex& index : search_indexes()) {
        if (!wish.types.empty() && !std::ranges::contains(wish.types, index.type)) continue;
        const Entry* e = s.cat.find(index.type);
        if (!e || !s.viewer.can("view", *e)) continue;
        Query q = s.visible(*e);
        const std::string p = q.param(pattern);
        const auto matches = [&](const std::string& sql) { return regex ? std::format("iregex({}, {})", p, sql) : std::format("{} LIKE {} ESCAPE '\\'", sql, p); };
        std::vector<Candidate> all;
        for (const SearchField& f : index.fields) {
            const Field* field = find_field(*e->model, f.name);
            if (words_only && field && (field->type == Type::Integer || field->type == Type::Decimal || field->type == Type::IpAddress || field->type == Type::IpNetwork)) continue;
            const std::string sql = text_sql(s.cat, *e, f.name);
            if (sql.empty()) continue;
            std::string match = matches(sql);
            if (ip && field && field->type == Type::IpAddress) {  // the same address, whatever its mask
                const auto& b = ip->get_binary();
                match = std::format("({} OR substr(o.\"{}\", 1, {}) = {})", match, field->column, b.size() - 1, q.param(Json::binary({b.begin(), b.end() - 1})));
            } else if (ip && partial && field && field->type == Type::IpNetwork) {  // networks around it
                std::string around;
                for (int length = 0; length <= ip->get_binary().back(); ++length) {
                    auto b = ip->get_binary();
                    for (size_t i = 0; i + 2 < b.size(); ++i) b[i + 1] &= std::uint8_t(~(0xff >> std::clamp(length - int(i) * 8, 0, 8)));
                    b.back() = std::uint8_t(length);
                    around += (around.empty() ? "" : ", ") + q.param(Json::binary(b));
                }
                match = std::format("({} OR o.\"{}\" IN ({}))", match, field->column, around);
            }
            all.push_back({std::string(f.name), sql, match, f.weight});
        }
        for (const Json& f : custom[e->content_type]) {
            if (words_only && (f["type"] == "integer" || f["type"] == "decimal")) continue;
            const std::string sql = "CAST(nullif(json_extract(o.custom_field_data, " + q.param("$.\"" + f["name"].get<std::string>() + "\"") + "), 0) AS TEXT)";
            all.push_back({"cf_" + f["name"].get<std::string>(), sql, matches(sql), f["weight"]});
        }
        if (all.empty()) continue;
        std::ranges::stable_sort(all, {}, &Candidate::weight);
        std::string which = "CASE", value = "CASE", any;
        for (size_t i = 0; i < all.size(); ++i) {
            which += std::format(" WHEN {} THEN {}", all[i].match, i);
            value += std::format(" WHEN {} THEN {}", i, all[i].sql);
            any += (i ? " OR " : "") + all[i].match;
        }
        q.where("(" + any + ")");
        const std::string id = std::format("o.\"{}\" AS id, ", e->pk->column);
        for (const Json& r : s.db.query("SELECT " + id + "which, substr(CASE which" + value.substr(4) + " END, 1, 100) AS value FROM (" + q.sql("o.*, " + which + " END AS which") + ") o ORDER BY which LIMIT " + std::to_string(most_hits), q.params())) {
            const Candidate& c = all[r["which"].get<size_t>()];
            hits.push_back({e, &index, r["id"], c.field, c.weight, r["value"].is_string() ? r["value"].get<std::string>() : ""});
        }
    }
    std::ranges::sort(hits, [](const SearchHit& a, const SearchHit& b) {
        if (a.weight != b.weight) return a.weight < b.weight;
        if (a.e != b.e) return a.e->content_type < b.e->content_type;
        const int order = natural_compare(a.value, b.value);
        return order ? order < 0 : a.id < b.id;
    });
    if (hits.size() > most_hits) hits.resize(most_hits);
    return hits;
}

std::string search_value(Store& s, const SearchHit& hit) {
    if (hit.field.starts_with("cf_")) {
        const Json data = Json::parse(s.get(*hit.e, hit.id).value("custom_field_data", "{}"), nullptr, false), v = data.is_object() ? data.value(hit.field.substr(3), Json()) : Json();
        return v.is_string() ? v.get<std::string>() : v.is_null() ? "" : v.dump();
    }
    const Json v = s.db.scalar(std::format("SELECT {} FROM \"{}\" o WHERE o.\"{}\" = ?1", text_sql(s.cat, *hit.e, hit.field), hit.e->model->table, hit.e->pk->column), {hit.id});
    return v.is_string() ? v.get<std::string>() : "";
}

}  // namespace nbx
