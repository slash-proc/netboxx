// What the files that run plugin code share. Nothing else includes this.
//
// Luau is compiled with C++ errors: lua_error and every lua_ call that runs out of memory throw, and Luau catches
// std::exception itself. So a function that Luau calls keeps its C++ work apart from its lua_ calls (see `work`).
#pragma once
#include <lua.h>
#include <lualib.h>

#include <cstdint>
#include <exception>
#include <functional>
#include <set>

#include "plugins/luau.hpp"

namespace nbx::luau {

struct Call {  // one run of a plugin's code, in a lua_State of its own
    const Plugin& plugin;
    const PluginCall* request = nullptr;  // null while the file is loaded
    bool inside = false;                  // a function of the plugin runs, not the top of the file
    std::exception_ptr failed{};          // set: the call fails with this, also when the plugin caught the error
    bool late = false, full = false;      // out of time, out of memory
    std::size_t used = 0;                 // bytes of Luau memory
    std::int64_t deadline = 0;
    double seconds = 0;
    const PluginCode* code = nullptr;
    std::vector<Handler> handlers{};      // registered by this run
    std::vector<int> functions{};         // their references
    std::set<std::string> loading{};      // modules that are being required
};

inline Call& of(lua_State* L) { return *static_cast<Call*>(lua_callbacks(L)->userdata); }

[[noreturn]] void raise_kept(lua_State* L);  // the Lua error for what Call::failed holds
void keep(lua_State* L, std::exception_ptr error);

// C++ work for a function that Luau calls: no lua_ call inside. What it throws is kept for run_handler, the call is
// lost from here on, and Luau gets an ordinary error.
template <class F> void work(lua_State* L, F&& f) {
    if (of(L).failed) raise_kept(L);
    try {
        f();
        return;
    } catch (...) { keep(L, std::current_exception()); }
    raise_kept(L);
}

// Values. Luau -> JSON throws PluginError (no error of Luau); JSON -> Luau raises errors of Luau.
struct Reading {
    bool binary_file = false;  // the key "file" of the outermost table may hold any bytes
    std::size_t bytes = 0;
};
Json to_json(lua_State* L, int index, Reading& reading, int depth = 0);
// skip_nulls: the empty members of the outermost object are left out, so that they are nil; else null is json.null.
void push(lua_State* L, const Json& value, bool skip_nulls = false, int depth = 0);
void push_text(lua_State* L, string_view text);
void mark_list(lua_State* L);  // the table at the top is a list, also when it is empty

std::string where(lua_State* L);      // "main.luau:12: " of the running code, or ""
void open_objects(lua_State* L);      // adds get, list, create ... to the table nbx at the top of the stack

}  // namespace nbx::luau
