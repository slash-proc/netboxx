#include "core/query.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <map>
#include <regex>

#include "core/ip.hpp"
#include "core/settings.hpp"
#include "core/write.hpp"

namespace nbx {
namespace {

std::string quote(string_view name) { return "\"" + std::string(name) + "\""; }

const Field* field_named(const Entry& e, string_view name) {
    if (name == "pk") return e.pk;
    for (const Field& f : e.model->fields)
        if (f.name == name || f.column == name) return &f;
    return nullptr;
}

const Field* pointing_at(const Model& through, string_view target, const Field* skip) {
    for (const Field& f : through.fields)
        if (f.target == target && &f != skip) return &f;
    return nullptr;
}

std::optional<Link> through_link(const Catalog& cat, string_view through, string_view near, string_view far, string_view target) {
    const Model& t = *cat.at(through).model;
    const Field* a = pointing_at(t, near, nullptr);
    const Field* b = pointing_at(t, far, a);
    if (!a || !b) return {};
    Link l{.target = std::string(target), .kind = Link::Through};
    l.table = t.table, l.near = a->column, l.far = b->column;
    return l;
}

std::int64_t integer(const std::string& s) {
    std::int64_t n;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), n);
    if (r.ec != std::errc() || r.ptr != s.data() + s.size()) throw BadRequest("Enter a number: " + s);
    return n;
}

bool truth(const std::string& s) {
    std::string v = s;
    std::ranges::transform(v, v.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (v == "true" || v == "1" || v == "on") return true;
    if (v == "false" || v == "0") return false;
    throw BadRequest("Enter true or false: " + s);
}

Json typed(const Field& f, const std::string& s) {
    switch (f.type) {
        case Type::Id: case Type::Integer: case Type::ForeignKey: case Type::OneToOne: return integer(s);
        case Type::Boolean: return truth(s);
        case Type::Decimal: try { return std::stod(s); } catch (const std::exception&) { throw BadRequest("Enter a number: " + s); }
        case Type::IpAddress: case Type::IpNetwork:
            if (auto ip = ip_parse(s)) return *ip;
            throw BadRequest("Enter a valid address: " + s);
        case Type::DateTime: return time_value(s);
        case Type::Date: return time_value(s, true);
        case Type::Uuid: return uuid_value(s);
        case Type::Duration: return duration_value(s);
        case Type::Mac: case Type::Wwn:
            if (auto mac = mac_text(s, f.type == Type::Mac ? 6 : 8)) return *mac;
            throw BadRequest("Invalid value: " + s);
        default: return s;
    }
}

std::string like_escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '%' || c == '_' || c == '\\') out += '\\';
        out += c;
    }
    return out;
}

}  // namespace

const std::string& regex_value(const std::string& s) {
    try { compile_regex(s); } catch (const std::regex_error&) { throw BadRequest("Enter a valid regular expression: " + s); }
    return s;
}

std::string uuid_value(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    static const std::regex form("[0-9a-f]{8}-?[0-9a-f]{4}-?[0-9a-f]{4}-?[0-9a-f]{4}-?[0-9a-f]{12}");
    if (!regex_fits(s, form)) throw BadRequest("Enter a valid UUID: " + s);
    std::erase(s, '-');
    for (const size_t at : {8, 13, 18, 23}) s.insert(at, "-");
    return s;
}

std::int64_t duration_value(const std::string& s) {  // [days] [[hours:]minutes:]seconds[.fraction], in microseconds
    static const std::regex form(R"((?:(-?\d{1,6})(?: days?,?)? )?(?:(?:(\d{1,6}):)?(\d{1,8}):)?(\d{1,10})(?:[.,](\d{1,6})\d*)?)");
    std::smatch m;
    if (!regex_fits(s, m, form)) throw BadRequest("Enter a valid duration: " + s);
    const auto n = [&](int i) { return m[i].matched ? std::stoll(m[i]) : 0LL; };
    std::string fraction = m[5].matched ? m[5].str() : "";
    fraction.resize(6, '0');
    return (((n(1) * 24 + n(2)) * 60 + n(3)) * 60 + n(4)) * 1000000 + std::stoi(fraction);
}

