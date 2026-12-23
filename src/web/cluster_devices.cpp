// Adding devices to a cluster from the cluster's page (NetBox's ClusterAddDevicesView): the devices the viewer may
// see, ticked and saved in one transaction. A cluster with a site or location takes only that scope's devices.
#include <set>

#include "web/forms.hpp"
#include "web/parts.hpp"
#include "web/view.hpp"

namespace nbx {
namespace {

// The cluster's scope as NetBox checks it: a device of another site or location is refused.
void check_scope(Visit& v, const Json& cluster, const Json& device, const std::string& name) {
    if (cluster["scope_type_id"].is_null() || cluster["scope_id"].is_null()) return;
    const Entry* scope = v.store.cat.by_content_type(cluster["scope_type_id"].get<std::int64_t>());
    if (!scope) return;
    for (const char* field : {"site", "location"}) {
        if (scope->key != std::string("dcim.") + field) continue;
        const Json& here = device[std::string(field) + "_id"];
        if (here == cluster["scope_id"]) continue;
        const Entry& kind = v.store.cat.at(std::string("dcim.") + field);
        const std::string device_scope = here.is_null() ? "" : v.store.display(kind, v.store.get(kind, here));
        const std::string cluster_scope = v.store.display(kind, v.store.get(kind, cluster["scope_id"]));
        throw Rejected(400, {{"devices", {name + " belongs to a different " + field + " (" + device_scope + ") than the cluster (" + cluster_scope + ")"}}});
    }
}

void add(Visit& v, const Entry& cluster_entry, const Json& cluster, const std::string& back) {
    const Entry& device = v.store.cat.at("dcim.device");
    const Entry& site = v.store.cat.at("dcim.site");
    std::set<std::string> chosen;  // the ids ticked
    for (const auto& [name, value] : v.args())
        if (name == "devices") chosen.insert(value);
    Json errors = Json::array();  // the messages on the page, above the form
    int status = 200;
    if (v.posted) {
        Transaction t(v.store.db);
        try {
            Writer w = v.writer();
            for (const std::string& text : chosen) {
                const Json row = all_digits(text) && text.size() < 19 ? v.store.allowed(device, std::stoll(text)) : Json();
                if (row.is_null()) throw Rejected(400, {{"devices", {"Select a valid choice. " + text + " is not one of the available choices."}}});
                check_scope(v, cluster, row, v.store.display(device, row));
                w.update(device, row["id"], {{"cluster", Store::id(cluster_entry, cluster)}}, true);
            }
            w.commit(t);
            return v.go(href(cluster_entry, Store::id(cluster_entry, cluster)));
        } catch (const Rejected& why) {
            v.store.forget();
            errors = Json::array();
            if (why.body.is_object())
                for (const auto& [name, messages] : why.body.items())
                    for (const Json& m : messages.is_array() ? messages : Json::array({messages})) errors.push_back(m);
            status = why.status;
        }
    }
    // the candidates: devices without a cluster, in the scope of this one
    Query q = v.store.visible(device);
    q.where("o.cluster_id IS NULL");
    Json options = Json::array();
    for (const Json& row : q.rows(v.store.db, 1000)) {
        const std::string id = std::to_string(row["id"].get<std::int64_t>());
        std::string label = v.store.display(device, row);
        if (!row["site_id"].is_null()) {  // a site the person may not see is only its number
            const Json where = v.store.allowed(site, row["site_id"], "view");
            label += " (" + (where.is_null() ? "#" + row["site_id"].dump() : v.store.display(site, where)) + ")";
        }
        options.push_back({{"value", id}, {"label", label}, {"on", chosen.contains(id)}});
    }
    const std::string name = v.store.display(cluster_entry, cluster);
    const Json field{{"name", "devices"}, {"id", "devices"}, {"label", "Devices"}, {"help", ""}, {"required", true}, {"error", ""},
                     {"kind", "checks"}, {"value", ""}, {"options", options}, {"describe", ""}, {"wide", true}};
    const Json section{{"title", ""}, {"items", Json::array({field})}};
    const std::string path = href(cluster_entry, Store::id(cluster_entry, cluster)) + "devices/add/";
    v.data["form"] = {{"title", "Add devices to " + name}, {"adding", false}, {"action", path}, {"cancel", back}, {"list", cluster_entry.list_path},
                      {"plural", "Clusters"}, {"sections", Json::array({section})}, {"errors", errors}, {"seen", ""},
                      {"message", ""}, {"logged", false}, {"zones", Json::array()}, {"files", false}, {"back", ""}};
    v.show(status, "form.html", "Add devices to " + name);
}

// The Assign Device button of a cluster, with its site (empty when there is none), as NetBox's cluster page.
void on_object(Visit& v, const Entry& e, const Json& row, Extras& extra) {
    if (e.key != "virtualization.cluster" || !v.store.viewer.can("change", e)) return;
    const std::string here = href(e, Store::id(e, row));
    const Json site_id = row.value("site_id", Json());
    const std::string site = site_id.is_null() ? "" : site_id.dump();
    extra.actions.push_back({{"label", "Assign Device"}, {"href", here + "devices/add/?site=" + site + "&return_url=" + here}});
}

bool page(Visit& v) {
    const std::string& p = v.req.path;
    static const std::string tail = "devices/add/";
    if (!p.ends_with("/" + tail)) return false;
    const auto [list, text] = split_id(p.substr(0, p.size() - tail.size()));
    const Entry* e = v.store.cat.by_list_path(list);
    if (!e || e->key != "virtualization.cluster" || !all_digits(text)) return false;
    if (!v.store.viewer.can("change", *e)) return v.not_allowed(), true;
    const Json row = v.store.allowed(*e, std::stoll(text));
    if (row.is_null()) return v.not_found(), true;
    add(v, *e, row, href(*e, row["id"]));
    return true;
}

}  // namespace

extern const Part cluster_devices_part;
const Part cluster_devices_part{.page = page, .object = on_object};

}  // namespace nbx
