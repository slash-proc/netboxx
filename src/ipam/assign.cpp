// Assigning an existing IP address to an interface: a search, then one button per address, as NetBox's assign page
// does. Also the link to that page from an interface, and the interface's FHRP groups.
#include "ipam/tabs.hpp"
#include "web/forms.hpp"
#include "web/parts.hpp"
#include "web/view.hpp"

namespace nbx {

// What an address is assigned to now: "sw-1 › eth0" when the viewer may see it, else "assigned", and "" when nothing.
std::string assigned_text(Store& s, const Json& row) {
    if (row["assigned_object_type_id"].is_null() || row["assigned_object_id"].is_null()) return "";
    const Entry* e = s.cat.by_content_type(row["assigned_object_type_id"].get<std::int64_t>());
    const Json obj = e ? s.allowed(*e, row["assigned_object_id"]) : Json();
    if (obj.is_null()) return "assigned";
    std::string text = s.display(*e, obj);
    const std::string parent_key = e->key == "dcim.interface" ? "device" : e->key == "virtualization.vminterface" ? "virtualmachine" : "";
    if (!parent_key.empty() && !obj["device_id"].is_null() && parent_key == "device") {
        const Json dev = s.allowed(s.cat.at("dcim.device"), obj["device_id"]);
        if (!dev.is_null()) text = s.display(s.cat.at("dcim.device"), dev) + " › " + text;
    } else if (parent_key == "virtualmachine" && !obj["virtual_machine_id"].is_null()) {
        const Json vm = s.allowed(s.cat.at("virtualization.virtualmachine"), obj["virtual_machine_id"]);
        if (!vm.is_null()) text = s.display(s.cat.at("virtualization.virtualmachine"), vm) + " › " + text;
    }
    return text;
}

bool assign_page(Visit& v) {
    if (v.req.path != "/ipam/ip-addresses/assign/") return false;
    Store& s = v.store;
    const Entry& ip = s.cat.at("ipam.ipaddress");
    if (v.arg("interface").empty() && v.arg("vminterface").empty()) return v.go("/ipam/ip-addresses/add/"), true;
    const bool vm = v.arg("interface").empty();
    const std::string param = vm ? "vminterface" : "interface", text = v.arg(param);
    const Entry& target = s.cat.at(vm ? "virtualization.vminterface" : "dcim.interface");
    if (!all_digits(text)) return v.not_found(), true;
    const Json tid = std::stoll(text);
    if (!s.viewer.can("change", target)) return v.not_allowed(), true;
    if (s.allowed(target, tid, "change").is_null()) return v.not_found(), true;
    if (!s.viewer.can("view", ip)) return v.not_allowed(), true;

    if (v.posted) {  // the button of one address
        if (!s.viewer.can("change", ip)) return v.not_allowed(), true;
        const std::string aid = v.arg("address");
        if (!all_digits(aid)) return v.not_found(), true;
        const Json id = std::stoll(aid);
        if (s.allowed(ip, id, "change").is_null()) return v.not_found(), true;
        Transaction t(s.db);
        try {
            Writer w = v.writer();
            w.update(ip, id, {{"assigned_object_type", target.key}, {"assigned_object_id", tid}}, true);
            w.commit(t);
            return v.go(href(target, tid)), true;
        } catch (const Rejected& why) {
            s.forget();
            return v.message(why.status, "Not assigned", why_text(why)), true;
        }
    }

    const std::string q = v.arg("q"), vrf = v.arg("vrf_id");
    if (!vrf.empty() && !all_digits(vrf)) return v.message(400, "Bad request", "The VRF must be given by its ID."), true;
    const bool searched = !q.empty() || !vrf.empty();
    Json results = Json::array();
    if (searched) {  // at most 100, as NetBox
        Query found = s.visible(ip);
        if (!q.empty()) found.filter({{"q", q}});
        if (!vrf.empty()) found.filter({{"vrf_id", vrf}});
        for (const Json& row : found.rows(s.db, 100)) {
            const std::string now = assigned_text(s, row);
            const bool here = !row["assigned_object_id"].is_null() && row["assigned_object_id"] == tid && s.cat.by_content_type(row["assigned_object_type_id"].get<std::int64_t>()) == &target;
            results.push_back({{"id", Store::id(ip, row)}, {"address", s.display(ip, row)}, {"status", Store::label(ip, "status", row["status"])},
                               {"now", now}, {"move", !now.empty() && !here}});
        }
    }
    const Json shown = s.get(target, tid);
    v.data["target"] = {{"name", s.display(target, shown)}, {"href", href(target, tid)}};
    v.data["param"] = param, v.data["target_id"] = text;
    v.data["q"] = q, v.data["vrf_id"] = vrf;
    v.data["searched"] = searched, v.data["results"] = results;
    v.show(200, "ipam_assign.html", "Assign an IP address");
    return true;
}

// The link to assign an address, and the FHRP groups of an interface with a card to add more.
void interface_extras(Visit& v, const Entry& e, const Json& row, Extras& extra) {
    Store& s = v.store;
    const Json id = Store::id(e, row);
    const Entry& ip = s.cat.at("ipam.ipaddress");
    const bool vm = e.key == "virtualization.vminterface";
    if (s.viewer.can("change", e) && !s.allowed(e, id, "change").is_null() && s.viewer.can("change", ip))
        extra.actions.push_back({{"label", "Assign address"}, {"href", std::string("/ipam/ip-addresses/assign/?") + (vm ? "vminterface=" : "interface=") + id.dump()}});

    const Entry& assignment = s.cat.at("ipam.fhrpgroupassignment");
    if (!s.viewer.can("view", assignment)) return;
    Query q = s.visible(assignment);
    q.where("o.interface_id = " + q.param(id) + " AND o.interface_type_id = " + q.param(Json(e.content_type)));
    const Entry& group = s.cat.at("ipam.fhrpgroup");
    Json groups = Json::array();
    for (const Json& a : q.rows(s.db, 100)) {  // a group the viewer may not see is not named
        const Json g = s.allowed(group, a["group_id"]);
        if (g.is_null()) continue;
        groups.push_back({{"name", s.display(group, g)}, {"href", href(group, a["group_id"])}, {"priority", a["priority"]}});
    }
    const std::string add = s.viewer.can("add", assignment) ? "/ipam/fhrp-group-assignments/add/?interface_type=" + e.key + "&interface_id=" + id.dump() : "";
    extra.bottom.push_back(v.text("_fhrp.html", {{"groups", groups}, {"add", add}}));
}

}  // namespace nbx