std::string time_value(const std::string& s, bool date_only) {
    static const std::regex form(R"(\s*(\d{4})-(\d\d?)-(\d\d?)(?:[T ](\d\d?):(\d\d)(?::(\d\d)(?:[.,](\d{1,6})\d*)?)?\s*(Z|[+-]\d\d(?::?\d\d)?)?)?\s*)");
    // Django also takes month/day/year, two or four digits, as its date and time fields do.
    static const std::regex slashed(R"(\s*(\d\d?)/(\d\d?)/(\d{4}|\d\d)((?:\s.*)?))");
    std::smatch u, m;
    std::string iso = s;
    if (std::regex_match(s, u, slashed)) {
        const int y = std::stoi(u[3]);
        iso = std::to_string(u[3].length() == 2 ? y + (y < 69 ? 2000 : 1900) : y) + "-" + u[1].str() + "-" + u[2].str() + u[4].str();
    }
    const bool fits = regex_fits(iso, m, form);
    const auto n = [&](int i) { return m[i].matched ? std::stoi(m[i]) : 0; };
    using namespace std::chrono;
    const year_month_day day = fits ? year_month_day{year(n(1)), month(unsigned(n(2))), std::chrono::day(unsigned(n(3)))} : year_month_day{};
    if (!fits || !day.ok() || n(4) > 23 || n(5) > 59 || n(6) > 59 || (date_only && m[4].matched)) throw BadRequest(std::string("Enter a valid date") + (date_only ? ": " : "/time: ") + s);
    std::string fraction = m[7].matched ? m[7].str() : "";
    fraction.resize(6, '0');
    std::int64_t us = duration_cast<microseconds>(sys_days(day).time_since_epoch()).count() + ((n(4) * 60LL + n(5)) * 60 + n(6)) * 1000000 + std::stoi(fraction);
    if (const std::string zone = m[8]; zone.size() > 1) us -= (zone[0] == '-' ? -1 : 1) * (std::stoi(zone.substr(1, 2)) * 60LL + (zone.size() > 3 ? std::stoi(zone.substr(zone.size() - 2)) : 0)) * 60000000;
    if (!date_only && !m[8].matched) us = from_local(us);
    const std::string out = time_text(us);
    return date_only ? out.substr(0, 10) : out;
}

std::optional<Link> find_link(const Catalog& cat, const Entry& e, string_view name) {
    const Model& m = *e.model;
    if (const Field* f = field_named(e, name); f && !f->target.empty() && f->name == name) {
        Link l{.target = std::string(f->target), .kind = Link::Forward};
        l.column = f->column;
        return l;
    }
    auto tagged = [&](const Entry& owner, bool from_tag) {
        Link l{.target = from_tag ? owner.key : "extras.tag", .kind = Link::Through};
        l.table = "extras_taggeditem";
        l.near = from_tag ? "tag_id" : "object_id";
        l.far = from_tag ? "object_id" : "tag_id";
        l.extra = "l.content_type_id = " + std::to_string(owner.content_type);
        return l;
    };
    for (const ManyToMany& r : m.many_to_many)
        if (r.name == name) {
            if (r.through == "extras.taggeditem") return tagged(e, false);
            return through_link(cat, r.through, m.key, r.target, r.target);
        }
    if (!e.spec->contains("reverse")) return {};
    for (const Json& r : (*e.spec)["reverse"]) {
        if (r["query_name"] != name && r["accessor"] != name) continue;
        const Entry* other = cat.find(r["from"].get_ref<const std::string&>());
        if (!other) return {};
        if (r.contains("type_field")) {
            const Field* type = field_named(*other, r["type_field"].get<std::string>());
            const Field* id = field_named(*other, r["id_field"].get<std::string>());
            if (!type || !id) return {};
            Link l{.target = other->key, .kind = Link::Reverse};
            l.column = id->column;
            l.extra = quote(type->column) + " = " + std::to_string(e.content_type);
            return l;
        }
        const std::string field = r["field"];
        if (r["many_to_many"].get<bool>()) {
            for (const ManyToMany& back : other->model->many_to_many)
                if (back.name == field) {
                    if (back.through == "extras.taggeditem") return tagged(*other, true);
                    auto l = through_link(cat, back.through, other->key, m.key, other->key);
                    if (l) std::swap(l->near, l->far);
                    return l;
                }
            return {};
        }
        const Field* f = field_named(*other, field);
        if (!f) return {};
        Link l{.target = other->key, .kind = Link::Reverse};
        l.column = f->column;
        return l;
    }
    return {};
}

