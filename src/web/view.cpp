#include "web/view.hpp"
#include "core/preferences.hpp"
#include "web/visit.hpp"

#include <algorithm>
#include <format>
#include <optional>
#include <functional>
#include <set>

#include "core/ip.hpp"
#include "core/serialize.hpp"
#include "core/settings.hpp"
#include "web/connections.hpp"
#include "dcim/trace.hpp"
#include "dcim/elevation.hpp"
#include "ipam/space.hpp"
#include "plugins/describe.hpp"

namespace nbx {
namespace {

std::string arg(const Query::Args& args, string_view name, const std::string& fallback = {}) {
    for (const auto& [k, v] : args)
        if (k == name) return v;
    return fallback;
}

int number(const std::string& s, int fallback, int low, int high) {
    try { return std::clamp(std::stoi(s), low, high); } catch (const std::exception&) { return fallback; }
}

std::string title_case(std::string s) {
    std::ranges::replace(s, '_', ' ');
    if (!s.empty()) s[0] = char(std::toupper(static_cast<unsigned char>(s[0])));
    static const std::set<std::string> upper{"id", "ip", "vlan", "vrf", "asn", "rd", "mac", "url", "vm", "cid", "mtu", "oob", "lag", "rir", "u", "poe", "ssid", "gps", "vpn", "vdc"};
    std::string out, word;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i < s.size() && s[i] != ' ') { word += s[i]; continue; }
        std::string low = word;
        std::ranges::transform(low, low.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (upper.contains(low)) std::ranges::transform(word, word.begin(), [](unsigned char c) { return char(std::toupper(c)); });
        out += (out.empty() ? "" : " ") + word;
        word.clear();
    }
    return out;
}

std::string field_label(const Entry& e, const std::string& name) {
    if (const auto& s = *e.spec; s.contains("table") && s["table"].is_object())
        for (const Json& c : s["table"]["columns"])
            if (c["name"] == name && c["label"].is_string() && c["label"] != "") return c["label"];
    return title_case(name);
}

std::string safe_colour(const std::string& c) {
    const bool ok = c.size() == 6 && std::ranges::all_of(c, [](unsigned char x) { return std::isxdigit(x); });
    return ok ? c : "";
}

Json plain(const std::string& text, bool code = false) { return {{"kind", text.empty() ? "none" : code ? "code" : "text"}, {"text", text}}; }

// Coordinates, and a link to the map when MAPS_URL is set. Its {lat} and {lon} are filled in; without them the pair goes on the end.
Json gps(const std::string& maps, double lat, double lon) {
    const std::string la = std::format("{}", lat), lo = std::format("{}", lon), pair = la + ", " + lo;
    if (maps.empty()) return plain(pair, true);
    std::string url = maps;
    if (!url.contains("{lat}") && !url.contains("{lon}")) url += la + "," + lo;
    for (const auto& [key, val] : {std::pair<std::string, std::string>{"{lat}", la}, {"{lon}", lo}})
        for (size_t p; (p = url.find(key)) != std::string::npos;) url.replace(p, key.size(), val);
    return {{"kind", "gps"}, {"text", pair}, {"map", url}};
}

}  // namespace

std::string query_string(const Query::Args& args, const std::vector<std::string>& drop, const Query::Args& add) {
    std::string out;
    auto put = [&](const std::string& k, const std::string& v) { out += (out.empty() ? "?" : "&") + url_encode(k) + "=" + url_encode(v); };
    for (const auto& [k, v] : args)
        if (!v.empty() && !std::ranges::contains(drop, k)) put(k, v);
    for (const auto& [k, v] : add) put(k, v);
    return out.empty() ? "?" : out;
}

namespace {

// Each area of the app has its own colour, as patch cables do.
std::string hue(string_view menu) {
    static const std::map<string_view, string_view> all{
        {"Organization", "violet"}, {"Racks", "amber"}, {"Devices", "coral"}, {"Connections", "pink"}, {"Wireless", "sky"}, {"IPAM", "blue"}, {"VPN", "violet"},
        {"Virtualization", "pink"}, {"Circuits", "amber"}, {"Power", "red"}, {"Cooling", "sky"}, {"Provisioning", "coral"}, {"Customization", "violet"}, {"Operations", "blue"}, {"Admin", "red"}};
    const auto it = all.find(menu);
    return std::string(it == all.end() ? "coral" : it->second);
}

const std::vector<std::string> paging{"page", "embed"};

}  // namespace

std::string heading(const Entry& e) { return title_case(std::string(e.model->label_plural)); }

std::string url_encode(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += char(c);
        else out += std::format("%{:02X}", c);
    }
    return out;
}

std::string href(const Entry& e, const Json& id) { return e.list_path.empty() ? "" : e.list_path + id.dump() + "/"; }

Json View::navigation(string_view path) const {
    Json out = Json::array();
    for (const Menu& m : menus()) {
        Json groups = Json::array();
        bool open = false, scripts = m.label == "Customization" && settings().scripts && s_.viewer.can("view", s_.cat.at("extras.script"));
        for (const MenuGroup& g : m.groups) {
            Json items = Json::array();
            for (const MenuItem& i : g.items) {
                const Entry* e = s_.cat.by_list_path(i.path);  // only pages that exist
                if (const auto key = connection_type(i.path); !key.empty()) e = s_.cat.find(key);
                if (i.path == "/dcim/rack-elevations/") e = s_.cat.by_list_path("/dcim/racks/");  // shown to whoever may see racks
                const bool ours = i.path == "/core/system/" || i.path == "/core/background-queues/";
                if (ours ? !s_.viewer.superuser : !e || !s_.viewer.can("view", *e)) continue;
                const bool active = path.starts_with(i.path);
                open |= active;
                items.push_back({{"label", i.label}, {"path", i.path}, {"active", active}});
                if (i.path == "/core/system/") {  // NetBox's "Plugins" follows it: the list of those that are on, for whoever may see System
                    const bool here = path == "/plugins/";
                    open |= here;
                    items.push_back({{"label", "Plugins"}, {"path", "/plugins/"}, {"active", here}});
                }
            }
            if (scripts) {  // Scripts comes first in Customization, only while the setting is on and the viewer may view them
                const bool active = path.starts_with("/extras/scripts/");
                open |= active, items.insert(items.begin(), Json{{"label", "Scripts"}, {"path", "/extras/scripts/"}, {"active", active}}), scripts = false;
            }
            if (!items.empty()) groups.push_back({{"label", g.label == m.label ? string_view{} : g.label}, {"items", items}});
        }
        if (!groups.empty()) out.push_back({{"label", m.label}, {"groups", groups}, {"open", open}, {"hue", hue(m.label)}});
    }
    // The menus of plugins: a type's item for who may view it, a page's item for who has all it needs.
    for (const Plugin& p : plugins())
        for (const Json& m : p.manifest["menu"]) {
            Json groups = Json::array();
            bool open = false;
            for (const Json& g : m["groups"]) {
                Json items = Json::array();
                for (const Json& i : g["items"]) {
                    const Entry* e = i.contains("model") ? s_.cat.find(p.type(i["model"].get<std::string>())) : nullptr;
                    if (i.contains("model") && (!e || !s_.viewer.can("view", *e))) continue;
                    if (i.contains("needs") && !std::ranges::all_of(i["needs"], [&](const Json& n) { return has_permission(s_.viewer, s_.cat, n.get<std::string>()); })) continue;
                    const std::string to = e ? e->list_path : "/plugins/" + p.name + "/" + i["page"].get<std::string>();
                    const bool active = path.starts_with(to);
                    open |= active;
                    items.push_back({{"label", i["label"]}, {"path", to}, {"active", active}});
                }
                if (!items.empty()) groups.push_back({{"label", g.value("label", "")}, {"items", items}});
            }
            if (!groups.empty()) out.push_back({{"label", m["label"]}, {"groups", groups}, {"open", open}, {"hue", "coral"}});
        }
    return out;
}

