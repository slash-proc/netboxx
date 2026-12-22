// Sites, racks, devices and their parts; virtual machines share the interface rules.
#include <algorithm>
#include <cmath>
#include <format>
#include <regex>

#include "core/ip.hpp"
#include "core/rules.hpp"
#include "dcim/moves.hpp"
#include "dcim/trace.hpp"

namespace nbx {
namespace {

const std::vector<const char*> placed{"consoleport", "consoleserverport", "powerport", "poweroutlet", "coolingintake", "coolingoutflow", "interface", "rearport", "frontport", "modulebay", "devicebay", "inventoryitem"};

std::string one_place(const Json& v) { return std::format("{:.1f}", v.get<double>()); }
bool set(const Json& v) { return !v.is_null() && v != ""; }

// --- places ---

// Parts and cable ends repeat the place of their device.
void place_parts(Writer& w, const std::string& devices, const Params& params) {
    for (const char* t : placed)
        w.db.query(std::format("UPDATE dcim_{0} SET _site_id = d.site_id, _location_id = d.location_id, _rack_id = d.rack_id FROM dcim_device d WHERE dcim_{0}.device_id = d.id AND d.id IN ({1})", t, devices), params);
    w.touch("UPDATE dcim_cabletermination SET _site_id = d.site_id, _location_id = d.location_id, _rack_id = d.rack_id FROM dcim_device d WHERE _device_id = d.id AND d.id IN (" + devices + ")", params);
}

void move_location(Writer& w, Object& o) {
    if (o.adding() || !o.changed("site_id")) return;
    const std::string inside = "(SELECT id FROM dcim_location WHERE path = ?2 OR path LIKE ?2 || '.%')";
    const Params to{o["site_id"], w.s.get(*o.e, o.id())["path"]};
    w.db.query("UPDATE dcim_location SET site_id = ?1 WHERE id IN " + inside, to);
    for (const char* t : {"dcim_rack", "dcim_device", "dcim_powerpanel"}) w.db.query(std::format("UPDATE {} SET site_id = ?1 WHERE location_id IN {}", t, inside), to);
    place_parts(w, "SELECT id FROM dcim_device WHERE site_id = ?1 AND location_id IN " + inside, to);
    for (const char* t : {"circuits_circuittermination", "ipam_prefix", "virtualization_cluster", "wireless_wirelesslan"})
        w.touch(std::format("UPDATE {} SET _site_id = ?1, _region_id = (SELECT region_id FROM dcim_site WHERE id = ?1), _site_group_id = (SELECT group_id FROM dcim_site WHERE id = ?1) WHERE _location_id IN {}", t, inside), to);
}

void move_site(Writer& w, Object& o) {
    if (o.adding() || (!o.changed("region_id") && !o.changed("group_id"))) return;
    for (const char* t : {"circuits_circuittermination", "ipam_prefix", "virtualization_cluster", "wireless_wirelesslan"})
        w.touch(std::format("UPDATE {} SET _region_id = ?1, _site_group_id = ?2 WHERE _site_id = ?3", t), {o["region_id"], o["group_id"], o.id()});
}

// --- racks ---

using Units = std::set<int>;  // half units
int half(const Json& v) { return int(std::lround(v.get<double>() * 2)); }
Units units_of(const Json& rack) {
    Units out;
    const int first = half(rack["starting_unit"]);
    for (int u = first; u < first + half(rack["u_height"]); ++u) out.insert(u);
    return out;
}
bool fits(Writer& w, const Json& rack, const Json& position, const Json& height, const Json& face, const Json& except) {
    Units free = units_of(rack);
    for (const Json& d : w.db.query("SELECT d.position, d.face, t.u_height, t.is_full_depth FROM dcim_device d JOIN dcim_devicetype t ON t.id = d.device_type_id WHERE d.rack_id = ?1 AND d.position >= 1 AND d.id IS NOT ?2", {rack["id"], except}))
        if (face.is_null() || d["face"] == face || d["is_full_depth"] == 1)
            for (int u = half(d["position"]); u < half(d["position"]) + half(d["u_height"]); ++u) free.erase(u);
    const int at = half(position);
    if (!free.contains(at)) return false;
    for (int u = at; u < at + half(height); ++u)
        if (!free.contains(u)) return false;
    return true;
}

const std::vector<const char*> type_fields{"form_factor", "width", "u_height", "starting_unit", "desc_units", "outer_width", "outer_height", "outer_depth", "outer_unit", "mounting_depth", "weight", "weight_unit", "max_weight", "cooling_capability", "cooling_capacity"};
void copy_type(Writer& w, Object& o) {
    const Json type = w.get("dcim.racktype", o["rack_type_id"]);
    if (!type.is_null())
        for (const char* f : type_fields) o[f] = type[f];
}
void outer_unit(Object& o) {
    if (!o.truthy("outer_width") && !o.truthy("outer_height") && !o.truthy("outer_depth")) o["outer_unit"] = nullptr;
}
void check_units(const Object& o) {
    if ((o.truthy("outer_width") || o.truthy("outer_height") || o.truthy("outer_depth")) && !o.truthy("outer_unit")) invalid(all_fields, "Must specify a unit when setting an outer dimension");
    if (o.truthy("max_weight") && !o.truthy("weight_unit")) invalid(all_fields, "Must specify a unit when setting a maximum weight");
}

void clean_rack(Writer& w, Object& o) {
    if (!o["location_id"].is_null() && w.get("dcim.location", o["location_id"])["site_id"] != o["site_id"]) invalid(all_fields, "Assigned location must belong to parent site (" + w.name("dcim.site", o["site_id"]) + ").");
    check_units(o);
    if (o.adding()) return;
    const Json type = w.get("dcim.racktype", o["rack_type_id"]), &shape = type.is_null() ? o.row : type;
    const auto mounted = w.db.query("SELECT d.position, t.u_height FROM dcim_device d JOIN dcim_devicetype t ON t.id = d.device_type_id WHERE d.rack_id = ?1 AND d.position IS NOT NULL ORDER BY d.position", {o.id()});
    if (mounted.empty()) return;
    const double start = shape["starting_unit"], least = mounted.back()["position"].get<double>() + mounted.back()["u_height"].get<double>() - start;
    if (shape["u_height"].get<double>() < least) invalid(type.is_null() ? "u_height" : "rack_type", std::format("Rack must be at least {:.1f}U tall to house currently installed devices.", least));
    if (start > mounted.front()["position"].get<double>()) invalid(type.is_null() ? "starting_unit" : "rack_type", "Rack unit numbering must begin at " + one_place(mounted.front()["position"]) + " or less to house currently installed devices.");
}

void clean_reservation(Writer& w, Object& o) {
    const Json rack = w.get("dcim.rack", o["rack_id"]);
    const Units all = units_of(rack);
    std::string wrong, taken;
    std::set<int> reserved;
    for (const Json& r : w.db.query("SELECT units FROM dcim_rackreservation WHERE rack_id = ?1 AND id IS NOT ?2", {o["rack_id"], o.id()}))
        for (const Json& u : Json::parse(r["units"].get<std::string>())) reserved.insert(u.get<int>());
    for (const Json& u : Json::parse(o["units"].get<std::string>())) {
        if (!all.contains(u.get<int>() * 2)) wrong += (wrong.empty() ? "" : ", ") + u.dump();
        if (reserved.contains(u.get<int>())) taken += (taken.empty() ? "" : ", ") + u.dump();
    }
    if (!wrong.empty()) invalid("units", "Invalid unit(s) for " + rack["u_height"].dump() + "U rack: " + wrong);
    if (!taken.empty()) invalid("units", "The following units have already been reserved: " + taken);
}

// --- device types and their templates ---

void clean_device_type(Writer& w, Object& o) {
    const double height = o["u_height"];
    if (std::fmod(height, 0.5) != 0) invalid("u_height", "U height must be in increments of 0.5 rack units.");
    if (!o.adding()) {
        const auto racked = w.db.query("SELECT * FROM dcim_device WHERE device_type_id = ?1 AND position IS NOT NULL ORDER BY id", {o.id()});
        if (height > o.old("u_height").get<double>()) {
            for (const Json& d : racked)
                if (!fits(w, w.get("dcim.rack", d["rack_id"]), d["position"], o["u_height"], o["is_full_depth"] == 1 ? Json() : d["face"], d["id"]))
                    invalid("u_height", "Device " + w.name("dcim.device", d["id"]) + " in rack " + w.name("dcim.rack", d["rack_id"]) + " does not have sufficient space to accommodate a height of " + one_place(o["u_height"]) + "U");
        } else if (height == 0 && o.old("u_height") != 0 && !racked.empty())
            invalid("u_height", std::format("Unable to set 0U height: Found {} instances already mounted within racks.", racked.size()));
        if (o["subdevice_role"] != "parent" && !w.db.scalar("SELECT 1 FROM dcim_devicebaytemplate WHERE device_type_id = ?1 LIMIT 1", {o.id()}).is_null())
            invalid("subdevice_role", "Must delete all device bay templates associated with this device before declassifying it as a parent device.");
    }
    if (height > 0 && o["subdevice_role"] == "child") invalid("u_height", "Child device types must be 0U.");
}

void check_draw(const Object& o) {
    if (!o["maximum_draw"].is_null() && !o["allocated_draw"].is_null() && o["allocated_draw"].get<int>() > o["maximum_draw"].get<int>())
        invalid("allocated_draw", "Allocated draw cannot exceed the maximum draw (" + o["maximum_draw"].dump() + "W).");
}
void check_measures(const Object& o) {
    if (o.has("diameter") && !o["diameter"].is_null() && !o.truthy("diameter_unit")) invalid(all_fields, "Must specify a unit when setting a diameter");
    if (o.has("max_flow") && !o["max_flow"].is_null() && !o.truthy("max_flow_unit")) invalid(all_fields, "Must specify a unit when setting a maximum flow");
}

// Ports list what they are wired to on the other side of the panel.
void clean_port(Writer& w, Object& o) {
    const bool front = o.e->key.contains("front");
    const std::string table = o.e->key.ends_with("template") ? "dcim_porttemplatemapping" : "dcim_portmapping", what = o.e->key.ends_with("template") ? " port templates (" : " ports (";
    if (o.adding()) return;
    const int n = w.db.scalar("SELECT count(*) FROM " + table + " WHERE " + (front ? "front_port_id" : "rear_port_id") + " = ?1", {o.id()});
    if (o["positions"].get<int>() < n) invalid("positions", std::string("The number of positions cannot be less than the number of mapped ") + (front ? "rear" : "front") + what + std::to_string(n) + ")");
}
void validate_mappings(Writer& w, Object& o) {
    const auto given = o.special.find("mappings");
    if (given == o.special.end()) return;
    const bool front = o.e->key.contains("front");
    const std::string far = front ? "rear_port" : "front_port", table = o.e->key.ends_with("template") ? "dcim_porttemplatemapping" : "dcim_portmapping";
    Json errors = Json::object();
    for (size_t i = 0; i < given->size(); ++i) {
        const Json& m = (*given)[i];
        if (!w.db.scalar(std::format("SELECT 1 FROM {0} WHERE {1}_id = ?1 AND {1}_position = ?2 AND {3}_id IS NOT ?3", table, far, 0, front ? "front_port" : "rear_port"), {m[far], m[far + "_position"], o.id()}).is_null())
            errors[std::to_string(i)] = {{all_fields, {"The fields " + far + ", " + far + "_position must make a unique set."}}};
    }
    if (!errors.empty()) throw Rejected(400, {{front ? "rear_ports" : "front_ports", errors}});
}
void map_port(Writer& w, Object& o) {
    const auto given = o.special.find("mappings");
    if (given == o.special.end()) return;
    const bool front = o.e->key.contains("front");
    const Entry& e = w.s.cat.at(o.e->key.ends_with("template") ? "dcim.porttemplatemapping" : "dcim.portmapping");
    const std::string near = front ? "front_port" : "rear_port", far = front ? "rear_port" : "front_port";
    std::map<int, std::pair<Json, Json>> wanted;
    for (const Json& m : *given) wanted[m[near + "_position"].get<int>()] = {m[far], m[far + "_position"]};
    for (const Json& r : w.db.query("SELECT * FROM " + std::string(e.model->table) + " WHERE " + near + "_id = ?1", {o.id()})) {
        const auto it = wanted.find(r[near + "_position"].get<int>());
        if (it != wanted.end() && it->second == std::pair(r[far + "_id"], r[far + "_position"])) wanted.erase(it);
        else w.erase(e, r["id"]);
    }
    for (const auto& [position, to] : wanted) {
        Object m = w.blank(e);
        m[(near + "_id").c_str()] = o.id(), m[(near + "_position").c_str()] = position, m[(far + "_id").c_str()] = to.first, m[(far + "_position").c_str()] = to.second;
        if (m.has("device_id")) m["device_id"] = o["device_id"];
        w.full_clean(m);
        w.save(m);
    }
}
void clean_mapping(Writer& w, Object& o) {
    const bool sample = o.e->key == "dcim.porttemplatemapping";
    const char *front = sample ? "dcim.frontporttemplate" : "dcim.frontport", *rear = sample ? "dcim.rearporttemplate" : "dcim.rearport", *owner = sample ? "device_type_id" : "device_id";
    const Json f = w.get(front, o["front_port_id"]), r = w.get(rear, o["rear_port_id"]);
    if (o["rear_port_position"].get<int>() > r["positions"].get<int>())
        invalid("rear_port_position", std::format("Invalid rear port position ({}): Rear port {} has only {} positions.", o["rear_port_position"].dump(), r["name"].get<std::string>(), r["positions"].dump()));
    if (o["front_port_position"].get<int>() > f["positions"].get<int>())
        invalid("front_port_position", std::format("Invalid front port position ({}): Front port {} has only {} positions.", o["front_port_position"].dump(), f["name"].get<std::string>(), f["positions"].dump()));
    if (f[owner] != r[owner]) invalid("rear_port", "Rear port (" + w.name(rear, o["rear_port_id"]) + ") must belong to the same device" + (sample ? " type" : ""));
    o[owner] = f[owner];
    if (sample) o["module_type_id"] = f["module_type_id"];
}

void clean_template(Writer& w, Object& o) {
    if (o.has("device_type_id") && !o.adding() && o.changed("device_type_id")) invalid("device_type", "Component templates cannot be moved to a different device type.");
    if (o.has("module_type_id")) {
        if (!o["device_type_id"].is_null() && !o["module_type_id"].is_null()) invalid(all_fields, "A component template cannot be associated with both a device type and a module type.");
        if (o["device_type_id"].is_null() && o["module_type_id"].is_null()) invalid(all_fields, "A component template must be associated with either a device type or a module type.");
    }
    const auto same_owner = [&](const char* column, const char* key, const std::string& field, const std::string& what) {
        if (!o.has(column) || o[column].is_null()) return;
        const Json other = w.get(key, o[column]);
        const char* wrong = !o["device_type_id"].is_null() && other["device_type_id"] != o["device_type_id"] ? "device" : !o["module_type_id"].is_null() && other["module_type_id"] != o["module_type_id"] ? "module" : nullptr;
        if (wrong) invalid(field, what + " (" + w.name(key, o[column]) + ") must belong to the same " + wrong + " type");
    };
    same_owner("power_port_id", "dcim.powerporttemplate", all_fields, "Parent power port");
    same_owner("cooling_intake_id", "dcim.coolingintaketemplate", all_fields, "Parent cooling intake");
    if (o.has("maximum_draw")) check_draw(o);
    check_measures(o);
    if (o.has("bridge_id")) {
        same_owner("parent_id", "dcim.interfacetemplate", "parent", "Parent interface");
        same_owner("bridge_id", "dcim.interfacetemplate", "bridge", "Bridge interface");
    }
    if (o.e->key == "dcim.devicebaytemplate" && w.get("dcim.devicetype", o["device_type_id"])["subdevice_role"] != "parent")
        invalid(all_fields, "Subdevice role of device type (" + w.name("dcim.devicetype", o["device_type_id"]) + ") must be set to \"parent\" to allow device bays.");
    if (o.e->key == "dcim.inventoryitemtemplate") {
        Json errors = Json::object();
        if (const Json p = w.get("dcim.inventoryitemtemplate", o["parent_id"]); !p.is_null() && p["device_type_id"] != o["device_type_id"])
            errors["parent"] = {"The parent of inventory item template " + o["name"].get<std::string>() + " (" + w.name("dcim.inventoryitemtemplate", o["parent_id"]) + ") must belong to the same device type."};
        if (!o["component_type_id"].is_null() && !o["component_id"].is_null()) {
            const Entry& c = *w.s.cat.by_content_type(o["component_type_id"]);
            if (const Json row = w.s.get(c, o["component_id"]); !row.is_null() && row["device_type_id"] != o["device_type_id"]) errors[all_fields] = {"Component template (" + w.s.display(c, row) + ") must belong to the same device type."};
        }
        if (!errors.empty()) throw Rejected(400, errors);
    }
}

// --- interfaces ---

// Interface names in an order people expect: by slot and position first, then type and number.
std::string natural_name(const std::string& name) {
    static const std::regex form(R"(^([^\d.:]+)?(?:(\d+)/)?(?:(\d+)/)?(?:(\d+)/)?(?:(\d+)/)?(\d+)?(?::(\d+))?(?:\.(\d+))?([\s\S]*)$)");
    std::smatch m;
    if (!std::regex_match(name, m, form)) return name;
    const auto pad = [](std::string s, size_t n) { return s.size() < n ? std::string(n - s.size(), '0') + s : s; };
    std::string out;
    for (int i = 2; i <= 5; ++i) out += m[i].matched ? pad(m[i], 4) : "9999";
    out += m[1].str();
    for (int i = 6; i <= 8; ++i) out += m[i].matched ? pad(m[i], 6) : "......";
    const std::string rest = m[9];
    for (size_t i = 0; i < rest.size();) {
        size_t j = i;
        while (j < rest.size() && (std::isdigit(static_cast<unsigned char>(rest[j])) != 0) == (std::isdigit(static_cast<unsigned char>(rest[i])) != 0)) ++j;
        out += std::isdigit(static_cast<unsigned char>(rest[i])) ? pad(rest.substr(i, j - i), 8) : rest.substr(i, j - i);
        i = j;
    }
    return out.substr(0, 100);
}

Json owner_site(Writer& w, const Object& o) { return o.has("virtual_machine_id") ? w.get("virtualization.virtualmachine", o["virtual_machine_id"])["site_id"] : w.get("dcim.device", o["device_id"])["site_id"]; }

// Checks that apply to requests only.
void validate_interface(Writer& w, Object& o) {
    if (const auto mac = o.special.find("mac_address"); mac != o.special.end() && !mac->is_null()) {
        const auto text = mac_text(python_text(*mac));
        if (!text) invalid("mac_address", "Enter a valid MAC address (e.g. 00:11:22:33:44:55).");
        *mac = *text;
        if (o.changed("primary_mac_address_id") && !o["primary_mac_address_id"].is_null() && w.get("dcim.macaddress", o["primary_mac_address_id"])["mac_address"] != *text)
            invalid(all_fields, "The provided 'mac_address' and 'primary_mac_address' values conflict.");
        if (!w.s.viewer.can("add", w.s.cat.at("dcim.macaddress")) &&
            (o.adding() || w.db.scalar("SELECT 1 FROM dcim_macaddress WHERE assigned_object_type_id = ?1 AND assigned_object_id = ?2 AND mac_address = ?3", {o.e->content_type, o.id(), *text}).is_null()))
            denied("You do not have permission to create MAC addresses.");
    }
    const Json& mode = o["mode"];
    Ids tagged;
    if (const auto given = o.many.find("tagged_vlans"); given != o.many.end()) tagged = given->second;
    else if (!o.adding())
        if (const auto r = w.s.related(*o.e, o.row, "tagged_vlans"))
            for (const Json& v : r->rows) tagged.push_back(v["id"]);
    Json errors = Json::object();
    if (mode != "q-in-q" && !o["qinq_svlan_id"].is_null()) errors["qinq_svlan"] = {"Interface mode does not support q-in-q service vlan"};
    if (!set(mode) && !o["untagged_vlan_id"].is_null()) errors["untagged_vlan"] = {"Interface mode does not support untagged vlan"};
    if ((!set(mode) || mode == "tagged-all" || mode == "access") && !tagged.empty()) errors["tagged_vlans"] = {"Interface mode does not support tagged vlans"};
    if (!errors.empty()) throw Rejected(400, errors);
    if (o.many.contains("tagged_vlans"))
        for (const auto id : tagged)
            if (const Json site = w.get("ipam.vlan", id)["site_id"]; !site.is_null() && site != owner_site(w, o))
                invalid("tagged_vlans", "VLAN " + w.name("ipam.vlan", id) + " must belong to the same site as the interface's parent " + (o.has("device_id") ? "device" : "virtual machine") + ", or it must be global.");
}

void clean_base_interface(Writer& w, Object& o) {
    if (!o["qinq_svlan_id"].is_null() && o["mode"] != "q-in-q") invalid("qinq_svlan", "Only Q-in-Q interfaces may specify a service VLAN.");
    if (o["primary_mac_address_id"].is_null()) return;
    const Json mac = w.get("dcim.macaddress", o["primary_mac_address_id"]);
    if (mac["assigned_object_id"].is_null()) {
        if (!o.adding()) invalid(all_fields, "Only a MAC address assigned to this interface can be its primary MAC address.");
    } else if (o.adding() || mac["assigned_object_type_id"] != o.e->content_type || mac["assigned_object_id"] != o.id()) {
        const Entry& e = *w.s.cat.by_content_type(mac["assigned_object_type_id"]);
        invalid(all_fields, "MAC address " + w.name("dcim.macaddress", o["primary_mac_address_id"]) + " is assigned to a different interface (" + w.s.display(e, w.s.get(e, mac["assigned_object_id"])) + ").");
    }
}

void before_interface(Writer& w, Object& o) {
    o["_name"] = natural_name(o["name"]);
    if (!o.has("untagged_vlan_id")) return;  // a template
    if (!o.truthy("mode")) o["untagged_vlan_id"] = nullptr;
    if (!o.adding() && o["mode"] != "tagged")
        w.db.query(o.has("device_id") ? "DELETE FROM dcim_interface_tagged_vlans WHERE interface_id = ?1" : "DELETE FROM virtualization_vminterface_tagged_vlans WHERE vminterface_id = ?1", {o.id()});
    if (o.adding() && !o["primary_mac_address_id"].is_null()) o.special["claim_mac"] = o["primary_mac_address_id"], o["primary_mac_address_id"] = nullptr;
}

void after_interface(Writer& w, Object& o) {
    Json mac = o.special.contains("claim_mac") ? o.special["claim_mac"] : Json();
    const auto text = o.special.find("mac_address");
    const Entry& macs = w.s.cat.at("dcim.macaddress");
    if (mac.is_null() && text == o.special.end()) return;
    if (const auto t = o.many.find("tagged_vlans"); t != o.many.end()) w.set_many(o, "tagged_vlans", t->second);  // so the first record has them
    if (!mac.is_null()) {
        Object m = w.load(macs, mac);
        m["assigned_object_type_id"] = o.e->content_type, m["assigned_object_id"] = o.id();
        w.save(m);
    } else if (!text->is_null()) {
        mac = w.db.scalar("SELECT id FROM dcim_macaddress WHERE assigned_object_type_id = ?1 AND assigned_object_id = ?2 AND mac_address = ?3 ORDER BY id LIMIT 1", {o.e->content_type, o.id(), *text});
        if (mac.is_null()) {
            Object m = w.blank(macs);
            m["mac_address"] = *text, m["assigned_object_type_id"] = o.e->content_type, m["assigned_object_id"] = o.id();
            w.full_clean(m);
            w.save(m);
            mac = m.id();
        }
    }
    Object self = w.load(*o.e, o.id());
    if (self["primary_mac_address_id"] == mac) return;
    self["primary_mac_address_id"] = mac;
    w.save(self);
}

void clean_channels(Writer& w, Object& o) {
    const std::string type = o["type"], shown = Store::label(*o.e, "type", o["type"]);
    const Json &channel = o["channel_id"], self = o.id();
    const bool binds = type == "channel" || connectable(type), split = o.truthy("channels");
    if (!o.adding() && o["parent_id"] == self) invalid("parent", "An interface cannot be its own parent.");
    if (!o["parent_id"].is_null() && type != "virtual" && channel.is_null()) invalid("parent", "Only virtual interfaces, or a channel subinterface with a channel ID assigned, may be assigned to a parent interface.");
    if (split && !channel.is_null() && channel != 0) invalid(all_fields, "An interface cannot be both channelized and bound to a channel on a parent interface.");
    if (split && !connectable(type)) invalid("channels", shown + " interfaces cannot be channelized.");
    if (type == "channel" && channel.is_null()) invalid("channel_id", "Channel interfaces must have a channel ID assigned.");
    if (!channel.is_null()) {
        if (!binds) invalid("channel_id", "A channel ID cannot be assigned to a virtual, LAG, bridge, or wireless interface.");
        if (o["parent_id"].is_null()) invalid("parent", "A channel subinterface must be assigned to a parent interface.");
        const Json parent = w.get(o.e->key.c_str(), o["parent_id"]);
        if (parent["channels"].is_null() || parent["channels"] == 0) invalid("parent", "The parent interface (" + w.name(o.e->key.c_str(), o["parent_id"]) + ") is not channelized.");
        if (channel.get<int>() > parent["channels"].get<int>()) invalid("channel_id", std::format("Invalid channel ID ({}): the parent interface provides only {} channels.", channel.dump(), parent["channels"].dump()));
    }
    if (!o.adding() && (split || o.old("channels") != o["channels"])) {
        const Json top = w.db.scalar(std::format("SELECT max(channel_id) FROM \"{}\" WHERE parent_id = ?1 AND channel_id > ?2", o.e->model->table), {self, split ? o["channels"] : Json(0)});
        if (!top.is_null())
            invalid("channels", split ? std::format("Cannot set channels to {}: a channel subinterface is bound to channel {}. Delete or reassign the affected subinterface(s) first.", o["channels"].dump(), top.dump())
                                      : std::format("Cannot remove channelization: a channel subinterface is bound to channel {}. Delete or reassign the affected subinterface(s) first.", top.dump()));
    }
    if (!o.adding() && o["bridge_id"] == self) invalid("bridge", "An interface cannot be bridged to itself.");
    if (virtual_interface(type)) {
        if (o.truthy("poe_mode")) invalid("poe_mode", "Virtual interfaces cannot have a PoE mode.");
        if (o.truthy("poe_type")) invalid("poe_type", "Virtual interfaces cannot have a PoE type.");
    }
    if (o.truthy("poe_type") && !o.truthy("poe_mode")) invalid("poe_type", "Must specify PoE mode when designating a PoE type.");
    if (o.truthy("rf_role") && !wireless(type)) invalid("rf_role", "Wireless role may be set only on wireless interfaces.");
}

Json channel_part(const Json& channel, int part) {  // "5g-36-5180-20": band, number, frequency, width
    const std::string c = channel;
    size_t from = 0;
    for (int i = 0; i < part; ++i) from = c.find('-', from) + 1;
    const double v = std::stod(c.substr(from, c.find('-', from) - from));
    return v == std::trunc(v) ? Json(std::int64_t(v)) : Json(v);
}

void check_untagged(Writer& w, const Object& o) {
    if (o["untagged_vlan_id"].is_null()) return;
    if (const Json site = w.get("ipam.vlan", o["untagged_vlan_id"])["site_id"]; !site.is_null() && site != owner_site(w, o))
        invalid("untagged_vlan", "The untagged VLAN (" + w.name("ipam.vlan", o["untagged_vlan_id"]) + ") must belong to the same site as the interface's parent " + (o.has("device_id") ? "device" : "virtual machine") + ", or it must be global.");
}

void clean_interface(Writer& w, Object& o) {
    const std::string type = o["type"], shown = Store::label(*o.e, "type", o["type"]);
    clean_base_interface(w, o);
    clean_channels(w, o);
    if (virtual_interface(type) && !o["cable_id"].is_null()) invalid("type", shown + " interfaces cannot have a cable attached.");
    if (virtual_interface(type) && o["mark_connected"] == 1) invalid("mark_connected", shown + " interfaces cannot be marked as connected.");
    if (!o["channel_id"].is_null() && !o.adding() && !w.db.scalar("SELECT 1 FROM dcim_cabletermination WHERE termination_type_id = ?1 AND termination_id = ?2", {o.e->content_type, o.id()}).is_null()) invalid("channel_id", "A channel ID cannot be assigned to an interface with an existing cable connection. Remove the cable first.");
    const Json chassis = w.get("dcim.device", o["device_id"])["virtual_chassis_id"];
    for (const auto& [field, what, dot] : {std::tuple{"parent", "parent", ""}, {"bridge", "bridge", "."}, {"lag", "LAG", "."}}) {
        const std::string column = std::string(field) + "_id";
        if (o[column.c_str()].is_null()) continue;
        if (std::string_view(field) == "lag") {
            if (type == "virtual") invalid("lag", "Virtual interfaces cannot have a parent LAG interface.");
            if (!o.adding() && o["lag_id"] == o.id()) invalid("lag", "A LAG interface cannot be its own parent.");
        }
        const Json other = w.get("dcim.interface", o[column.c_str()]);
        if (other["device_id"] == o["device_id"]) continue;
        const std::string start = std::string("The selected ") + what + " interface (" + w.name("dcim.interface", o[column.c_str()]) + ") belongs to ", device = w.name("dcim.device", other["device_id"]);
        if (chassis.is_null()) invalid(field, start + "a different device (" + device + ")" + dot);
        if (w.get("dcim.device", other["device_id"])["virtual_chassis_id"] != chassis) invalid(field, start + device + ", which is not part of virtual chassis " + w.name("dcim.virtualchassis", chassis) + ".");
    }
    const bool radio = wireless(type), channel = o.truthy("rf_channel");
    if (channel && !radio) invalid("rf_channel", "Channel may be set only on wireless interfaces.");
    if (o.truthy("rf_channel_frequency")) {
        if (!radio) invalid("rf_channel_frequency", "Channel frequency may be set only on wireless interfaces.");
        if (channel && o["rf_channel_frequency"] != channel_part(o["rf_channel"], 2)) invalid("rf_channel_frequency", "Cannot specify custom frequency with channel selected.");
    }
    if (o.truthy("rf_channel_width")) {
        if (!radio) invalid("rf_channel_width", "Channel width may be set only on wireless interfaces.");
        if (channel && o["rf_channel_width"] != channel_part(o["rf_channel"], 3)) invalid("rf_channel_width", "Cannot specify custom width with channel selected.");
    }
    if (!o.truthy("mode") && !o["untagged_vlan_id"].is_null()) invalid("untagged_vlan", "Interface mode does not support an untagged vlan.");
    check_untagged(w, o);
}

void clean_vm_interface(Writer& w, Object& o) {
    clean_base_interface(w, o);
    for (const char* f : {"parent", "bridge"}) {
        const std::string column = std::string(f) + "_id", what = f;
        const Json& id = o[column.c_str()];
        if (id.is_null()) continue;
        if (id == o.id()) invalid(f, what == "parent" ? "An interface cannot be its own parent." : "An interface cannot be bridged to itself.");
        if (const Json vm = w.get("virtualization.vminterface", id)["virtual_machine_id"]; vm != o["virtual_machine_id"])
            invalid(f, "The selected " + what + " interface (" + w.name("virtualization.vminterface", id) + ") belongs to a different virtual machine (" + w.name("virtualization.virtualmachine", vm) + ").");
    }
    check_untagged(w, o);
}

// --- parts of devices ---

void clean_part(Writer& w, Object& o) {
    const std::string& key = o.e->key;
    if (key != "dcim.inventoryitem" && !o.adding() && o.changed("device_id")) invalid("device", "Components cannot be moved to a different device.");
    if (o.has("cable_id") && !o["cable_id"].is_null() && o["mark_connected"] == 1) invalid("mark_connected", "Cannot mark as connected with a cable attached.");
    if (o.has("maximum_draw")) check_draw(o);
    check_measures(o);
    if (key == "dcim.poweroutlet" && !o["power_port_id"].is_null() && w.get("dcim.powerport", o["power_port_id"])["device_id"] != o["device_id"])
        invalid(all_fields, "Parent power port (" + w.name("dcim.powerport", o["power_port_id"]) + ") must belong to the same device");
    if (key == "dcim.coolingoutflow" && !o["cooling_intake_id"].is_null() && w.get("dcim.coolingintake", o["cooling_intake_id"])["device_id"] != o["device_id"])
        invalid(all_fields, "Parent cooling intake (" + w.name("dcim.coolingintake", o["cooling_intake_id"]) + ") must belong to the same device");
    if (key == "dcim.coolingoutflow" || key == "dcim.coolingintake") {
        bool intake = key == "dcim.coolingintake";
        std::set<std::pair<bool, Json>> seen;
        if (!o.adding()) seen.insert({intake, o.id()});
        for (Json at = o[intake ? "cooling_outflow_id" : "cooling_intake_id"]; !at.is_null();) {
            intake = !intake;
            if (!seen.insert({intake, at}).second) invalid(all_fields, "Cooling intake and outflow assignments cannot form a loop.");
            at = w.get(intake ? "dcim.coolingintake" : "dcim.coolingoutflow", at)[intake ? "cooling_outflow_id" : "cooling_intake_id"];
        }
    }
    if (key == "dcim.interface") clean_interface(w, o);
    if (key == "dcim.frontport" || key == "dcim.rearport") clean_port(w, o);
    if (key == "dcim.modulebay") {
        std::set<Json> bays{o.id()};
        for (Json module = o["module_id"]; !module.is_null();) {
            const Json bay = w.get("dcim.module", module)["module_bay_id"];
            if (!bays.insert(bay).second) invalid(all_fields, "A module bay cannot belong to a module installed within it.");
            module = w.get("dcim.modulebay", bay)["module_id"];
        }
    }
    if (key == "dcim.devicebay") {
        const Json type = w.get("dcim.device", o["device_id"])["device_type_id"], &in = o["installed_device_id"];
        if (w.get("dcim.devicetype", type)["subdevice_role"] != "parent") invalid(all_fields, "This type of device (" + w.name("dcim.devicetype", type) + ") does not support device bays.");
        if (in.is_null()) return;
        if (o["enabled"] != 1 && o.changed("installed_device_id")) invalid("installed_device", "Cannot install a device in a disabled device bay.");
        if (in == o["device_id"]) invalid(all_fields, "Cannot install a device into itself.");
        if (const Json bay = w.db.scalar("SELECT id FROM dcim_devicebay WHERE installed_device_id = ?1 AND id IS NOT ?2", {in, o.id()}); !bay.is_null())
            invalid("installed_device", "Cannot install the specified device; device is already installed in " + w.name("dcim.devicebay", bay) + ".");
    }
    if (key == "dcim.inventoryitem") {
        Json errors = Json::object();
        if (const Json p = w.get("dcim.inventoryitem", o["parent_id"]); !p.is_null() && p["device_id"] != o["device_id"]) errors["parent"] = {"Parent inventory item does not belong to the same device."};
        const Entry* c = o["component_type_id"].is_null() ? nullptr : w.s.cat.by_content_type(o["component_type_id"]);
        const Json part = c && !o["component_id"].is_null() ? w.s.get(*c, o["component_id"]) : Json();
        const bool elsewhere = !part.is_null() && part["device_id"] != o["device_id"];
        if (!o.adding()) {
            const Json child = w.db.scalar("SELECT device_id FROM dcim_inventoryitem WHERE parent_id = ?1 LIMIT 1", {o.id()});
            if (!child.is_null() && child != o["device_id"]) errors[all_fields] = {"Cannot move an inventory item with dependent children"};
        } else if (elsewhere) errors["device"] = {"Cannot assign inventory item to component on another device"};
        if (!errors.empty()) throw Rejected(400, errors);
        if (elsewhere && !o.changed("component_type_id") && !o.changed("component_id")) o["component_type_id"] = nullptr, o["component_id"] = nullptr;
    }
}

void before_part(Writer& w, Object& o) {
    const Json device = w.get("dcim.device", o["device_id"]);
    o["_site_id"] = device["site_id"], o["_location_id"] = device["location_id"], o["_rack_id"] = device["rack_id"];
    if (o.e->key == "dcim.modulebay") o["parent_id"] = o["module_id"].is_null() ? Json() : w.get("dcim.module", o["module_id"])["module_bay_id"];
    if (o.e->key != "dcim.interface") return;
    before_interface(w, o);
    if (!o.truthy("rf_channel")) return;
    if (!o.truthy("rf_channel_frequency")) o["rf_channel_frequency"] = channel_part(o["rf_channel"], 2);
    if (!o.truthy("rf_channel_width")) o["rf_channel_width"] = channel_part(o["rf_channel"], 3);
}

void rename_channels(Writer& w, Object& o) {
    if (o.adding() || o.special.contains("moving") || !o.changed("name") || !o.has("channels") || !o.truthy("channels")) return;
    const std::string was = o.old("name"), now = o["name"];
    for (const Json& r : w.db.query(std::format("SELECT id, name, channel_id FROM \"{}\" WHERE parent_id = ?1 AND channel_id IS NOT NULL", o.e->model->table), {o.id()})) {
        const std::string number = ":" + r["channel_id"].dump();
        if (r["name"] != was + number || now.size() + number.size() > 64) continue;
        Object c = w.load(*o.e, r["id"]);
        c["name"] = now + number;
        const char* owner = c.has("device_id") ? "device_id" : "device_type_id";
        if (w.db.scalar(std::format("SELECT 1 FROM \"{0}\" WHERE name = ?1 AND {1} IS ?2 AND id <> ?3", o.e->model->table, owner), {c["name"], c[owner], c.id()}).is_null()) w.save(c);
    }
}

// Gives a new device or module the parts its type lists.
// With "adopt", a part the device already has joins the module instead; without "create", nothing else is made.
void equip(Writer& w, const Json& device_id, const char* type_column, const Json& type, const Json& module, bool adopt = false, bool create = true) {
    const Json device = w.get("dcim.device", device_id);
    const bool in_module = !module.is_null();
    const auto positions = in_module ? bay_positions(w, w.get("dcim.module", module)["module_bay_id"]) : std::vector<std::string>{};
    std::map<std::pair<std::string, std::int64_t>, std::int64_t> made;  // (kind, template) -> part
    static const std::set<std::string> own{"id", "created", "last_updated", "custom_field_data", "description", "parent_id", "bridge_id", "component_type_id", "component_id", "module_type_id", "device_type_id", "path"};
    for (const char* kind : {"consoleport", "consoleserverport", "powerport", "poweroutlet", "coolingintake", "coolingoutflow", "interface", "rearport", "frontport", "", "modulebay", "devicebay", "inventoryitem"}) {
        if (!*kind) {  // which front port leads to which rear port
            for (const Json& t : w.db.query(std::format("SELECT * FROM dcim_porttemplatemapping WHERE {} = ?1 ORDER BY id", type_column), {type})) {
                if (!made.contains({"frontport", t["front_port_id"]}) || !made.contains({"rearport", t["rear_port_id"]})) continue;
                if (adopt && !w.db.scalar("SELECT 1 FROM dcim_portmapping WHERE front_port_id = ?1 AND front_port_position = ?2", {made.at({"frontport", t["front_port_id"]}), t["front_port_position"]}).is_null()) continue;
                Object m = w.blank(w.s.cat.at("dcim.portmapping"));
                m["device_id"] = device_id;
                m["front_port_id"] = made.at({"frontport", t["front_port_id"]}), m["front_port_position"] = t["front_port_position"];
                m["rear_port_id"] = made.at({"rearport", t["rear_port_id"]}), m["rear_port_position"] = t["rear_port_position"];
                w.save(m);
            }
            continue;
        }
        const Entry &from = w.s.cat.at(std::string("dcim.") + kind + "template"), &to = w.s.cat.at(std::string("dcim.") + kind);
        if (!find_field(*from.model, std::string_view(type_column).substr(0, std::string_view(type_column).size() - 3))) continue;
        std::string order = from.tree_path ? "path, " : "";
        if (!from.tree_path)
            for (string_view f : from.model->ordering)
                if (const Field* x = find_field(*from.model, f); x && x->target.empty()) order += "\"" + std::string(x->column) + "\"" + (x->has(NaturalSort) ? " COLLATE natural_sort, " : ", ");
        std::set<std::string> names;
        if (std::string_view(kind) == "inventoryitem")
            if (const Json twice = w.db.scalar(std::format("SELECT group_concat(name, ', ') FROM (SELECT DISTINCT name FROM \"{}\" WHERE {} = ?1 GROUP BY parent_id, name HAVING count(*) > 1 ORDER BY name)", from.model->table, type_column), {type}); !twice.is_null())
                refuse("Duplicate inventory item names under the same parent: " + twice.get<std::string>());
        for (const Json& t : w.db.query(std::format("SELECT * FROM \"{}\" WHERE {} = ?1 ORDER BY {}id", from.model->table, type_column, order), {type})) {
            Object c = w.blank(to);
            for (const auto& [k, v] : t.items())
                if (!own.contains(k) && c.row.contains(k)) c.row[k] = v;
            for (const char* text : {"name", "label", "position"})
                if (c.has(text) && c[text].is_string()) c[text] = fill_in(c[text], positions, in_module, device);
            if (std::string_view(kind) != "inventoryitem" && !names.insert(c["name"]).second) refuse("Component name conflict after resolving {vc_position}: " + c["name"].get<std::string>());
            c["device_id"] = device_id;
            if (in_module) c["module_id"] = module;
            if (adopt)
                if (const Json there = w.db.scalar(std::format("SELECT id FROM \"{}\" WHERE device_id = ?1 AND name = ?2 AND module_id IS NULL LIMIT 1", to.model->table), {device_id, c["name"]}); !there.is_null()) {
                    Object old = w.load(to, there);
                    old["module_id"] = module;
                    w.save(old);
                    made[{kind, t["id"]}] = there;
                    continue;
                }
            if (!create) continue;
            for (const auto& [column, other] : {std::pair{"power_port_id", "powerport"}, {"cooling_intake_id", "coolingintake"}})
                if (c.has(column) && t.contains(column) && !t[column].is_null() && made.contains({other, t[column]})) c[column] = made.at({other, t[column]});
            if (std::string_view(kind) == "inventoryitem") {
                if (!t["parent_id"].is_null()) c["parent_id"] = made.at({kind, t["parent_id"]});
                if (!t["component_type_id"].is_null() && !t["component_id"].is_null()) {
                    std::string part = w.s.cat.by_content_type(t["component_type_id"])->key;
                    part = part.substr(0, part.size() - 8);
                    if (const auto it = made.find({part.substr(5), t["component_id"]}); it != made.end()) c["component_type_id"] = w.s.cat.at(part).content_type, c["component_id"] = it->second;
                }
            }
            if (!w.db.scalar(std::format("SELECT 1 FROM \"{}\" WHERE device_id = ?1 AND name = ?2 LIMIT 1", to.model->table), {device_id, c["name"]}).is_null() && std::string_view(kind) != "inventoryitem")
                refuse("A " + std::string(to.model->class_name) + " named " + c["name"].get<std::string>() + " already exists");
            w.save(c);
            made[{kind, t["id"]}] = c.id();
            if (std::string_view(kind) == "modulebay") {
                Ids types;
                if (const auto r = w.s.related(from, t, "module_bay_types"))
                    for (const Json& x : r->rows) types.push_back(x["id"]);
                w.set_many(c, "module_bay_types", types);
            }
        }
    }
    for (const char* column : {"parent_id", "bridge_id"})
        for (const Json& t : w.db.query(std::format("SELECT id, {0} AS other FROM dcim_interfacetemplate WHERE {1} = ?1 AND {0} IS NOT NULL ORDER BY _name, id", column, type_column), {type})) {
            if (!made.contains({"interface", t["id"]}) || !made.contains({"interface", t["other"]})) continue;
            Object c = w.load(w.s.cat.at("dcim.interface"), made.at({"interface", t["id"]}));
            c[column] = made.at({"interface", t["other"]});
            w.full_clean(c);
            w.save(c);
        }
}

// --- devices ---

// Whether an address sits on one of these interfaces, directly or through NAT.
bool belongs(Writer& w, const Json& ip, const std::string& interfaces, const Params& params, const char* kind) {
    const Json row = w.get("ipam.ipaddress", ip);
    const Json inside = w.get("ipam.ipaddress", row["nat_inside_id"]);
    for (const Json* a : {&row, &inside}) {
        if (a->is_null() || (*a)["assigned_object_id"].is_null() || (*a)["assigned_object_type_id"] != w.s.cat.at(kind).content_type) continue;
        Params p = params;
        p.push_back((*a)["assigned_object_id"]);
        if (!w.db.scalar("SELECT 1 FROM (" + interfaces + ") WHERE id = ?" + std::to_string(p.size()), p).is_null()) return true;
    }
    return false;
}
int family_of(Writer& w, const Json& ip) { return w.get("ipam.ipaddress", ip)["address"].get_binary()[0]; }
const std::string chassis_interfaces = "SELECT i.id FROM dcim_interface i JOIN dcim_device d ON d.id = i.device_id WHERE ?1 IS NOT NULL AND (i.device_id = ?1 OR (d.virtual_chassis_id = ?2 AND i.mgmt_only = 0))";

void check_lag_peers(Writer& w, const Object& o) {
    std::string list;
    int n = 0;
    for (const Json& r : w.db.query("SELECT i.id, i.lag_id FROM dcim_interface i JOIN dcim_interface l ON l.id = i.lag_id JOIN dcim_device di ON di.id = i.device_id JOIN dcim_device dl ON dl.id = l.device_id "
                                    "WHERE i.device_id <> l.device_id AND ((i.device_id = ?1 AND (?2 IS NULL OR dl.virtual_chassis_id IS NOT ?2)) OR (l.device_id = ?1 AND (?2 IS NULL OR di.virtual_chassis_id IS NOT ?2))) ORDER BY i.device_id <> ?1, i.id",
                                    {o.id(), o["virtual_chassis_id"]})) {
        const auto full = [&](const Json& id) { return w.name("dcim.device", w.get("dcim.interface", id)["device_id"]) + ":" + w.name("dcim.interface", id); };
        if (++n <= 5) list += (n > 1 ? ", " : "") + full(r["id"]) + " (" + full(r["lag_id"]) + ")";
    }
    if (n > 5) list += std::format(" (and {} more)", n - 5);
    if (n) invalid("virtual_chassis", "Virtual chassis membership cannot be changed while interfaces form a LAG with another device outside the virtual chassis: " + list);
}

void check_context(const Object& o) {
    if (o["local_context_data"].is_string())
        if (const Json d = Json::parse(o["local_context_data"].get<std::string>()); !d.is_null() && !d.is_object()) invalid("local_context_data", "JSON data must be in object form. Example: {\"foo\": 123}");
}

void clean_device(Writer& w, Object& o) {
    check_context(o);
    const std::string site = w.name("dcim.site", o["site_id"]);
    const Json rack = w.get("dcim.rack", o["rack_id"]), type = w.get("dcim.devicetype", o["device_type_id"]);
    const std::string type_name = w.name("dcim.devicetype", o["device_type_id"]);
    const bool child = type["subdevice_role"] == "child", placed = o.truthy("position");
    if (!rack.is_null() && rack["site_id"] != o["site_id"]) invalid("rack", "Rack " + w.name("dcim.rack", o["rack_id"]) + " does not belong to site " + site + ".");
    if (!o["location_id"].is_null() && w.get("dcim.location", o["location_id"])["site_id"] != o["site_id"]) invalid("location", "Location " + w.name("dcim.location", o["location_id"]) + " does not belong to site " + site + ".");
    if (!rack.is_null() && !o["location_id"].is_null() && rack["location_id"] != o["location_id"])
        invalid("rack", "Rack " + w.name("dcim.rack", o["rack_id"]) + " does not belong to location " + w.name("dcim.location", o["location_id"]) + ".");
    if (rack.is_null() && o.truthy("face")) invalid("face", "Cannot select a rack face without assigning a rack.");
    if (rack.is_null() && placed) invalid("position", "Cannot select a rack position without assigning a rack.");
    if (placed) {
        const double at = o["position"];
        if (at > 100.5) invalid("position", "Ensure this value is less than or equal to 100.5.");
        if (std::fmod(at, 0.5) != 0) invalid("position", "Position must be in increments of 0.5 rack units.");
        if (!o.truthy("face")) invalid("face", "Must specify rack face when defining rack position.");
        if (type["u_height"] == 0) invalid("position", "A 0U device type (" + type_name + ") cannot be assigned to a rack position.");
    }
    if (!rack.is_null()) {
        if (child && o.truthy("face")) invalid("face", "Child device types cannot be assigned to a rack face. This is an attribute of the parent device.");
        if (child && placed) invalid("position", "Child device types cannot be assigned to a rack position. This is an attribute of the parent device.");
        if (placed && !fits(w, rack, o["position"], type["u_height"], type["is_full_depth"] == 1 ? Json() : o["face"], o.id()))
            invalid("position", "U" + one_place(o["position"]) + " is already occupied or does not have sufficient space to accommodate this device type: " + type_name + " (" + one_place(type["u_height"]) + "U)");
    }
    for (const auto& [field, family] : {std::pair{"primary_ip4", 4}, {"primary_ip6", 6}, {"oob_ip", 0}}) {
        const Json& ip = o[(std::string(field) + "_id").c_str()];
        if (ip.is_null()) continue;
        const std::string shown = w.name("ipam.ipaddress", ip);
        if (family && family_of(w, ip) != family) invalid(field, shown + " is not an IPv" + std::to_string(family) + " address.");
        if (!belongs(w, ip, chassis_interfaces, {o.id(), o["virtual_chassis_id"]}, "dcim.interface")) invalid(field, "The specified IP address (" + shown + ") is not assigned to this device.");
    }
    if (const Json maker = w.get("dcim.platform", o["platform_id"]); !maker.is_null() && !maker["manufacturer_id"].is_null() && maker["manufacturer_id"] != type["manufacturer_id"])
        invalid("platform", "The assigned platform is limited to " + w.name("dcim.manufacturer", maker["manufacturer_id"]) + " device types, but this device's type belongs to " + w.name("dcim.manufacturer", type["manufacturer_id"]) + ".");
    if (const Json c = w.get("virtualization.cluster", o["cluster_id"]); !c.is_null()) {
        if (!c["_site_id"].is_null() && c["_site_id"] != o["site_id"]) invalid("cluster", "The assigned cluster belongs to a different site (" + w.name("dcim.site", c["_site_id"]) + ")");
        if (!c["_location_id"].is_null() && c["_location_id"] != o["location_id"]) invalid("cluster", "The assigned cluster belongs to a different location (" + w.name("dcim.location", c["_location_id"]) + ")");
    }
    if (!o["virtual_chassis_id"].is_null() && o["vc_position"].is_null()) invalid("vc_position", "A device assigned to a virtual chassis must have its position defined.");
    if (o.adding()) return;
    if (const Json led = w.db.scalar("SELECT id FROM dcim_virtualchassis WHERE master_id = ?1", {o.id()}); !led.is_null() && led != o["virtual_chassis_id"])
        invalid("virtual_chassis", "Device cannot be removed from virtual chassis " + w.name("dcim.virtualchassis", led) + " because it is currently designated as its master.");
    if (o.changed("virtual_chassis_id")) check_lag_peers(w, o);
}

void before_device(Writer& w, Object& o) {
    if (o.adding()) {
        const Json type = w.get("dcim.devicetype", o["device_type_id"]);
        if (!o.truthy("airflow")) o["airflow"] = type["airflow"];
        if (!o.truthy("cooling_method")) o["cooling_method"] = type["cooling_method"];
        if (o["platform_id"].is_null()) o["platform_id"] = type["default_platform_id"];
    }
    if (const Json at = w.get("dcim.rack", o["rack_id"]); !at.is_null() && !at["location_id"].is_null()) o["location_id"] = at["location_id"];
}

void after_device(Writer& w, Object& o) {
    if (o.adding()) return equip(w, o.id(), "device_type_id", o["device_type_id"], nullptr);
    if (!o.changed("site_id") && !o.changed("rack_id") && !o.changed("location_id")) return;
    place_parts(w, "?1", {o.id()});
    for (const Json& r : w.db.query("SELECT installed_device_id AS id FROM dcim_devicebay WHERE device_id = ?1 AND installed_device_id IS NOT NULL", {o.id()})) {
        Object inside = w.load(*o.e, r["id"]);
        for (const char* c : {"site_id", "rack_id", "location_id"}) inside[c] = o[c];
        w.save(inside);
    }
}

void release_chassis(Writer& w, Object& o) {
    std::vector<std::pair<const Entry*, std::int64_t>> crossing;
    for (const Json& r : w.db.query("SELECT i.id FROM dcim_interface i JOIN dcim_interface l ON l.id = i.lag_id JOIN dcim_device d ON d.id = i.device_id WHERE d.virtual_chassis_id = ?1 AND l.device_id <> i.device_id", {o.id()}))
        crossing.push_back({&w.s.cat.at("dcim.interface"), r["id"].get<std::int64_t>()});
    if (!crossing.empty()) w.protect(crossing);
    if (!o["master_id"].is_null()) {
        Object self = w.load(*o.e, o.id());
        self["master_id"] = nullptr;
        w.save(self);
    }
    for (const Json& r : w.db.query("SELECT id FROM dcim_device WHERE virtual_chassis_id = ?1 ORDER BY id", {o.id()})) {
        Object d = w.load(w.s.cat.at("dcim.device"), r["id"]);
        for (const char* c : {"virtual_chassis_id", "vc_position", "vc_priority"}) d[c] = nullptr;
        w.save(d);
    }
}

// What the type lists must fit in beside what the device already has.
void check_new_parts(Writer& w, Object& o) {
    const bool adopt = o.special.value("adopt_components", false);
    if (!adopt && !o.special.value("replicate_components", true)) return;
    const auto positions = bay_positions(w, o["module_bay_id"]);
    const Json device = w.get("dcim.device", o["device_id"]);
    const auto resolve = [&](const Json& text) {
        try { return fill_in(text.is_string() ? text.get<std::string>() : "", positions, true, device); } catch (const Rejected& why) { invalid(all_fields, why.body["detail"].get<std::string>()); }
    };
    for (const char* kind : {"consoleport", "consoleserverport", "interface", "powerport", "poweroutlet", "coolingintake", "coolingoutflow", "rearport", "frontport"}) {
        const std::string shown(w.s.cat.at(std::string("dcim.") + kind).model->class_name);
        for (const Json& t : w.db.query(std::format("SELECT name, label FROM dcim_{}template WHERE module_type_id = ?1 ORDER BY name COLLATE natural_sort, id", kind), {o["module_type_id"]})) {
            const std::string name = resolve(t["name"]);
            resolve(t["label"]);
            const auto there = w.db.query(std::format("SELECT module_id FROM dcim_{} WHERE device_id = ?1 AND name = ?2", kind), {o["device_id"], name});
            if (there.empty()) continue;
            if (!adopt) invalid(all_fields, "A " + shown + " named " + name + " already exists");
            if (!there[0]["module_id"].is_null()) invalid(all_fields, "Cannot adopt " + shown + " " + name + " as it already belongs to a module");
        }
    }
    for (const Json& t : w.db.query("SELECT name, label, position FROM dcim_modulebaytemplate WHERE module_type_id = ?1", {o["module_type_id"]}))
        for (const char* c : {"name", "label", "position"}) resolve(t[c]);
}

void clean_module(Writer& w, Object& o) {
    const Json bay = w.get("dcim.modulebay", o["module_bay_id"]);
    if (bay["device_id"] != o["device_id"]) invalid(all_fields, "Module must be installed within a module bay belonging to the assigned device (" + w.name("dcim.device", o["device_id"]) + ").");
    const auto kinds = [&](const char* key, const Json& row) {
        std::set<Json> out;
        if (const auto r = w.s.related(w.s.cat.at(key), row, "module_bay_types"))
            for (const Json& x : r->rows) out.insert(x["id"]);
        return out;
    };
    const auto a = kinds("dcim.modulebay", bay), b = kinds("dcim.moduletype", w.get("dcim.moduletype", o["module_type_id"]));
    if (!a.empty() && !b.empty() && std::ranges::none_of(a, [&](const Json& x) { return b.contains(x); }))
        invalid(all_fields, "Module type " + w.name("dcim.moduletype", o["module_type_id"]) + " is not compatible with module bay " + w.name("dcim.modulebay", o["module_bay_id"]) + ": their bay type sets have no common members.");
    if (bay["enabled"] != 1 && o.changed("module_bay_id")) invalid("module_bay", "Cannot install a module in a disabled module bay.");
    if (const Json other = w.db.scalar("SELECT id FROM dcim_module WHERE module_bay_id = ?1 AND id IS NOT ?2", {o["module_bay_id"], o.id()}); !other.is_null())
        invalid("module_bay", "Module bay " + w.name("dcim.modulebay", o["module_bay_id"]) + " is already occupied by module " + w.name("dcim.module", other) + ".");
    if (o.adding()) check_new_parts(w, o);
    check_move(w, o);
}

// The device follows from the bay, unless both are given.
void validate_module(Writer& w, Object& o) {
    if (!o.adding() && o.changed("module_bay_id") && !o.special.contains("device")) o["device_id"] = w.get("dcim.modulebay", o["module_bay_id"])["device_id"];
}

// --- virtual machines ---

void clean_vm(Writer& w, Object& o) {
    check_context(o);
    const Json cluster = w.get("virtualization.cluster", o["cluster_id"]), device = w.get("dcim.device", o["device_id"]), &site = o["site_id"];
    const std::string at = site.is_null() ? "" : w.name("dcim.site", site), host = device.is_null() ? "" : w.name("dcim.device", o["device_id"]), group = cluster.is_null() ? "" : w.name("virtualization.cluster", o["cluster_id"]);
    if (site.is_null() && cluster.is_null() && device.is_null()) invalid(all_fields, "A virtual machine must be assigned to a site, cluster, or device.");
    if (!cluster.is_null() && !site.is_null() && !cluster["_site_id"].is_null() && cluster["_site_id"] != site) invalid("cluster", "The selected cluster (" + group + ") is not assigned to this site (" + at + ").");
    if (!device.is_null() && !site.is_null() && device["site_id"] != site) invalid("site", "The selected device (" + host + ") is not assigned to this site (" + at + ").");
    if (!device.is_null() && cluster.is_null() && !device["cluster_id"].is_null())
        invalid("cluster", "Must specify the assigned device's cluster (" + w.name("virtualization.cluster", device["cluster_id"]) + ") when assigning host device " + host + ".");
    if (!device.is_null() && !cluster.is_null() && device["cluster_id"] != o["cluster_id"]) invalid("device", "The selected device (" + host + ") is not assigned to this cluster (" + group + ").");
    if (!o.adding())
        if (const Json total = w.db.scalar("SELECT sum(size) FROM virtualization_virtualdisk WHERE virtual_machine_id = ?1", {o.id()}); !total.is_null() && total != 0) {
            if (o["disk"].is_null()) o["disk"] = total;
            else if (o["disk"] != total) invalid("disk", "The specified disk size (" + o["disk"].dump() + ") must match the aggregate size of assigned virtual disks (" + total.dump() + ").");
        }
    for (const int family : {4, 6}) {
        const std::string field = "primary_ip" + std::to_string(family);
        const Json& ip = o[(field + "_id").c_str()];
        if (ip.is_null()) continue;
        const std::string shown = w.name("ipam.ipaddress", ip);
        if (const int is = family_of(w, ip); is != family) invalid(field, std::format("Must be an IPv{} address. ({} is an IPv{} address.)", family, shown, is));
        if (!belongs(w, ip, "SELECT id FROM virtualization_vminterface WHERE virtual_machine_id = ?1", {o.id()}, "virtualization.vminterface")) invalid(field, "The specified IP address (" + shown + ") is not assigned to this VM.");
    }
}
void before_vm(Writer& w, Object& o) {
    if (o["site_id"].is_null()) o["site_id"] = o["cluster_id"].is_null() ? Json() : w.get("virtualization.cluster", o["cluster_id"])["_site_id"];
    if (o["site_id"].is_null() && !o["device_id"].is_null()) o["site_id"] = w.get("dcim.device", o["device_id"])["site_id"];
    if (!o.adding() || o["virtual_machine_type_id"].is_null()) return;
    const Json type = w.get("virtualization.virtualmachinetype", o["virtual_machine_type_id"]);
    for (const auto& [column, from] : {std::pair{"platform_id", "default_platform_id"}, {"vcpus", "default_vcpus"}, {"memory", "default_memory"}})
        if (o[column].is_null()) o[column] = type[from];
}

void clean_cluster(Writer& w, Object& o) {
    check_scope(w, o);
    cache_scope(w, o);  // names are unique within a site
    if (o.adding() || o["scope_type_id"].is_null()) return;
    const std::string key = w.s.cat.by_content_type(o["scope_type_id"])->key;
    const Json location = key == "dcim.location" ? o["scope_id"] : Json(), site = key == "dcim.site" ? o["scope_id"] : location.is_null() ? Json() : w.get("dcim.location", location)["site_id"];
    const auto away = [&](const char* column, const Json& id) { return w.db.scalar(std::format("SELECT count(*) FROM dcim_device WHERE cluster_id = ?1 AND {} IS NOT ?2", column), {o.id(), id}).get<int>(); };
    if (!site.is_null())
        if (const int n = away("site_id", site)) invalid("scope", std::format("{} devices are assigned as hosts for this cluster but are not in site {}", n, w.name("dcim.site", site)));
    if (!location.is_null())
        if (const int n = away("location_id", location)) invalid("scope", std::format("{} devices are assigned as hosts for this cluster but are not in location {}", n, w.name("dcim.location", location)));
}

void total_disks(Writer& w, Object& o) {
    w.touch("UPDATE virtualization_virtualmachine SET disk = (SELECT sum(size) FROM virtualization_virtualdisk WHERE virtual_machine_id = ?1) WHERE id = ?1", {o["virtual_machine_id"]});
}

}  // namespace

bool virtual_interface(const Json& t) { return t == "virtual" || t == "lag" || t == "bridge"; }
bool wireless(const Json& t) {
    static const std::set<std::string> all{"ieee802.11a", "ieee802.11g", "ieee802.11n", "ieee802.11ac", "ieee802.11ad", "ieee802.11ax", "ieee802.11ay", "ieee802.11be", "ieee802.15.1", "ieee802.15.4", "other-wireless", "gsm", "cdma", "lte", "4g", "5g"};
    return t.is_string() && all.contains(t.get<std::string>());
}
bool connectable(const Json& t) { return !virtual_interface(t) && !wireless(t) && t != "channel"; }

void device_rules(RuleMap& m) {
    m["dcim.site"].before_save = [](Writer&, Object& o) {
        if (o["time_zone"].is_null()) o["time_zone"] = "";
    };
    m["dcim.site"].after_save = move_site;
    m["dcim.location"].clean = [](Writer& w, Object& o) {
        if (!o["parent_id"].is_null() && w.get("dcim.location", o["parent_id"])["site_id"] != o["site_id"])
            invalid(all_fields, "Parent location (" + w.name("dcim.location", o["parent_id"]) + ") must belong to the same site (" + w.name("dcim.site", o["site_id"]) + ").");
    };
    m["dcim.location"].after_save = move_location;

    Rules& type = m["dcim.racktype"];
    type.clean = [](Writer&, Object& o) { check_units(o); };
    type.before_save = [](Writer&, Object& o) { outer_unit(o); };
    type.after_save = [](Writer& w, Object& o) {
        if (o.adding()) return;
        for (const Json& r : w.db.query("SELECT id FROM dcim_rack WHERE rack_type_id = ?1", {o.id()})) {
            Object rack = w.load(w.s.cat.at("dcim.rack"), r["id"]);
            w.save(rack);
        }
    };
    Rules& rack = m["dcim.rack"];
    rack.clean = clean_rack;
    rack.before_save = [](Writer& w, Object& o) { copy_type(w, o), outer_unit(o); };
    rack.after_save = [](Writer& w, Object& o) {
        if (o.adding() || (!o.changed("site_id") && !o.changed("location_id"))) return;
        w.db.query("UPDATE dcim_device SET site_id = ?1, location_id = ?2 WHERE rack_id = ?3", {o["site_id"], o["location_id"], o.id()});
        w.db.query("UPDATE dcim_cabletermination SET _site_id = ?1, _location_id = ?2 WHERE _rack_id = ?3 AND _device_id IS NULL", {o["site_id"], o["location_id"], o.id()});
        place_parts(w, "SELECT id FROM dcim_device WHERE rack_id = ?1", {o.id()});
    };
    m["dcim.rackreservation"].clean = clean_reservation;

    m["dcim.devicetype"].clean = clean_device_type;
    m["dcim.moduletype"].clean = [](Writer& w, Object& o) {
        const Json schema = o["profile_id"].is_null() ? Json() : w.get("dcim.moduletypeprofile", o["profile_id"])["schema"];
        const Json rules = schema.is_string() ? Json::parse(schema.get<std::string>()) : Json();
        if (rules.is_null() || rules.empty()) { o["attribute_data"] = nullptr; return; }
        if (const std::string why = schema_error(rules, o["attribute_data"].is_null() ? Json() : Json::parse(o["attribute_data"].get<std::string>())); !why.empty()) invalid(all_fields, "Invalid schema: " + why);
    };
    for (const char* t : {"consoleport", "consoleserverport", "powerport", "poweroutlet", "coolingintake", "coolingoutflow", "interface", "rearport", "frontport", "modulebay", "devicebay", "inventoryitem"}) {
        Rules &sample = m[std::string("dcim.") + t + "template"], &part = m[std::string("dcim.") + t];
        sample.clean = clean_template, part.clean = clean_part, part.before_save = before_part;
    }
    m["dcim.interfacetemplate"].clean = [](Writer& w, Object& o) { clean_template(w, o), clean_channels(w, o); };
    m["dcim.interfacetemplate"].before_save = before_interface;
    m["dcim.interfacetemplate"].after_save = rename_channels;
    for (const char* k : {"dcim.frontport", "dcim.rearport"}) m[k].after_save = map_port;
    for (const char* k : {"dcim.frontporttemplate", "dcim.rearporttemplate"}) m[k].clean = [](Writer& w, Object& o) { clean_template(w, o), clean_port(w, o); }, m[k].after_save = map_port;
    for (const char* k : {"dcim.frontport", "dcim.rearport", "dcim.frontporttemplate", "dcim.rearporttemplate"}) m[k].validate = validate_mappings;
    m["dcim.portmapping"].clean = m["dcim.porttemplatemapping"].clean = clean_mapping;
    m["dcim.interface"].validate = m["virtualization.vminterface"].validate = validate_interface;
    m["dcim.interface"].after_save = [](Writer& w, Object& o) { after_interface(w, o), rename_channels(w, o), follow_channels(w, o); };
    m["dcim.interface"].after_delete = [](Writer& w, Object& o) {
        if (!o["channel_id"].is_null() && !o["parent_id"].is_null() && !w.deleting("dcim.interface", o["parent_id"].get<std::int64_t>())) retrace_channels(w, o["parent_id"]);
    };

    m["dcim.moduletypeprofile"].clean = [](Writer&, Object& o) {
        if (o["schema"].is_string())
            if (const std::string why = schema_problem(Json::parse(o["schema"].get<std::string>())); !why.empty()) invalid("schema", why);
    };
    Rules& mac = m["dcim.macaddress"];
    mac.clean = [](Writer& w, Object& o) {
        if (o.adding() || o.old("assigned_object_id").is_null() || o.old("assigned_object_type_id").is_null()) return;
        const Entry* was = w.s.cat.by_content_type(o.old("assigned_object_type_id"));
        if (!was || w.s.get(*was, o.old("assigned_object_id"))["primary_mac_address_id"] != o.id()) return;
        if (o["assigned_object_id"].is_null()) invalid(all_fields, "Cannot unassign MAC Address while it is designated as the primary MAC for an object");
        if (o.changed("assigned_object_id") || o.changed("assigned_object_type_id")) invalid(all_fields, "Cannot reassign MAC Address while it is designated as the primary MAC for an object");
    };

    Rules& device = m["dcim.device"];
    device.clean = clean_device, device.before_save = before_device, device.after_save = after_device;
    Rules& chassis = m["dcim.virtualchassis"];
    chassis.clean = [](Writer& w, Object& o) {
        if (!o.adding() && !o["master_id"].is_null() && w.get("dcim.device", o["master_id"])["virtual_chassis_id"] != o.id())
            invalid("master", "The selected master (" + w.name("dcim.device", o["master_id"]) + ") is not assigned to this virtual chassis.");
    };
    chassis.before_save = [](Writer&, Object& o) {
        if (o.adding() && !o["master_id"].is_null()) o.special["master"] = o["master_id"], o["master_id"] = nullptr;
    };
    chassis.after_save = [](Writer& w, Object& o) {
        if (!o.special.contains("master")) return;
        Object d = w.load(w.s.cat.at("dcim.device"), o.special["master"]);
        d["virtual_chassis_id"] = o.id(), d["vc_position"] = 1;
        w.save(d);
        Object self = w.load(*o.e, o.id());
        self["master_id"] = d.id();
        w.save(self);
    };
    chassis.before_delete = release_chassis;
    m["dcim.virtualdevicecontext"].clean = [](Writer& w, Object& o) {
        const Json chassis_id = w.get("dcim.device", o["device_id"])["virtual_chassis_id"];
        for (const int family : {4, 6}) {
            const std::string field = "primary_ip" + std::to_string(family);
            const Json& ip = o[(field + "_id").c_str()];
            if (ip.is_null()) continue;
            if (family_of(w, ip) != family) invalid(field, w.name("ipam.ipaddress", ip) + " is not an IPv" + std::to_string(family) + " address.");
            const Json row = w.get("ipam.ipaddress", ip);
            if (row["assigned_object_type_id"] != w.s.cat.at("dcim.interface").content_type || w.db.scalar("SELECT 1 FROM (" + chassis_interfaces + ") WHERE id = ?3", {o["device_id"], chassis_id, row["assigned_object_id"]}).is_null())
                invalid(field, "Primary IP address must belong to an interface on the assigned device.");
        }
    };
    Rules& module = m["dcim.module"];
    module.validate = validate_module, module.clean = clean_module;
    module.after_save = [](Writer& w, Object& o) {
        const bool adopt = o.special.value("adopt_components", false), create = o.special.value("replicate_components", true);
        if (o.adding() && (adopt || create)) equip(w, o["device_id"], "module_type_id", o["module_type_id"], o.id(), adopt, create);
        carry_out_move(w, o);
    };

    const auto same_site = [](const char* what, const char* key, const char* column) {
        return [=](Writer& w, Object& o) {
            const Json rack = w.get("dcim.rack", o["rack_id"]), source = w.get(key, o[column]);
            if (!rack.is_null() && rack["site_id"] != source["site_id"])
                invalid(all_fields, std::format("Rack {} ({}) and {} {} ({}) are in different sites.", w.name("dcim.rack", o["rack_id"]), w.name("dcim.site", rack["site_id"]), what, w.name(key, o[column]), w.name("dcim.site", source["site_id"])));
        };
    };
    for (const char* k : {"dcim.powerpanel", "dcim.coolingsource"})
        m[k].clean = [](Writer& w, Object& o) {
            const Json at = w.get("dcim.location", o["location_id"]);
            if (!at.is_null() && at["site_id"] != o["site_id"])
                invalid(all_fields, "Location " + w.name("dcim.location", o["location_id"]) + " (" + w.name("dcim.site", at["site_id"]) + ") is in a different site than " + w.name("dcim.site", o["site_id"]));
        };
    m["dcim.coolingfeed"].clean = [check = same_site("cooling source", "dcim.coolingsource", "cooling_source_id")](Writer& w, Object& o) { check_measures(o), check(w, o); };
    Rules& feed = m["dcim.powerfeed"];
    feed.clean = [check = same_site("power panel", "dcim.powerpanel", "power_panel_id")](Writer& w, Object& o) {
        if (o["voltage"] == 0) invalid("voltage", "This value may not be 0.");
        if (!o["cable_id"].is_null() && o["mark_connected"] == 1) invalid("mark_connected", "Cannot mark as connected with a cable attached.");
        check(w, o);
        if (o["voltage"].get<int>() < 0 && o["supply"] == "ac") invalid("voltage", "Voltage cannot be negative for AC supply");
    };
    feed.before_save = [](Writer&, Object& o) {
        const double va = std::abs(o["voltage"].get<double>()) * o["amperage"].get<double>() * (o["max_utilization"].get<double>() / 100);
        o["available_power"] = std::int64_t(std::nearbyint(o["phase"] == "three-phase" ? va * 1.732 : va));
    };

    Rules& vm = m["virtualization.virtualmachine"];
    vm.clean = clean_vm, vm.before_save = before_vm;
    Rules& nic = m["virtualization.vminterface"];
    nic.clean = clean_vm_interface, nic.before_save = before_interface, nic.after_save = after_interface;
    m["virtualization.virtualdisk"].after_save = m["virtualization.virtualdisk"].after_delete = total_disks;
    Rules& cluster = m["virtualization.cluster"];
    cluster.clean = clean_cluster, cluster.before_save = [](Writer& w, Object& o) { cache_scope(w, o); };
    cluster.after_save = [](Writer& w, Object& o) {
        if (!o["_site_id"].is_null()) w.touch("UPDATE virtualization_virtualmachine SET site_id = ?1 WHERE cluster_id = ?2", {o["_site_id"], o.id()});
    };
    m["wireless.wirelesslan"].clean = check_scope, m["wireless.wirelesslan"].before_save = cluster.before_save;
}

}  // namespace nbx
