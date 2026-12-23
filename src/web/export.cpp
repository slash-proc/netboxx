// Export of many objects: YAML documents for device and module types (as NetBox writes them), and CSV with the
// columns the import takes for every other type. ?export gives all rows of a list, a POST with ids gives those rows.
#include <format>
#include <map>
#include <optional>

#include "core/db.hpp"
#include "core/ip.hpp"
#include "core/yaml.hpp"
#include "web/forms.hpp"
#include "web/import.hpp"
#include "web/many.hpp"
#include "web/parts.hpp"

namespace nbx {

extern const Part export_part;
namespace {

// A column of a row, or null when the row has none.
Json cell(const Json& row, const std::string& column) { return row.contains(column) ? row.at(column) : Json(); }

// A field of a row as YAML: a relation by the name of the object it points to, decimals as numbers.
Json yaml_value(Store& s, const Field& f, const Json& row) {
    const Json v = cell(row, std::string(f.column));
    if (v.is_null()) return v;
    if (f.type == Type::ForeignKey || f.type == Type::OneToOne) {
        const Entry* target = s.cat.find(f.target);
        if (!target) return v;
        const std::vector<Json> found = s.db.query("SELECT name FROM " + std::string(target->model->table) + " WHERE id = ?1", {v});
        return found.empty() ? Json() : found[0]["name"];
    }
    if (f.type == Type::Decimal) return Json(v.is_string() ? std::stod(v.get<std::string>()) : v.get<double>());  // 1.0, not 1
    if (f.type == Type::Boolean) return Json(v.is_boolean() ? v.get<bool>() : v.get<int>() != 0);
    if (f.type == Type::Json && v.is_string()) return parse_json(v.get<std::string>());
    return v;
}

// The fields of a row that the YAML names, in the order given; a name the model lacks is left out.
Json fields_yaml(Store& s, const Entry& e, const Json& row, const std::vector<std::string>& names) {
    Json out = Json::object();
    for (const std::string& name : names)
        if (const Field* f = find_field(*e.model, name)) out[name] = yaml_value(s, *f, row);
    return out;
}

// A component list of a type: the component templates of the type, by their fields, in NetBox's order.
struct Kind {
    const char* list;
    const char* type;
    std::vector<std::string> names;
};

const std::vector<Kind> component_kinds{
    {"console-ports", "dcim.consoleporttemplate", {"name", "type", "label", "description"}},
    {"console-server-ports", "dcim.consoleserverporttemplate", {"name", "type", "label", "description"}},
    {"power-ports", "dcim.powerporttemplate", {"name", "type", "maximum_draw", "allocated_draw", "label", "description"}},
    {"power-outlets", "dcim.poweroutlettemplate", {"name", "type", "color", "power_port", "feed_leg", "label", "description"}},
    {"cooling-intakes", "dcim.coolingintaketemplate", {"name", "type", "diameter", "diameter_unit", "max_flow", "max_flow_unit", "label", "description"}},
    {"cooling-outflows", "dcim.coolingoutflowtemplate", {"name", "type", "diameter", "diameter_unit", "cooling_intake", "label", "description"}},
    {"interfaces", "dcim.interfacetemplate", {"name", "type", "channels", "channel_id", "enabled", "mgmt_only", "label", "description", "parent", "bridge", "poe_mode", "poe_type", "rf_role"}},
    {"front-ports", "dcim.frontporttemplate", {"name", "type", "color", "positions", "label", "description"}},
    {"rear-ports", "dcim.rearporttemplate", {"name", "type", "color", "positions", "label", "description"}},
    {"module-bays", "dcim.modulebaytemplate", {"name", "label", "position", "enabled", "description"}},
    {"device-bays", "dcim.devicebaytemplate", {"name", "label", "enabled", "description"}},
};

// The templates of one list that belong to a type, in the order NetBox lists them (by name in natural_sort, then id).
Json components(Store& s, const Kind& kind, const std::string& parent_field, std::int64_t parent) {
    const Entry& part = s.cat.at(kind.type);
    Json out = Json::array();
    for (const Json& row : s.db.query("SELECT * FROM " + std::string(part.model->table) + " WHERE " + parent_field + "_id = ?1 ORDER BY name COLLATE natural_sort, id", {parent})) {
        Json item = fields_yaml(s, part, row, kind.names);
        if (kind.list == std::string("module-bays")) {  // the module bay types the bay takes, by name; NetBox writes the key even when empty
            Json types = Json::array();
            for (const Json& t : s.db.query("SELECT t.name FROM dcim_modulebaytemplate_module_bay_types j JOIN dcim_modulebaytype t ON t.id = j.modulebaytype_id WHERE j.modulebaytemplate_id = ?1 ORDER BY t.name COLLATE natural_sort", {row["id"]}))
                types.push_back(t["name"]);
            item["module_bay_types"] = types;
        }
        out.push_back(item);
    }
    return out;
}

// The port mappings of a type, by the names of their ports.
Json port_mappings(Store& s, const std::string& parent_field, std::int64_t parent) {
    Json out = Json::array();
    const Entry& mapping = s.cat.at("dcim.porttemplatemapping");
    for (const Json& row : s.db.query("SELECT * FROM " + std::string(mapping.model->table) + " WHERE " + parent_field + "_id = ?1 ORDER BY id", {parent})) {
        const auto name_of = [&](const char* port, const char* key) {
            const Entry& e = s.cat.at(key);
            const std::vector<Json> found = s.db.query("SELECT name FROM " + std::string(e.model->table) + " WHERE id = ?1", {cell(row, port)});
            return found.empty() ? Json() : found[0]["name"];
        };
        out.push_back({{"front_port", name_of("front_port_id", "dcim.frontporttemplate")}, {"front_port_position", cell(row, "front_port_position")},
                       {"rear_port", name_of("rear_port_id", "dcim.rearporttemplate")}, {"rear_port_position", cell(row, "rear_port_position")}});
    }
    return out;
}

// One device or module type as the YAML NetBox writes: its fields, then its component lists.
Json type_yaml(Store& s, const Entry& e, const Json& row, const std::vector<std::string>& names) {
    Json doc = fields_yaml(s, e, row, names);
    const std::string parent_field = e.key == "dcim.moduletype" ? "module_type" : "device_type";
    const std::int64_t id = cell(row, "id").get<std::int64_t>();
    if (e.key == "dcim.moduletype") {
        Json types = Json::array();
        if (const auto related = s.related(e, row, "module_bay_types"))
            for (const Json& t : related->rows) types.push_back(t["name"]);
        doc["module_bay_types"] = types;
    }
    for (const Kind& kind : component_kinds) {
        if (e.key == "dcim.moduletype" && (kind.list == std::string("module-bays") || kind.list == std::string("device-bays"))) continue;
        Json list = components(s, kind, parent_field, id);
        if (!list.empty()) doc[kind.list] = list;
    }
    Json mappings = port_mappings(s, parent_field, id);
    if (!mappings.empty()) doc["port-mappings"] = mappings;
    return doc;
}

// The fields of a type's YAML document, as the import reads them.
std::vector<std::string> main_fields(const Entry& e, const Json& spec) {
    if (e.key == "dcim.devicetype")
        return {"manufacturer", "model", "slug", "description", "default_platform", "part_number", "u_height", "is_full_depth", "subdevice_role",
                "airflow", "cooling_method", "weight", "weight_unit", "end_of_life", "comments"};
    if (e.key == "dcim.moduletype")
        return {"profile", "manufacturer", "model", "part_number", "description", "weight", "weight_unit", "airflow", "cooling_method", "end_of_life", "attribute_data", "comments"};
    std::vector<std::string> out;
    for (const auto& [name, f] : spec.at("fields").items())
        if (name != "id") out.push_back(name);
    return out;
}

bool yaml_type(const Entry& e) { return e.key == "dcim.devicetype" || e.key == "dcim.moduletype"; }

// Quoted the way Python's csv module quotes, so it reads back the same.
std::string csv_field(const std::string& text) {
    if (text.find_first_of("\",\r\n") == std::string::npos) return text;
    std::string out = "\"";
    for (const char c : text) out += c == '"' ? "\"\"" : std::string(1, c);
    return out + "\"";
}

// The name of an object by an attribute (the one the import looks it up by), "" when it has none.
std::string named(Store& s, const Entry& target, const std::string& attr, const Json& id) {
    if (!id.is_number() || !find_field(*target.model, attr)) return "";
    const std::vector<Json> found = s.db.query("SELECT " + attr + " FROM " + std::string(target.model->table) + " WHERE id = ?1", {id});
    if (found.empty() || found[0][attr].is_null()) return "";
    return found[0][attr].is_string() ? found[0][attr].get<std::string>() : found[0][attr].dump();
}

// What the REST API takes but never shows, such as a password.
bool write_only(Store& s, const Entry& e, const std::string& name) {
    return e.serializer >= 0 && std::ranges::any_of(s.cat.serializer(e.serializer), [&](const Json& d) { return (d["name"] == name || d["source"] == name) && d.value("write_only", false); });
}

// A prefix's VLAN site or group, by name: the import narrows the VLAN of a prefix by it.
std::string narrowing_cell(Store& s, const std::string& name, const Json& row) {
    if (!cell(row, "vlan_id").is_number()) return "";
    const std::vector<Json> found = s.db.query("SELECT site_id, group_id FROM ipam_vlan WHERE id = ?1", {cell(row, "vlan_id")});
    if (found.empty()) return "";
    return name == "vlan_site" ? named(s, s.cat.at("dcim.site"), "name", found[0]["site_id"]) : named(s, s.cat.at("ipam.vlangroup"), "name", found[0]["group_id"]);
}

// The object type a content type id names, or null.
const Entry* type_of(Store& s, const Json& content_type) { return content_type.is_number() ? s.cat.by_content_type(content_type.get<std::int64_t>()) : nullptr; }

// The text of the object a reference names, or the id when it has no unique name: such a column is exported by id.
bool ambiguous(Store& s, const Entry& target, const std::string& attr, const Json& id) {
    const std::string name = named(s, target, attr, id);
    return name.empty() || s.db.scalar("SELECT count(*) FROM " + std::string(target.model->table) + " WHERE " + attr + " = ?1", {name}).get<std::int64_t>() > 1;
}

// The device or VM that the interface (or VM interface) of an assignment belongs to, as its id; vm says which.
Json owner_of(Store& s, const Json& type, const Json& id, bool& vm) {
    const Entry* t = type_of(s, type);
    vm = false;
    if (!t || !id.is_number()) return Json();
    if (t->key == "virtualization.vminterface") vm = true;
    else if (t->key != "dcim.interface") return Json();
    return s.db.scalar("SELECT " + std::string(vm ? "virtual_machine_id" : "device_id") + " FROM " + std::string(t->model->table) + " WHERE id = ?1", {id});
}

// The text of a column the import takes but the model does not have, read from the objects the row points to (see
// by_hand in import.cpp): a prefix's VLAN site or group, the interface of an address, MAC address or termination and its
// device or VM, a port's rear port, a child device's parent and bay, the site and location of a scoped object, and so on.
std::string hand_cell(Store& s, const Entry& e, const std::string& name, const Json& row) {
    const Json id = cell(row, "id");
    const Json type = cell(row, "assigned_object_type_id"), object = cell(row, "assigned_object_id");
    const Entry* iface = type_of(s, type);
    if (e.key == "ipam.prefix" && (name == "vlan_site" || name == "vlan_group")) return narrowing_cell(s, name, row);
    if (e.key == "ipam.service" && name == "parent") {  // the name of the device or VM the service belongs to
        const Entry* parent = type_of(s, cell(row, "parent_object_type_id"));
        return parent ? named(s, *parent, "name", cell(row, "parent_object_id")) : "";
    }
    if (e.key == "dcim.device" && name == "manufacturer") {
        const std::vector<Json> found = s.db.query("SELECT m.id FROM dcim_devicetype t JOIN dcim_manufacturer m ON m.id = t.manufacturer_id WHERE t.id = ?1", {cell(row, "device_type_id")});
        return found.empty() ? "" : named(s, s.cat.at("dcim.manufacturer"), "name", found[0]["id"]);
    }
    if (e.key == "ipam.ipaddress" && name == "fhrp_group") return iface && iface->key == "ipam.fhrpgroup" ? named(s, *iface, "name", object) : "";
    const bool assigned = e.key == "ipam.ipaddress" || e.key == "dcim.macaddress" || e.key == "vpn.l2vpntermination";
    if (assigned && name == "vlan") return iface && iface->key == "ipam.vlan" ? named(s, *iface, "name", object) : "";
    if (assigned && name == "interface") return iface && (iface->key == "dcim.interface" || iface->key == "virtualization.vminterface") ? named(s, *iface, "name", object) : "";
    if (assigned && (name == "device" || name == "virtual_machine")) {
        bool vm = false;
        const Json owner = owner_of(s, type, object, vm);
        return (name == "virtual_machine") != vm || owner.is_null() ? "" : named(s, s.cat.at(vm ? "virtualization.virtualmachine" : "dcim.device"), "name", owner);
    }
    if (e.key == "ipam.ipaddress" && (name == "is_primary" || name == "is_oob")) {  // yes or no, when the address has a device or VM
        bool vm = false;
        const Json owner = owner_of(s, type, object, vm);
        if (owner.is_null() || (name == "is_oob" && vm)) return "";
        const std::vector<Json> found = s.db.query("SELECT * FROM " + std::string(s.cat.at(vm ? "virtualization.virtualmachine" : "dcim.device").model->table) + " WHERE id = ?1", {owner});
        if (found.empty()) return "";
        const bool yes = name == "is_oob" ? cell(found[0], "oob_ip_id") == id : cell(found[0], "primary_ip4_id") == id || cell(found[0], "primary_ip6_id") == id;
        return yes ? "true" : "false";
    }
    if (e.key == "dcim.macaddress" && name == "is_primary") {  // whether it is the primary MAC address of its interface
        bool vm = false;
        if (owner_of(s, type, object, vm).is_null()) return "";
        const std::vector<Json> found = s.db.query("SELECT primary_mac_address_id FROM " + std::string(iface->model->table) + " WHERE id = ?1", {object});
        return !found.empty() && cell(found[0], "primary_mac_address_id") == id ? "true" : "false";
    }
    if (e.key == "vpn.tunneltermination") {
        const Json termination = cell(row, "termination_id"), termination_type = cell(row, "termination_type_id");
        if (name == "termination") {
            const Entry* t = type_of(s, termination_type);
            return t ? named(s, *t, "name", termination) : "";
        }
        bool vm = false;
        const Json owner = owner_of(s, termination_type, termination, vm);
        return (name == "virtual_machine") != vm || owner.is_null() ? "" : named(s, s.cat.at(vm ? "virtualization.virtualmachine" : "dcim.device"), "name", owner);
    }
    if (e.key == "dcim.frontport" && (name == "rear_port" || name == "rear_port_position")) {  // the mapping of the first position
        const std::vector<Json> found = s.db.query("SELECT rear_port_id, rear_port_position FROM dcim_portmapping WHERE front_port_id = ?1 AND front_port_position = 1 ORDER BY id LIMIT 1", {id});
        if (found.empty()) return "";
        return name == "rear_port" ? named(s, s.cat.at("dcim.rearport"), "name", found[0]["rear_port_id"]) : found[0]["rear_port_position"].dump();
    }
    if (e.key == "dcim.device" && (name == "parent" || name == "device_bay")) {
        const std::vector<Json> found = s.db.query("SELECT id, device_id FROM dcim_devicebay WHERE installed_device_id = ?1 ORDER BY id LIMIT 1", {id});
        if (found.empty()) return "";
        return name == "device_bay" ? named(s, s.cat.at("dcim.devicebay"), "name", found[0]["id"]) : named(s, s.cat.at("dcim.device"), "name", found[0]["device_id"]);
    }
    if (e.key == "wireless.wirelesslink" && (name == "device_a" || name == "device_b" || name == "site_a" || name == "site_b")) {  // of the interface of that side
        const char* side = name.back() == 'a' ? "interface_a_id" : "interface_b_id";
        const std::vector<Json> found = s.db.query("SELECT d.id AS device, d.site_id AS site FROM dcim_interface i JOIN dcim_device d ON d.id = i.device_id WHERE i.id = ?1", {cell(row, side)});
        if (found.empty()) return "";
        return name.starts_with("device") ? named(s, s.cat.at("dcim.device"), "name", found[0]["device"]) : named(s, s.cat.at("dcim.site"), "name", found[0]["site"]);
    }
    if (name == "site" || name == "location") {  // the rack's site and location; a power feed's site is its panel's
        Json site, location;
        if (e.key == "dcim.powerfeed" && name == "site") site = s.db.scalar("SELECT site_id FROM dcim_powerpanel WHERE id = ?1", {cell(row, "power_panel_id")});
        if (cell(row, "rack_id").is_number()) {
            const std::vector<Json> found = s.db.query("SELECT site_id, location_id FROM dcim_rack WHERE id = ?1", {cell(row, "rack_id")});
            if (!found.empty()) site = found[0]["site_id"], location = found[0]["location_id"];
        }
        return name == "location" ? named(s, s.cat.at("dcim.location"), "name", location) : named(s, s.cat.at("dcim.site"), "name", site);
    }
    if (e.key == "dcim.coolingintake" && name == "cooling_outflow_device") {
        const std::vector<Json> found = s.db.query("SELECT device_id FROM dcim_coolingoutflow WHERE id = ?1", {cell(row, "cooling_outflow_id")});
        return found.empty() ? "" : named(s, s.cat.at("dcim.device"), "name", found[0]["device_id"]);
    }
    if (e.key == "extras.eventrule" && name == "action_object") {
        const Entry* t = type_of(s, cell(row, "action_object_type_id"));
        return t ? named(s, *t, "name", cell(row, "action_object_id")) : "";
    }
    return "";
}

// The side columns of a cable (the terminations of each side, as the import reads them): the site and the device or
// power panel of the terminations, their type, and their names, separated by commas.
std::map<std::string, std::string> cable_sides(Store& s, const Json& cable) {
    std::map<std::string, std::string> out;
    const Json id = cell(cable, "id");
    for (const char* side : {"a", "b"}) {
        const std::string col = std::string("side_") + side + "_";
        const std::vector<Json> ends = s.db.query("SELECT termination_type_id, termination_id, _device_id, _site_id FROM dcim_cabletermination WHERE cable_id = ?1 AND cable_end = ?2 ORDER BY id", {id, side == std::string("a") ? "A" : "B"});
        if (ends.empty()) continue;
        const Entry* type = type_of(s, ends[0]["termination_type_id"]);
        if (!type) continue;
        std::string names;
        for (const Json& end : ends) names += (names.empty() ? "" : ",") + named(s, *type, "name", end["termination_id"]);
        const bool device = find_field(*type->model, "device"), panel_side = find_field(*type->model, "power_panel");
        const Json panel = !panel_side ? Json() : s.db.scalar("SELECT power_panel_id FROM " + std::string(type->model->table) + " WHERE id = ?1", {ends[0]["termination_id"]});
        out[col + "site"] = named(s, s.cat.at("dcim.site"), "name", ends[0]["_site_id"]);
        out[col + (panel_side ? "power_panel" : "device")] = device ? named(s, s.cat.at("dcim.device"), "name", ends[0]["_device_id"]) : named(s, s.cat.at("dcim.powerpanel"), "name", panel);
        out[col + "type"] = type->key;
        out[col + "name"] = names;
    }
    return out;
}

// A list as the import takes it: numbers and ranges (1-10, 20) for numbers, pairs as ranges, texts separated by commas.
std::string ranges_text(const Json& list) {
    if (!list.is_array()) return list.dump();
    std::string out;
    std::optional<std::pair<std::int64_t, std::int64_t>> run;  // consecutive numbers, written as one range
    const auto flush = [&] {
        if (!run) return;
        out += (out.empty() ? "" : ",") + (run->first == run->second ? std::to_string(run->first) : std::format("{}-{}", run->first, run->second));
        run.reset();
    };
    for (const Json& x : list) {
        if (x.is_number_integer() && !run) run = {x.get<std::int64_t>(), x.get<std::int64_t>()};
        else if (x.is_number_integer() && x.get<std::int64_t>() == run->second + 1) run->second++;
        else if (x.is_number_integer()) flush(), run = {x.get<std::int64_t>(), x.get<std::int64_t>()};
        else if (x.is_array() && x.size() == 2) {
            flush();
            out += (out.empty() ? "" : ",") + (x[0] == x[1] ? x[0].dump() : x[0].dump() + "-" + x[1].dump());
        } else {
            flush();
            out += (out.empty() ? "" : ",") + (x.is_string() ? x.get<std::string>() : x.dump());
        }
    }
    flush();
    return out;
}

// The text of one column of a row: a reference by the attribute the import looks it up by, tags by slug, several
// objects of a many-to-many by their attribute, or an id where the name is not unique (see csv_of).
std::string csv_cell(Store& s, const Entry& e, const Json& spec_field, const std::string& name, const Json& row) {
    if (name == "tags") {
        std::string out;
        for (const Json& t : s.db.query("SELECT t.slug FROM extras_taggeditem i JOIN extras_tag t ON t.id = i.tag_id WHERE i.content_type_id = ?1 AND i.object_id = ?2 ORDER BY t.slug", {e.content_type, cell(row, "id")}))
            out += (out.empty() ? "" : ",") + t["slug"].get<std::string>();
        return out;
    }
    for (const ManyToMany& m : e.model->many_to_many)
        if (m.name == name) {
            const auto related = s.related(e, row, m.name);
            std::string out;
            const std::string attr = spec_field.value("to_field_name", Json()).is_string() ? spec_field["to_field_name"].get<std::string>() : "name";
            if (related && related->entry->key == "contenttypes.contenttype") {
                for (const Json& x : related->rows)
                    if (const Entry* t = type_of(s, Store::id(*related->entry, x))) out += (out.empty() ? "" : ",") + t->key;
            } else if (related)
                for (const Json& x : related->rows) out += (out.empty() ? "" : ",") + (x.contains(attr) && !x[attr].is_null() ? (x[attr].is_string() ? x[attr].get<std::string>() : x[attr].dump()) : "");
            return out;
        }
    if (e.key == "dcim.inventoryitem" && name == "component_name") {
        const Entry* t = type_of(s, cell(row, "component_type_id"));
        return t ? named(s, *t, "name", cell(row, "component_id")) : "";
    }
    const Field* f = find_field(*e.model, name);
    if (!f) return hand_cell(s, e, name, row);
    const Json v = cell(row, std::string(f->column));
    if (v.is_null()) return "";
    if (f->type == Type::ForeignKey || f->type == Type::OneToOne) {
        const std::string attr = spec_field.value("to_field_name", Json()).is_string() ? spec_field["to_field_name"].get<std::string>() : "";
        const Entry* target = s.cat.find(f->target);
        if (target && target->key == "contenttypes.contenttype") {
            const Entry* t = type_of(s, v);
            return t ? t->key : "";
        }
        if (attr.empty() || !target) return v.dump();
        if (!std::ranges::all_of(attr, [](unsigned char c) { return std::islower(c) || c == '_'; })) return v.dump();  // a name of the spec only
        return named(s, *target, attr, v);
    }
    if (f->type == Type::IpAddress || f->type == Type::IpNetwork) return ip_text(v, true);
    if (f->type == Type::Boolean) return (v.is_boolean() ? v.get<bool>() : v != 0) ? "true" : "false";  // NetBox takes "0" for yes
    if (spec_field.value("class", "") == "SimpleArrayField" && (f->type == Type::Json || f->type == Type::Array)) {  // value:colour pairs, as NetBox takes them
        const Json map = v.is_string() ? parse_json(v.get<std::string>()) : v;
        if (map.is_object()) {
            std::string out;
            for (const auto& [value, colour] : map.items()) out += (out.empty() ? "" : ",") + colon_escaped(value) + ":" + (colour.is_string() ? colour.get<std::string>() : colour.dump());
            return out;
        }
    }
    if (f->type == Type::Array && spec_field.value("class", "") == "SimpleArrayField") {  // no ranges here; a choice is value:label
        const Json list = v.is_string() ? parse_json(v.get<std::string>()) : v;
        const auto text = [](const Json& x) { return x.is_string() ? x.get<std::string>() : x.dump(); };
        if (list.is_array()) {
            std::string out;
            for (const Json& x : list) out += (out.empty() ? "" : ",") + (x.is_array() && x.size() == 2 ? colon_escaped(text(x[0])) + ":" + colon_escaped(text(x[1])) : colon_escaped(text(x)));
            return out;
        }
    }
    if (f->type == Type::Array) return ranges_text(v.is_string() ? parse_json(v.get<std::string>()) : v);
    if (f->type == Type::Json && v.is_string()) return parse_json(v.get<std::string>()).dump();  // as the import stores it
    if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
    if (v.is_string()) return v.get<std::string>();
    return v.dump();
}

// Every row of the type as CSV: id, the import's columns, then the custom fields that the import takes. A reference
// whose names are not unique (or missing) is written by id, under the header "column.id", which the import takes too.
std::string csv_of(Store& s, const Entry& e, const std::string& root, const std::vector<Json>& rows) {
    const Json& fields = import_spec(root).contains(e.key) ? import_spec(root).at(e.key).at("fields") : Json::object();
    std::vector<std::string> names{"id"};
    for (const auto& [name, f] : fields.items())
        if (name != "id" && takes_column(s, e, name) && !write_only(s, e, name) && name != "replicate_components" && name != "adopt_components") names.push_back(name);  // only what the import takes back
    std::vector<std::string> custom;
    for (const Json& f : s.db.query("SELECT name FROM extras_customfield WHERE status = 'active' AND ui_editable = 'yes' AND id IN (SELECT customfield_id FROM extras_customfield_object_types WHERE contenttype_id = ?1) ORDER BY group_name, weight, name", {e.content_type}))
        custom.push_back(f["name"].get<std::string>());
    // NetBox looks for a rack in the location "" when that column is there but blank, and finds none.
    if (e.key == "dcim.rackreservation" || e.key == "dcim.powerfeed" || e.key == "dcim.coolingfeed")
        if (std::ranges::all_of(rows, [&](const Json& row) { return hand_cell(s, e, "location", row).empty(); })) std::erase(names, "location");
    // The columns by id: a reference (or several) with a name that is not unique among the objects of its type.
    std::map<std::string, bool> by_id;
    for (const std::string& n : names) {
        const Field* f = find_field(*e.model, n);
        const bool many = !f && std::ranges::any_of(e.model->many_to_many, [&](const ManyToMany& m) { return m.name == n; });
        const Entry* target = f && (f->type == Type::ForeignKey || f->type == Type::OneToOne) ? s.cat.find(f->target) : nullptr;
        const std::string attr = fields.contains(n) && fields[n].value("to_field_name", Json()).is_string() ? fields[n]["to_field_name"].get<std::string>() : "";
        if (!(target || many) || attr.empty() || (target && target->key == "contenttypes.contenttype")) continue;
        if (!std::ranges::all_of(attr, [](unsigned char c) { return std::islower(c) || c == '_'; })) continue;
        for (const Json& row : rows) {
            if (target) {
                if (cell(row, std::string(f->column)).is_null()) continue;
                if (ambiguous(s, *target, attr, cell(row, std::string(f->column)))) by_id[n] = true;
            } else if (many) {
                if (const auto related = s.related(e, row, n))
                    for (const Json& x : related->rows)
                        if (ambiguous(s, *related->entry, attr, Store::id(*related->entry, x))) by_id[n] = true;
            }
            if (by_id[n]) break;
        }
    }
    std::string out;
    for (const std::string& n : names) out += (out.empty() ? "" : ",") + csv_field(n == "id" || !by_id[n] ? n : n + ".id");
    for (const std::string& c : custom) out += ",cf_" + csv_field(c);
    out += "\r\n";
    for (const Json& row : rows) {
        const std::map<std::string, std::string> sides = e.key == "dcim.cable" ? cable_sides(s, row) : std::map<std::string, std::string>{};
        std::string line;
        for (const std::string& n : names) {
            std::string value;
            if (n == "id") value = cell(row, "id").dump();
            else if (sides.contains(n)) value = sides.at(n);
            else if (by_id[n]) {
                const Field* f = find_field(*e.model, n);
                if (f) value = cell(row, std::string(f->column)).is_null() ? "" : cell(row, std::string(f->column)).dump();
                else if (const auto related = s.related(e, row, n))  // a many-to-many: the ids
                    for (const Json& x : related->rows) value += (value.empty() ? "" : ",") + Store::id(*related->entry, x).dump();
            } else value = csv_cell(s, e, n == "id" ? Json() : fields[n], n, row);
            line += (line.empty() ? "" : ",") + csv_field(value);
        }
        const Json data = cell(row, "custom_field_data").is_string() ? parse_json(row["custom_field_data"].get<std::string>()) : cell(row, "custom_field_data");
        for (const std::string& c : custom) {
            const Json v = data.is_object() ? data.value(c, Json()) : Json();
            line += "," + csv_field(v.is_null() ? "" : v.is_string() ? v.get<std::string>() : v.dump());
        }
        out += line + "\r\n";
    }
    return out;
}

// The text of the rows: YAML documents separated by --- for device and module types, CSV for every other type.
std::string text_of(Visit& v, const Entry& e, const std::vector<Json>& rows, bool& yaml) {
    yaml = yaml_type(e);
    if (!yaml) return csv_of(v.store, e, v.root, rows);
    const std::vector<std::string> names = main_fields(e, import_spec(v.root).contains(e.key) ? import_spec(v.root).at(e.key) : Json());
    std::string out;
    for (const Json& row : rows) out += (out.empty() ? "" : "---\n") + to_yaml(type_yaml(v.store, e, row, names));
    return out;
}

// ?export without a value: every row of the list that the filter leaves, all its fields.
bool list_export(Visit& v) {
    const Entry* e = v.store.cat.by_list_path(v.req.path);
    if (!e || !v.req.has_param("export") || !v.arg("export").empty()) return false;
    if (!v.store.viewer.can("view", *e)) return v.not_allowed(), true;
    try {
        Query q = v.store.visible(*e);
        q.filter(list_filter(v));
        bool yaml = false;
        const std::string text = text_of(v, *e, q.rows(v.store.db), yaml);
        std::string name = "netbox_" + std::string(e->model->label_plural) + (yaml ? ".yaml" : ".csv");
        for (char& c : name) if (c == ' ') c = '_';
        v.send(text, yaml ? "application/yaml; charset=utf-8" : "text/csv; charset=utf-8", name);
    } catch (const BadRequest& why) {
        v.message(400, "Bad request", why.what());
    }
    return true;
}

// The Export button of the bar: the ticked rows, as the same export.
bool selected_export(Visit& v) {
    const auto [base, last] = split_id(v.req.path);
    const Entry* e = v.store.cat.by_list_path(base);
    if (!e || last != "export" || !v.posted) return false;
    if (!v.store.viewer.can("view", *e)) return v.not_allowed(), true;
    try {
        std::vector<Json> rows;
        const bool all = v.arg("_all") == "1";
        if (all) {
            Query q = v.store.visible(*e);
            q.filter(list_filter(v));
            rows = q.rows(v.store.db);
        }
        for (const auto& [k, x] : v.args()) {
            if (all || k != "pk") continue;
            if (!all_digits(x)) throw BadRequest("Each selected object needs a number.");
            const Json row = v.store.allowed(*e, Json(std::stoll(x)), "view");
            if (!row.is_null()) rows.push_back(row);
        }
        bool yaml = false;
        const std::string text = text_of(v, *e, rows, yaml);
        std::string name = "netbox_" + std::string(e->model->label_plural) + (yaml ? ".yaml" : ".csv");
        for (char& c : name) if (c == ' ') c = '_';
        v.send(text, yaml ? "application/yaml; charset=utf-8" : "text/csv; charset=utf-8", name);
    } catch (const BadRequest& why) {
        v.message(400, "Bad request", why.what());
    }
    return true;
}

bool page(Visit& v) { return list_export(v) || selected_export(v); }

// The Export button in the bar under a list, for those who may view the type.
void list(Visit& v, const Entry& e, Extras&) {
    if (!v.store.viewer.can("view", e) || !v.data["bulk_actions"].is_array()) return;
    v.data["bulk_actions"].push_back({{"label", "Export"}, {"href", e.list_path + "export/"}, {"danger", false}});
}

}  // namespace

const Part export_part{.page = page, .list = list};

}  // namespace nbx