Json View::link(const Entry& e, const Json& row) {
    Json out{{"kind", "link"}, {"text", s_.display(e, row)}, {"href", href(e, Store::id(e, row))}};
    if (const auto c = row.find("color"); c != row.end() && c->is_string())
        if (const std::string hex = safe_colour(*c); !hex.empty()) out["hex"] = hex;
    if (out["href"] == "") out["kind"] = "text";
    return out;
}

Json View::cell(const Entry& e, const Json& row, const std::string& path, int depth) {
    if (row.is_null() || depth > 4) return plain("");
    if (path == "pk") {  // accessor "pk": the object itself, linked with its number (rack reservation's "Reservation")
        Json out = link(e, row);
        out["text"] = Store::id(e, row).dump();
        return out;
    }
    if (path == "u_height" && e.key == "dcim.rack") return plain(std::format("{}U", row["u_height"].get<double>()));  // NetBox's "{{ value }}U"
    if (path == "schema__properties" && e.key == "dcim.moduletypeprofile") {  // the attribute names of the schema
        const Json schema = row["schema"].is_string() ? Json::parse(row["schema"].get<std::string>()) : row["schema"];
        std::string text;
        if (schema.is_object() && schema.contains("properties"))
            for (const auto& [name, options] : schema["properties"].items()) text += (text.empty() ? "" : ", ") + name;
        return plain(text);
    }
    if (path.starts_with("cf_") && depth == 0) {
        for (const Json& f : custom_fields(e))
            if (f["name"] == path.substr(3)) return custom_value(f, row);
        return nullptr;
    }
    const auto cut = path.find("__");
    const std::string head = path.substr(0, cut);
    const bool more = cut != std::string::npos;

    const Field* f = nullptr;
    for (const Field& x : e.model->fields)
        if (x.name == head || x.column == head) f = &x;
    if (f && f->target.empty()) {
        const Json& raw = row[std::string(f->column)];
        if (raw.is_null() || raw == "") return plain("");
        if (!f->choices.empty()) {
            Json out{{"kind", "text"}, {"text", Store::label(e, f->name, raw)}};
            const Json& spec = *e.spec;
            if (spec.contains("colors") && spec["colors"].contains(head) && spec["colors"][head].is_object()) {
                const std::string v = raw.is_string() ? raw.get<std::string>() : raw.dump();
                if (const auto c = spec["colors"][head].find(v); c != spec["colors"][head].end() && c->is_string())
                    out["kind"] = "pill", out["colour"] = *c;
            }
            return out;
        }
        switch (f->type) {
            case Type::Boolean:  // NetBox's BooleanColumn with false_mark=None: False is a dash
                if (raw == 0 && std::set<std::string>{"dcim.devicerole.vm_role", "dcim.devicetype.is_full_depth", "extras.customfield.required", "extras.customfield.unique", "ipam.rir.is_private"}.contains(std::string(e.key) + "." + head)) return plain("—");
                return {{"kind", "bool"}, {"text", raw != 0 ? "Yes" : "No"}, {"on", raw != 0}};
            case Type::DateTime: return plain(time_for_people(raw));
            case Type::Json: case Type::Array: {
                const Json v = Store::value(*f, raw);
                if (v.empty()) return plain("");
                std::string text;
                if (v.is_array() && std::ranges::none_of(v, [](const Json& x) { return x.is_structured(); })) {
                    for (const Json& x : v) text += (text.empty() ? "" : ", ") + (x.is_string() ? x.get<std::string>() : x.dump());
                    return plain(text);
                }
                return plain(v.dump(), true);
            }
            case Type::IpAddress: case Type::IpNetwork: case Type::Mac: case Type::Wwn: {
                Json out = plain(raw.is_binary() ? ip_text(raw) : raw.get<std::string>(), true);
                return out;
            }
            default: break;
        }
        if (f->django_type == "ColorField") return {{"kind", "swatch"}, {"text", ""}, {"hex", safe_colour(raw)}};
        return plain(raw.is_string() ? raw.get<std::string>() : raw.is_number_float() ? std::format("{}", raw.get<double>()) : raw.dump());
    }
    if (head == "primary_ip" && row.contains("primary_ip4_id")) return cell(e, row, primary_ip_column(s_, row).substr(0, 11), depth + 1);
    if (head == "reachable") {  // the connection is up end to end
        if (!is_cabled(e)) return nullptr;
        const auto p = trace(s_, {{&e, Store::id(e, row)}});
        return plain(p && p->complete && p->active ? "Yes" : "No");
    }
    const bool destinations = path == "_path__destinations";
    if (head == "link_peer" || head == "link_peers" || head == "connection" || destinations) {
        if (!is_cabled(e)) return nullptr;
        const Node self{&e, Store::id(e, row)};
        std::vector<Node> ends;
        if (head == "link_peer" || head == "link_peers") ends = link_peers(s_, self);
        else if (const auto p = trace(s_, {self}); p && p->complete) ends = p->hops.back();
        Json items = Json::array();
        for (const Node& n : ends) {
            const Json& r = s_.get(*n.entry, n.id);
            if (s_.allowed(*n.entry, Store::id(*n.entry, r), "view").is_null()) {  // hidden: its number only, as elsewhere
                items.push_back(plain("#" + std::to_string(n.id)));
                continue;
            }
            for (const char* parent : {"device", "circuit"})
                if (find_field(*n.entry->model, parent)) {
                    const auto owner = s_.related(*n.entry, r, parent, 1);
                    if (owner && !owner->rows.empty() && s_.allowed(*owner->entry, Store::id(*owner->entry, owner->rows[0]), "view").is_null())
                        items.push_back(plain("#" + Store::id(*owner->entry, owner->rows[0]).dump()));
                    else items.push_back(cell(*n.entry, r, parent, depth + 1));
                    if (head != "link_peer") items.back()["sep"] = " > ";  // NetBox's export: "device > port"
                }
            items.push_back(link(*n.entry, r));
        }
        return items.empty() ? plain("") : Json{{"kind", "list"}, {"items", items}, {"text", ""}};
    }
    if (e.key == "dcim.cable" && (head.starts_with("a_terminations") || head.starts_with("b_terminations"))) {
        Json items = Json::array();
        for (const Json& ct : s_.db.query("SELECT termination_type_id, termination_id FROM dcim_cabletermination WHERE cable_id = ?1 AND cable_end = ?2 ORDER BY id",
                                          {row["id"], head[0] == 'a' ? "A" : "B"})) {
            const Entry& t = *s_.cat.by_content_type(ct["termination_type_id"]);
            const Json& r = s_.get(t, ct["termination_id"]);
            for (const char* parent : {"device", "circuit"})
                if (find_field(*t.model, parent)) items.push_back(cell(t, r, parent, depth + 1));
            items.push_back(link(t, r));
        }
        return items.empty() ? plain("") : Json{{"kind", "list"}, {"items", items}, {"text", ""}};
    }

    if (head == "get_utilization" || head == "get_power_utilization" || head == "utilization") {  // the same numbers as the detail pages
        std::optional<double> pct;
        if (e.key == "dcim.rack") pct = head == "get_utilization" ? Racks(s_, {row}).used(row) : rack_power(s_, row);
        else if (e.key == "ipam.aggregate") pct = aggregate_used(s_.db, row);
        else if (e.key == "ipam.prefix") pct = prefix_used(s_.db, row);
        else if (e.key == "ipam.iprange") pct = range_used(s_.db, row);
        else if (e.key == "ipam.vlangroup" && row["total_vlan_ids"].get<double>() > 0)
            pct = s_.db.scalar("SELECT count(*) FROM ipam_vlan WHERE group_id = ?1", {row["id"]}).get<std::int64_t>() * 100.0 / row["total_vlan_ids"].get<double>();
        if (pct) return plain(std::format("{:.1f}%", std::round(*pct * 10) / 10));  // halves up, as the original rounds
    }
    if (head == "unit_count" && e.key == "dcim.rackreservation") return plain(std::to_string(Json::parse(row["units"].get<std::string>()).size()));
    if (head == "vrf" && (e.key == "ipam.prefix" || e.key == "ipam.iprange") && row.value("vrf_id", Json()).is_null()) return plain("Global");  // NetBox's VRF_LINK
    if (head == "mappings" && (e.key == "dcim.frontport" || e.key == "dcim.rearport")) {  // "Rear Splice:1, Rear Splice:2": every other end, with its position
        const bool front = e.key == "dcim.frontport";
        std::string text;
        for (const Json& m : s_.db.query(front ? "SELECT p.name AS n, m.rear_port_position AS pos FROM dcim_portmapping m JOIN dcim_rearport p ON p.id = m.rear_port_id WHERE m.front_port_id = ?1 ORDER BY m.id"
                                               : "SELECT p.name AS n, m.front_port_position AS pos FROM dcim_portmapping m JOIN dcim_frontport p ON p.id = m.front_port_id WHERE m.rear_port_id = ?1 ORDER BY m.id",
                                         {row["id"]}))
            text += (text.empty() ? "" : ", ") + m["n"].get<std::string>() + ":" + std::to_string(m["pos"].get<std::int64_t>());
        return plain(text);
    }
    if (head == "unit_list" && e.key == "dcim.rackreservation") {  // "0-2, 10, 14-16", as NetBox's array_to_string
        std::vector<std::int64_t> units;
        for (const Json& u : Json::parse(row["units"].get<std::string>())) units.push_back(u.get<std::int64_t>());
        std::ranges::sort(units);
        std::string text;
        for (size_t i = 0; i < units.size();) {
            size_t j = i;
            while (j + 1 < units.size() && units[j + 1] == units[j] + 1) ++j;
            text += (text.empty() ? "" : ", ") + (j > i ? std::format("{}-{}", units[i], units[j]) : std::to_string(units[i]));
            i = j + 1;
        }
        return plain(text);
    }
    if (head == "color_name" && e.key == "dcim.cable") {  // NetBox's ColorChoices label of the colour, blank if it has none
        static const std::map<std::string, std::string> names{
            {"aa1409", "Dark Red"}, {"f44336", "Red"}, {"e91e63", "Pink"}, {"ffe4e1", "Rose"}, {"ff66ff", "Fuchsia"}, {"9c27b0", "Purple"},
            {"673ab7", "Dark Purple"}, {"3f51b5", "Indigo"}, {"2196f3", "Blue"}, {"03a9f4", "Light Blue"}, {"00bcd4", "Cyan"}, {"009688", "Teal"},
            {"00ffff", "Aqua"}, {"2f6a31", "Dark Green"}, {"4caf50", "Green"}, {"8bc34a", "Light Green"}, {"cddc39", "Lime"}, {"ffeb3b", "Yellow"},
            {"ffc107", "Amber"}, {"ff9800", "Orange"}, {"ff5722", "Dark Orange"}, {"795548", "Brown"}, {"c0c0c0", "Light Grey"}, {"9e9e9e", "Grey"},
            {"607d8b", "Dark Grey"}, {"111111", "Black"}, {"ffffff", "White"}};
        const auto c = names.find(row["color"].get<std::string>());
        return plain(c == names.end() ? "" : c->second);
    }
    if (head == "status" && e.key == "dcim.devicebay") {  // the installed device's status, "Vacant" when none
        if (row["installed_device_id"].is_null()) return plain("Vacant");
        const Entry& d = s_.cat.at("dcim.device");
        const Json& dev = s_.get(d, row["installed_device_id"]);
        return dev.is_null() ? plain("") : plain(Store::label(d, "status", dev["status"]));
    }
    if (head == "attributes" && e.key == "dcim.moduletype") {  // the profile's attributes with this type's data, sorted by title
        std::map<std::string, std::string> pairs;
        if (!row.value("profile_id", Json()).is_null() && !row.value("attribute_data", Json()).is_null()) {
            const Json profile = s_.get(s_.cat.at("dcim.moduletypeprofile"), row["profile_id"]);
            const Json schema = profile.is_null() ? Json() : profile["schema"].is_string() ? Json::parse(profile["schema"].get<std::string>()) : profile["schema"];
            const Json data = row["attribute_data"].is_string() ? Json::parse(row["attribute_data"].get<std::string>()) : row["attribute_data"];
            if (schema.is_object() && schema.contains("properties") && data.is_object())
                for (const auto& [name, options] : schema["properties"].items()) {  // NetBox's title(): first letter up, nothing else
                    std::string key = options.value("title", name);
                    key[0] = char(std::toupper(static_cast<unsigned char>(key[0])));
                    const Json v = data.value(name, Json());
                    std::string text = v.is_null() ? "None" : v.is_boolean() ? (v ? "True" : "False") : v.is_array() ? "" : v.is_string() ? v.get<std::string>() : v.dump();
                    if (v.is_array())
                        for (const Json& x : v) text += (text.empty() ? "" : ", ") + (x.is_string() ? x.get<std::string>() : x.dump());
                    pairs[key] = text;
                }
        }
        Json items = Json::array();
        for (const auto& [k, v] : pairs) items.push_back(plain(k + ": " + v));
        return items.empty() ? plain("") : Json{{"kind", "list"}, {"items", items}, {"text", ""}};
    }
    if (head == "choices" && e.key == "extras.customfield") {  // NetBox's ChoicesColumn: the labels, nine and "(N more)" past ten
        const auto sets = s_.db.query("SELECT * FROM extras_customfieldchoiceset WHERE id = ?1", {row["choice_set_id"]});
        if (sets.empty()) return plain("");
        const auto all = s_.cat.choices(sets[0]);
        std::string text;
        for (size_t i = 0; i < all.size() && i < (all.size() > 10 ? 9u : 10u); ++i) text += (i ? ", " : "") + all[i].label;
        if (all.size() > 10) text += std::format(", ({} more)", all.size() - 10);
        return plain(text);
    }
    if (head == "items" && e.key == "extras.tag")  // tagged objects of the tag, as the list's count
        return plain(std::to_string(s_.db.scalar("SELECT count(*) FROM extras_taggeditem WHERE tag_id = ?1", {row["id"]}).get<std::int64_t>()));
    if (head == "asn_asdot" && e.key == "ipam.asn") {  // ASDOT: "1.10" above 16 bits, the number below
        const std::int64_t asn = row["asn"].get<std::int64_t>();
        return plain(asn >= 65536 ? std::format("{}.{}", asn / 65536, asn % 65536) : std::to_string(asn));
    }
    if (head == "vid_ranges_items" && e.key == "ipam.vlangroup") {  // "1-100, 200", as NetBox's ArrayColumn of the ranges
        std::string text;
        for (const Json& r : Json::parse(row["vid_ranges"].get<std::string>())) {
            const auto lo = r[0].get<std::int64_t>(), hi = r[1].get<std::int64_t>();
            text += (text.empty() ? "" : ", ") + (hi > lo ? std::format("{}-{}", lo, hi) : std::to_string(lo));
        }
        return plain(text);
    }
    // NetBox's counts are filters on the list: the visible rows that match, as the list would show them.
    if (head == "asn_count" && (e.key == "circuits.provider" || e.key == "dcim.site")) {
        Query q = s_.visible(s_.cat.at("ipam.asn"));
        q.filter({{e.key == "dcim.site" ? "site_id" : "provider_id", std::to_string(Store::id(e, row).get<std::int64_t>())}});
        return plain(std::to_string(q.count(s_.db)));
    }
    if (head == "child_count" && e.key == "ipam.aggregate") {  // prefixes inside it, any VRF
        Query q = s_.visible(s_.cat.at("ipam.prefix"));
        q.filter({{"within_include", ip_text(row["prefix"])}});
        return plain(std::to_string(q.count(s_.db)));
    }
    if (e.key == "circuits.circuit" && (head == "termination_a" || head == "termination_z")) {  // NetBox's CIRCUITTERMINATION_LINK: the end's site or provider network
        const auto end = s_.related(e, row, head, 4);
        if (!end || end->rows.empty()) return plain("");
        const Json& t = end->rows[0];
        if (!t.value("_site_id", Json()).is_null()) return link(s_.cat.at("dcim.site"), s_.get(s_.cat.at("dcim.site"), t["_site_id"]));
        if (!t.value("_provider_network_id", Json()).is_null()) return link(s_.cat.at("circuits.providernetwork"), s_.get(s_.cat.at("circuits.providernetwork"), t["_provider_network_id"]));
        return plain("");
    }
    if (e.key == "dcim.cable" && (head == "termination_a" || head == "termination_b")) {  // NetBox's termination of that end: the first one, linked
        const auto ct = s_.db.query("SELECT termination_type_id, termination_id FROM dcim_cabletermination WHERE cable_id = ?1 AND cable_end = ?2 ORDER BY id LIMIT 1",
                                    {row["id"], head.back() == 'a' ? "A" : "B"});
        if (ct.empty()) return plain("");
        const Entry& t = *s_.cat.by_content_type(ct[0]["termination_type_id"]);
        Json out = link(t, s_.get(t, ct[0]["termination_id"]));
        out["text"] = s_.display(t, s_.get(t, ct[0]["termination_id"]));  // the termination's own name, without its device or circuit
        return out;
    }
    const std::string end_kind = head.size() > 2 ? head.substr(0, head.size() - 2) : "";
    if (e.key == "dcim.cable" && (end_kind == "device" || end_kind == "rack" || end_kind == "location" || end_kind == "site") && (head.ends_with("_a") || head.ends_with("_b"))) {  // NetBox's CableTerminationsColumn: the end's own device, rack, location or site
        const std::string kind = end_kind, column = "_" + kind + "_id";
        const auto found = s_.db.query("SELECT " + column + " AS id FROM dcim_cabletermination WHERE cable_id = ?1 AND cable_end = ?2 AND " + column + " IS NOT NULL ORDER BY id LIMIT 1",
                                       {row["id"], head.ends_with("_a") ? "A" : "B"});
        if (found.empty()) return plain("");
        return link(s_.cat.at("dcim." + kind), s_.get(s_.cat.at("dcim." + kind), found[0]["id"]));
    }
    // NetBox's reverse names are plural: "l2vpn_termination" is the list "l2vpn_terminations", first one shown.
    const std::string relation = head == "l2vpn_termination" || head == "tunnel_termination" ? head + "s" : head;
    const auto r = s_.related(e, row, relation, 4);
    if (!r) {
        // "<thing>_count" columns: table() counts them in one query per column; this is the single-cell fallback.
        if (const auto relation = s_.count_relation(e, head))
            if (auto n = s_.count(e, row, *relation)) return plain(std::to_string(*n));
        return nullptr;
    }
    if (r->rows.empty()) return plain("");
    if (more) return cell(*r->entry, r->rows[0], path.substr(cut + 2), depth + 1);
    if (r->rows.size() == 1) return link(*r->entry, r->rows[0]);
    Json items = Json::array();
    for (size_t i = 0; i < std::min<size_t>(r->rows.size(), 3); ++i) items.push_back(link(*r->entry, r->rows[i]));
    return {{"kind", "list"}, {"items", items}, {"text", ""}, {"more", r->rows.size() > 3}};
}

