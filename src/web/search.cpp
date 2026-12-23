// The search page and the list under the search box.
#include "core/search.hpp"

#include <algorithm>
#include <ranges>
#include <regex>

#include "web/view.hpp"
#include "web/visit.hpp"

namespace nbx {
namespace {

std::string label_of(const SearchHit& h) {  // of the field that matched
    if (h.field.starts_with("cf_")) return h.field.substr(3);
    static const std::map<std::string, std::string> special{{"cid", "Circuit ID"}, {"asn", "ASN"}, {"rd", "RD"}, {"ssid", "SSID"}, {"mac_address", "MAC address"}, {"source_url", "URL"}, {"vid", "VLAN ID"}, {"dns_name", "DNS name"}};
    if (const auto at = special.find(h.field); at != special.end()) return at->second;
    std::string out = capital(h.field);
    std::ranges::replace(out, '_', ' ');
    return out;
}

// The value around the match, in three pieces. Cuts only between characters.
Json around_match(const std::string& value, const SearchWish& wish) {
    size_t at = std::string::npos, length = 0;
    if (wish.lookup == "iregex") {
        std::smatch m;
        const std::string start = value.substr(0, 10000);
        if (std::regex_search(start, m, compile_regex(wish.text, true)) && m.length()) at = size_t(m.position()), length = size_t(m.length());
    } else {
        const auto same = [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); };
        const auto found = wish.lookup == "iendswith" ? std::ranges::find_end(value, wish.text, same) : std::ranges::search(value, wish.text, same);
        if (!found.empty()) at = size_t(found.begin() - value.begin()), length = wish.text.size();
    }
    const auto inside = [&](size_t i) { return i < value.size() && (static_cast<unsigned char>(value[i]) & 0xC0) == 0x80; };
    if (at == std::string::npos) {
        size_t end = std::min<size_t>(value.size(), 90);
        while (inside(end)) --end;
        return {{"before", value.substr(0, end) + (end < value.size() ? "…" : "")}, {"match", ""}, {"after", ""}};
    }
    size_t from = at > 30 ? at - 30 : 0, to = std::min(value.size(), at + length + 60);
    while (inside(from)) --from;
    while (inside(to)) ++to;
    return {{"before", (from ? "…" : "") + value.substr(from, at - from)}, {"match", value.substr(at, length)}, {"after", value.substr(at + length, to - at - length) + (to < value.size() ? "…" : "")}};
}

std::string text_of(const Json& cell) {
    if (!cell.is_object()) return "";
    if (cell.value("text", "") != "" || !cell.contains("items") || cell["items"].empty()) return cell.value("text", "");
    return text_of(cell["items"].back());
}

}  // namespace

