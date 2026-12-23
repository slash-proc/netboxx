// Pages that set one or two fields of an object: a bay's installed device, and a device's virtual chassis.
// They write through the same Writer as the REST API, so the rules answer the same way.
#include <algorithm>
#include <optional>

#include "core/write.hpp"
#include "web/forms.hpp"
#include "web/parts.hpp"
#include "web/view.hpp"

namespace nbx {
namespace {

// The id in /<list>/<id>/<action>/ for this list and action; null when the path is another page.
std::optional<std::int64_t> id_of(const std::string& path, std::string_view list, std::string_view action) {
    const std::string tail = std::string(action) + "/";
    if (!path.ends_with("/" + tail)) return std::nullopt;
    const auto [base, text] = split_id(path.substr(0, path.size() - tail.size()));
    if (base != list || !all_digits(text)) return std::nullopt;
    return std::stoll(text);
}

// A form field: a select of options, or a number; its value is what the page shows first.
Json select(const std::string& name, const std::string& label, const Json& options) {
    return {{"kind", "select"}, {"name", name}, {"label", label}, {"options", options}, {"value", ""}};
}

Json number(const std::string& name, const std::string& label, const std::string& value) {
    return {{"kind", "number"}, {"name", name}, {"label", label}, {"options", Json::array()}, {"value", value}};
}

// Shows the form of an action, with the refusal of the last try on it.
void show_form(Visit& v, const std::string& title, const Json& fields, const std::string& back, const std::string& button, const std::string& error, bool danger) {
    v.data["title"] = title, v.data["fields"] = fields, v.data["back"] = back, v.data["button"] = button, v.data["error"] = error, v.data["danger"] = danger;
    v.data["action"] = v.req.path;
    v.show(error.empty() ? 200 : 409, "action_form.html", title);
}

// Writes one object's change as the REST API would; returns the refusal, or "" when it is saved.
std::string change(Visit& v, const Entry& e, const Json& id, const Json& input) {
    try {
        Transaction t(v.store.db);
        Writer w = v.writer();
        w.update(e, id, input, true);
        w.commit(t);
        return "";
    } catch (const Rejected& why) {
        v.store.forget();
        return why_text(why);
    }
}

// A number from a form: empty is no number; anything else must be digits.
std::optional<Json> number_of(const std::string& text, std::string& error, const char* what) {
    if (text.empty()) return nullptr;
    if (!all_digits(text)) return error = std::string(what) + " must be a whole number.", std::nullopt;
    return std::stoll(text);
}

// The choices of a select: each row of the query as a value and its display text.
Json options(Visit& v, const Entry& e, const Query& q) {
    Json out = Json::array();
    for (const Json& row : q.rows(v.store.db)) out.push_back({{"value", std::to_string(row["id"].get<std::int64_t>())}, {"label", v.store.display(e, row)}});
    return out;
}

// Devices that may join a virtual chassis: not in one yet, and changeable by the viewer.
Query loose_devices(Visit& v, const Entry& device) {
    Query q = v.store.visible(device, "change");
    q.where("o.virtual_chassis_id IS NULL");
    return q;
}

// The devices that may be installed in a bay: children with no height, in the bay's site and rack, in no bay yet,
// and changeable by the viewer. The conditions are in the query, so every device is looked at.
Json candidates(Visit& v, const Json& parent) {
    const Entry& device = v.store.cat.at("dcim.device");
    Query q = v.store.visible(device, "change");
    q.where("o.site_id = " + std::to_string(parent["site_id"].get<std::int64_t>()));
    q.where(parent["rack_id"].is_null() ? "o.rack_id IS NULL" : "o.rack_id = " + std::to_string(parent["rack_id"].get<std::int64_t>()));
    q.where("o.id <> " + std::to_string(parent["id"].get<std::int64_t>()));
    q.where("o.device_type_id IN (SELECT id FROM dcim_devicetype WHERE u_height = 0 AND subdevice_role = 'child')");
    q.where("o.id NOT IN (SELECT installed_device_id FROM dcim_devicebay WHERE installed_device_id IS NOT NULL)");
    return options(v, device, q);
}

// Installs a child device in a bay (GET: the choice; POST: the change). /dcim/device-bays/<id>/populate/
bool populate_page(Visit& v) {
    const Entry& bay = v.store.cat.at("dcim.devicebay");
    const auto id = id_of(v.req.path, "/dcim/device-bays/", "populate");
    if (!id) return false;
    if (!v.store.viewer.can("change", bay)) return v.not_allowed(), true;
    const Json row = v.store.allowed(bay, *id, "change");
    if (row.is_null()) return v.not_found(), true;
    const Entry& device = v.store.cat.at("dcim.device");
    const Json parent = v.store.get(device, row["device_id"]);
    const std::string back = href(device, row["device_id"]), title = "Populate " + v.store.display(bay, row);
    const auto form = [&](Visit& w, const Json& d) { return Json::array({select("installed_device", "Child device", candidates(w, d))}); };
    if (!v.posted) {
        show_form(v, title, form(v, parent), back, "Install", "", false);
        return true;
    }
    const std::string chosen = v.arg("installed_device");
    const Json options = candidates(v, parent);
    const bool offered = std::ranges::any_of(options, [&](const Json& o) { return o["value"] == chosen; });
    std::string error = offered ? change(v, bay, *id, {{"installed_device", std::stoll(chosen)}}) : "Choose a child device from the bay's site and rack.";
    if (!error.empty()) return show_form(v, title, form(v, parent), back, "Install", error, false), true;
    v.go(back);
    return true;
}

// Takes the child device out of a bay. /dcim/device-bays/<id>/depopulate/
bool depopulate_page(Visit& v) {
    const Entry& bay = v.store.cat.at("dcim.devicebay");
    const auto id = id_of(v.req.path, "/dcim/device-bays/", "depopulate");
    if (!id) return false;
    if (!v.store.viewer.can("change", bay)) return v.not_allowed(), true;
    const Json row = v.store.allowed(bay, *id, "change");
    if (row.is_null()) return v.not_found(), true;
    const Entry& device = v.store.cat.at("dcim.device");
    const std::string back = href(device, row["device_id"]);
    if (row["installed_device_id"].is_null()) return v.go(back), true;
    if (!v.posted) {
        const Json child = v.store.allowed(device, row["installed_device_id"]);
        const std::string who = child.is_null() ? "the installed device" : v.store.display(device, child);  // a child the viewer may not see is not named
        show_form(v, "Remove " + who + " from " + v.store.display(bay, row) + "?", Json::array(), back, "Remove", "", true);
        return true;
    }
    const std::string error = change(v, bay, *id, {{"installed_device", nullptr}});
    if (!error.empty()) return show_form(v, "Remove the device from this bay?", Json::array(), back, "Remove", error, true), true;
    v.go(back);
    return true;
}

// Puts a device into a virtual chassis with its position and priority. /dcim/virtual-chassis/<id>/add-member/
bool add_member_page(Visit& v) {
    const Entry& chassis = v.store.cat.at("dcim.virtualchassis");
    const auto id = id_of(v.req.path, "/dcim/virtual-chassis/", "add-member");
    if (!id) return false;
    if (!v.store.viewer.can("change", chassis)) return v.not_allowed(), true;
    const Json row = v.store.allowed(chassis, *id, "change");
    if (row.is_null()) return v.not_found(), true;
    const Entry& device = v.store.cat.at("dcim.device");
    const std::string back = href(chassis, *id);
    const std::string title = "Add a member to " + v.store.display(chassis, row);
    auto choices = [&] {
        return Json::array({select("device", "Device", options(v, device, loose_devices(v, device))), number("vc_position", "Position", v.arg("vc_position")), number("vc_priority", "Priority", v.arg("vc_priority"))});
    };
    if (!v.posted) return show_form(v, title, choices(), back, "Add member", "", false), true;
    std::string error;
    const std::string chosen = v.arg("device");
    const auto position = number_of(v.arg("vc_position"), error, "Position");
    const auto priority = number_of(v.arg("vc_priority"), error, "Priority");
    const Json offered = options(v, device, loose_devices(v, device));
    if (error.empty() && (!position || !priority || !std::ranges::any_of(offered, [&](const Json& o) { return o["value"] == chosen; }))) error = "Choose a device that is not in a virtual chassis.";
    if (!error.empty()) return show_form(v, title, choices(), back, "Add member", error, false), true;
    const Json input = {{"virtual_chassis", *id}, {"vc_position", *position}, {"vc_priority", *priority}};
    error = change(v, device, std::stoll(chosen), input);
    if (!error.empty()) return show_form(v, title, choices(), back, "Add member", error, false), true;
    v.go(back);
    return true;
}

// Takes a device out of its virtual chassis. /dcim/virtual-chassis-members/<device id>/delete/
bool remove_member_page(Visit& v) {
    const Entry& device = v.store.cat.at("dcim.device");
    const auto id = id_of(v.req.path, "/dcim/virtual-chassis-members/", "delete");
    if (!id) return false;
    if (!v.store.viewer.can("change", device)) return v.not_allowed(), true;
    const Json row = v.store.allowed(device, *id, "change");
    if (row.is_null()) return v.not_found(), true;
    const std::string back = href(device, *id);
    if (row["virtual_chassis_id"].is_null()) return v.go(back), true;
    const std::string title = "Remove " + v.store.display(device, row) + " from its virtual chassis?";
    if (!v.posted) return show_form(v, title, Json::array(), back, "Remove", "", true), true;
    const std::string error = change(v, device, *id, {{"virtual_chassis", nullptr}, {"vc_position", nullptr}, {"vc_priority", nullptr}});
    if (!error.empty()) return show_form(v, title, Json::array(), back, "Remove", error, true), true;
    v.go(back);
    return true;
}

bool page(Visit& v) {
    return populate_page(v) || depopulate_page(v) || add_member_page(v) || remove_member_page(v);
}

// The actions of an object that these pages serve, shown where the object is.
void on_object(Visit& v, const Entry& e, const Json& row, Extras& extra) {
    if (!v.store.viewer.can("change", e)) return;
    if (e.key == "dcim.device" && !row["virtual_chassis_id"].is_null()) {
        extra.actions.push_back({{"label", "Remove from virtual chassis"}, {"href", "/dcim/virtual-chassis-members/" + std::to_string(Store::id(e, row).get<std::int64_t>()) + "/delete/"}});
    }
}

}  // namespace

extern const Part chassis_part;
const Part chassis_part{.page = page, .object = on_object};

}  // namespace nbx