std::string table_name(const Entry& e) { return std::string(e.model->class_name) + "Table"; }

const std::vector<Json>& View::custom_fields(const Entry& e) {
    const auto known = custom_fields_.find(e.key);
    if (known != custom_fields_.end()) return known->second;
    return custom_fields_[e.key] = s_.db.query("SELECT * FROM extras_customfield WHERE id IN (SELECT customfield_id FROM extras_customfield_object_types WHERE contenttype_id = ?1) AND ui_visible <> 'hidden' ORDER BY group_name, weight, name", {e.content_type});
}

Json View::custom_value(const Json& f, const Json& row) {
    const Json data = Json::parse(row.value("custom_field_data", "{}")), v = data.value(f["name"].get<std::string>(), Json());
    if (v.is_boolean()) return {{"kind", "bool"}, {"text", v.get<bool>() ? "Yes" : "No"}, {"on", v}};
    const Entry* t = f["related_object_type_id"].is_null() ? nullptr : s_.cat.by_content_type(f["related_object_type_id"]);
    const auto target = [&](const Json& id) { const Json& r = s_.get(*t, id); return r.is_null() ? plain("") : link(*t, r); };
    if (t && v.is_number_integer()) return target(v);
    if (v.is_array() && std::ranges::none_of(v, [](const Json& x) { return x.is_structured(); })) {
        Json items = Json::array();
        for (const Json& x : v) items.push_back(t && x.is_number_integer() ? target(x) : plain(x.is_string() ? x.get<std::string>() : x.dump()));
        return items.empty() ? plain("") : Json{{"kind", "list"}, {"items", items}, {"text", ""}};
    }
    return plain(v.is_null() ? "" : v.is_string() ? v.get<std::string>() : v.dump());
}