std::string Query::leaf(const Field& f, const std::string& c, const Rule& rule, const std::vector<std::string>& values) {
    const std::string& op = rule.lookup;
    if (op == "isnull" || op == "empty") {
        const std::string none = op == "isnull" || (f.type != Type::Text && f.type != Type::Slug) ? c + " IS NULL"
                                                                                                 : "coalesce(" + c + ", '') = ''";
        return truth(values.at(0)) ? "(" + none + ")" : "NOT (" + none + ")";
    }
    std::string out;
    auto add = [&](const std::string& s) { out += (out.empty() ? "" : " OR ") + s; };
    const auto number = [&](const std::string& v) { return param(integer(v)); };
    if (f.type == Type::Array && (op == "range_contains" || op == "contains" || op == "exact" || op == "lt" || op == "lte" || op == "gt" || op == "gte")) {
        const std::string first = "json_extract(" + c + ", '$[0]')", size = "json_array_length(" + c + ")";
        for (const auto& v : values) {
            if (op == "range_contains") add("EXISTS (SELECT 1 FROM json_each(" + c + ") WHERE " + number(v) + " BETWEEN json_extract(value, '$[0]') AND json_extract(value, '$[1]'))");
            else if (op == "lt" || op == "gte") add(first + (op == "lt" ? " < " : " >= ") + number(v));  // lists compare by their first difference
            else if (op == "lte" || op == "gt") add("(" + first + (op == "lte" ? " < " : " > ") + number(v) + " OR (" + first + " = " + number(v) + " AND " + size + (op == "lte" ? " = 1))" : " > 1))"));
            else if (v == "null") add(c + " IS NULL");
            else add("EXISTS (SELECT 1 FROM json_each(" + c + ") WHERE CAST(value AS TEXT) = " + param(v) + ")");
        }
        return "(" + out + ")";
    }
    if (op == "family" || op.starts_with("net_mask_length")) {
        const auto byte = [&](const std::string& v) {
            const auto n = integer(v);
            if (n < 0 || n > 255) throw BadRequest("Enter a valid number: " + v);
            return param(Json::binary({std::uint8_t(n)}));
        };
        for (const auto& v : values) {
            // A length beyond a byte is compared as a number, as the original does: every row or none.
            const auto n = integer(v);
            if (op != "family" && (n < 0 || n > 255)) {
                const bool all = op.ends_with("gte") ? n < 0 : op.ends_with("lte") ? n > 255 : false;
                add(all ? "1 = 1" : "1 = 0");
                continue;
            }
            add(op == "family" ? "substr(" + c + ", 1, 1) = " + byte(v) : "substr(" + c + ", -1) " + (op.ends_with("gte") ? ">= " : op.ends_with("lte") ? "<= " : "= ") + byte(v));
        }
        return "(" + out + ")";
    }
    static const std::map<std::string, std::pair<std::string, std::string>> patterns{
        {"icontains", {"%", "%"}}, {"istartswith", {"", "%"}}, {"iendswith", {"%", ""}}, {"iexact", {"", ""}}};
    static const std::map<std::string, std::string> compare{{"gt", ">"}, {"gte", ">="}, {"lt", "<"}, {"lte", "<="}};
    if (auto p = patterns.find(op); p != patterns.end()) {
        for (const auto& v : values)
            add(c + " LIKE " + param(p->second.first + like_escape(v) + p->second.second) + " ESCAPE '\\'");
    } else if (auto q = compare.find(op); q != compare.end()) {
        for (const auto& v : values) add(c + " " + q->second + " " + param(typed(f, v)));
    } else if (op == "contains" || op == "startswith" || op == "endswith") {  // unlike LIKE, these mind upper and lower case
        for (const auto& v : values) {
            const std::string p = param(v);
            add(op == "contains" ? "instr(" + c + ", " + p + ") > 0" : op == "startswith" ? "substr(" + c + ", 1, length(" + p + ")) = " + p : "(length(" + p + ") = 0 OR substr(" + c + ", -length(" + p + ")) = " + p + ")");
        }
    } else if (op == "regex" || op == "iregex") {
        for (const auto& v : values) add(op + "(" + param(regex_value(v)) + ", " + c + ")");
    } else if (const bool address = f.type == Type::IpNetwork || f.type == Type::IpAddress; address && (op.starts_with("net_contain") || op.starts_with("net_host"))) {
        // NetBox's <<, >>, HOST() comparisons: the mask is the last byte of a stored address; the host part is the rest
        const auto host_of = [&](const Json& bytes) { auto b = bytes.get_binary(); b.pop_back(); return Json::binary(b); };
        for (const auto& v : values) {
            const auto net = ip_parse(v);
            if (!net) throw BadRequest("Enter a valid prefix: " + v);
            const std::string host = "substr(" + c + ", 1, length(" + c + ") - 1)";
            if (op == "net_contained" || op == "net_contained_or_equal") {
                const IpRange r = ip_range(*net);
                add("(" + c + " BETWEEN " + param(r.first) + " AND " + param(r.last) + " AND substr(" + c + ", -1) " + (op == "net_contained" ? "> " : ">= ") + param(Json::binary({net->get_binary().back()})) + ")");
            } else if (op == "net_contains" || op == "net_contains_or_equals") {
                add(around(c, *net, op == "net_contains_or_equals"));
            } else if (op == "net_host") {
                add(host + " = " + param(host_of(net->get_binary())));
            } else if (op == "net_host_contained") {
                const IpRange r = ip_range(*net);
                add("(" + host + " BETWEEN " + param(host_of(r.first)) + " AND " + param(host_of(r.last)) + ")");
            } else {
                throw BadRequest("lookup '" + op + "' is not supported yet");
            }
        }
    } else if (op == "exact" || op == "in") {
        for (const auto& v : values) {
            if (v == "null") add(c + " IS NULL");
            else add(c + " = " + param(typed(f, v)));
        }
    } else {
        throw BadRequest("lookup '" + op + "' is not supported yet");
    }
    return "(" + out + ")";
}

