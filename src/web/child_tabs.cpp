#include "web/child_tabs.hpp"

#include <algorithm>

#include "web/view.hpp"

namespace nbx {

Json row_actions(Visit& v, const Entry& child, const Json& id) {
    Json links = Json::array();
    const std::string here = href(child, id);
    if (v.store.viewer.can("change", child) && !v.store.allowed(child, id, "change").is_null()) links.push_back({{"kind", "link"}, {"text", "Edit"}, {"href", here + "edit/"}});
    if (v.store.viewer.can("change", child) && child.key == "dcim.devicebay") {  // as NetBox's device bay rows: install or remove
        const Json bay = v.store.allowed(child, id, "change");
        if (!bay.is_null() && bay.value("installed_device_id", Json()).is_null() && bay.value("enabled", Json(true)) != Json(false) && bay.value("enabled", Json(true)) != Json(0)) links.push_back({{"kind", "link"}, {"text", "Populate"}, {"href", here + "populate/"}});
        if (!bay.is_null() && !bay.value("installed_device_id", Json()).is_null()) links.push_back({{"kind", "link"}, {"text", "Depopulate"}, {"href", here + "depopulate/"}});
    }
    if (v.store.viewer.can("delete", child) && !v.store.allowed(child, id, "delete").is_null()) links.push_back({{"kind", "link"}, {"text", "Delete"}, {"href", here + "delete/"}});
    return {{"kind", "actions"}, {"items", links}, {"text", ""}};
}

void stay_on(Json& table, const std::string& from, const std::string& to) {
    if (from.empty()) return;
    const auto move = [&](Json& link) {
        if (link.is_string() && link.get<std::string>().starts_with(from)) link = to + link.get<std::string>().substr(from.size());
    };
    for (Json& column : table["head"]) move(column["href"]);
    for (const char* name : {"previous", "next", "all"}) move(table[name]);
}

}  // namespace nbx