std::string View::column_label(const Entry& e, const std::string& name) {
    if (name.starts_with("cf_"))
        for (const Json& f : custom_fields(e))
            if (name.compare(3, std::string::npos, f["name"].get_ref<const std::string&>()) == 0) return s_.display(s_.cat.at("extras.customfield"), f);
    return field_label(e, name);
}

// Those of a saved table layout, else the person's own choice, else NetBox's standard.
std::vector<std::string> View::column_names(const Entry& e, const Query::Args& args, bool embedded) {
    Json names;
    if (const std::string id = arg(args, "tableconfig_id"); all_digits(id) && id.size() < 19) {
        const Json c = s_.allowed(s_.cat.at("extras.tableconfig"), std::stoll(id));
        if (!c.is_null() && c["object_type_id"] == e.content_type && (c["shared"] == 1 || c["user_id"] == s_.viewer.id)) names = Json::parse(c["columns"].get<std::string>());
    }
    if (names.is_null() && !embedded && s_.viewer.id) names = preference(s_, "tables." + table_name(e) + ".columns");
    if (!names.is_array() || names.empty()) names = e.spec->contains("table") && (*e.spec)["table"].is_object() ? (*e.spec)["table"].value("default", Json::array()) : Json::array();
    std::vector<std::string> out;
    for (const Json& name : names)
        if (name.is_string() && name != "pk" && name != "actions" && std::ranges::none_of(args, [&](const auto& a) { return a.first == "exclude" && a.second == name.get_ref<const std::string&>(); })) out.push_back(name);
    return out;
}