// Whether the row `alias` of e is linked to a target row (called `t`) that satisfies `inner`. An empty foreign key makes IN yield
// NULL, which counts as "no" so the result can be negated.
std::string Query::member(const Entry& e, const std::string& alias, const Link& link, const std::string& t, const std::string& inner) const {
    const Entry& target = cat_.at(link.target);
    const std::string id = alias + "." + quote(e.pk->column), from = quote(target.model->table) + " " + t;
    const std::string scope = "SELECT " + t + "." + quote(target.pk->column) + " FROM " + from + (inner.empty() ? "" : " WHERE " + inner);
    std::string sql;
    switch (link.kind) {
        case Link::Forward: sql = (link.extra.empty() ? "" : alias + "." + link.extra + " AND ") + alias + "." + quote(link.column) + " IN (" + scope + ")"; break;
        case Link::Reverse:
            sql = id + " IN (SELECT " + t + "." + quote(link.column) + " FROM " + from + " WHERE " + t + "." + quote(link.column) + " IS NOT NULL" +
                  (link.extra.empty() ? "" : " AND " + t + "." + link.extra) + (inner.empty() ? "" : " AND " + inner) + ")";
            break;
        case Link::Through:
            sql = id + " IN (SELECT l." + quote(link.near) + " FROM " + quote(link.table) + " l WHERE " + (link.extra.empty() ? "" : link.extra + " AND ") +
                  "l." + quote(link.far) + " IN (" + scope + "))";
    }
    return "coalesce(" + sql + ", 0)";
}

std::string Query::match(const Json& constraints, std::int64_t user) { return match(entry_, "o", constraints, user); }

