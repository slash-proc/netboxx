// The routes below /api/extras/scripts/ and the methods each answers. The handler (scripts_api.cpp) and the API's description
// (openapi.cpp) both read this list, so that they cannot say different things. HEAD goes with GET; OPTIONS is always answered.
#pragma once
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace nbx {

struct ScriptRoute {
    std::string_view path;  // below /api/extras/scripts/
    std::vector<std::string_view> methods;
};
enum ScriptRouteKind { script_list, script_one, script_upload, script_replace };  // places in script_routes
inline const std::array<ScriptRoute, 4> script_routes{{{"", {"GET"}}, {"{id}/", {"GET", "POST"}}, {"upload/", {"POST"}}, {"upload/{id}/", {"PUT", "PATCH"}}}};

inline std::string allowed_methods(const ScriptRoute& route) {  // the Allow header
    std::string out;
    for (const std::string_view m : route.methods) out += std::string(m) + (m == "GET" ? ", HEAD, " : ", ");
    return out + "OPTIONS";
}

}  // namespace nbx