std::vector<View::Col> View::chosen_columns(const Entry& e, const std::vector<std::string>& names) {
    std::vector<Col> out;
    if (!e.spec->contains("table") || !(*e.spec)["table"].is_object()) return out;
    for (const std::string& name : names) {
        std::string path = name;
        bool known = false;
        for (const Json& c : (*e.spec)["table"]["columns"])
            if (c["name"] == name) {
                known = true;
                if (c["accessor"].is_string() && !(e.key == "dcim.cable" && c["accessor"] == "terminations")) path = c["accessor"];  // a cable's side columns keep their names: the end is part of the column
            }
        if (name.starts_with("cf_")) known = std::ranges::any_of(custom_fields(e), [&](const Json& f) { return f["name"] == name.substr(3); }), path = name;
        if (!known) continue;
        for (size_t p; (p = path.find('.')) != std::string::npos;) path.replace(p, 1, "__");
        out.push_back({name, path});
    }
    return out;
}

Json View::columns(const Entry& e) {
    std::vector<std::string> names = column_names(e, {}, false);
    const size_t shown = names.size();
    if (e.spec->contains("table") && (*e.spec)["table"].is_object())
        for (const Json& c : (*e.spec)["table"]["columns"])
            if (const std::string n = c["name"]; n != "pk" && n != "actions" && !std::ranges::contains(names, n)) names.push_back(n);
    for (const Json& f : custom_fields(e))
        if (const std::string n = "cf_" + f["name"].get<std::string>(); !std::ranges::contains(names, n)) names.push_back(n);
    // Every column the type has is offered; a cell without logic of its own stays blank (see table()).
    Json out = Json::array();
    for (const Col& c : chosen_columns(e, names)) {
        const bool on = std::ranges::find(names, c.name) - names.begin() < std::ptrdiff_t(shown);
        out.push_back({{"name", c.name}, {"label", column_label(e, c.name)}, {"on", on}});
    }
    return out;
}

Json table_look(Store& s) {
    const Json where = preference(s, "pagination.placement", "bottom");
    return {{"top", where == "top" || where == "both"}, {"bottom", where != "top"}, {"striped", preference(s, "ui.tables.striping") == "true"}};
}

Json View::table(const Entry& e, const Query::Args& args, bool embedded, const Shape* shape) {
    Query q = s_.visible(e);
    if (shape) q.where(shape->where);
    if (shape && shape->narrow) shape->narrow(q);
    q.filter(args);
    const std::string sort = arg(args, "sort"), list_path = shape ? shape->list_path : e.list_path;
    if (!sort.empty()) q.order(sort);
    else q.table_order();
    const std::int64_t total = q.count(s_.db);
    const int size = shape && shape->all ? int(std::max<std::int64_t>(1, total)) : embedded ? number(arg(args, "per_page"), 10, 1, 1000) : page_size(s_, args);
    const int pages = std::max<int>(1, int((total + size - 1) / size));
    const int page = number(arg(args, "page"), 1, 1, pages);
    const auto rows = q.rows(s_.db, size, std::int64_t(page - 1) * size);

    std::vector<Col> cols = chosen_columns(e, column_names(e, args, embedded));
    if (shape && !shape->columns.empty()) {  // without columns of its own, the type's
        cols.clear();
        for (const auto& [label, name, path] : shape->columns) cols.push_back({name, path, label});
    }

    Json head = Json::array(), body = Json::array();
    std::vector<Json> cells(rows.size(), Json::array());
    for (const Col& c : cols) {
        std::vector<Json> column;
        const auto relation = s_.count_relation(e, c.path);  // a count column: all its numbers in one query
        const auto totals = relation ? s_.counts(e, rows, *relation) : std::map<std::string, std::int64_t>{};
        for (const Json& row : rows) {
            Json v;
            if (relation) {
                const auto n = totals.find(Store::id(e, row).dump());
                v = plain(std::to_string(n == totals.end() ? 0 : n->second));
            } else v = cell(e, row, c.path);
            column.push_back(v.is_null() ? Json{{"kind", "nologic"}, {"col", c.path}} : v);  // no logic yet: marked (tests/columns_web.py), blank, the heading stays
        }
        bool sortable = false;
        for (const Field& f : e.model->fields) sortable |= f.name == c.path;
        const bool up = sort == c.path, down = sort == "-" + c.path;
        head.push_back({{"name", c.path}, {"label", c.label.empty() ? column_label(e, c.name) : c.label}, {"sortable", sortable && !embedded}, {"dir", up ? "up" : down ? "down" : ""},
                        {"href", list_path + query_string(args, {"sort", "page", "embed"}, {{"sort", (up ? "-" : "") + c.path}})}});
        for (size_t i = 0; i < rows.size(); ++i) cells[i].push_back(std::move(column[i]));
    }
    for (size_t i = 0; i < rows.size(); ++i) {
        const std::string url = href(e, Store::id(e, rows[i]));
        // The first text column is the way in, unless something already links there.
        const bool linked = std::ranges::any_of(cells[i], [&](const Json& c) { return c.value("href", "") == url; });
        if (!linked && !url.empty()) {
            for (size_t k = 0; k < cells[i].size(); ++k) {
                Json& c = cells[i][k];
                if (c["kind"] == "text" || c["kind"] == "code" || (c["kind"] == "none" && cols[k].path == "name")) {
                    if (c["kind"] == "none") c["text"] = s_.display(e, rows[i]);  // unnamed objects still need a way in, in the name column only
                    c["mono"] = c["kind"] == "code", c["kind"] = "link", c["href"] = url;
                    break;
                }
            }
        }
        int depth = 0;
        if (e.tree_path && arg(args, "sort").empty()) depth = int(std::ranges::count(rows[i][std::string(e.tree_path->column)].get<std::string>(), '.'));
        body.push_back({{"id", Store::id(e, rows[i])}, {"cells", cells[i]}, {"depth", depth}});
    }
    auto at = [&](int p) { return list_path + query_string(args, paging, {{"page", std::to_string(p)}}); };
    Json out{{"head", head}, {"rows", body}, {"total", total}, {"page", page}, {"pages", pages}, {"embedded", embedded}, {"selectable", false},
            {"first", total ? std::int64_t(page - 1) * size + 1 : 0}, {"last", std::min<std::int64_t>(total, std::int64_t(page) * size)},
            {"previous", page > 1 ? at(page - 1) : ""}, {"next", page < pages ? at(page + 1) : ""},
            {"all", list_path + query_string(args, {"page", "embed", "exclude", "per_page"})}, {"label", e.model->label_plural}};
    out.update(table_look(s_));
    return out;
}

