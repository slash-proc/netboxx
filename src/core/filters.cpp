// The filters a list accepts: those NetBox declares, those it writes by hand (methods of its filter sets), the search box,
// custom fields, module attributes and saved filters. Anything unknown or invalid is an error, never ignored.
#include <algorithm>
#include <chrono>
#include <format>
#include <map>
#include <regex>
#include <set>

#include "core/ip.hpp"
#include "core/query.hpp"
#include "core/settings.hpp"
#include "plugins/describe.hpp"

namespace nbx {
namespace {

using Values = std::vector<std::string>;

std::string strip(const std::string& s) {
    const auto a = s.find_first_not_of(" \t\r\n\f\v"), b = s.find_last_not_of(" \t\r\n\f\v");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::string lower(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

std::optional<std::int64_t> whole(const std::string& s) {
    static const std::regex form("[+-]?[0-9]{1,18}");
    const std::string t = strip(s);
    return regex_fits(t, form) ? std::optional(std::stoll(t)) : std::nullopt;
}

std::int64_t number(const std::string& s) {
    if (const auto n = whole(s)) return *n;
    throw BadRequest("Enter a whole number: " + s);
}

bool yes(const std::string& s) {
    const std::string v = lower(s);
    if (v == "true" || v == "1" || v == "on") return true;
    if (v == "false" || v == "0") return false;
    throw BadRequest("Enter true or false: " + s);
}

std::string pattern(const std::string& s, const char* before = "%", const char* after = "%") {
    std::string out = before;
    for (char c : s) {
        if (c == '%' || c == '_' || c == '\\') out += '\\';
        out += c;
    }
    return out + after;
}

std::string either(const std::vector<std::string>& any, const char* word = " OR ") {
    std::string out;
    for (const auto& a : any) out += (out.empty() ? "" : word) + a;
    return out.empty() ? "0" : "(" + out + ")";
}

Json blob_part(const Json& ip, size_t bytes) {  // the first bytes of a stored address: 1 = family, all but the last = without the mask
    const auto& b = ip.get_binary();
    return Json::binary({b.begin(), b.begin() + std::ptrdiff_t(bytes)});
}

std::uint8_t mask_of(const Json& ip) { return ip.get_binary().back(); }

Json with_mask(const Json& ip, int length) {  // the network of that size around an address
    auto b = ip.get_binary();
    for (size_t i = 0; i + 2 < b.size(); ++i) b[i + 1] &= std::uint8_t(~(0xff >> std::clamp(length - int(i) * 8, 0, 8)));
    b.back() = std::uint8_t(length);
    return Json::binary(b);
}

constexpr string_view colors = "aa1409 f44336 e91e63 ffe4e1 ff66ff 9c27b0 673ab7 3f51b5 2196f3 03a9f4 00bcd4 009688 00ffff 2f6a31 4caf50 8bc34a cddc39 ffeb3b ffc107 ff9800 ff5722 795548 c0c0c0 9e9e9e 607d8b 111111 ffffff";
void must_be_color(const std::string& v) {
    if (v != "null" && (v.size() != 6 || !colors.contains(v))) throw BadRequest("Select a valid choice: " + v);
}

// What the search box looks at in each type. "=" compares a whole number, "-" ignores spaces around the text.
const std::map<string_view, string_view>& searched() {
    static constexpr string_view named = "name description", commented = "name description comments", organizational = "name slug description",
                                 nested = "name slug description comments", component = "name label description";
    static const std::map<string_view, string_view> fields{
        {"circuits.circuit", "cid terminations__xconnect_id terminations__pp_info terminations__description description comments"},
        {"circuits.circuitgroup", organizational}, {"circuits.circuittype", organizational}, {"circuits.virtualcircuittype", organizational},
        {"circuits.circuitgroupassignment", "circuit__cid virtual_circuit__cid group__name"},
        {"circuits.circuittermination", "circuit__cid xconnect_id pp_info description"},
        {"circuits.provider", commented}, {"circuits.provideraccount", "name description account comments"},
        {"circuits.providernetwork", "name service_id description comments"},
        {"circuits.virtualcircuit", "cid description comments"}, {"circuits.virtualcircuittermination", "virtual_circuit__cid description"},
        {"core.configrevision", "comment"}, {"core.datafile", "path"}, {"core.datasource", commented}, {"core.job", "user__username name"},
        {"core.objectchange", "user_name object_repr message"}, {"core.objecttype", "contenttype_ptr__app_label contenttype_ptr__model"},
        {"dcim.cable", "label description"}, {"dcim.cablebundle", commented},
        {"dcim.consoleport", component}, {"dcim.consoleserverport", component}, {"dcim.coolingintake", component}, {"dcim.coolingoutflow", component},
        {"dcim.devicebay", component}, {"dcim.frontport", component}, {"dcim.interface", component}, {"dcim.modulebay", component},
        {"dcim.poweroutlet", component}, {"dcim.powerport", component}, {"dcim.rearport", component},
        {"dcim.consoleporttemplate", named}, {"dcim.consoleserverporttemplate", named}, {"dcim.coolingintaketemplate", named},
        {"dcim.coolingoutflowtemplate", named}, {"dcim.devicebaytemplate", named}, {"dcim.frontporttemplate", named}, {"dcim.interfacetemplate", named},
        {"dcim.modulebaytemplate", named}, {"dcim.poweroutlettemplate", named}, {"dcim.powerporttemplate", named}, {"dcim.rearporttemplate", named},
        {"dcim.inventoryitem", "name part_id serial asset_tag description"}, {"dcim.inventoryitemtemplate", "name part_id description"},
        {"dcim.coolingfeed", "name description cooling_source__name comments"}, {"dcim.coolingsource", commented},
        {"dcim.device", "name virtual_chassis__name -serial -asset_tag -description comments"},
        {"dcim.devicerole", nested}, {"dcim.platform", nested}, {"dcim.region", nested}, {"dcim.sitegroup", nested},
        {"dcim.location", "name slug description comments facility"},
        {"dcim.devicetype", "manufacturer__name model part_number description comments"}, {"dcim.moduletype", "manufacturer__name model part_number description comments"},
        {"dcim.inventoryitemrole", organizational}, {"dcim.manufacturer", organizational}, {"dcim.rackgroup", organizational}, {"dcim.rackrole", organizational},
        {"dcim.macaddress", "mac_address description"}, {"dcim.module", "-device__name -serial -asset_tag description comments"},
        {"dcim.modulebaytype", nested}, {"dcim.moduletypeprofile", commented},
        {"dcim.powerfeed", "name description power_panel__name comments"}, {"dcim.powerpanel", named},
        {"dcim.rack", "name facility_id -serial -asset_tag description comments"},
        {"dcim.rackreservation", "rack__name rack__facility_id user__username description"}, {"dcim.racktype", "model description comments"},
        {"dcim.site", "name facility description physical_address shipping_address comments =asns__asn"},
        {"dcim.virtualchassis", "name description members__name domain"}, {"dcim.virtualdevicecontext", "name description =identifier"},
        {"extras.configcontext", "name description data"}, {"extras.configcontextprofile", commented}, {"extras.configtemplate", named},
        {"extras.customfield", "name label group_name description comments"}, {"extras.customfieldchoiceset", named},
        {"extras.customlink", "name link_text link_url group_name"}, {"extras.eventrule", commented}, {"extras.exporttemplate", "name description file_name"},
        {"extras.imageattachment", "name image description"}, {"extras.journalentry", "comments"}, {"extras.notificationgroup", named},
        {"extras.savedfilter", named}, {"extras.script", "name"}, {"extras.tableconfig", "name description table"}, {"extras.tag", organizational},
        {"extras.taggeditem", "tag__name tag__slug tag__description"}, {"extras.webhook", "name description payload_url"},
        {"ipam.aggregate", "description"}, {"ipam.asn", "description =asn"}, {"ipam.asnrange", named}, {"ipam.fhrpgroup", "description name"},
        {"ipam.ipaddress", "dns_name description"}, {"ipam.iprange", "description"}, {"ipam.prefix", "description"}, {"ipam.rir", organizational},
        {"ipam.role", organizational}, {"ipam.routetarget", named}, {"ipam.service", named}, {"ipam.servicetemplate", named},
        {"ipam.vlan", "name description =vid"}, {"ipam.vlangroup", named}, {"ipam.vlantranslationpolicy", named},
        {"ipam.vlantranslationrule", "policy__name =local_vid =remote_vid"}, {"ipam.vrf", "name rd description"},
        {"tenancy.contact", "name title phone email address link description comments"}, {"tenancy.contactassignment", "contact__name role__name"},
        {"tenancy.contactgroup", nested}, {"tenancy.contactrole", organizational}, {"tenancy.tenant", nested}, {"tenancy.tenantgroup", nested},
        {"users.group", named}, {"users.objectpermission", named}, {"users.owner", named}, {"users.ownergroup", named},
        {"users.token", "user__username description"}, {"users.user", "username first_name last_name email"},
        {"virtualization.cluster", commented}, {"virtualization.clustergroup", organizational}, {"virtualization.clustertype", organizational},
        {"virtualization.virtualdisk", named}, {"virtualization.virtualmachine", "name description comments serial"},
        {"virtualization.virtualmachinetype", commented}, {"virtualization.vminterface", named},
        {"vpn.ikepolicy", commented}, {"vpn.ikeproposal", commented}, {"vpn.ipsecpolicy", commented}, {"vpn.ipsecprofile", commented}, {"vpn.ipsecproposal", commented},
        {"vpn.l2vpn", "name description =identifier"}, {"vpn.l2vpntermination", "l2vpn__name"}, {"vpn.tunnel", commented},
        {"vpn.tunnelgroup", organizational}, {"vpn.tunneltermination", "tunnel__name"},
        {"wireless.wirelesslan", "ssid description"}, {"wireless.wirelesslangroup", nested}, {"wireless.wirelesslink", "ssid description"},
    };
    return fields;
}

}  // namespace

std::string Query::list(const Values& values, bool numbers) {
    std::string out;
    for (const auto& v : values) out += (out.empty() ? "" : ", ") + param(numbers ? Json(number(v)) : Json(v));
    return out;
}

std::int64_t Query::type(string_view key) const { return cat_.at(key).content_type; }

// Refuses a value that names no object, as NetBox does for filters that are a choice of objects.
void Query::must_exist(const Entry& target, string_view field, const std::string& value) {
    const Field* f = field == "id" ? target.pk : find_field(*target.model, field);
    if (!f) return;
    const bool id = f == target.pk || !f->target.empty() || f->type == Type::Integer;
    if (id && !whole(value)) throw BadRequest("Select a valid choice: " + value);
    if (db_ && db_->query(std::format("SELECT 1 FROM \"{}\" WHERE \"{}\" = ?1 LIMIT 1", target.model->table, f->column), {id ? Json(*whole(value)) : Json(value)}).empty())
        throw BadRequest("Select a valid choice: " + value + " is not one of the available choices");
}

std::string Query::search(const std::string& given) {
    const std::string text = strip(given);
    if (text.empty()) return "1";
    const auto known = searched().find(entry_.key);
    const string_view paths = known != searched().end() ? known->second : plugin_searched(entry_.key);
    if (paths.empty()) return "1";  // NetBox does not search this type either: everything matches
    std::vector<std::string> any;
    for (size_t at = 0; at < paths.size();) {
        const size_t end = std::min(paths.find(' ', at), paths.size());
        string_view path = paths.substr(at, end - at);
        at = end + 1;
        const char how = path[0];
        if (how == '=' || how == '-') path.remove_prefix(1);
        if (how != '=') any.push_back("coalesce(" + condition(entry_, "o", path, {.path = {}, .lookup = "icontains"}, {text}) + ", 0)");
        else if (const auto n = whole(text)) any.push_back("coalesce(" + condition(entry_, "o", path, {.path = {}, .lookup = "exact"}, {std::to_string(*n)}) + ", 0)");
    }
    const auto ip = ip_parse(text);
    const std::string& key = entry_.key;
    if (ip && (key == "dcim.device" || key == "virtualization.virtualmachine")) {
        const auto size = ip->get_binary().size();
        any.push_back(std::format("coalesce(o.primary_ip{}_id IN (SELECT id FROM ipam_ipaddress WHERE substr(address, 1, {}) = {}), 0)", size == 6 ? 4 : 6, size - 1, param(blob_part(*ip, size - 1))));
    } else if (key == "ipam.prefix" || key == "ipam.aggregate") {
        any.push_back("instr(ip_text(o.prefix), " + param(text) + ") > 0");
        if (ip) any.push_back(around("o.prefix", *ip, true));
    } else if (key == "ipam.iprange") {
        for (const char* c : {"start_address", "end_address"}) {
            any.push_back(std::format("instr(ip_text(o.{}), {}) > 0", c, param(text)));
            if (ip) any.push_back(std::format("o.{} = {}", c, param(*ip)));
        }
    } else if (key == "ipam.ipaddress") {
        any.push_back("ip_text(o.address) LIKE " + param(pattern(text, "")) + " ESCAPE '\\'");
    } else if (key == "ipam.fhrpgroup") {
        any.push_back("instr(CAST(o.group_id AS TEXT), " + param(text) + ") > 0");
    }
    return either(any);
}

// Stored networks that contain the given one: every possible size around it, so the index on the column can answer.
std::string Query::around(const std::string& column, const Json& ip, bool or_equal) {
    std::string any;
    for (int length = 0; length < mask_of(ip) + int(or_equal); ++length) any += (any.empty() ? "" : ", ") + param(with_mask(ip, length));
    return column + " IN (" + any + ")";
}

std::string Query::inside(const std::string& column, const Json& net) {
    const IpRange r = ip_range(net);
    return "(" + column + " BETWEEN " + param(r.first) + " AND " + param(r.last) + ")";
}

// Interfaces of the devices, and for a virtual chassis those of the other members when a device is its master (or always).
std::string Query::chassis_interfaces(const std::string& devices, bool only_master) const {
    return std::format("SELECT i.id FROM dcim_interface i WHERE i.device_id IN ({0}) OR (i.mgmt_only = 0 AND i.device_id IN (SELECT m.id FROM dcim_device d JOIN dcim_virtualchassis c "
                       "ON c.id = d.virtual_chassis_id JOIN dcim_device m ON m.virtual_chassis_id = c.id WHERE d.id IN ({0}){1}))", devices, only_master ? " AND c.master_id = d.id" : "");
}

namespace {

std::string ancestors(string_view table, const std::string& ids) {
    return std::format("SELECT a.id FROM {0} b JOIN {0} a ON (b.path = a.path OR b.path LIKE a.path || '.%') WHERE b.id IN ({1})", table, ids);
}

}  // namespace

// VLANs whose group's scope reaches a place, plus those of the site itself and the global ones.
std::string Query::vlans_at(const std::string& site, const std::map<std::string, std::string>& scopes) const {
    std::vector<std::string> any;
    for (const auto& [key, ids] : scopes) any.push_back(std::format("(g.scope_type_id = {} AND g.scope_id IN ({}))", type(key), ids));
    std::string out = "(o.group_id IN (SELECT g.id FROM ipam_vlangroup g WHERE " + either(any) + ")";
    if (!site.empty()) out += " OR o.site_id IN (" + site + ")";
    return out + " OR (o.site_id IS NULL AND (o.group_id IS NULL OR o.group_id IN (SELECT id FROM ipam_vlangroup WHERE scope_id IS NULL))))";
}

std::string Query::vlans_for(const std::string& name, const std::string& value) {
    const std::string id = param(number(value));
    std::map<std::string, std::string> scopes;
    const auto of_site = [&](const std::string& site) {
        scopes["dcim.site"] = site;
        scopes["dcim.region"] = ancestors("dcim_region", "SELECT region_id FROM dcim_site WHERE id IN (" + site + ")");
        scopes["dcim.sitegroup"] = ancestors("dcim_sitegroup", "SELECT group_id FROM dcim_site WHERE id IN (" + site + ")");
    };
    if (name == "available_at_site_group") return vlans_at("", {{"dcim.sitegroup", ancestors("dcim_sitegroup", id)}});
    if (name == "available_at_site") return of_site(id), vlans_at(id, scopes);
    if (name == "available_on_device") {
        const auto of = [&](const char* column) { return std::format("SELECT {} FROM dcim_device WHERE id = {}", column, id); };
        of_site(of("site_id"));
        scopes["virtualization.cluster"] = of("cluster_id");
        scopes["virtualization.clustergroup"] = "SELECT group_id FROM virtualization_cluster WHERE id IN (" + of("cluster_id") + ")";
        scopes["dcim.location"] = ancestors("dcim_location", of("location_id"));
        scopes["dcim.rack"] = of("rack_id");
        return vlans_at(of("site_id"), scopes);
    }
    const auto of = [&](const std::string& column, string_view scope = {}) {
        return std::format("SELECT {} FROM virtualization_virtualmachine v LEFT JOIN virtualization_cluster c ON c.id = v.cluster_id WHERE v.id = {}{}", column, id,
                           scope.empty() ? "" : std::format(" AND c.scope_type_id = {}", type(scope)));
    };
    const std::string site = of(std::format("coalesce(v.site_id, CASE c.scope_type_id WHEN {} THEN (SELECT site_id FROM dcim_location WHERE id = c.scope_id) WHEN {} THEN c.scope_id END)", type("dcim.location"), type("dcim.site")));
    of_site(site);
    scopes["dcim.site"] += " UNION " + of("c.scope_id", "dcim.site");
    scopes["dcim.region"] += " UNION " + ancestors("dcim_region", of("c.scope_id", "dcim.region"));
    scopes["dcim.sitegroup"] += " UNION " + ancestors("dcim_sitegroup", of("c.scope_id", "dcim.sitegroup"));
    scopes["dcim.location"] = ancestors("dcim_location", of("c.scope_id", "dcim.location"));
    scopes["virtualization.cluster"] = of("v.cluster_id");
    scopes["virtualization.clustergroup"] = of("c.group_id");
    return vlans_at(site, scopes);
}

// A service matches when one and the same of its "protocol/port" pairs satisfies everything asked about protocol and port.
std::string Query::port_mapping(const std::map<std::string, Values>& tests) {
    std::vector<std::string> all;
    for (const auto& [name, values] : tests) {
        if (name == "protocol") {
            all.push_back("substr(m.value, 1, instr(m.value, '/') - 1) IN (" + list(values) + ")");
            continue;
        }
        static const std::map<std::string, const char*> compare{{"port", "="}, {"port__gt", ">"}, {"port__gte", ">="}, {"port__lt", "<"}, {"port__lte", "<="}};
        std::vector<std::string> any;
        for (const auto& v : values) any.push_back(std::format("CAST(substr(m.value, instr(m.value, '/') + 1) AS INTEGER) {} {}", compare.at(name), param(number(v))));
        all.push_back(either(any));
    }
    return "EXISTS (SELECT 1 FROM json_each(o.port_mappings) m WHERE " + either(all, " AND ") + ")";
}

// Filters NetBox implements as methods rather than declarations. Empty when we do not know this one.
std::string Query::special(const std::string& name, const std::string& method, const Values& values, const std::map<std::string, Values>& all) {
    const std::string& key = entry_.key;
    const std::string& last = values.back();  // of a filter that takes one value, the last given counts
    const auto test = [&](const std::string& sql) { return std::string(yes(last) ? "" : "NOT ") + "coalesce(" + sql + ", 0)"; };
    const auto has = [&](const std::string& table, const std::string& column) { return "o.id IN (SELECT " + column + " FROM " + table + " WHERE " + column + " IS NOT NULL)"; };
    const bool by_id = name.ends_with("_id");
    // The rows of a table chosen by id or by name.
    const auto chosen = [&](const std::string& table, const char* column = "name") {
        return std::format("SELECT id FROM {} WHERE {} IN ({})", table, by_id ? "id" : column, list(values, by_id));
    };
    const auto one_of = [&](string_view target, string_view field = "id") {
        for (const auto& v : values) must_exist(cat_.at(target), field, v);
    };
    const auto assigned = [&](const char* kind, const char* id, string_view target, const std::string& ids) { return std::format("(o.{} = {} AND o.{} IN ({}))", kind, type(target), id, ids); };

    if (method == "filter_by_request") {
        const char* actions = name == "created_by_request" ? "'create'" : name == "updated_by_request" ? "'update'" : "'create', 'update'";
        return std::format("o.{} IN (SELECT changed_object_id FROM core_objectchange WHERE changed_object_type_id = {} AND request_id = {} AND action IN ({}))", entry_.pk->column, entry_.content_type, param(uuid_value(last)), actions);
    }

    // --- yes or no ---
    if (name == "has_primary_ip") return test("(o.primary_ip4_id IS NOT NULL OR o.primary_ip6_id IS NOT NULL)");
    if (name == "has_oob_ip") return test("o.oob_ip_id IS NOT NULL");
    if (name == "has_front_image" || name == "has_rear_image") return test("coalesce(o." + name.substr(4) + ", '') <> ''");
    if (name == "local_context_data") return test("o.local_context_data IS NOT NULL");
    if (name == "connected") return test("(SELECT is_active AND is_complete FROM dcim_cablepath WHERE id = o._path_id)");
    if (name == "occupied") return test(key == "dcim.interface" ? "(o.cable_id IS NOT NULL OR o.wireless_link_id IS NOT NULL OR o.mark_connected = 1)" : "(o.cable_id IS NOT NULL OR o.mark_connected = 1)");
    if (method == "_virtual_chassis_member") return test("o.virtual_chassis_id IS NOT NULL");
    if (name == "has_virtual_device_context") return test(has("dcim_virtualdevicecontext", "device_id"));
    if (key == "dcim.device" || key == "dcim.devicetype" || key == "dcim.moduletype") {
        static const std::map<std::string, std::string> parts{{"console_ports", "consoleport"}, {"console_server_ports", "consoleserverport"}, {"power_ports", "powerport"}, {"power_outlets", "poweroutlet"},
                                                              {"interfaces", "interface"}, {"module_bays", "modulebay"}, {"device_bays", "devicebay"}, {"inventory_items", "inventoryitem"}};
        const std::string kind = key == "dcim.device" ? "" : "template", owner = key == "dcim.device" ? "device_id" : key == "dcim.devicetype" ? "device_type_id" : "module_type_id";
        if (const auto p = parts.find(name); p != parts.end()) return test(has("dcim_" + p->second + kind, owner));
        if (name == "pass_through_ports")  // "false" only leaves out those that have both
            return test("(" + has("dcim_frontport" + kind, owner) + (yes(last) ? " OR " : " AND ") + has("dcim_rearport" + kind, owner) + ")");
    }
    if (name == "assigned") return test("(o.assigned_object_type_id IS NOT NULL OR o.assigned_object_id IS NOT NULL)");
    if (name == "assigned_to_interface") return test(std::format("(o.assigned_object_type_id IN ({}, {}) AND o.assigned_object_id IS NOT NULL)", type("dcim.interface"), type("virtualization.vminterface")));
    if (method == "filter_primary") return test("(" + has("dcim_interface", "primary_mac_address_id") + " OR " + has("virtualization_vminterface", "primary_mac_address_id") + ")");
    if (name == "unterminated") return test("NOT (o.id IN (SELECT cable_id FROM dcim_cabletermination WHERE cable_end = 'A') AND o.id IN (SELECT cable_id FROM dcim_cabletermination WHERE cable_end = 'B'))");
    if (name == "usable") return test("(o.enabled = 1 AND (o.shared = 1 OR o.user_id = " + param(viewer_) + "))");
    if (name == "action_is_available") return test("o.action_type IN ('webhook', 'script', 'notification')");
    if (method == "_check_action") return test("EXISTS (SELECT 1 FROM json_each(o.actions) WHERE value = " + param(name.substr(4)) + ")");

    // --- devices, virtual machines and their interfaces ---
    if (method == "filter_device") {
        const std::string devices = chosen("dcim_device");
        if (key == "ipam.service") return assigned("parent_object_type_id", "parent_object_id", "dcim.device", devices);
        const std::string interfaces = chassis_interfaces(devices, true);
        return key == "ipam.fhrpgroupassignment" ? assigned("interface_type_id", "interface_id", "dcim.interface", interfaces) : assigned("assigned_object_type_id", "assigned_object_id", "dcim.interface", interfaces);
    }
    if (method == "filter_virtual_machine") {
        const std::string machines = chosen("virtualization_virtualmachine");
        if (key == "ipam.service") return assigned("parent_object_type_id", "parent_object_id", "virtualization.virtualmachine", machines);
        const std::string interfaces = "SELECT id FROM virtualization_vminterface WHERE virtual_machine_id IN (" + machines + ")";
        return key == "ipam.fhrpgroupassignment" ? assigned("interface_type_id", "interface_id", "virtualization.vminterface", interfaces) : assigned("assigned_object_type_id", "assigned_object_id", "virtualization.vminterface", interfaces);
    }
    if (method == "filter_fhrp_group") return assigned("parent_object_type_id", "parent_object_id", "ipam.fhrpgroup", chosen("ipam_fhrpgroup"));
    if (method == "filter_virtual_chassis_member" || method == "filter_virtual_chassis_member_or_master")
        return "o.id IN (" + chassis_interfaces(chosen("dcim_device"), method.ends_with("master")) + ")";
    if (name == "kind") {
        static const std::string made_up = "'virtual', 'lag', 'bridge'",
                                 radio = "'ieee802.11a', 'ieee802.11g', 'ieee802.11n', 'ieee802.11ac', 'ieee802.11ad', 'ieee802.11ax', 'ieee802.11ay', 'ieee802.11be', 'ieee802.15.1', 'ieee802.15.4', "
                                         "'other-wireless', 'gsm', 'cdma', 'lte', '4g', '5g'";
        const std::string kind = lower(last);
        if (kind == "physical") return "(o.type NOT IN (" + made_up + ", " + radio + ", 'channel') AND o.channel_id IS NULL)";
        return kind == "virtual" ? "o.type IN (" + made_up + ")" : kind == "wireless" ? "o.type IN (" + radio + ")" : "0";
    }
    if (method == "filter_vlan_id" || method == "filter_vlan") {
        const bool machine = key == "virtualization.vminterface";
        const std::string vlans = std::format("SELECT id FROM ipam_vlan WHERE {} = {}", by_id ? "id" : "vid", param(number(last)));
        return std::format("(o.untagged_vlan_id IN ({0}) OR o.qinq_svlan_id IN ({0}) OR o.id IN (SELECT {1}_id FROM {2}_tagged_vlans WHERE vlan_id IN ({0})))", vlans, machine ? "vminterface" : "interface", entry_.model->table);
    }

    // --- cables ---
    static const std::map<std::string, std::string> ends{{"consoleport_id", "dcim.consoleport"}, {"consoleserverport_id", "dcim.consoleserverport"}, {"powerport_id", "dcim.powerport"}, {"poweroutlet_id", "dcim.poweroutlet"},
        {"interface_id", "dcim.interface"}, {"frontport_id", "dcim.frontport"}, {"rearport_id", "dcim.rearport"}, {"powerfeed_id", "dcim.powerfeed"}, {"circuittermination_id", "circuits.circuittermination"}};
    if (const auto end = ends.find(name); end != ends.end() && key != "ipam.vlan")
        return key == "dcim.cable" ? std::format("o.id IN (SELECT cable_id FROM dcim_cabletermination WHERE termination_type_id = {} AND termination_id IN ({}))", type(end->second), list(values, true))
                                   : std::format("(o.termination_type_id = {} AND o.termination_id IN ({}))", type(end->second), list(values, true));
    if (method.starts_with("filter_by_cable_end_"))
        return std::format("o.id IN (SELECT cable_id FROM dcim_cabletermination WHERE cable_end = '{}' AND termination_id IN ({}))", method.ends_with("a") ? "A" : "B", list(values, true));
    if (method == "filter_by_termination") {  // each end knows the device, rack, location and site it is at
        const std::string place = by_id ? name.substr(0, name.size() - 3) : name;
        return std::format("o.id IN (SELECT cable_id FROM dcim_cabletermination WHERE _{}_id IN ({}))", place, chosen("dcim_" + place, place == "site" ? "slug" : "name"));
    }

    // --- circuits and VPN ---
    if (method == "filter_circuit") return assigned("member_type_id", "member_id", "circuits.circuit", chosen("circuits_circuit", "cid"));
    if (method == "filter_virtual_circuit") return assigned("member_type_id", "member_id", "circuits.virtualcircuit", chosen("circuits_virtualcircuit", "cid"));
    if (method == "filter_provider") {
        const std::string providers = chosen("circuits_provider", "slug");
        return "(" + assigned("member_type_id", "member_id", "circuits.circuit", "SELECT id FROM circuits_circuit WHERE provider_id IN (" + providers + ")") + " OR " +
               assigned("member_type_id", "member_id", "circuits.virtualcircuit", "SELECT c.id FROM circuits_virtualcircuit c JOIN circuits_providernetwork n ON n.id = c.provider_network_id WHERE n.provider_id IN (" + providers + ")") + ")";
    }
    if (key == "vpn.l2vpntermination" && (method == "filter_site" || method == "filter_region")) {
        const std::string sites = method == "filter_site" ? chosen("dcim_site", "slug") : "SELECT id FROM dcim_site WHERE region_id IN (" + chosen("dcim_region", "slug") + ")";
        return "(" + assigned("assigned_object_type_id", "assigned_object_id", "ipam.vlan", "SELECT id FROM ipam_vlan WHERE site_id IN (" + sites + ")") + " OR " +
               assigned("assigned_object_type_id", "assigned_object_id", "dcim.interface", "SELECT i.id FROM dcim_interface i JOIN dcim_device d ON d.id = i.device_id WHERE d.site_id IN (" + sites + ")") + " OR " +
               assigned("assigned_object_type_id", "assigned_object_id", "virtualization.vminterface", "SELECT i.id FROM virtualization_vminterface i JOIN virtualization_virtualmachine v ON v.id = i.virtual_machine_id WHERE v.site_id IN (" + sites + ")") + ")";
    }

    // --- addresses ---
    if (method == "filter_address") {
        std::vector<std::string> any;
        for (const auto& v : values)
            if (const auto ip = ip_parse(v)) {
                const auto size = ip->get_binary().size();
                any.push_back(v.contains('/') ? "o." + name + " = " + param(*ip) : std::format("substr(o.{}, 1, {}) = {}", name, size - 1, param(blob_part(*ip, size - 1))));
            }
        return either(any);
    }
    if (method == "search_by_parent") {
        std::vector<std::string> any;
        for (const auto& v : values) {
            const auto net = ip_parse(v);
            if (!net) return "0";
            any.push_back(key == "ipam.ipaddress" ? inside("o.address", *net) : "(" + inside("o.start_address", *net) + " AND " + inside("o.end_address", *net) + ")");
        }
        return either(any);
    }
    if (method == "filter_prefix") {
        std::vector<std::string> any;
        const bool one = key == "ipam.aggregate";
        for (const auto& v : one ? Values{last} : values)
            if (const auto net = ip_parse(v)) any.push_back("o.prefix = " + param(one ? with_mask(*net, mask_of(*net)) : *net));
        return either(any);
    }
    if (method == "search_within" || method == "search_within_include") {
        const auto net = ip_parse(last);
        if (!net) return "0";
        return "(" + inside("o.prefix", *net) + " AND substr(o.prefix, -1) " + (method == "search_within" ? "> " : ">= ") + param(Json::binary({mask_of(*net)})) + ")";
    }
    if (method == "search_contains") {
        const auto ip = ip_parse(last);
        if (!ip) return "0";
        if (key == "ipam.prefix") return around("o.prefix", *ip, last.contains('/'));
        return "(ip_compare(o.start_address, " + param(*ip) + ") <= 0 AND ip_compare(o.end_address, " + param(*ip) + ") >= 0)";
    }
    if (method.starts_with("filter_present_in_vrf")) {
        must_exist(cat_.at("ipam.vrf"), by_id ? "id" : "rd", last);
        const std::string vrf = std::format("SELECT id FROM ipam_vrf WHERE {} = {}", by_id ? "id" : "rd", param(by_id ? Json(number(last)) : Json(last)));
        return std::format("(o.vrf_id IN ({0}) OR o.vrf_id IN (SELECT e.vrf_id FROM ipam_vrf_export_targets e JOIN ipam_vrf_import_targets i ON i.routetarget_id = e.routetarget_id WHERE i.vrf_id IN ({0})))", vrf);
    }
    if (method == "filter_related_ip") {
        one_of("ipam.ipaddress");
        if (!db_) return {};
        std::vector<std::string> any;
        for (const auto& v : values)
            for (const Json& row : db_->query("SELECT address, vrf_id FROM ipam_ipaddress WHERE id = ?1", {number(v)}))
                any.push_back("(" + inside("a.address", row["address"]) + " AND substr(a.address, -1) >= " + param(Json::binary({mask_of(row["address"])})) + " AND a.vrf_id IS " + param(row["vrf_id"]) + ")");
        return std::format("o.id IN (SELECT a.assigned_object_id FROM ipam_ipaddress a WHERE a.assigned_object_type_id = {} AND {})", entry_.content_type, either(any));
    }

    // --- VLANs ---
    if (method == "filter_scope") {
        std::string model = "dcim." + name;
        std::erase(model, '_');
        if (name.starts_with("cluster")) model.replace(0, 4, "virtualization");
        return std::format("(o.scope_type_id = {} AND o.scope_id IN ({}))", type(model), list(values, true));
    }
    if (name.starts_with("available_") && key == "ipam.vlan") {
        must_exist(cat_.at(name == "available_at_site" ? "dcim.site" : name == "available_at_site_group" ? "dcim.sitegroup" : name == "available_on_device" ? "dcim.device" : "virtualization.virtualmachine"), "id", last);
        return vlans_for(name, last);
    }
    if (method.starts_with("filter_related_to_site")) {
        one_of("dcim.site");
        const std::string sites = list(values, true);
        return (name.ends_with("__n") ? "NOT " : "") + std::format("(coalesce(o.site_id IN ({0}), 0) OR coalesce(o.group_id IN (SELECT id FROM ipam_vlangroup WHERE (scope_type_id = {1} AND scope_id IN ({0})) OR (scope_type_id = {2} AND scope_id IN ({3}))), 0))",
                                                                    sites, type("dcim.site"), type("dcim.sitegroup"), ancestors("dcim_sitegroup", "SELECT group_id FROM dcim_site WHERE id IN (" + sites + ")"));
    }
    if (key == "ipam.vlan" && (name == "interface_id" || name == "vminterface_id")) {
        const std::string table = name == "interface_id" ? "dcim_interface" : "virtualization_vminterface", id = param(whole(last) ? Json(*whole(last)) : Json());
        must_exist(cat_.at(name == "interface_id" ? "dcim.interface" : "virtualization.vminterface"), "id", last);
        return std::format("(o.id IN (SELECT untagged_vlan_id FROM {0} WHERE id = {1}) OR o.id IN (SELECT vlan_id FROM {0}_tagged_vlans WHERE {2} = {1}))", table, id, name);
    }

    // --- services ---
    if (name == "protocol" || name == "protocol__n")
        for (const auto& v : values)
            if (!std::ranges::contains(Values{"tcp", "udp", "sctp", "null"}, v)) throw BadRequest("Select a valid choice: " + v);
    if (method == "filter_noop" || method == "filter_protocol_noop") {
        std::map<std::string, Values> tests;
        for (const char* n : {"protocol", "port", "port__gt", "port__gte", "port__lt", "port__lte"})
            if (const auto t = all.find(n); t != all.end()) tests[n] = t->second;
        return tests.begin()->first == name ? port_mapping(tests) : "1";  // all of them at once, in the place of the first
    }
    if (method == "filter_protocol_negated") return "NOT " + port_mapping({{"protocol", values}});
    if (method == "filter_port_negated") {
        std::map<std::string, Values> tests{{"port", values}};
        if (const auto t = all.find("protocol"); t != all.end()) tests["protocol"] = t->second;
        return "NOT " + port_mapping(tests);
    }
    if (method.starts_with("filter_port_mappings")) {
        Values wanted;
        for (const auto& v : values) {
            static const std::regex form("(tcp|udp|sctp)/([0-9]{1,18})", std::regex::icase);
            std::smatch m;
            wanted.push_back(regex_fits(v, m, form) ? lower(m[1]) + "/" + std::to_string(std::stoll(m[2])) : v);
        }
        return (name.ends_with("__n") ? "NOT " : "") + ("EXISTS (SELECT 1 FROM json_each(o.port_mappings) WHERE value IN (" + list(wanted) + "))");
    }

    // --- the rest ---
    if (name == "available_for_device_type") {
        must_exist(cat_.at("dcim.devicetype"), "id", last);
        return "(o.manufacturer_id IS NULL OR o.manufacturer_id IN (SELECT manufacturer_id FROM dcim_devicetype WHERE id = " + param(number(last)) + "))";
    }
    if (method == "filter_features") return "o.features LIKE " + param(pattern(last)) + " ESCAPE '\\'";
    if (method == "filter_event_type") return "EXISTS (SELECT 1 FROM json_each(o.event_types) WHERE value IN (" + list(values) + "))";
    if (method == "filter_by_choice") return "EXISTS (SELECT 1 FROM json_tree(coalesce(o.extra_choices, '[]')) WHERE atom IN (" + list(values) + "))";
    if (method == "filter_by_choice_colors") {
        static const std::set<string_view> known{"blue", "indigo", "purple", "pink", "red", "orange", "yellow", "green", "teal", "cyan", "gray", "black", "white", "null"};
        for (const auto& v : values)
            if (!known.contains(v)) throw BadRequest("Select a valid choice: " + v);
        return "EXISTS (SELECT 1 FROM json_each(o.choice_colors) WHERE value IN (" + list(values) + "))";
    }
    if (method == "_content_type") {
        std::string ids = "0";
        if (std::ranges::none_of(values, [](const auto& v) { return std::ranges::count(v, '.') == 1; })) throw BadRequest("Enter object types such as dcim.site: " + last);
        for (const auto& v : values)
            if (const Entry* e = cat_.find(lower(v))) ids += ", " + std::to_string(e->content_type);
        return "o.id IN (SELECT tag_id FROM extras_taggeditem WHERE content_type_id IN (" + ids + "))";
    }
    if (method == "_content_type_id") return "o.id IN (SELECT tag_id FROM extras_taggeditem WHERE content_type_id IN (" + list(values, true) + "))";
    if (method == "_for_object_type") return "(o.id IN (SELECT tag_id FROM extras_tag_object_types WHERE contenttype_id IN (" + list(values, true) + ")) OR o.id NOT IN (SELECT tag_id FROM extras_tag_object_types))";
    return {};
}

// cf_<name>, optionally with a lookup; which ones exist depends on the type of the custom field.
std::string Query::custom_field(const std::string& filter, const Values& given) {
    const auto cut = filter.find("__");
    const std::string name = filter.substr(3, cut == std::string::npos ? cut : cut - 3), suffix = cut == std::string::npos ? "" : filter.substr(cut + 2);
    if (!db_ || !find_field(*entry_.model, "custom_field_data")) throw BadRequest("unknown filter: " + filter);
    const auto rows = db_->query("SELECT f.type, f.filter_logic FROM extras_customfield f JOIN extras_customfield_object_types t ON t.customfield_id = f.id WHERE f.name = ?1 AND t.contenttype_id = ?2", {name, entry_.content_type});
    if (rows.empty()) throw BadRequest("unknown filter: " + filter);
    const std::string kind = rows[0]["type"], logic = rows[0]["filter_logic"];
    if (logic == "disabled" || kind == "json") throw BadRequest("objects cannot be filtered by the custom field " + name);

    const std::string value = "json_extract(o.custom_field_data, " + param("$.\"" + name + "\"") + ")", text = "CAST(" + value + " AS TEXT)";
    if (suffix == "empty") return (yes(given.back()) ? "" : "NOT ") + ("(" + value + " IS NULL OR " + text + " = '')");

    const bool numeric = kind == "integer" || kind == "decimal" || kind == "object", dated = kind == "date" || kind == "datetime", many = kind == "multiselect" || kind == "multiobject";
    const bool loose = logic == "loose" && (kind == "text" || kind == "longtext" || kind == "url");
    static const std::map<std::string, const char*> compare{{"lt", "<"}, {"lte", "<="}, {"gt", ">"}, {"gte", ">="}};
    static const std::map<std::string, std::pair<const char*, const char*>> like{{"ic", {"%", "%"}}, {"isw", {"", "%"}}, {"iew", {"%", ""}}, {"ie", {"", ""}}};
    if (kind == "boolean") {
        if (suffix.empty()) return "coalesce(" + value + " = " + (yes(given.back()) ? "1" : "0") + ", 0)";
        throw BadRequest("unknown filter: " + filter);
    }
    std::string op = suffix;
    const bool negated = op.starts_with("n");
    if (negated) op.erase(0, 1);
    const bool known = op.empty() || (negated && op.empty()) || (compare.contains(op) && !negated && (numeric || dated)) || (like.contains(op) && !numeric && !dated && kind != "multiobject") ||
                       ((op == "regex" || op == "iregex") && !negated && !numeric && !dated && kind != "multiobject");
    if (!known || (loose && !suffix.empty())) throw BadRequest("unknown filter: " + filter);
    if (loose) op = "ic";
    const auto typed = [&](const std::string& v) -> Json {
        if (kind == "decimal") {
            size_t used = 0;
            try { if (const double d = std::stod(v, &used); used == v.size()) return d; } catch (const std::exception&) {}
            throw BadRequest("Enter a number: " + v);
        }
        return numeric || kind == "multiobject" ? Json(number(v)) : dated ? Json(time_value(v, kind == "date")) : Json(v);
    };
    std::vector<std::string> any;
    for (const auto& v : given) {
        if (v == "null") any.push_back(value + " IS NULL");
        else if (const auto c = compare.find(op); c != compare.end() || (dated && op.empty())) {
            const std::string is = c == compare.end() ? "=" : c->second;
            any.push_back(kind == "datetime" ? std::format("julianday({}) {} julianday({})", value, is, param(typed(v))) : std::format("{} {} {}", value, is, param(typed(v))));
        } else if (const auto l = like.find(op); l != like.end()) any.push_back(text + " LIKE " + param(pattern(v, l->second.first, l->second.second)) + " ESCAPE '\\'");
        else if (op == "regex" || op == "iregex") any.push_back(op + "(" + param(regex_value(v)) + ", " + text + ")");
        else if (many) any.push_back("EXISTS (SELECT 1 FROM json_each(o.custom_field_data, " + param("$.\"" + name + "\"") + ") WHERE atom = " + param(typed(v)) + ")");
        else any.push_back(numeric ? value + " = " + param(typed(v)) : text + " = " + param(v));
    }
    return (negated ? "NOT " : "") + ("coalesce(" + either(any) + ", 0)");
}

// attr_<name>: a module type's attribute, whose value is read as JSON when it is that.
std::string Query::attribute(const std::string& filter, const std::string& value) {
    std::string name = filter.substr(5), op;
    static const std::map<std::string, std::string> compare{{"lt", "<"}, {"lte", "<="}, {"gt", ">"}, {"gte", ">="}};
    static const std::map<std::string, std::pair<const char*, const char*>> like{{"icontains", {"%", "%"}}, {"istartswith", {"", "%"}}, {"iendswith", {"%", ""}}, {"iexact", {"", ""}}};
    if (const auto cut = name.rfind("__"); cut != std::string::npos)
        if (const std::string last = name.substr(cut + 2); last == "exact" || last == "isnull" || compare.contains(last) || like.contains(last)) op = last, name.resize(cut);
    if (name.empty() || name.contains('"')) throw BadRequest("unknown filter: " + filter);
    std::string path = "$";
    for (size_t at = 0; at <= name.size();) {
        const size_t end = std::min(name.find("__", at), name.size());
        path += ".\"" + name.substr(at, end - at) + "\"";
        at = end + 2;
    }
    const std::string p = param(path), at = "json_extract(o.attribute_data, " + p + ")", kind = "json_type(o.attribute_data, " + p + ")";
    if (op == "isnull") return kind + (yes(value) ? " IS NULL" : " IS NOT NULL");
    if (const auto l = like.find(op); l != like.end()) return "coalesce(CAST(" + at + " AS TEXT) LIKE " + param(pattern(value, l->second.first, l->second.second)) + " ESCAPE '\\', 0)";
    Json v = parse_json(value);
    if (v.is_discarded()) v = value;
    const std::string is = op.empty() || op == "exact" ? "=" : compare.at(op);
    if (v.is_null()) return "coalesce(" + kind + " = 'null', 0)";
    if (v.is_boolean()) return "coalesce(" + kind + " = " + (v.get<bool>() ? "'true'" : "'false'") + ", 0)";
    if (v.is_number()) return "coalesce(" + kind + " IN ('integer', 'real') AND " + at + " " + is + " " + param(v) + ", 0)";
    if (v.is_string()) return "coalesce(" + kind + " = 'text' AND " + at + " " + is + " " + param(v) + ", 0)";
    return "coalesce(" + kind + " = " + (v.is_array() ? "'array'" : "'object'") + " AND json(" + at + ") = json(" + param(v.dump()) + "), 0)";
}

// The parameters of the saved filters asked for, as far as the viewer may use them.
Query::Args Query::with_saved(const Args& args) {
    Args out;
    std::vector<std::string> any;
    Params params{viewer_, everything_};
    for (const auto& [k, v] : args) {
        if (k != "filter" && k != "filter_id") {
            out.emplace_back(k, v);
            continue;
        }
        if (v.empty()) continue;
        if (k == "filter_id" && !whole(v)) continue;
        params.push_back(k == "filter" ? Json(v) : Json(*whole(v)));
        any.push_back((k == "filter" ? "slug = ?" : "id = ?") + std::to_string(params.size()));
    }
    if (any.empty() || !db_) return out;
    for (const Json& row : db_->query("SELECT parameters FROM extras_savedfilter WHERE (shared = 1 OR user_id = ?1 OR ?2) AND " + either(any) + " ORDER BY weight, name", params))
        for (const auto& [k, v] : Json::parse(row["parameters"].get<std::string>()).items())
            for (const Json& one : v.is_array() ? v : Json::array({v}))
                if (!one.is_null()) out.emplace_back(k, one.is_string() ? one.get<std::string>() : one.dump());
    return out;
}

// Where a filter's path ends: the model and, unless it ends in a relation, the field.
std::pair<const Entry*, const Field*> Query::end_of(const std::string& path) const {
    const Entry* at = &entry_;
    for (size_t from = 0; from < path.size();) {
        const size_t end = std::min(path.find("__", from), path.size());
        const std::string step = path.substr(from, end - from);
        from = end + 2;
        auto link = find_link(cat_, *at, step);
        if (!link) link = generic_link(cat_, *at, step);
        if (link) {
            at = cat_.find(link->target);
            if (!at) return {};
            continue;
        }
        for (const Field& f : at->model->fields)
            if (from >= path.size() && (f.name == step || f.column == step)) return f.target.empty() ? std::pair(at, &f) : std::pair(cat_.find(f.target), static_cast<const Field*>(nullptr));
        if (step == "id" || step == "pk") return {at, at->pk};
        return {};
    }
    return {at, nullptr};
}

void Query::filter(const Args& given) {
    static const std::set<std::string> reserved{"limit", "offset", "ordering", "sort", "page", "per_page", "format", "brief", "fields", "omit", "embed", "exclude", "start", "tableconfig_id"};
    static const std::set<std::string> texts{"CharFilter", "MultiValueCharFilter", "MultiValueContentTypeFilter", "MultiValueMACAddressFilter", "MultiValueWWNFilter", "UUIDFilter"};
    std::map<std::string, Values> grouped;
    for (const auto& [k, v] : with_saved(given))
        if ((!reserved.contains(k) || (k == "start" && find_field(*entry_.model, "start"))) && !v.empty()) grouped[k].push_back(v);  // ASN ranges filter by start
    std::map<std::string, const Json*> known;
    if (entry_.spec->contains("filters"))
        for (const Json& f : (*entry_.spec)["filters"])
            if (const std::string name = f[0]; grouped.contains(name) || f[1] == "DateTimeFromToRangeFilter") known[name] = &f;

    // Asking for "no value" is refused by some choice filters and allowed by others, just as in NetBox.
    const auto never_null = [&](const std::string& name) {
        static const std::set<string_view> refuse{"status", "type", "feed_leg", "diameter_unit", "max_flow_unit", "fluid_type", "notifications", "start_on_boot"},
            allow{"wireless.wirelesslan", "wireless.wirelesslink", "vpn.tunnel", "dcim.virtualdevicecontext", "dcim.cable", "extras.customfield"};
        const std::string base = name.substr(0, name.find("__"));
        return (refuse.contains(base) && !allow.contains(entry_.key) && !(entry_.key == "vpn.l2vpn" && base == "status")) || (entry_.key == "circuits.virtualcircuittermination" && base == "role");
    };

    for (auto& [name, values] : grouped) {
        if (name == "q") {
            where_.push_back(search(values.back()));
            continue;
        }
        if (name.starts_with("cf_")) {
            where_.push_back(custom_field(name, values));
            continue;
        }
        if (name.starts_with("attr_") && entry_.key == "dcim.moduletype") {
            where_.push_back(attribute(name, values.back()));
            continue;
        }
        const auto def = known.find(name);
        if (def == known.end()) {
            // A range of time is asked as <name>_after and <name>_before.
            const bool after = name.ends_with("_after"), before = name.ends_with("_before");
            const auto range = after || before ? known.find(name.substr(0, name.rfind('_'))) : known.end();
            if (range == known.end() || (*range->second)[1] != "DateTimeFromToRangeFilter") throw BadRequest("unknown filter: " + name);
            where_.push_back("(" + condition(entry_, "o", (*range->second)[2].get<std::string>(), {.path = {}, .lookup = after ? "gte" : "lte"}, {values.back()}) + ")");
            continue;
        }
        const auto text = [&](size_t i) { const Json& x = (*def->second)[i]; return x.is_string() ? x.get<std::string>() : std::string(); };
        const std::string cls = text(1), method = text(5), to = text(6);
        const bool exclude = (*def->second)[4].get<bool>(), choices = cls == "MultipleChoiceFilter" || cls == "ChoiceFilter", objects = cls.contains("Model") || cls.starts_with("Tree") || cls.starts_with("Tag");
        // django-filter has no field of that name for a range of time: it ignores the value, as the original does.
        if (cls == "DateTimeFromToRangeFilter") continue;
        if (texts.contains(cls)) {
            for (auto& v : values) v = strip(v);
            std::erase(values, "");
            if (values.empty()) continue;
        }
        if (!method.empty()) {
            const std::string sql = special(name, method, values, grouped);
            if (sql.empty()) throw BadRequest("filter '" + name + "' is not supported");
            where_.push_back(sql);
            continue;
        }
        if (!cls.starts_with("Multi") && !objects) values = {values.back()};  // takes one value: the last given counts
        if (cls == "ModelChoiceFilter") {
            values = {values.back()};
            if (values[0] == "null") throw BadRequest("Select a valid choice: null");
        }
        if (text(2) == "unit_count") {
            where_.push_back("json_array_length(o.units) " + std::string(text(3) == "gte" ? ">= " : "<= ") + param(number(values.back())));
            continue;
        }
        Rule rule{.path = text(2), .lookup = text(3), .tree = cls == "TreeNodeMultipleChoiceFilter"};
        const auto [target, field] = end_of(rule.path.ends_with("__" + to) && !to.empty() ? rule.path.substr(0, rule.path.size() - to.size() - 2) : rule.path);
        if (cls == "MultiValueContentTypeFilter" || cls == "ContentTypeFilter") {
            Values ids;
            for (const auto& v : values)
                if (const Entry* e = v.contains('.') ? cat_.find(lower(v)) : nullptr) ids.push_back(std::to_string(e->content_type));
            values = ids;  // unknown types match nothing
        } else if (objects && target) {
            for (const auto& v : values)
                if (v != "null") must_exist(*target, to.empty() ? "id" : to, v);
        } else if ((cls.contains("NumberFilter") || cls == "NumericArrayFilter") && rule.lookup != "isnull" && rule.lookup != "empty") {
            for (const auto& v : values)
                if (v != "null" || !cls.starts_with("Multi")) number(v);
        } else if (cls == "MultiValueTimeZoneFilter" && (rule.lookup == "exact")) {
            for (const auto& v : values)
                if (v != "null" && !known_time_zone(v)) throw BadRequest("Invalid time zone: " + v);
        } else if (choices && field && !field->choices.empty()) {
            for (const auto& v : values)
                if ((v != "null" || never_null(name)) && std::ranges::none_of(field->choices, [&](const Choice& c) { return c.value == v; })) throw BadRequest("Select a valid choice: " + v);
        }
        if (choices && entry_.key == "core.datasource" && name.starts_with("type"))
            for (const auto& v : values)
                if (v != "local" && v != "git" && v != "amazon-s3") throw BadRequest("Select a valid choice: " + v);
        if (choices && name.starts_with("color"))
            for (const auto& v : values) must_be_color(v);
        if (!to.empty() && !rule.path.ends_with("__" + to)) rule.path += "__" + to;
        if (rule.tree) rule.lookup = "exact";
        std::string sql;
        if (values.empty()) sql = "0";
        else if (cls.starts_with("Tag") && !exclude && !name.ends_with("__any"))  // several tags must all be present
            for (const auto& v : values) sql += (sql.empty() ? "" : " AND ") + condition(entry_, "o", rule.path, rule, {v});
        else sql = condition(entry_, "o", rule.path, rule, values);
        where_.push_back(exclude ? "NOT coalesce(" + sql + ", 0)" : "(" + sql + ")");
    }
}

}  // namespace nbx