std::string Query::match(const Entry& e, const std::string& alias, const Json& constraints, std::int64_t user) {
    static const std::vector<std::string> lookups{"exact", "iexact", "contains", "icontains", "startswith", "istartswith", "endswith", "iendswith", "in", "gt", "gte", "lt", "lte",
                                                  "isnull", "empty", "regex", "iregex", "net_contained", "net_contained_or_equal", "net_contains", "net_contains_or_equals", "net_host", "net_host_contained"};
    if (!constraints.is_object()) throw BadRequest("constraints must be an object");
    std::string all;
    std::map<std::string, Json> deeper;  // conditions through the same relation must hold for one and the same object
    const auto add = [&](const std::string& sql) { all += (all.empty() ? "" : " AND ") + sql; };
    for (const auto& [key, value] : constraints.items()) {
        if (key == "$not") {  // Q objects: ~ and exclude()
            add("NOT " + match(e, alias, value, user));
            continue;
        }
        if (key == "$and" || key == "$or") {  // Q objects: & and |
            std::string parts;
            for (const Json& c : value) parts += (parts.empty() ? "" : key == "$and" ? " AND " : " OR ") + match(e, alias, c, user);
            add("(" + (parts.empty() ? std::string(key == "$and" ? "1" : "0") : parts) + ")");
            continue;
        }
        std::string path = key, lookup = "exact";
        if (const auto cut = path.rfind("__"); cut != std::string::npos && std::ranges::contains(lookups, path.substr(cut + 2))) lookup = path.substr(cut + 2), path.resize(cut);
        const auto cut = path.find("__");
        if (cut != std::string::npos && find_link(cat_, e, path.substr(0, cut))) {
            Json& group = deeper[path.substr(0, cut)];
            if (group.is_null()) group = Json::object();
            group[key.substr(cut + 2)] = value;
            continue;
        }
        const auto text = [&](const Json& v) {
            if (v == "$user") return std::to_string(user);
            return v.is_string() ? v.get<std::string>() : v.is_null() ? std::string("null") : v.dump();
        };
        std::vector<std::string> values;
        if (value.is_array())
            for (const Json& v : value) values.push_back(text(v));
        else values.push_back(text(value));
        add(values.empty() ? "0" : "coalesce(" + condition(e, alias, path, {.path = path, .lookup = lookup == "in" ? "exact" : lookup}, values) + ", 0)");
    }
    for (const auto& [head, inner] : deeper) {
        const Link link = *find_link(cat_, e, head);
        const std::string t = "t" + std::to_string(++aliases_);
        add(member(e, alias, link, t, match(cat_.at(link.target), t, inner, user)));
    }
    return "(" + (all.empty() ? "1" : all) + ")";
}

// NetBox names the possible targets of a generic relation after their type: an assignment has a "circuit" or a "virtual_circuit".
std::optional<Link> generic_link(const Catalog& cat, const Entry& e, string_view name) {
    if (field_named(e, name)) return {};
    std::string wanted(name);
    std::erase(wanted, '_');
    for (const GenericFk& g : e.model->generic_fks)
        for (const auto& [key, target] : cat.entries()) {
            if (target.model->name != wanted || !target.spec->contains("reverse")) continue;
            for (const Json& r : (*target.spec)["reverse"])
                if (r["from"] == e.key && r.contains("type_field") && r["type_field"] == g.type_field)
                    return Link{.target = key, .kind = Link::Forward, .column = std::string(field_named(e, g.id_field)->column), .extra = quote(field_named(e, g.type_field)->column) + " = " + std::to_string(target.content_type)};
        }
    return {};
}

