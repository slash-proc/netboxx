// Tabs and the space bar of the pages of IP ranges, prefixes, aggregates, IP addresses, VLANs and VLAN groups.
#pragma once
#include "web/parts.hpp"

namespace nbx {

bool ipam_page(Visit& v);                                                   // the pages of this part: assigning, and the lists of tabs
bool tabs_page(Visit& v);                                                    // the list of a tab, in pages
bool assign_page(Visit& v);                                                   // search for an address and assign it to an interface
void interface_extras(Visit& v, const Entry& e, const Json& row, Extras& extra);  // link to assign, and FHRP groups
void tabs_object(Visit& v, const Entry& e, const Json& row, Extras& extra);  // the tabs, counts and space bar of an object

}  // namespace nbx