Json View::search(const Query::Args& args) {
    SearchWish wish;
    bool grouped = false;
    int page = 1;
    for (const auto& [k, v] : args) {
        if (k == "q") wish.text = v;
        if (k == "obj_types" && !v.empty()) wish.types.push_back(v);
        if (k == "lookup" && !v.empty()) wish.lookup = v;
        if (k == "group") grouped = v == "type";
        if (k == "page" && all_digits(v) && v.size() < 5) page = std::max(1, std::stoi(v));
    }
    const auto address = [&](const std::vector<std::string>& types, bool group, int number) {
        std::string out = "/search/?q=" + url_encode(wish.text);
        for (const auto& t : types) out += "&obj_types=" + url_encode(t);
        if (wish.lookup != "icontains") out += "&lookup=" + url_encode(wish.lookup);
        if (group) out += "&group=type";
        if (number > 1) out += "&page=" + std::to_string(number);
        return out;
    };
    Json out{{"q", wish.text}, {"error", ""}, {"rows", Json::array()}, {"types", Json::array()}, {"total", 0}, {"first", 0}, {"last", 0}, {"previous", ""}, {"next", ""}, {"capped", false}, {"grouped", grouped},
             {"all", address({}, grouped, 1)}, {"turn", address(wish.types, !grouped, 1)}, {"chosen", wish.types}, {"lookups", Json::array()}};
    for (const auto& [value, label] : {std::pair{"icontains", "Contains"}, {"iexact", "Is exactly"}, {"istartswith", "Starts with"}, {"iendswith", "Ends with"}, {"iregex", "Regular expression"}})
        out["lookups"].push_back({{"value", value}, {"label", label}, {"on", wish.lookup == value}});
    std::vector<SearchHit> hits;
    try {
        SearchWish any = wish;
        any.types.clear();  // to say how many there are of each type; the search is fast enough
        hits = search_everything(s_, any);
        std::map<const SearchIndex*, std::int64_t> counts;
        for (const SearchHit& h : hits) ++counts[h.index];
        for (const SearchIndex& x : search_indexes()) {
            const bool on = std::ranges::contains(wish.types, x.type);
            if (!counts.contains(&x) && !on) continue;
            auto types = wish.types;
            if (on) std::erase(types, x.type);
            else types.push_back(std::string(x.type));
            out["types"].push_back({{"label", capital(s_.cat.at(x.type).model->label_plural)}, {"count", counts[&x]}, {"on", on}, {"href", address(types, grouped, 1)}});
        }
        if (!wish.types.empty()) hits = search_everything(s_, wish);
    } catch (const BadRequest& why) {
        out["error"] = why.what();
        return out;
    }
    if (grouped) std::ranges::stable_sort(hits, {}, [](const SearchHit& h) { return h.index; });
    const int size = std::max<int>(1, int(s_.config.number("PAGINATE_COUNT"))), pages = std::max(1, int((hits.size() + size_t(size) - 1) / size_t(size)));
    page = std::min(page, pages);
    const size_t from = size_t(page - 1) * size_t(size), to = std::min(hits.size(), from + size_t(size));
    const SearchIndex* last = nullptr;
    for (size_t i = from; i < to; ++i) {
        const SearchHit& h = hits[i];
        const Json row = s_.get(*h.e, h.id);
        Json facts = Json::array();
        for (const string_view a : h.index->attributes) {
            if (a == h.field) continue;  // shown as the match
            std::string text = text_of(cell(*h.e, row, std::string(a)));
            if (text.empty()) continue;
            if (text.size() > 60) {
                size_t end = 60;
                while (end && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
                text = text.substr(0, end) + "…";
            }
            std::string label = capital(a);
            std::ranges::replace(label, '_', ' ');
            facts.push_back({{"label", label}, {"text", text}});
        }
        out["rows"].push_back({{"object", link(*h.e, row)}, {"type", capital(h.e->model->label)}, {"field", label_of(h)}, {"value", around_match(search_value(s_, h), wish)}, {"facts", facts},
                               {"heading", grouped && h.index != last ? capital(h.e->model->label_plural) : ""}});
        last = h.index;
    }
    out["total"] = hits.size(), out["capped"] = hits.size() == most_hits, out["first"] = hits.empty() ? 0 : from + 1, out["last"] = to;
    if (page > 1) out["previous"] = address(wish.types, grouped, page - 1);
    if (page < pages) out["next"] = address(wish.types, grouped, page + 1);
    return out;
}

Json View::search_brief(const std::string& text) {
    Json out{{"q", text}, {"groups", Json::array()}, {"short", text.size() < 2}, {"all", "/search/?q=" + url_encode(text)}};
    if (text.size() < 2) return out;
    std::vector<const SearchIndex*> order;  // the type with the best match first
    std::map<const SearchIndex*, std::vector<const SearchHit*>> found;
    const auto hits = search_everything(s_, {.text = text, .types = {}});
    for (const SearchHit& h : hits) {
        auto& list = found[h.index];
        if (list.empty()) order.push_back(h.index);
        list.push_back(&h);
    }
    if (order.size() > 8) order.resize(8);
    for (const SearchIndex* x : order) {
        Json items = Json::array();
        for (const SearchHit* h : found[x] | std::views::take(5)) {
            const Json row = s_.get(*h->e, h->id);
            Json item = link(*h->e, row);
            item["note"] = "";
            for (const char* c : {"device", "site", "provider", "description"})
                if (const std::string note = text_of(cell(*h->e, row, c)); !note.empty()) {
                    item["note"] = note;
                    break;
                }
            items.push_back(item);
        }
        out["groups"].push_back({{"label", capital(s_.cat.at(x->type).model->label_plural)}, {"count", found[x].size()}, {"items", items}, {"all", out["all"].get<std::string>() + "&obj_types=" + url_encode(std::string(x->type))}});
    }
    return out;
}

}  // namespace nbx