// SQL condition on `alias` (a row of e) that its `path` (Django style, a__b__c) satisfies the rule.
std::string Query::condition(const Entry& e, const std::string& alias, string_view path, const Rule& rule,
                             const std::vector<std::string>& values) {
    const auto cut = path.find("__");
    const string_view head = path.substr(0, cut);
    const string_view rest = cut == string_view::npos ? string_view{} : path.substr(cut + 2);
    auto link = find_link(cat_, e, head);
    if (!link) link = generic_link(cat_, e, head);
    if (!link) {
        const Field* f = field_named(e, head);
        if (f && f->type == Type::Json && !rest.empty() && rule.lookup == "exact") {  // a key inside JSON, such as a custom field
            std::string out;
            for (const auto& v : values) out += (out.empty() ? "" : " OR ") + ("CAST(json_extract(" + alias + "." + quote(f->column) + ", '$.\"' || " + param(std::string(rest)) + " || '\"') AS TEXT) = " + param(v));
            return "(" + out + ")";
        }
        if (!f)
            for (const Field& parent : e.model->fields)  // a field of the table this one extends
                if (parent.has(PrimaryKey) && !parent.target.empty()) return condition(e, alias, std::string(parent.name) + "__" + std::string(path), rule, values);
        if (f && !f->target.empty() && (rest == "id" || rest == "pk")) return leaf(*f, alias + "." + quote(f->column), rule, values);
        if (!f || !rest.empty()) throw BadRequest("filter on '" + std::string(path) + "' is not supported yet");
        return leaf(*f, alias + "." + quote(f->column), rule, values);
    }
    const Entry& target = cat_.at(link->target);
    const std::string t = "t" + std::to_string(++aliases_);

    // "null" at the end of a path means "has no related object".
    std::vector<std::string> wanted;
    bool none = false;
    const bool last = rest.empty() || rest == target.pk->name || (!rest.contains("__") && !find_link(cat_, target, rest));
    for (const auto& v : values) {  // further along the path it means that, or that nothing leads there
        if (v == "null" && rule.lookup != "isnull") none = true;
        if (v != "null" || !(last && (rule.tree || rest.empty()))) wanted.push_back(v);
    }

    const auto members = [&](const std::string& inner) { return member(e, alias, *link, t, inner); };
    // A field of the related object is empty when no related object has it set: the rows without one count too (as a LEFT JOIN).
    if (!rest.empty() && (rule.lookup == "empty" || rule.lookup == "isnull")) {
        const std::string filled = members(condition(target, t, rest, rule, {"false"}));
        return truth(values.at(0)) ? "NOT coalesce(" + filled + ", 0)" : "(" + filled + ")";
    }
    if (rest.empty() && rule.lookup == "isnull") return (truth(values.at(0)) ? "NOT " : "") + ("(" + members("") + ")");
    std::string out;
    if (!wanted.empty()) {
        std::string inner;
        if (rule.tree && last) {
            const Field* by = field_named(target, rest.empty() ? "pk" : rest);
            if (!by || !target.tree_path) throw BadRequest("filter on '" + std::string(path) + "' is not supported yet");
            const std::string p = quote(target.tree_path->column);
            inner = "EXISTS (SELECT 1 FROM " + quote(target.model->table) + " r WHERE " +
                    leaf(*by, "r." + quote(by->column), {.path = {}, .lookup = "exact"}, wanted) + " AND (" + t + "." + p + " = r." + p +
                    " OR " + t + "." + p + " LIKE r." + p + " || '.%'))";
        } else {
            inner = condition(target, t, rest.empty() ? string_view("pk") : rest, rule, wanted);
        }
        out = members(inner);
    }
    if (none) out += std::string(out.empty() ? "" : " OR ") + "NOT (" + members("") + ")";
    return "(" + out + ")";
}

void Query::related_to(const Entry& owner, const Json& id, const Link& l) {
    const std::string pk = "o." + quote(entry_.pk->column), p = param(id);
    switch (l.kind) {
        case Link::Forward:
            where_.push_back(pk + " = (SELECT " + quote(l.column) + " FROM " + quote(owner.model->table) + " WHERE " + quote(owner.pk->column) + " = " + p + ")");
            break;
        case Link::Reverse:
            where_.push_back("o." + quote(l.column) + " = " + p + (l.extra.empty() ? "" : " AND o." + l.extra));
            break;
        case Link::Through:
            where_.push_back(pk + " IN (SELECT l." + quote(l.far) + " FROM " + quote(l.table) + " l WHERE l." + quote(l.near) + " = " + p +
                             (l.extra.empty() ? "" : " AND " + l.extra) + ")");
    }
}

