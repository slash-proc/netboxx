#include "core/write.hpp"
#include "core/serialize.hpp"

#include <algorithm>
#include <cmath>
#include <format>

#include "core/ip.hpp"
#include "dcim/trace.hpp"

namespace nbx {
namespace {

std::int64_t descendants_count(Store& s, const Entry& e, const Json& row, const std::string& target_table, const std::string& column) {
    const std::string p = std::string(e.tree_path->column);
    return s.db.scalar(std::format("SELECT count(*) FROM \"{0}\" x WHERE x.\"{1}\" IN (SELECT id FROM \"{2}\" WHERE \"{3}\" = ?1 OR \"{3}\" LIKE ?1 || '.%')",
                                   target_table, column, e.model->table, p), {row[p]});
}

bool set(const Json& v) { return !v.is_null() && v != ""; }

// Later values win; objects are merged key by key, everything else is replaced.
void merge(Json& into, const Json& from) {
    for (const auto& [key, v] : from.items()) {
        const auto at = into.find(key);
        if (at != into.end() && at->is_object() && v.is_object() && !v.empty()) merge(*at, v);
        else into[key] = v;
    }
}

}  // namespace

std::string primary_ip_column(const Store& s, const Json& row) {
    const bool v4 = !row["primary_ip4_id"].is_null(), v6 = !row["primary_ip6_id"].is_null();
    return !v6 || (v4 && s.config.flag("PREFER_IPV4")) ? "primary_ip4_id" : "primary_ip6_id";
}

Json Serializer::object(const Entry& e, const Json& row, int shape, bool top) {
    if (row.is_null() || shape < 0) return nullptr;
    Json out = Json::object();
    for (const Json& def : s_.cat.serializer(shape)) {
        if (def.value("write_only", false)) continue;  // passwords, and switches that are not data
        bool known = true;
        Json v = field(e, row, def, top, known);
        if (v.is_discarded()) continue;
        if (!known) missing_.insert(e.key + "." + def["name"].get<std::string>());
        out.push_back({def["name"], std::move(v)});
    }
    return out;
}

Json Serializer::custom_fields(const Entry& e, const Json& row) {
    const Json data = Json::parse(row.value("custom_field_data", "{}"));
    Json out = Json::object();
    for (const Json& cf : s_.db.query(
             "SELECT f.name, f.type, f.related_object_type_id, c.extra_choices, c.base_choices FROM extras_customfield f LEFT JOIN extras_customfieldchoiceset c ON c.id = f.choice_set_id WHERE f.id IN (SELECT customfield_id FROM extras_customfield_object_types "
             "WHERE contenttype_id = ?1) ORDER BY f.group_name, f.weight, f.name", {e.content_type})) {
        const std::string name = cf["name"];
        Json v = data.contains(name) ? data[name] : Json();
        if (!v.is_null() && !cf["related_object_type_id"].is_null()) {
            const Entry* t = s_.cat.by_content_type(cf["related_object_type_id"]);
            if (v.is_array()) {
                for (Json& x : v) x = nested(*t, s_.get(*t, x));
            } else {
                v = nested(*t, s_.get(*t, v));
            }
        }
        if (!v.is_null() && (cf["type"] == "select" || cf["type"] == "multiselect")) {
            const Json choices = cf["extra_choices"].is_string() ? Json::parse(cf["extra_choices"].get_ref<const std::string&>()) : Json::array();
            const auto labelled = [&](const Json& x) -> Json {
                const auto at = std::find_if(choices.begin(), choices.end(), [&](const Json& c) { return c[0] == x; });
                if (at == choices.end() && set(cf["base_choices"])) missing_.insert(e.key + ".custom_fields.label");  // built-in lists are not carried
                return {{"value", x}, {"label", at == choices.end() ? x : (*at)[1]}};
            };
            if (v.is_array())
                for (Json& x : v) x = labelled(x);
            else v = labelled(v);
        }
        out.push_back({name, v});
    }
    return out;
}

Json Serializer::config_context(const Entry& e, const Json& row) {
    static const std::vector<std::pair<const char*, const char*>> limits{
        {"regions", "region_id"}, {"site_groups", "sitegroup_id"}, {"sites", "site_id"}, {"locations", "location_id"}, {"device_types", "devicetype_id"}, {"roles", "devicerole_id"}, {"platforms", "platform_id"},
        {"cluster_types", "clustertype_id"}, {"cluster_groups", "clustergroup_id"}, {"clusters", "cluster_id"}, {"tenant_groups", "tenantgroup_id"}, {"tenants", "tenant_id"}, {"tags", "tag_id"}};
    if (!contexts_) {
        contexts_.emplace();
        std::map<std::int64_t, size_t> place;
        for (const Json& c : s_.db.query("SELECT id, data FROM extras_configcontext WHERE is_active = 1 ORDER BY weight, name")) {
            place[c["id"]] = contexts_->size();
            contexts_->push_back({Json::parse(c["data"].get_ref<const std::string&>()), {}});
        }
        if (!place.empty())
            for (const auto& [table, column] : limits)
                for (const Json& r : s_.db.query(std::format("SELECT configcontext_id AS c, {} AS x FROM extras_configcontext_{}", column, table)))
                    if (const auto at = place.find(r["c"]); at != place.end()) (*contexts_)[at->second].only[table].insert(r["x"].get<std::int64_t>());
    }
    Json out = Json::object();
    if (!contexts_->empty()) {
        std::map<std::string, std::set<std::int64_t>> has;
        const auto put = [&](const char* limit, const Json& id) { if (id.is_number()) has[limit].insert(id.get<std::int64_t>()); };
        const auto put_tree = [&](const char* limit, const char* key, const Json& id) {  // and everything above it
            const Json& node = s_.get(s_.cat.at(key), id);
            if (node.is_null()) return;
            const std::string path = node["path"];
            for (size_t from = 0, dot; from < path.size(); from = dot + 1) {
                dot = std::min(path.find('.', from), path.size());
                has[limit].insert(std::stoll(path.substr(from, dot - from)));
            }
        };
        const auto of = [&](const char* key, const Json& id, const char* column) { const Json& r = s_.get(s_.cat.at(key), id); return r.is_null() ? Json() : r[column]; };
        const auto own = [&](const char* column) { return row.contains(column) ? row[column] : Json(); };
        put_tree("regions", "dcim.region", of("dcim.site", own("site_id"), "region_id"));
        put_tree("site_groups", "dcim.sitegroup", of("dcim.site", own("site_id"), "group_id"));
        put_tree("locations", "dcim.location", own("location_id"));
        put_tree("roles", "dcim.devicerole", own("role_id"));
        put_tree("platforms", "dcim.platform", own("platform_id"));
        put("sites", own("site_id")), put("device_types", own("device_type_id")), put("clusters", own("cluster_id")), put("tenants", own("tenant_id"));
        put("cluster_types", of("virtualization.cluster", own("cluster_id"), "type_id"));
        put("cluster_groups", of("virtualization.cluster", own("cluster_id"), "group_id"));
        put("tenant_groups", of("tenancy.tenant", own("tenant_id"), "group_id"));
        if (std::ranges::any_of(*contexts_, [](const Context& c) { return c.only.contains("tags"); }))
            for (const Json& t : s_.db.query("SELECT tag_id FROM extras_taggeditem WHERE content_type_id = ?1 AND object_id = ?2", {e.content_type, Store::id(e, row)})) put("tags", t["tag_id"]);
        for (const Context& c : *contexts_)
            if (std::ranges::all_of(c.only, [&](const auto& limit) { return std::ranges::any_of(has[limit.first], [&](auto id) { return limit.second.contains(id); }); })) merge(out, c.data);
    }
    if (const Json& local = row["local_context_data"]; local.is_string())
        if (const Json own = Json::parse(local.get_ref<const std::string&>()); own.is_object()) merge(out, own);
    return out;
}

Json Serializer::field(const Entry& e, const Json& row, const Json& def, bool top, bool& known) {
    const std::string name = def["name"], cls = def["class"], source = def["source"];
    const std::string id = Store::id(e, row).dump();
    if (cls == "NetBoxAPIHyperlinkedIdentityField" || cls == "HyperlinkedIdentityField") return base_ + e.api_path + id + "/";
    if (cls == "NetBoxURLHyperlinkedIdentityField")
        return base_ + (e.list_path.empty() ? "/" + e.api_path.substr(5) : e.list_path) + id + "/";
    if (name == "display") return s_.display(e, row);
    if (cls == "CustomFieldsDataField") return custom_fields(e, row);
    if (cls == "RelatedObjectCountField") {
        if (auto n = s_.count(e, row, def["relation"].get<std::string>())) return *n;
        known = false;
        return nullptr;
    }
    if (cls == "GFKSerializerField") {
        const auto r = s_.related(e, row, source);
        return r && !r->rows.empty() ? nested(*r->entry, r->rows[0]) : Json();
    }
    if (def.value("child", "") == "GenericObjectSerializer") {  // cable terminations
        Json out = Json::array();
        const std::string end = name == "a_terminations" ? "A" : "B";
        for (const Json& ct : s_.db.query("SELECT termination_type_id, termination_id FROM dcim_cabletermination WHERE cable_id = ?1 AND cable_end = ?2 ORDER BY id",
                                          {row["id"], end})) {
            const Entry& t = *s_.cat.by_content_type(ct["termination_type_id"]);
            out.push_back({{"object_type", t.key}, {"object_id", ct["termination_id"]}, {"object", nested(t, s_.get(t, ct["termination_id"]))}});
        }
        return out;
    }

    const Field* f = nullptr;
    for (const Field& x : e.model->fields)
        if (x.name == source || (x.column == source && x.target.empty())) f = &x;

    if (cls == "ContentTypeField" || def.value("child", "") == "ContentTypeField") {
        if (f) {
            const Json& t = row[std::string(f->column)];
            if (t.is_null()) return nullptr;
            // Types outside our scope still have a name.
            const auto r = s_.db.query("SELECT app_label || '.' || model AS k FROM django_content_type WHERE id = ?1", {t});
            return r.empty() ? Json() : r[0]["k"];
        }
        if (auto r = s_.related(e, row, source)) {
            Json out = Json::array();
            for (const Json& t : r->rows)
                out.push_back(t.contains("app_label") ? t["app_label"].get<std::string>() + "." + t["model"].get<std::string>()
                                                      : s_.db.scalar("SELECT app_label || '.' || model FROM django_content_type WHERE id = ?1", {Store::id(*r->entry, t)}).get<std::string>());
            std::sort(out.begin(), out.end());
            return out;
        }
    }
    if (def.contains("nested") || cls == "PrimaryKeyRelatedField" || def.value("child", "") == "SlugRelatedField") {
        if (auto r = s_.related(e, row, source)) {
            const bool many = def.value("many", false);
            auto show = [&](const Json& x) -> Json {
                if (def.contains("nested")) return object(*r->entry, x, def["nested"]);
                return def.value("child", "") == "SlugRelatedField" ? x["slug"] : Store::id(*r->entry, x);
            };
            if (!many) return r->rows.empty() ? Json() : show(r->rows[0]);
            Json out = Json::array();
            for (const Json& x : r->rows) out.push_back(show(x));
            return out;
        }
    }
    if (f) {
        const Json& raw = row[std::string(f->column)];
        if (cls == "ChoiceField") {
            if (raw.is_null() || raw == "") return nullptr;
            const Json v = Store::value(*f, raw);
            return {{"value", v}, {"label", Store::label(e, f->name, raw)}};
        }
        if (cls == "ImageField") return raw.is_null() || raw == "" ? Json() : Json(base_ + "/media/" + raw.get<std::string>());
        return Store::value(*f, raw);
    }
    // Tree totals are only worked out for the object itself. Where it is merely mentioned, NetBox shows the
    // field's default, or leaves the field out if it has none.
    if (!top && e.tree_path && name.ends_with("_count")) return def.contains("default") ? def["default"] : Json(Json::value_t::discarded);
    if (name == "primary_ip" && row.contains("primary_ip4_id")) {
        const Entry& ip = s_.cat.at("ipam.ipaddress");
        return object(ip, s_.get(ip, row[primary_ip_column(s_, row)]), def.value("nested", ip.nested));
    }
    if (Json v = computed(e, row, name, known); known) return name == "family" && def["class"] == "IntegerField" ? v["value"] : v;
    if (def.contains("default")) {
        known = true;
        return def["default"];
    }
    return nullptr;
}

Json Serializer::computed(const Entry& e, const Json& row, const std::string& name, bool& known) {
    const Node self{&e, Store::id(e, row)};
    if (name == "_depth" && e.tree_path) return std::ranges::count(row[std::string(e.tree_path->column)].get<std::string>(), '.');
    if (name == "_occupied" && is_cabled(e))
        return row.value("mark_connected", 0) != 0 || link_of(s_, self).has_value();
    if (name == "_occupied") {
        const bool device_bay = e.key == "dcim.devicebay";
        return row.value("enabled", 1) == 0 || (device_bay ? !row["installed_device_id"].is_null() : s_.count(e, row, "installed_module").value_or(0) > 0);
    }
    if (name == "link_peers" || name == "link_peers_type") {
        const bool type = name.ends_with("type");
        std::vector<Node> peers;
        if (!type || !row["cable_id"].is_null()) peers = link_peers(s_, self);
        if (type) return peers.empty() ? Json() : Json(peers[0].entry->key);
        Json out = Json::array();
        for (const Node& p : peers) out.push_back(nested(*p.entry, s_.get(*p.entry, p.id)));
        return out;
    }
    if (name.starts_with("connected_endpoints")) {
        const Json& p = s_.get(s_.cat.at("dcim.cablepath"), row["_path_id"]);
        if (name.ends_with("reachable")) return !p.is_null() && p["is_complete"] == 1 && p["is_active"] == 1;
        if (p.is_null() || p["is_complete"] != 1) return nullptr;
        const Json last = Json::parse(p["path"].get_ref<const std::string&>()).back();
        Json out = Json::array();
        const Entry* type = nullptr;
        for (const Json& n : last) {
            const std::string node = n;
            const auto cut = node.find(':');
            type = s_.cat.by_content_type(std::stoll(node.substr(0, cut)));
            out.push_back(nested(*type, s_.get(*type, std::stoll(node.substr(cut + 1)))));
        }
        if (name.ends_with("type")) return type ? Json(type->key) : Json();
        return out;
    }
    // Totals that include everything further down the tree.
    if (e.tree_path && name.ends_with("_count")) {
        if (name == "contact_count")
            return s_.db.scalar("SELECT count(DISTINCT m.contact_id) FROM tenancy_contact_groups m JOIN tenancy_contactgroup g ON g.id = m.contactgroup_id "
                                "WHERE g.path = ?1 OR g.path LIKE ?1 || '.%'", {row["path"]});
        std::string what = name.substr(0, name.size() - 6);
        if (what == "virtualmachine") what = "virtual_machine";
        for (const Json& r : (*e.spec)["reverse"]) {
            const std::string from = r["from"];
            if (r.contains("type_field") || r["many_to_many"].get<bool>() || from == e.key) continue;
            if (std::string(s_.cat.at(from).model->label) == [&] { std::string t = what; std::ranges::replace(t, '_', ' '); return t; }() || from.ends_with("." + what)) {
                const Field* f = find_field(*s_.cat.at(from).model, r["field"].get<std::string>());
                if (f) return descendants_count(s_, e, row, std::string(s_.cat.at(from).model->table), std::string(f->column));
            }
        }
    }
    if (name == "family") {
        for (const char* c : {"prefix", "address", "start_address"})
            if (row.contains(c)) {
                const int v = row[c].get_binary()[0];
                return {{"value", v}, {"label", std::format("IPv{}", v)}};
            }
    }
    if (name == "parent_device") {
        const auto bay = s_.db.query("SELECT device_id FROM dcim_devicebay WHERE installed_device_id = ?1", {row["id"]});
        if (bay.empty()) return nullptr;
        return nested(e, s_.get(e, bay[0]["device_id"]));
    }
    if (name == "user_count") return s_.db.scalar("SELECT count(*) FROM users_user_groups WHERE group_id = ?1", {row["id"]});
    if (name == "children" && row.contains("_children")) return row["_children"];
    if (name == "mac_address" && row.contains("primary_mac_address_id"))
        return s_.db.scalar("SELECT mac_address FROM dcim_macaddress WHERE id = ?1", {row["primary_mac_address_id"]});
    if (name == "utilization" && e.key == "ipam.vlangroup") {
        const Json n = s_.db.scalar("SELECT round((SELECT count(*) FROM ipam_vlan WHERE group_id = ?1) * 100.0 / nullif(?2, 0), 2)", {row["id"], row["total_vlan_ids"]});
        if (n.is_null()) return n;
        const std::string s = std::format("{}", n.get<double>());  // a string, always with a decimal point
        return s.contains('.') ? s : s + ".0";
    }
    if (name.starts_with("allocated_") && e.key == "virtualization.cluster")
        return s_.db.scalar(std::format("SELECT sum({}) FROM virtualization_virtualmachine WHERE cluster_id = ?1", name == "allocated_vcpus" ? "vcpus" : name == "allocated_memory" ? "memory" : "disk"), {row["id"]});
    if (name == "is_module_compatible" || name == "is_bay_compatible") {
        // Compatible unless both the bay and the module type name bay types and none is shared.
        const bool bay = name == "is_module_compatible";
        const Json module_type = bay ? s_.db.scalar("SELECT module_type_id FROM dcim_module WHERE module_bay_id = ?1", {row["id"]}) : row["module_type_id"];
        const Json bay_id = bay ? row["id"] : row["module_bay_id"];
        auto types = [&](const Entry& owner, const Json& id) {
            std::set<std::int64_t> out;
            if (const auto r = s_.related(owner, s_.get(owner, id), "module_bay_types"))
                for (const Json& t : r->rows) out.insert(t["id"].get<std::int64_t>());
            return out;
        };
        if (module_type.is_null() || bay_id.is_null()) return true;
        const auto a = types(s_.cat.at("dcim.modulebay"), bay_id), b = types(s_.cat.at("dcim.moduletype"), module_type);
        return a.empty() || b.empty() || std::ranges::any_of(a, [&](auto t) { return b.contains(t); });
    }
    if (name == "config_context") return config_context(e, row);
    if (name == "choices_count" && !set(row["base_choices"])) return row["extra_choices"].is_string() ? Json::parse(row["extra_choices"].get_ref<const std::string&>()).size() : 0;
    if (e.key == "dcim.macaddress" && name == "is_primary") {
        const Entry* t = row["assigned_object_type_id"].is_null() ? nullptr : s_.cat.by_content_type(row["assigned_object_type_id"]);
        const Json on = t ? s_.get(*t, row["assigned_object_id"]) : Json();
        return !on.is_null() && on.value("primary_mac_address_id", Json()) == row["id"];
    }
    if (name == "action_is_available") return row["action_type"] == "webhook" || row["action_type"] == "script" || row["action_type"] == "notification";
    if (name == "asn_count" && e.key == "ipam.asnrange") return s_.db.scalar("SELECT count(*) FROM ipam_asn WHERE asn BETWEEN ?1 AND ?2", {row["start"], row["end"]});
    if ((name == "protocol" || name == "ports") && row.contains("port_mappings")) {
        const auto [protocol, ports] = single_protocol(Json::parse(row["port_mappings"].get<std::string>()));
        if (name == "ports") return ports;
        if (protocol.is_null()) return protocol;
        std::string label = protocol;
        std::ranges::transform(label, label.begin(), [](unsigned char c) { return char(std::toupper(c)); });
        return {{"value", protocol}, {"label", label}};
    }
    if (name == "unit_count") return Json::parse(row["units"].get<std::string>()).size();
    if (name == "data_type") {
        const std::string t = row["type"];
        if (t == "integer") return "integer";
        if (t == "decimal") return "number";
        if (t == "boolean") return "boolean";
        if (t == "object" || t == "json") return "object";
        if (t == "multiselect" || t == "multiobject") return "array";
        return "string";
    }
    if (name == "l2vpn_termination") {
        const auto r = s_.related(e, row, "l2vpn_terminations", 1);
        return r && !r->rows.empty() ? nested(*r->entry, r->rows[0]) : Json();
    }
    known = false;
    return nullptr;
}

}  // namespace nbx
