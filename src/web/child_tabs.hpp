// What the tabs of object pages share: the Edit and Delete links of a row in a tab's table, and keeping a table's links
// on the tab they came from.
#pragma once
#include "web/visit.hpp"

namespace nbx {

Json row_actions(Visit& v, const Entry& child, const Json& id);                 // Edit and Delete, where allowed
void stay_on(Json& table, const std::string& from, const std::string& to);      // links that point at the list page

}  // namespace nbx