// Ordering by a relation means ordering by the related model's own default order, as Django does.
void Query::order_terms(const Entry& e, const std::string& alias, string_view path, bool desc, int depth, const std::string& wrap,
                        std::vector<std::string>& out) const {
    if (const auto open = path.find("F("); open != string_view::npos) {
        const bool explicit_order = path.starts_with("OrderBy");  // NetBox writes these to put "no VRF" first
        if (explicit_order) out.push_back(alias + "." + quote(field_named(e, path.substr(open + 2, path.find(')', open) - open - 2))->column) + " IS NOT NULL");
        path = path.substr(open + 2, path.find(')', open) - open - 2);
    }
    const auto cut = path.find("__");
    const Field* f = field_named(e, path.substr(0, cut));
    if (!f || depth > 4) return;
    const std::string column = alias + "." + quote(f->column);
    if (!f->target.empty() && f->name == path.substr(0, cut)) {
        const Entry& t = cat_.at(f->target);
        const std::string a = "s" + std::to_string(depth);
        const std::string next = wrap.substr(0, wrap.find('@')) + "(SELECT @ FROM " + quote(t.model->table) + " " + a + " WHERE " + a + "." +
                                 quote(t.pk->column) + " = " + column + ")" + wrap.substr(wrap.find('@') + 1);
        if (cut != string_view::npos) return order_terms(t, a, path.substr(cut + 2), desc, depth + 1, next, out);
        for (string_view term : t.model->ordering) {
            const bool flip = term.starts_with('-');
            order_terms(t, a, flip ? term.substr(1) : term, desc != flip, depth + 1, next, out);
        }
        if (!t.model->ordering.empty()) return;
    }
    const auto at = wrap.find('@');
    out.push_back(wrap.substr(0, at) + column + wrap.substr(at + 1) + (f->has(NaturalSort) ? " COLLATE natural_sort" : "") +
                  (desc ? " DESC NULLS FIRST" : " ASC NULLS LAST"));
}

void Query::order(const std::string& spec) {
    for (size_t start = 0; start < spec.size();) {
        const size_t end = std::min(spec.find(',', start), spec.size());
        string_view term(spec.data() + start, end - start);
        const bool desc = term.starts_with('-');
        if (desc) term.remove_prefix(1);
        const size_t before = order_.size();
        order_terms(entry_, "o", term, desc, 0, "@", order_);
        if (order_.size() == before) throw BadRequest("cannot order by " + std::string(term));
        start = end + 1;
    }
}

void Query::table_order() {  // the device component tables of NetBox (DeviceComponentTable) only; the module bay table keeps its own order
    static constexpr string_view components[] = {"dcim.interface", "dcim.consoleport", "dcim.consoleserverport", "dcim.powerport", "dcim.poweroutlet", "dcim.frontport", "dcim.rearport"};
    if (std::ranges::find(components, entry_.model->key) != std::end(components) && field_named(entry_, "device") && field_named(entry_, "name")) order("device,name");
}

std::string Query::sql_where() const {
    std::string out;
    for (const auto& w : where_) out += (out.empty() ? " WHERE " : " AND ") + w;
    return out;
}

std::int64_t Query::count(Db& db) const {
    return db.scalar("SELECT count(*) FROM " + quote(entry_.model->table) + " o" + sql_where(), params_).get<std::int64_t>();
}

std::vector<Json> Query::select(Db& db, const std::string& columns, const std::string& joins, const std::string& tail) const {
    return db.query("SELECT " + columns + " FROM " + quote(entry_.model->table) + " o " + joins + sql_where() + " " + tail, params_);
}

std::vector<Json> Query::rows(Db& db, std::int64_t limit, std::int64_t offset) const {
    std::vector<std::string> terms = order_;
    if (terms.empty())
        for (string_view t : entry_.model->ordering) {
            const bool desc = t.starts_with('-');
            order_terms(entry_, "o", desc ? t.substr(1) : t, desc, 0, "@", terms);
        }
    terms.push_back("o." + quote(entry_.pk->column));
    std::string sql = "SELECT o.* FROM " + quote(entry_.model->table) + " o" + sql_where() + " ORDER BY ";
    for (size_t i = 0; i < terms.size(); ++i) sql += (i ? ", " : "") + terms[i];
    if (limit >= 0) sql += " LIMIT " + std::to_string(limit) + " OFFSET " + std::to_string(offset);
    return db.query(sql, params_);
}

}  // namespace nbx
