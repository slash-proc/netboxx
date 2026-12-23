// Tabs of components and children on the pages of devices, device types, module types, virtual machines, clusters
// and contacts. One table says what each tab shows; the same code counts, lists and answers all of them.
#include <algorithm>

#include "dcim/trace.hpp"
#include "web/child_tabs.hpp"
#include "web/forms.hpp"
#include "web/parts.hpp"
#include "web/view.hpp"

namespace nbx {
namespace {

// owner (what page has the tab; "*" = every type with contacts), path, label, child list, filter that picks one owner's
// rows, parameter of the child's Add link, hidden when empty (NetBox's hide_if_empty), generic (the child points at its
// owner by object_type_id and object_id), weight (NetBox's order), where (a condition on the child's rows, "o" is the child).
struct Tab {
    std::string_view owner, path, label, child, filter, add;
    bool hide, generic;
    int weight;
    std::string_view where = {};
};
// Devices that are not in a rack position nor in a device bay (NetBox's position and parent_bay both empty).
constexpr std::string_view unracked = "o.position IS NULL AND o.id NOT IN (SELECT installed_device_id FROM dcim_devicebay WHERE installed_device_id IS NOT NULL)";
constexpr Tab tabs_table[] = {
    {"dcim.virtualchassis", "members/", "Members", "dcim.device", "virtual_chassis_id", "", false, false, 100},
    {"dcim.device", "device-bays/", "Device Bays", "dcim.devicebay", "device_id", "device", true, false, 500},
    {"dcim.device", "module-bays/", "Module Bays", "dcim.modulebay", "device_id", "device", true, false, 510},
    {"dcim.device", "interfaces/", "Interfaces", "dcim.interface", "device_id", "device", true, false, 520},
    {"dcim.device", "front-ports/", "Front Ports", "dcim.frontport", "device_id", "device", true, false, 530},
    {"dcim.device", "rear-ports/", "Rear Ports", "dcim.rearport", "device_id", "device", true, false, 540},
    {"dcim.device", "console-ports/", "Console Ports", "dcim.consoleport", "device_id", "device", true, false, 550},
    {"dcim.device", "console-server-ports/", "Console Server Ports", "dcim.consoleserverport", "device_id", "device", true, false, 560},
    {"dcim.device", "power-ports/", "Power Ports", "dcim.powerport", "device_id", "device", true, false, 570},
    {"dcim.device", "power-outlets/", "Power Outlets", "dcim.poweroutlet", "device_id", "device", true, false, 580},
    {"dcim.device", "cooling-intakes/", "Cooling Intakes", "dcim.coolingintake", "device_id", "device", true, false, 590},
    {"dcim.device", "cooling-outflows/", "Cooling Outflows", "dcim.coolingoutflow", "device_id", "device", true, false, 600},
    {"dcim.device", "inventory/", "Inventory Items", "dcim.inventoryitem", "device_id", "device", true, false, 610},

    {"dcim.devicetype", "device-bays/", "Device Bays", "dcim.devicebaytemplate", "device_type_id", "device_type", true, false, 500},
    {"dcim.devicetype", "module-bays/", "Module Bays", "dcim.modulebaytemplate", "device_type_id", "device_type", true, false, 510},
    {"dcim.devicetype", "interfaces/", "Interfaces", "dcim.interfacetemplate", "device_type_id", "device_type", true, false, 520},
    {"dcim.devicetype", "front-ports/", "Front Ports", "dcim.frontporttemplate", "device_type_id", "device_type", true, false, 530},
    {"dcim.devicetype", "rear-ports/", "Rear Ports", "dcim.rearporttemplate", "device_type_id", "device_type", true, false, 540},
    {"dcim.devicetype", "console-ports/", "Console Ports", "dcim.consoleporttemplate", "device_type_id", "device_type", true, false, 550},
    {"dcim.devicetype", "console-server-ports/", "Console Server Ports", "dcim.consoleserverporttemplate", "device_type_id", "device_type", true, false, 560},
    {"dcim.devicetype", "power-ports/", "Power Ports", "dcim.powerporttemplate", "device_type_id", "device_type", true, false, 570},
    {"dcim.devicetype", "power-outlets/", "Power Outlets", "dcim.poweroutlettemplate", "device_type_id", "device_type", true, false, 580},
    {"dcim.devicetype", "cooling-intakes/", "Cooling Intakes", "dcim.coolingintaketemplate", "device_type_id", "device_type", true, false, 590},
    {"dcim.devicetype", "cooling-outflows/", "Cooling Outflows", "dcim.coolingoutflowtemplate", "device_type_id", "device_type", true, false, 600},
    {"dcim.devicetype", "inventory-items/", "Inventory Items", "dcim.inventoryitemtemplate", "device_type_id", "device_type", true, false, 610},

    {"dcim.moduletype", "interfaces/", "Interfaces", "dcim.interfacetemplate", "module_type_id", "module_type", true, false, 500},
    {"dcim.moduletype", "front-ports/", "Front Ports", "dcim.frontporttemplate", "module_type_id", "module_type", true, false, 510},
    {"dcim.moduletype", "rear-ports/", "Rear Ports", "dcim.rearporttemplate", "module_type_id", "module_type", true, false, 520},
    {"dcim.moduletype", "console-ports/", "Console Ports", "dcim.consoleporttemplate", "module_type_id", "module_type", true, false, 530},
    {"dcim.moduletype", "console-server-ports/", "Console Server Ports", "dcim.consoleserverporttemplate", "module_type_id", "module_type", true, false, 540},
    {"dcim.moduletype", "power-ports/", "Power Ports", "dcim.powerporttemplate", "module_type_id", "module_type", true, false, 550},
    {"dcim.moduletype", "power-outlets/", "Power Outlets", "dcim.poweroutlettemplate", "module_type_id", "module_type", true, false, 560},
    {"dcim.moduletype", "cooling-intakes/", "Cooling Intakes", "dcim.coolingintaketemplate", "module_type_id", "module_type", true, false, 570},
    {"dcim.moduletype", "cooling-outflows/", "Cooling Outflows", "dcim.coolingoutflowtemplate", "module_type_id", "module_type", true, false, 580},
    {"dcim.moduletype", "module-bays/", "Module Bays", "dcim.modulebaytemplate", "module_type_id", "module_type", true, false, 590},

    {"virtualization.virtualmachine", "interfaces/", "Interfaces", "virtualization.vminterface", "virtual_machine_id", "virtual_machine", false, false, 500},
    {"virtualization.virtualmachine", "disks/", "Virtual Disks", "virtualization.virtualdisk", "virtual_machine_id", "virtual_machine", false, false, 500},

    {"virtualization.cluster", "virtual-machines/", "Virtual Machines", "virtualization.virtualmachine", "cluster_id", "cluster", false, false, 500},
    {"virtualization.cluster", "devices/", "Devices", "dcim.device", "cluster_id", "cluster", false, false, 600},
    {"dcim.rack", "nonracked-devices/", "Non-Racked Devices", "dcim.device", "rack_id", "rack", false, false, 500, unracked},
    {"dcim.rack", "reservations/", "Reservations", "dcim.rackreservation", "rack_id", "rack", false, false, 510},

    {"*", "contacts/", "Contacts", "tenancy.contactassignment", "object_id", "", false, true, 5000},
};

bool applies(const Tab& t, const Entry& owner) {
    return t.owner == owner.key || (t.owner == "*" && std::ranges::contains(owner.spec->value("features", Json::array()), Json("contacts")));
}

// The tabs of one type, in NetBox's order.
std::vector<const Tab*> tabs_of(const Entry& owner) {
    std::vector<const Tab*> out;
    for (const Tab& t : tabs_table)
        if (applies(t, owner)) out.push_back(&t);
    std::ranges::stable_sort(out, {}, [](const Tab* t) { return t->weight; });
    return out;
}

// The filter that picks one owner's rows in the child list.
Query::Args picks(const Tab& t, const Entry& owner, const Json& id) {
    Query::Args args{{std::string(t.filter), id.dump()}};
    if (t.generic) args.emplace_back("object_type_id", std::to_string(owner.content_type));
    return args;
}

std::int64_t count_of(Store& store, const Tab& t, const Entry& owner, const Json& id) {
    Query q = store.visible(store.cat.at(std::string(t.child)));  // only what the viewer may see
    q.filter(picks(t, owner, id));
    if (!t.where.empty()) q.where(std::string(t.where));
    return q.count(store.db);
}

// What a port leads to, or a link to connect it.
Json connected(Visit& v, const Entry& child, const Json& row, const std::string& tab) {
    const Json none{{"kind", "none"}, {"text", ""}};
    if (row["cable_id"].is_null() && row.value("wireless_link_id", Json()).is_null()) {
        if (row.value("mark_connected", 0) == 1) return {{"kind", "text"}, {"text", "Marked connected"}};
        if (!v.store.viewer.can("add", v.store.cat.at("dcim.cable"))) return none;
        return {{"kind", "go"}, {"text", "Connect"}, {"href", connect_href(child, row["id"]) + "&return_url=" + url_encode(tab)}};
    }
    const Json path = v.view.connection(child, row);
    if (path.is_null()) return none;
    const Json& last = path["hops"].back();
    Json items = Json::array();
    for (const Json& node : last["nodes"]) {
        Json item = node;
        if (const std::string owner = node.contains("parent") ? node["parent"].value("text", "") : ""; !owner.empty()) item["text"] = owner + " " + node["text"].get<std::string>();
        items.push_back(item);
        if (items.size() == 3) break;
    }
    return {{"kind", "list"}, {"items", items}, {"text", ""}, {"more", last["nodes"].size() > 3}};
}

// The table of one child list. Component templates have no columns in the catalog: then their own columns are listed,
// all of them on one page.
Json listing(Visit& v, const Entry& child, const Query::Args& args, const std::string& owner, const std::string& tab, std::string_view where) {
    const Shape shape{child.list_path, std::string(where), {}, false, nullptr};  // no columns of its own: the type's
    Json table = v.view.table(child, args, false, where.empty() ? nullptr : &shape);
    for (size_t i = 0; i < table["head"].size(); ++i) {  // the owner is the page itself
        if (owner.empty() || table["head"][i]["name"] != owner) continue;
        table["head"].erase(i);
        for (Json& row : table["rows"]) row["cells"].erase(i);
        break;
    }
    if (is_cabled(child) && !table["head"].empty()) {
        Json head = Json::array();
        for (const Json& h : table["head"]) {
            head.push_back(h);
            if (head.size() == 1) head.push_back({{"label", "Connected to"}, {"sortable", false}, {"dir", ""}, {"href", ""}});
        }
        table["head"] = head;
        for (Json& row : table["rows"]) {
            Json cells = Json::array();
            for (const Json& c : row["cells"]) {
                cells.push_back(c);
                if (cells.size() == 1) cells.push_back(connected(v, child, v.store.get(child, row["id"]), tab));
            }
            row["cells"] = cells;
        }
    }
    const bool pages = editable(child);  // only types with pages have Edit and Delete
    if (table["head"].empty()) {
        Json head = Json::array();
        head.push_back({{"label", "Name"}, {"sortable", false}, {"dir", ""}, {"href", ""}});
        std::vector<std::string> columns;
        for (const char* name : {"label", "type", "mgmt_only", "enabled"})
            if (std::ranges::any_of(child.model->fields, [&](const Field& f) { return f.name == name; })) {
                columns.push_back(name);
                head.push_back({{"label", name == std::string("mgmt_only") ? "Management only" : capital(std::string(name))}, {"sortable", false}, {"dir", ""}, {"href", ""}});
            }
        if (pages) head.push_back({{"label", ""}, {"sortable", false}, {"dir", ""}, {"href", ""}});
        Query q = v.store.visible(child);
        q.filter(args);
        Json rows = Json::array();
        for (const Json& row : q.rows(v.store.db, 1000)) {
            Json cells = Json::array();
            cells.push_back({{"kind", "text"}, {"text", v.store.display(child, row)}});
            for (const std::string& name : columns) {
                const Json& raw = row[name];
                if (name == "mgmt_only" || name == "enabled") {
                    const bool on = raw.is_boolean() ? raw.get<bool>() : raw == 1;
                    cells.push_back({{"kind", "bool"}, {"on", on}, {"text", on ? "Yes" : "No"}});
                } else cells.push_back({{"kind", "text"}, {"text", Store::label(child, name, raw)}});
            }
            if (pages) cells.push_back(row_actions(v, child, Store::id(child, row)));
            rows.push_back({{"id", Store::id(child, row)}, {"cells", cells}, {"depth", 0}});
        }
        table["head"] = head, table["rows"] = rows, table["pages"] = 1, table["previous"] = "", table["next"] = "";
    } else if (pages) {
        Json head = table["head"];
        head.push_back({{"label", ""}, {"sortable", false}, {"dir", ""}, {"href", ""}});
        table["head"] = head;
        for (Json& row : table["rows"]) row["cells"].push_back(row_actions(v, child, row["id"]));
    }
    stay_on(table, child.list_path, tab);
    return table;
}

void on_object(Visit& v, const Entry& e, const Json& row, Extras& extra) {
    const Json id = Store::id(e, row);
    for (const Tab* t : tabs_of(e)) {
        if (!v.store.viewer.can("view", v.store.cat.at(std::string(t->child)))) continue;
        const std::int64_t n = count_of(v.store, *t, e, id);
        if (t->hide && n == 0) continue;
        extra.tabs.push_back({{"label", std::string(t->label)}, {"href", href(e, id) + std::string(t->path)}, {"count", n}});
    }
}

bool page(Visit& v) {
    const std::string& p = v.req.path;
    if (v.posted) return false;
    for (const Tab& t : tabs_table) {
        const std::string path(t.path);
        if (!p.ends_with("/" + path)) continue;
        const auto [list, text] = split_id(p.substr(0, p.size() - path.size()));
        const Entry* owner = v.store.cat.by_list_path(list);
        if (!owner || !all_digits(text) || !applies(t, *owner)) continue;
        const Entry& child = v.store.cat.at(std::string(t.child));
        if (!v.store.viewer.can("view", child)) return v.not_allowed(), true;
        const Json id = std::stoll(text);
        const Json row = v.store.allowed(*owner, id);
        if (row.is_null()) return v.not_found(), true;
        Query::Args args = picks(t, *owner, id);
        for (const char* key : {"sort", "page"})
            if (!v.arg(key).empty()) args.emplace_back(key, v.arg(key));
        v.data["error"] = "";
        v.data["table"] = listing(v, child, args, std::string(t.add), p, t.where);
        // no bulk actions where "select all" could not name the same rows by its filter
        v.data["bulk_actions"] = t.generic || !t.where.empty() || !editable(child) ? Json::array() : bulk_actions(v, child);
        v.data["bulk_filter"] = std::string(t.filter) + "=" + text;  // "select all" means all of this tab, not of the whole list
        v.data["table"]["selectable"] = !v.data["bulk_actions"].empty();
        if (v.partial) return v.render(200, "_table.html"), true;  // a sort or a page, from the tab's own links
        object_header(v, *owner, row, p);
        const bool cluster = owner->key == "virtualization.cluster";  // its devices are added on the cluster's own page
        const bool addable = cluster ? v.store.viewer.can("change", *owner) : (t.generic || !t.add.empty()) && editable(child) && v.store.viewer.can("add", child);  // no Add where a page of its own adds
        std::string param = t.generic ? "object_type=" + owner->key + "&object_id=" + text : std::string(t.add) + "=" + text;
        if (owner->key == "dcim.rack") param += "&site=" + std::to_string(row["site_id"].get<std::int64_t>());  // the form takes the rack's site
        if (cluster) v.data["add"] = addable ? p + "add/" : "";  // p is the tab, .../devices/
        else v.data["add"] = addable ? child.list_path + "add/?" + param + "&return_url=" + url_encode(p) : "";
        v.data["add_label"] = "Add " + std::string(child.model->label);
        v.show(200, "component_tab.html", std::string(t.label));
        return true;
    }
    return false;
}

}  // namespace

extern const Part device_part;
const Part device_part{.page = page, .object = on_object};

}  // namespace nbx