Json View::filters(const Entry& e, const Query::Args& args) {
    Json selects = Json::array(), chips = Json::array();
    std::set<std::string> shown;
    const Json& spec = *e.spec;
    if (spec.contains("filters"))
        for (const Field& f : e.model->fields) {
            if (f.choices.empty() || f.choices.size() > 60 || selects.size() == 3) continue;
            if (std::ranges::none_of(spec["filters"], [&](const Json& x) { return x[0] == f.name && x[5].is_null(); })) continue;
            // Offer only the values in use.
            Json options = Json::array();
            const std::string now = arg(args, f.name);
            for (const Json& r : s_.visible(e).select(s_.db, std::format("o.\"{}\" AS v, count(*) AS n", f.column), "", "GROUP BY 1 ORDER BY 2 DESC")) {
                if (r["v"].is_null() || r["v"] == "") continue;
                const std::string v = r["v"].is_string() ? r["v"].get<std::string>() : r["v"].dump();
                options.push_back({{"value", v}, {"label", Store::label(e, f.name, r["v"])}, {"count", r["n"]}, {"on", v == now}});
            }
            if (options.size() < 2 && now.empty()) continue;
            shown.insert(std::string(f.name));
            selects.push_back({{"name", f.name}, {"label", field_label(e, std::string(f.name))}, {"options", options}});
        }
    Json hidden = Json::array();
    for (const auto& [k, v] : args) {
        if (v.empty() || k == "q" || k == "page" || shown.contains(k)) continue;
        hidden.push_back({{"name", k}, {"value", v}});
        if (k == "sort" || k == "per_page" || k == "embed" || k == "exclude") continue;
        std::string text = v;
        for (const Json& f : spec["filters"])  // show names, not ids
            if (f[0] == k && (k.ends_with("_id") || k == "id") && v.find_first_not_of("0123456789") == std::string::npos) {
                const Entry* at = &e;
                std::string path = f[2];
                while (at && !path.empty() && path != "id" && path != "pk") {
                    const auto cut = path.find("__");
                    std::string step = path.substr(0, cut);
                    if (step.ends_with("_id")) step.resize(step.size() - 3);
                    const auto l = find_link(s_.cat, *at, step);
                    at = l ? &s_.cat.at(l->target) : nullptr;
                    path = cut == std::string::npos ? "" : path.substr(cut + 2);
                }
                if (at)
                    if (const std::string d = s_.display(*at, s_.get(*at, std::stoll(v))); !d.empty()) text = d;
            }
        Query::Args rest;
        for (const auto& a : args)
            if (a != std::pair(k, v)) rest.push_back(a);
        chips.push_back({{"label", title_case(k.ends_with("_id") ? k.substr(0, k.size() - 3) : k)}, {"value", v == "null" ? "none" : text}, {"href", e.list_path + query_string(rest, paging)}});
    }
    return {{"selects", selects}, {"chips", chips}, {"hidden", hidden}, {"q", arg(args, "q")}};
}

Json View::attribute(const Entry& e, const Json& row, const Json& def) {
    const std::string cls = def["class"], name = def["name"];
    std::string path = def.value("accessor", name);
    for (size_t p; (p = path.find('.')) != std::string::npos;) path.replace(p, 1, "__");
    Json value;
    if (cls == "GPSCoordinatesAttr") {
        value = row["latitude"].is_null() || row["longitude"].is_null() ? plain("") : gps(s_.config.text("MAPS_URL"), row["latitude"].get<double>(), row["longitude"].get<double>());
    } else if (cls == "NestedObjectAttr" || cls == "RelatedObjectAttr") {
        const auto r = path.contains("__") ? std::nullopt : s_.related(e, row, path, 1);
        if (r && !r->rows.empty()) {  // show where it sits: parents first, or its group
            Json items = Json::array();
            Json at = r->rows[0];
            const bool tree = r->entry->tree_path && at.contains("parent_id");
            items.push_back(link(*r->entry, at));
            for (int i = 0; tree && i < 6 && !at["parent_id"].is_null(); ++i) {
                at = s_.get(*r->entry, at["parent_id"]);
                items.insert(items.begin(), link(*r->entry, at));
            }
            if (!tree && def.contains("grouped_by") && def["grouped_by"].is_string())
                if (Json g = cell(*r->entry, at, def["grouped_by"]); g.is_object() && g["kind"] == "link") items.insert(items.begin(), g);
            value = {{"kind", "path"}, {"items", items}, {"text", ""}};
        } else {
            value = cell(e, row, path);
        }
    } else {
        value = cell(e, row, path);
    }
    if (value.is_null()) return value;
    if (def.contains("unit_accessor") && def["unit_accessor"].is_string() && value["kind"] == "text") {
        std::string unit = def["unit_accessor"];
        if (unit.starts_with("get_") && unit.ends_with("_display")) unit = unit.substr(4, unit.size() - 12);
        if (const Json u = cell(e, row, unit); u.is_object() && u["kind"] == "text") value["text"] = value["text"].get<std::string>() + " " + u["text"].get<std::string>();
    }
    if (def.contains("unit_attr") && def["unit_attr"].is_string() && value["kind"] == "text")
        if (const Json u = cell(e, row, def["unit_attr"]); u.is_object() && u["kind"] == "text") value["text"] = value["text"].get<std::string>() + " " + u["text"].get<std::string>();
    if (def.contains("format_string") && def["format_string"].is_string() && value["kind"] == "text") {
        std::string f = def["format_string"];
        if (const auto p = f.find("{}"); p != std::string::npos) value["text"] = f.replace(p, 2, value["text"].get<std::string>());
    }
    const Json label = def.contains("label") ? def["label"] : Json();
    return {{"label", label.is_string() ? label.get<std::string>() : title_case(name)}, {"value", value}};
}

Json View::related_counts(const Entry& e, const Json& row) {
    Json items = Json::array();
    std::set<std::string> seen;
    for (const Json& r : (*e.spec)["reverse"]) {
        const std::string from = r["from"];
        const Entry* t = s_.cat.find(from);
        if (!t || t->list_path.empty() || r.contains("type_field") || from == e.key || !t->spec->contains("filters")) continue;
        // Count through the list page's own filter, so the number always matches where the link goes.
        const std::string name = r["field"].get<std::string>() + "_id";
        if (std::ranges::none_of((*t->spec)["filters"], [&](const Json& f) { return f[0] == name && f[5].is_null(); }) || !seen.insert(from).second) continue;
        Query q = s_.visible(*t);
        try { q.filter({{name, Store::id(e, row).dump()}}); } catch (const BadRequest&) { continue; }
        if (const auto n = q.count(s_.db)) items.push_back({{"label", heading(*t)}, {"count", n}, {"href", t->list_path + "?" + name + "=" + Store::id(e, row).dump()}});
    }
    std::sort(items.begin(), items.end(), [](const Json& a, const Json& b) { return a["label"] < b["label"]; });
    return items;
}

Json View::connection(const Entry& e, const Json& row) {
    const auto path = trace(s_, {{&e, Store::id(e, row)}});
    if (!path) return nullptr;
    Json hops = Json::array();
    for (const auto& hop : path->hops) {
        Json nodes = Json::array();
        bool wire = false;
        for (const Node& n : hop) {
            const Json& r = s_.get(*n.entry, n.id);
            wire = n.entry->key == "dcim.cable" || n.entry->key == "wireless.wirelesslink";
            Json node = link(*n.entry, r);
            node["type"] = title_case(std::string(n.entry->model->label));
            if (wire) node["status"] = cell(*n.entry, r, "status");
            for (const char* p : {"device", "circuit", "power_panel"})
                if (!wire && find_field(*n.entry->model, p)) node["parent"] = cell(*n.entry, r, p);
            nodes.push_back(node);
        }
        hops.push_back({{"wire", wire}, {"nodes", nodes}});
    }
    const std::string state = path->split ? "split" : !path->complete ? "open" : path->active ? "up" : "inactive";
    static const std::map<std::string, std::string> words{{"split", "Path splits"}, {"open", "Does not reach an endpoint"}, {"up", "Connected end to end"}, {"inactive", "Complete, but a link is not connected"}};
    return {{"hops", hops}, {"state", state}, {"summary", words.at(state)}};
}

