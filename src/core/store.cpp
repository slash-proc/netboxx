#include "core/store.hpp"

#include <algorithm>
#include <format>
#include <functional>

#include "core/ip.hpp"
#include "core/settings.hpp"
#include "plugins/describe.hpp"

namespace nbx {
namespace {

std::string text(const Json& row, const char* column) {
    const auto it = row.find(column);
    if (it == row.end() || it->is_null()) return {};
    return it->is_string() ? it->get<std::string>() : it->is_binary() ? ip_text(*it) : it->dump();
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out(1);
    for (char c : s) {
        if (c == sep) out.emplace_back();
        else out.back() += c;
    }
    return out;
}

std::string join(const std::vector<std::string>& parts, size_t from, size_t to, char sep) {
    std::string out;
    for (size_t i = from; i < to; ++i) out += (i > from ? std::string(1, sep) : "") + parts[i];
    return out;
}

using Namer = std::function<std::string(Store&, const Entry&, const Json&)>;

Namer column(const char* c) {
    return [c](Store&, const Entry&, const Json& r) { return text(r, c); };
}
Namer with_suffix(const char* main, const char* extra) {
    return [=](Store&, const Entry&, const Json& r) {
        const std::string x = text(r, extra);
        return x.empty() ? text(r, main) : std::format("{} ({})", text(r, main), x);
    };
}
Namer generic(const char* relation) {
    return [relation](Store& s, const Entry& e, const Json& r) { return s.display(e, r, relation); };
}

const std::map<std::string, Namer, std::less<>>& namers() {
    static const std::map<std::string, Namer, std::less<>> all{
        {"circuits.circuit", column("cid")},
        {"circuits.virtualcircuit", column("cid")},
        {"circuits.provideraccount", with_suffix("account", "name")},
        {"circuits.circuittermination", [](Store& s, const Entry& e, const Json& r) {
             return s.display(e, r, "circuit") + ": Termination " + text(r, "term_side"); }},
        {"circuits.virtualcircuittermination", [](Store& s, const Entry& e, const Json& r) {
             return std::format("{}: {} termination", s.display(e, r, "virtual_circuit"), Store::label(e, "role", r["role"])); }},
        {"circuits.circuitgroupassignment", [](Store& s, const Entry& e, const Json& r) {
             const std::string p = text(r, "priority"), g = s.display(e, r, "group");
             return p.empty() ? g : std::format("{} ({})", g, Store::label(e, "priority", r["priority"])); }},
        {"core.datafile", column("path")},
        {"core.objectchange", [](Store& s, const Entry& e, const Json& r) {
             std::string action = Store::label(e, "action", r["action"]);
             std::ranges::transform(action, action.begin(), [](unsigned char c) { return char(std::tolower(c)); });
             const Entry* t = r["changed_object_type_id"].is_null() ? nullptr : s.cat.by_content_type(r["changed_object_type_id"]);
             return std::format("{} {} {} by {}", t ? std::string(t->model->label) : "", text(r, "object_repr"), action, text(r, "user_name")); }},
        {"core.configrevision", [](Store&, const Entry&, const Json& r) {
             return r["active"] == 1 ? std::string("Current configuration") : "Config revision #" + r["id"].dump(); }},
        {"dcim.cable", [](Store&, const Entry&, const Json& r) {
             const std::string l = text(r, "label");
             return l.empty() ? "#" + r["id"].dump() : l; }},
        {"wireless.wirelesslan", column("ssid")},
        {"wireless.wirelesslink", [](Store&, const Entry&, const Json& r) {
             const std::string l = text(r, "ssid");
             return l.empty() ? "#" + r["id"].dump() : l; }},
        {"dcim.cabletermination", [](Store& s, const Entry& e, const Json& r) {
             return "Cable " + s.display(e, r, "cable") + " to " + s.display(e, r, "termination"); }},
        {"dcim.portmapping", [](Store& s, const Entry& e, const Json& r) {
             return s.display(e, r, "front_port") + ":" + r["front_port_position"].dump() + " to " + s.display(e, r, "rear_port") + ":" + r["rear_port_position"].dump(); }},
        {"dcim.porttemplatemapping", [](Store& s, const Entry& e, const Json& r) {
             return s.display(e, r, "front_port") + ":" + r["front_port_position"].dump() + " to " + s.display(e, r, "rear_port") + ":" + r["rear_port_position"].dump(); }},
        {"dcim.cablepath", [](Store&, const Entry&, const Json& r) {
             return std::format("Path #{}: {} hops", r["id"].dump(), Json::parse(text(r, "path")).size()); }},
        {"dcim.devicetype", column("model")},
        {"dcim.moduletype", column("model")},
        {"dcim.racktype", column("model")},
        {"dcim.macaddress", column("mac_address")},
        {"dcim.rack", with_suffix("name", "facility_id")},
        {"dcim.rackreservation", [](Store& s, const Entry& e, const Json& r) { return "Reservation for rack " + s.display(e, r, "rack"); }},
        {"dcim.device", [](Store& s, const Entry& e, const Json& r) {
             const std::string asset = text(r, "asset_tag");
             std::string name = text(r, "name");
             if (name.empty() && !r["virtual_chassis_id"].is_null())
                 name = s.display(e, r, "virtual_chassis") + ":" + (r["vc_position"].is_null() ? "None" : r["vc_position"].dump());
             if (!name.empty()) return asset.empty() ? name : std::format("{} ({})", name, asset);
             const Entry& type = s.cat.at("dcim.devicetype");
             const Json& t = s.get(type, r["device_type_id"]);
             return std::format("{} {} ({})", s.display(type, t, "manufacturer"), text(t, "model"), asset.empty() ? r["id"].dump() : asset); }},
        {"dcim.module", [](Store& s, const Entry& e, const Json& r) {
             return std::format("{}: {} ({})", text(s.get(s.cat.at("dcim.modulebay"), r["module_bay_id"]), "name"), s.display(e, r, "module_type"), r["id"].dump()); }},
        {"extras.customfield", [](Store&, const Entry&, const Json& r) {
             std::string l = text(r, "label");
             if (!l.empty()) return l;
             l = text(r, "name");
             std::ranges::replace(l, '_', ' ');
             if (!l.empty()) l[0] = char(std::toupper(static_cast<unsigned char>(l[0])));
             return l; }},
        {"extras.journalentry", [](Store&, const Entry& e, const Json& r) {
             return std::format("{} ({})", time_for_people(text(r, "created")), Store::label(e, "kind", r["kind"])); }},
        {"extras.bookmark", generic("object")},
        {"extras.taggeditem", [](Store& s, const Entry& e, const Json& r) {
             const std::string o = s.display(e, r, "content_object"); return (o.empty() ? "None" : o) + " tagged with " + s.display(e, r, "tag"); }},
        {"extras.subscription", generic("object")},
        {"extras.notification", column("object_repr")},
        {"ipam.aggregate", column("prefix")},
        {"ipam.prefix", column("prefix")},
        {"ipam.ipaddress", column("address")},
        {"ipam.iprange", [](Store&, const Entry&, const Json& r) { return ip_range_text(r["start_address"], r["end_address"]); }},
        {"ipam.asn", [](Store&, const Entry&, const Json& r) {
             const std::int64_t n = r["asn"];
             return n < 65536 ? std::format("AS{}", n) : std::format("AS{} ({}.{})", n, n >> 16, n & 65535); }},
        {"ipam.asnrange", [](Store&, const Entry&, const Json& r) { return std::format("{} ({}-{})", text(r, "name"), r["start"].dump(), r["end"].dump()); }},
        {"ipam.vlan", with_suffix("name", "vid")},
        {"ipam.vrf", with_suffix("name", "rd")},
        {"ipam.fhrpgroup", [](Store& s, const Entry& e, const Json& r) {
             const std::string n = text(r, "name");
             std::string out = (n.empty() ? "" : n + " ") + Store::label(e, "protocol", r["protocol"]) + ": " + r["group_id"].dump();
             if (auto ips = s.related(e, r, "ip_addresses", 1); ips && !ips->rows.empty()) out += " (" + text(ips->rows[0], "address") + ")";
             return out; }},
        {"ipam.fhrpgroupassignment", [](Store& s, const Entry& e, const Json& r) {
             return std::format("{}: {} ({})", s.display(e, r, "interface"), s.display(e, r, "group"), r["priority"].dump()); }},
        {"ipam.vlantranslationrule", [](Store& s, const Entry& e, const Json& r) {
             return std::format("{} -> {} ({})", r["local_vid"].dump(), r["remote_vid"].dump(), s.display(e, r, "policy")); }},
        {"tenancy.contactassignment", [](Store& s, const Entry& e, const Json& r) {
             const std::string p = text(r, "priority");
             return s.display(e, r, "contact") + (p.empty() ? "" : " (" + Store::label(e, "priority", r["priority"]) + ")") + " -> " + s.display(e, r, "object"); }},
        {"users.user", column("username")},
        // The full v1 secret is never shown.
        {"users.token", [](Store&, const Entry&, const Json& r) {
             const std::string key = text(r, "key"), secret = text(r, "plaintext");
             return !key.empty() ? key : secret.size() < 6 ? std::string() : std::string(34, '*') + secret.substr(secret.size() - 6); }},
        {"vpn.l2vpn", with_suffix("name", "identifier")},
        {"vpn.l2vpntermination", [](Store& s, const Entry& e, const Json& r) { return s.display(e, r, "assigned_object") + " <> " + s.display(e, r, "l2vpn"); }},
        {"vpn.tunneltermination", [](Store& s, const Entry& e, const Json& r) { return s.display(e, r, "tunnel") + ": Termination " + r["id"].dump(); }},
    };
    return all;
}

}  // namespace

std::string ip_range_text(const Json& first, const Json& last) {
    const std::string a = ip_text(first, false), b = ip_text(last, false), mask = std::to_string(first.get_binary().back());
    if (a == b) return a + "-" + b + "/" + mask;
    const char sep = a.contains(':') ? ':' : '.';
    const auto x = split(a, sep), y = split(b, sep);
    std::vector<std::string> base;
    for (size_t i = 0; i < std::min(x.size(), y.size()); ++i)
        if (x[i] == y[i]) base.push_back(x[i]);
    return join(base, 0, base.size(), sep) + sep + join(x, base.size(), x.size(), sep) + "-" + join(y, base.size(), y.size(), sep) + "/" + mask;
}

Query Store::visible(const Entry& e, string_view action) const {
    Query q(cat, e);
    q.seen_by(db, viewer.id, viewer.superuser);
    viewer.restrict(q, action, e);
    return q;
}

Json Store::allowed(const Entry& e, const Json& id, string_view action) {
    Query q = visible(e, action);
    q.where(std::format("o.\"{}\" = {}", e.pk->column, q.param(id)));
    auto rows = q.rows(db, 1);
    return rows.empty() ? Json() : std::move(rows[0]);
}

const Json& Store::get(const Entry& e, const Json& id) {
    static const Json none;
    if (!id.is_number_integer()) return none;
    const auto key = std::pair(&e, id.get<std::int64_t>());
    if (auto it = cache_.find(key); it != cache_.end()) return it->second;
    auto rows = db.query(std::format("SELECT * FROM \"{}\" WHERE \"{}\" = ?1", e.model->table, e.pk->column), {id});
    return cache_[key] = rows.empty() ? Json() : std::move(rows[0]);
}

std::string Store::display(const Entry& e, const Json& row) {
    if (row.is_null()) return {};
    if (auto it = namers().find(e.key); it != namers().end()) return it->second(*this, e, row);
    if (auto shown = plugin_display(*this, e, row)) return *shown;
    // Device and VM components carry an optional physical label.
    if (e.key.starts_with("dcim.") && row.contains("label") && row.contains("name")) {
        const std::string l = text(row, "label");
        return l.empty() ? text(row, "name") : std::format("{} ({})", text(row, "name"), l);
    }
    for (const char* c : {"name", "label", "username"})
        if (std::string s = text(row, c); !s.empty()) return s;
    if (e.model->label == std::string_view("content type"))  // a type, as NetBox names it: "Site", not "content type #57"
        if (const Entry* t = cat.by_content_type(row["id"]); t && !t->model->label.empty()) {
            std::string s(t->model->label);
            s[0] = char(std::toupper(static_cast<unsigned char>(s[0])));
            return s;
        }
    return std::format("{} #{}", e.model->label, id(e, row).dump());
}

std::string Store::display(const Entry& e, const Json& row, string_view relation) {
    const auto r = related(e, row, relation, 1);
    return r && !r->rows.empty() ? display(*r->entry, r->rows[0]) : std::string();
}

std::optional<Store::Related> Store::related(const Entry& e, const Json& row, string_view relation, std::int64_t limit) {
    for (const GenericFk& g : e.model->generic_fks)
        if (g.name == relation) {
            const Json &type = row.at(std::string(find_field(*e.model, g.type_field)->column)), &oid = row.at(std::string(find_field(*e.model, g.id_field)->column));
            const Entry* t = type.is_null() ? nullptr : cat.by_content_type(type);
            if (!t) return Related{&e, {}};
            const Json& target = get(*t, oid);
            return Related{t, target.is_null() ? std::vector<Json>{} : std::vector<Json>{target}};
        }
    const auto link = find_link(cat, e, relation);
    if (!link) return {};
    const Entry& t = cat.at(link->target);
    if (link->kind == Link::Forward) {
        const Json& target = get(t, row.at(link->column));
        return Related{&t, target.is_null() ? std::vector<Json>{} : std::vector<Json>{target}};
    }
    Query q(cat, t);
    q.related_to(e, id(e, row), *link);
    return Related{&t, q.rows(db, limit)};
}

static std::optional<Link> tree_parent(const Catalog& cat, const Entry& e);

std::optional<std::int64_t> Store::count(const Entry& e, const Json& row, string_view relation) {
    const auto link = find_link(cat, e, relation);
    if (!link) return {};
    if (link->kind != Link::Forward && tree_parent(cat, e)) {
        const auto all = counts(e, std::vector<Json>{row}, relation);
        const auto n = all.find(id(e, row).dump());
        return n == all.end() ? 0 : n->second;
    }
    Query q = visible(cat.at(link->target));
    q.related_to(e, id(e, row), *link);
    return q.count(db);
}

std::optional<std::string> Store::count_relation(const Entry& e, string_view column) {
    // NetBox names some counts for the relation, not the type: "vm_count" counts virtual_machines.
    static const std::map<std::string, std::string> named = {{"vm_count", "virtual_machines"}, {"account_count", "accounts"}, {"count_circuits", "circuits"},
                                                             {"assignment_count", "assignments"}, {"users_count", "users"}};
    const std::string name(column);
    if (const auto a = named.find(name); a != named.end()) return find_link(cat, e, a->second) ? std::optional<std::string>(a->second) : std::nullopt;
    if (!column.ends_with("_count")) return {};
    const std::string base = name.substr(0, name.size() - 6);
    if (e.serializer >= 0)
        for (const Json& d : cat.serializer(e.serializer))
            if (d["name"] == name && d.contains("relation") && find_link(cat, e, d["relation"].get<std::string>())) return d["relation"].get<std::string>();
    if (e.spec->contains("reverse"))  // the counted type's reverse relation: "device_count" is dcim.device
        for (const Json& r : (*e.spec)["reverse"])
            if (r["from"].get<std::string>().ends_with("." + base) && find_link(cat, e, r["accessor"].get<std::string>())) return r["accessor"].get<std::string>();
    return {};
}

// The parent link of a tree model (a node whose "parent" is its own kind), else nothing.
static std::optional<Link> tree_parent(const Catalog& cat, const Entry& e) {
    const auto up = find_link(cat, e, "parent");
    if (up && up->kind == Link::Forward && up->target == e.key) return up;
    return std::nullopt;
}

std::map<std::string, std::int64_t> Store::counts(const Entry& e, const std::vector<Json>& rows, string_view relation) {
    const auto link = find_link(cat, e, relation);
    if (!link || rows.empty()) return {};
    const auto up = link->kind == Link::Forward ? std::nullopt : tree_parent(cat, e);
    if (!up) return direct_counts(e, rows, relation);
    // NetBox counts a tree cumulatively (add_related_count(cumulative=True)): a node counts the rows of its whole subtree.
    std::string in;
    for (const Json& row : rows) in += (in.empty() ? "" : ", ") + id(e, row).dump();
    const std::string pk = "\"" + std::string(e.pk->column) + "\"", table = "\"" + std::string(e.model->table) + "\"", parent = "\"" + up->column + "\"";
    const auto pairs = db.query("WITH RECURSIVE sub(root, node) AS (SELECT " + pk + ", " + pk + " FROM " + table + " WHERE " + pk + " IN (" + in + ") "
                                "UNION ALL SELECT sub.root, c." + pk + " FROM " + table + " c JOIN sub ON c." + parent + " = sub.node) SELECT root, node FROM sub");
    std::vector<Json> nodes;
    for (const Json& p : pairs) nodes.push_back({{std::string(e.pk->column), p["node"]}});
    const auto direct = direct_counts(e, nodes, relation);
    std::map<std::string, std::int64_t> out;
    for (const Json& p : pairs)
        if (const auto n = direct.find(p["node"].dump()); n != direct.end()) out[p["root"].dump()] += n->second;
    return out;
}

std::map<std::string, std::int64_t> Store::direct_counts(const Entry& e, const std::vector<Json>& rows, string_view relation) {
    std::map<std::string, std::int64_t> out;
    const auto link = find_link(cat, e, relation);
    if (!link || rows.empty()) return out;
    if (link->kind == Link::Forward) {
        for (const Json& row : rows) out[id(e, row).dump()] = count(e, row, relation).value_or(0);
        return out;
    }
    const Entry& target = cat.at(link->target);
    Query q = visible(target);
    std::string in;
    for (const Json& row : rows) in += (in.empty() ? "" : ", ") + q.param(id(e, row));
    const bool reverse = link->kind == Link::Reverse;
    const std::string key = reverse ? "o.\"" + link->column + "\"" : "l.\"" + link->near + "\"";
    const std::string extra = link->extra.empty() ? "" : " AND " + std::string(reverse ? "o." : "") + link->extra;
    q.where(key + " IN (" + in + ")" + extra);
    const std::string pk = "o.\"" + std::string(target.pk->column) + "\"";
    const std::string joins = reverse ? "" : "JOIN \"" + link->table + "\" l ON l.\"" + link->far + "\" = " + pk;
    const std::string columns = reverse ? key + " AS k, count(*) AS n" : key + " AS k, count(DISTINCT " + pk + ") AS n";
    for (const Json& r : q.select(db, columns, joins, "GROUP BY 1")) out[r["k"].dump()] = r["n"].get<std::int64_t>();
    return out;
}

Json Store::value(const Field& f, const Json& raw) {
    if (raw.is_null()) return raw;
    switch (f.type) {
        case Type::Boolean: return raw != 0;
        case Type::Decimal: return raw.is_number() ? Json(raw.get<double>()) : raw;
        case Type::Json: case Type::Array: return raw.is_string() ? Json::parse(raw.get_ref<const std::string&>()) : raw;
        case Type::IpAddress: case Type::IpNetwork: return ip_text(raw);
        case Type::DateTime: return time_for_api(raw);
        default: return f.django_type == "TimeZoneField" && raw == "" ? Json() : raw;
    }
}

std::string Store::label(const Entry& e, string_view field, const Json& raw) {
    if (raw.is_null()) return {};
    const std::string v = raw.is_string() ? raw.get<std::string>() : raw.dump();
    if (const Field* f = find_field(*e.model, field))
        for (const Choice& c : f->choices)
            if (c.value == v) return std::string(c.label);
    return v;
}

}  // namespace nbx
