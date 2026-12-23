#include "web/redirects.hpp"

#include <string_view>

#include "web/visit.hpp"

namespace nbx {
namespace {

constexpr std::string_view id = "{id}";  // a number, the same in both addresses

struct Move {
    std::string_view from, to;
};

const Move moves[] = {
    {"/dcim/devices/console-ports/add/", "/dcim/devices/add-components/?kind=dcim.consoleport"},
    {"/dcim/devices/console-server-ports/add/", "/dcim/devices/add-components/?kind=dcim.consoleserverport"},
    {"/dcim/devices/power-ports/add/", "/dcim/devices/add-components/?kind=dcim.powerport"},
    {"/dcim/devices/power-outlets/add/", "/dcim/devices/add-components/?kind=dcim.poweroutlet"},
    {"/dcim/devices/cooling-intakes/add/", "/dcim/devices/add-components/?kind=dcim.coolingintake"},
    {"/dcim/devices/cooling-outflows/add/", "/dcim/devices/add-components/?kind=dcim.coolingoutflow"},
    {"/dcim/devices/interfaces/add/", "/dcim/devices/add-components/?kind=dcim.interface"},
    {"/dcim/devices/rear-ports/add/", "/dcim/devices/add-components/?kind=dcim.rearport"},
    {"/dcim/devices/module-bays/add/", "/dcim/devices/add-components/?kind=dcim.modulebay"},
    {"/dcim/devices/device-bays/add/", "/dcim/devices/add-components/?kind=dcim.devicebay"},
    {"/dcim/devices/inventory-items/add/", "/dcim/devices/add-components/?kind=dcim.inventoryitem"},
    {"/virtualization/virtual-machines/interfaces/add/", "/virtualization/virtual-machines/add-components/?kind=virtualization.vminterface"},
    {"/virtualization/virtual-machines/disks/add/", "/virtualization/virtual-machines/add-components/?kind=virtualization.virtualdisk"},
    {"/dcim/inventory-items/{id}/children/", "/dcim/inventory-items/?parent_id={id}"},
    {"/dcim/devices/{id}/virtual-machines/", "/virtualization/virtual-machines/?device_id={id}"},
    {"/dcim/mac-addresses/{id}/set_primary/", "/dcim/mac-addresses/{id}/"},
    {"/ipam/asn-ranges/{id}/asns/", "/ipam/asns/?asn_range_id={id}"},
    {"/core/data-sources/{id}/jobs/", "/core/jobs/?object_type=core.datasource&object_id={id}"},
    {"/extras/bookmarks/add/", "/user/bookmarks/"},
    {"/extras/bookmarks/delete/", "/user/bookmarks/"},
    {"/extras/subscriptions/add/", "/user/subscriptions/"},
    {"/extras/subscriptions/delete/", "/user/subscriptions/"},
    {"/extras/notifications/delete/", "/user/notifications/"},
    {"/dcim/module-bay-types/bulk_import/", "/dcim/module-bay-types/import/"},
    {"/dcim/module-type-profiles/bulk_import/", "/dcim/module-type-profiles/import/"},
};

// The address here for one of the original's, with its number in place of {id}; empty when it is not that page.
std::string placed(std::string_view from, std::string_view to, const std::string& path) {
    const size_t at = from.find(id);
    if (at == std::string_view::npos) return path == from ? std::string(to) : "";
    const std::string_view head = from.substr(0, at), tail = from.substr(at + id.size());
    if (path.size() <= head.size() + tail.size() || !path.starts_with(head) || !path.ends_with(tail)) return "";
    const std::string number = path.substr(head.size(), path.size() - head.size() - tail.size());
    if (!all_digits(number)) return "";
    std::string out(to);
    for (size_t p; (p = out.find(id)) != std::string::npos;) out.replace(p, id.size(), number);
    return out;
}

// A bulk page that only posts (rename, bulk_rename) answers a GET with the list of its type.
std::string list_of_bulk(Visit& v, const std::string& path) {
    const auto [base, last] = split_id(path);
    if ((last != "rename" && last != "bulk_rename") || !v.store.cat.by_list_path(base)) return "";
    return base;
}

}  // namespace

bool moved(Visit& v) {
    if (v.posted) return false;  // a POST is for the page that does it, if there is one
    const std::string& path = v.req.path;
    std::string to = list_of_bulk(v, path);
    for (const Move& m : moves)
        if (to.empty()) to = placed(m.from, m.to, path);
    if (to.empty()) return false;
    std::string query;
    for (const auto& [k, x] : v.req.params) query += (query.empty() ? "" : "&") + url_encode(k) + "=" + url_encode(x);
    if (!query.empty()) to += (to.contains('?') ? "&" : "?") + query;
    v.go(to);
    return true;
}

}  // namespace nbx