// Everything a device reaches through its cables, grouped by the device or circuit at the far end.
Json View::neighbours(const Entry& e, const Json& row) {
    std::map<std::string, Json> found;
    for (const char* key : {"dcim.interface", "dcim.consoleport", "dcim.consoleserverport", "dcim.powerport", "dcim.poweroutlet"}) {
        const Entry& t = s_.cat.at(key);
        for (const Json& r : s_.db.query(std::format("SELECT * FROM \"{}\" WHERE device_id = ?1 AND (cable_id IS NOT NULL{}) ORDER BY name COLLATE natural_sort", t.model->table,
                                                     t.key == "dcim.interface" ? " OR wireless_link_id IS NOT NULL" : ""), {Store::id(e, row)})) {
            std::optional<CablePath> p;
            try { p = trace(s_, {{&t, r["id"]}}); } catch (const UnsupportedPath&) { continue; }
            if (!p || !p->complete) continue;
            const auto wires = std::ranges::count_if(p->hops, [](const auto& hop) { return hop[0].entry->key == "dcim.cable" || hop[0].entry->key == "wireless.wirelesslink"; });
            for (const Node& n : p->hops.back()) {
                const Json& far = s_.get(*n.entry, n.id);
                Json owner = find_field(*n.entry->model, "device") ? cell(*n.entry, far, "device") : link(*n.entry, far);
                Json& group = found[owner["text"].get<std::string>()];
                if (group.is_null()) group = {{"owner", owner}, {"links", Json::array()}};
                group["links"].push_back({{"near", link(t, r)}, {"far", link(*n.entry, far)}, {"direct", p->hops.size() == 3}, {"via", wires > 1 ? std::format("{} cables", wires) : "circuit"}, {"active", p->active}});
            }
        }
    }
    Json out = Json::array();
    for (auto& [name, group] : found) out.push_back(group);
    return out;
}

