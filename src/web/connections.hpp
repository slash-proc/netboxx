// The lists of connections: the console, power and interface ports that have a complete cable path.
#pragma once
#include <string_view>

namespace nbx {

// The port type a connections list shows, by its address ("/dcim/console-connections/" -> "dcim.consoleport"); empty if none.
std::string_view connection_type(std::string_view path);

}  // namespace nbx