Json View::panel(const Entry& e, const Json& row, const Json& def) {
    const std::string cls = def["class"];
    const auto is = [&](string_view base) { return cls == base || std::ranges::any_of(def["bases"], [&](const Json& b) { return b == base; }); };
    std::string title = def.contains("title") && def["title"].is_string() ? def["title"].get<std::string>() : "";
    if (is("ObjectAttributesPanel")) {
        Json items = Json::array();
        const Entry* owner = &e;
        Json subject = row;
        if (def.contains("accessor") && def["accessor"].is_string() && def["accessor"] != "object") {
            const auto r = s_.related(e, row, def["accessor"].get<std::string>(), 1);
            if (!r || r->rows.empty()) return nullptr;
            owner = r->entry, subject = r->rows[0];
        }
        if (def.contains("attrs"))
            for (const Json& a : def["attrs"])
                if (Json v = attribute(*owner, subject, a); !v.is_null() && v["value"]["kind"] != "none") items.push_back(v);
        if (items.empty()) return nullptr;
        return {{"kind", "attrs"}, {"title", title.empty() ? title_case(std::string(owner->model->label)) : title}, {"items", items}};
    }
    if (cls == "TagsPanel") {
        const auto tags = s_.related(e, row, "tags");
        Json items = Json::array();
        if (tags)
            for (const Json& t : tags->rows) items.push_back(link(*tags->entry, t));
        return items.empty() ? Json() : Json{{"kind", "tags"}, {"title", "Tags"}, {"items", items}};
    }
    if (cls == "CustomFieldsPanel") {
        const Json data = Json::parse(row.value("custom_field_data", "{}"));
        Json items = Json::array();
        const Entry& cf = s_.cat.at("extras.customfield");
        for (const Json& f : custom_fields(e)) {
            const auto v = data.find(f["name"].get<std::string>());
            if ((v == data.end() || v->is_null()) && f["ui_visible"] == "if-set") continue;
            const Json value = custom_value(f, row);
            items.push_back({{"label", s_.display(cf, f)}, {"value", value}});
        }
        return items.empty() ? Json() : Json{{"kind", "attrs"}, {"title", "Custom fields"}, {"items", items}};
    }
    if (cls == "CommentsPanel") {
        const std::string field = def.value("field_name", "comments");
        const Json text = row.contains(field) ? row[field] : Json();
        return !text.is_string() || text == "" ? Json() : Json{{"kind", "prose"}, {"title", title.empty() ? "Comments" : title}, {"text", text}};
    }
    if (cls == "JSONPanel" || cls == "TextCodePanel") {
        const std::string field = def.value("field_name", "");
        if (!row.contains(field) || !row[field].is_string() || row[field] == "") return nullptr;
        std::string text = row[field];
        if (cls == "JSONPanel") {
            const Json v = Json::parse(text);
            if (v.empty()) return nullptr;
            text = v.dump(2);
        }
        return {{"kind", "pre"}, {"title", title.empty() ? title_case(field) : title}, {"text", text}};
    }
    if (cls == "RelatedObjectsPanel") {
        Json items = related_counts(e, row);
        return items.empty() ? Json() : Json{{"kind", "counts"}, {"title", "Related objects"}, {"items", items}};
    }
    if (is("ObjectsTablePanel") && def.contains("model_label")) {
        std::string key = def["model_label"];
        std::ranges::transform(key, key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        const Entry* t = s_.cat.find(key);
        if (!t || t->list_path.empty()) return nullptr;
        Query::Args args;
        if (def.contains("filters") && def["filters"].is_object())
            for (const auto& [name, v] : def["filters"].items()) {
                std::string text = v.is_string() ? v.get<std::string>() : v.dump();
                if (text == "{pk}" || text == "{id}") text = Store::id(e, row).dump();
                else if (text.starts_with("{") || text.starts_with("<")) return nullptr;
                args.push_back({name, text});
            }
        Query q = s_.visible(*t);
        try {
            q.filter(args);
        } catch (const BadRequest&) { return nullptr; }
        const auto n = q.count(s_.db);
        if (!n) return nullptr;
        if (def.contains("exclude_columns") && def["exclude_columns"].is_array())
            for (const Json& c : def["exclude_columns"]) args.push_back({"exclude", c});
        args.push_back({"embed", "1"});
        return {{"kind", "table"}, {"title", title.empty() ? heading(*t) : title}, {"count", n}, {"src", t->list_path + query_string(args, {})}};
    }
    return nullptr;
}

Json View::detail(const Entry& e, const Json& row) {
    Json columns = Json::array(), wide = Json::array();
    if (e.spec->contains("layout") && (*e.spec)["layout"].is_array())
        for (const Json& r : (*e.spec)["layout"]) {
            if (r.size() == 1) {
                for (const Json& p : r[0])
                    if (Json v = panel(e, row, p); !v.is_null()) wide.push_back(v);
                continue;
            }
            for (size_t i = 0; i < r.size(); ++i) {
                while (columns.size() <= i) columns.push_back(Json::array());
                for (const Json& p : r[i])
                    if (Json v = panel(e, row, p); !v.is_null()) (v["kind"] == "table" ? wide : columns[i]).push_back(v);
            }
        }
    Json facts = Json::array();
    for (const char* c : {"status", "role", "site", "tenant"})
        if (Json v = cell(e, row, c); v.is_object() && v["kind"] != "none" && v["text"] != "") facts.push_back({{"label", title_case(c)}, {"value", v}});
    Json trail = Json::array();
    if (e.tree_path && row.contains("parent_id"))
        for (Json at = row; trail.size() < 8 && !at["parent_id"].is_null();) {
            at = s_.get(e, at["parent_id"]);
            trail.insert(trail.begin(), link(e, at));
        }
    else
        for (const char* p : {"device", "circuit", "virtual_machine"})
            if (find_field(*e.model, p))
                if (Json v = cell(e, row, p); v["kind"] == "link") trail.push_back(v);
    Json out{{"title", s_.display(e, row)}, {"type", title_case(std::string(e.model->label))}, {"plural", heading(e)}, {"list", e.list_path},
             {"api", e.api_path.empty() ? "" : e.api_path + Store::id(e, row).dump() + "/"}, {"trail", trail}, {"facts", facts},
             {"description", row.contains("description") && row["description"].is_string() ? row["description"] : Json("")},
             {"columns", columns}, {"wide", wide}, {"path", nullptr}, {"neighbours", Json::array()}, {"warning", ""}};
    try {
        if (is_cabled(e)) out["path"] = connection(e, row);
        if (e.key == "dcim.cable")  // a cable shows the whole path it is part of
            if (const auto ends = s_.db.query("SELECT termination_type_id, termination_id FROM dcim_cabletermination WHERE cable_id = ?1 AND cable_end = 'A' ORDER BY id LIMIT 1", {row["id"]}); !ends.empty())
                if (const Entry* t = s_.cat.by_content_type(ends[0]["termination_type_id"])) out["path"] = connection(*t, s_.get(*t, ends[0]["termination_id"]));
        if (e.key == "dcim.device") out["neighbours"] = neighbours(e, row);
    } catch (const UnsupportedPath& error) {
        out["warning"] = error.what();
    }
    return out;
}

Json View::numbers(const std::vector<std::string>& models) {
    static const std::map<string_view, string_view> hues{{"dcim.site", "violet"}, {"dcim.device", "coral"}, {"dcim.cable", "pink"}, {"ipam.prefix", "blue"}, {"ipam.ipaddress", "sky"}, {"virtualization.virtualmachine", "amber"}, {"circuits.circuit", "red"}};
    static constexpr string_view others[]{"coral", "amber", "pink", "violet", "blue", "sky", "red"};
    Json out = Json::array();
    for (const std::string& key : models)
        if (const Entry* e = s_.cat.find(key); e && !e->list_path.empty() && s_.viewer.can("view", *e)) {
            const auto known = hues.find(key);
            out.push_back({{"label", heading(*e)}, {"path", e->list_path}, {"hue", known == hues.end() ? others[out.size() % 7] : known->second}, {"count", s_.visible(*e).count(s_.db)}});
        }
    return out;
}

Json View::racks() {
    // Every rack as a small elevation: one unit is 4 tall, devices in the colour of their role.
    constexpr double unit = 4;
    std::map<std::int64_t, Json> racked;
    for (const Json& d : s_.visible(s_.cat.at("dcim.device")).select(s_.db, "o.id, o.name, o.rack_id, o.position, t.u_height, r.color, r.name AS role",
                                                 "JOIN dcim_devicetype t ON t.id = o.device_type_id JOIN dcim_devicerole r ON r.id = o.role_id AND o.rack_id IS NOT NULL AND o.position IS NOT NULL",
                                                 "ORDER BY o.face DESC, o.id"))
        racked[d["rack_id"].get<std::int64_t>()].push_back(d);
    constexpr int shown = 72;
    Json sites = Json::array();
    for (const Json& r : s_.visible(s_.cat.at("dcim.rack")).select(s_.db, "o.id, o.name, o.u_height, o.starting_unit, o.desc_units, s.id AS site_id, s.name AS site", "JOIN dcim_site s ON s.id = o.site_id",
                                               std::format("ORDER BY s.name COLLATE natural_sort, o.name COLLATE natural_sort LIMIT {}", shown))) {
        const double height = r["u_height"].get<double>();
        Json slots = Json::array();
        for (const Json& d : racked[r["id"].get<std::int64_t>()]) {
            const double u = std::max(d["u_height"].get<double>(), .5), from = d["position"].get<double>() - r["starting_unit"].get<double>();
            slots.push_back({{"y", (r["desc_units"] == 1 ? from : height - from - u) * unit + 3.4}, {"h", u * unit - .8}, {"hex", safe_colour(d["color"])},
                             {"href", "/dcim/devices/" + d["id"].dump() + "/"}, {"title", (d["name"].is_null() ? "Unnamed" : d["name"].get<std::string>()) + ", " + d["role"].get<std::string>()}});
        }
        if (sites.empty() || sites.back()["id"] != r["site_id"])
            sites.push_back({{"id", r["site_id"]}, {"name", r["site"]}, {"href", "/dcim/sites/" + r["site_id"].dump() + "/"}, {"racks", Json::array()}});
        sites.back()["racks"].push_back({{"name", r["name"]}, {"href", "/dcim/racks/" + r["id"].dump() + "/"}, {"height", height * unit + 6}, {"slots", slots}});
    }
    std::stable_sort(sites.begin(), sites.end(), [](const Json& a, const Json& b) {  // biggest first, so the wall packs tightly
        const auto size = [](const Json& s) { return std::pair(s["racks"].size() > 1 ? s["racks"].size() : 1, s["racks"][0]["height"].get<double>()); };
        return size(a) > size(b);
    });
    Json roles = Json::array();
    for (const Json& r : s_.visible(s_.cat.at("dcim.device")).select(s_.db, "r.id, r.name, r.color, count(*) AS n", "JOIN dcim_devicerole r ON r.id = o.role_id", "GROUP BY r.id ORDER BY n DESC, r.name LIMIT 10"))
        roles.push_back({{"name", r["name"]}, {"hex", safe_colour(r["color"])}, {"count", r["n"]}, {"href", "/dcim/devices/?role_id=" + r["id"].dump()}});
    const std::int64_t total = s_.visible(s_.cat.at("dcim.rack")).count(s_.db);
    return {{"sites", sites}, {"roles", roles}, {"hidden", total > shown ? total - shown : 0}};
}

Json View::networks() {
    // Fullest networks, by addresses recorded inside them.
    std::vector<Json> networks;
    for (const Json& p : s_.visible(s_.cat.at("ipam.prefix")).select(s_.db, "o.id, o.prefix, o.vrf_id, o.is_pool, o.status", "", "LIMIT 2000")) {
        if (p["status"] == "container") continue;
        const IpRange range = ip_range(p["prefix"]);
        const std::int64_t used = s_.db.scalar("SELECT count(DISTINCT substr(address, 1, length(address) - 1)) FROM ipam_ipaddress WHERE address BETWEEN ?1 AND ?2 AND vrf_id IS ?3",
                                               {range.first, range.last, p["vrf_id"]});
        const auto& raw = p["prefix"].get_binary();
        const double size = raw[0] == 4 && raw.back() < 31 && p["is_pool"] == 0 ? range.size - 2 : range.size;  // network and broadcast are not usable
        if (used) networks.push_back({{"text", ip_text(p["prefix"])}, {"href", "/ipam/prefixes/" + p["id"].dump() + "/"}, {"used", used},
                                      {"size", size < 1e9 ? std::format("{:.0f}", size) : std::format("{:.0e}", size)}, {"percent", std::min(100., used * 100. / size)}});
    }
    std::ranges::stable_sort(networks, std::greater{}, [](const Json& n) { return n["percent"].get<double>(); });
    if (networks.size() > 7) networks.resize(7);
    return networks;
}

Json View::cabling() {
    Json cables = Json::array();
    const Entry& cable = s_.cat.at("dcim.cable");
    for (const Json& c : s_.visible(s_.cat.at("dcim.cable")).select(s_.db, "coalesce(o.type, '') AS type, count(*) AS n", "", "GROUP BY 1 ORDER BY 2 DESC LIMIT 7"))
        cables.push_back({{"text", c["type"] == "" ? "No type" : Store::label(cable, "type", c["type"])}, {"count", c["n"]},
                          {"href", "/dcim/cables/" + (c["type"] == "" ? std::string() : "?type=" + url_encode(c["type"]))}});
    for (Json& c : cables) c["percent"] = c["count"].get<double>() * 100 / cables[0]["count"].get<double>();
    const Json paths = s_.db.query("SELECT count(*) AS total, coalesce(sum(is_complete AND is_active), 0) AS up FROM dcim_cablepath")[0];
    return {{"types", cables}, {"paths", paths}};
}

}  // namespace nbx
