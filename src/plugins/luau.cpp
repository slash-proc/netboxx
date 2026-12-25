// The code of plugins: compiled once, then run in a new lua_State for every call, with limits on time and memory.
#include <lua.h>
#include <lualib.h>
#include <luacode.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <print>

#include "plugins/luau_internal.hpp"

namespace nbx {

namespace fs = std::filesystem;

struct PluginCode {
    struct File {
        std::string name;
        std::uintmax_t size;
        fs::file_time_type time;
        bool operator==(const File&) const = default;
    };
    std::vector<File> files;                                    // as they were when read
    std::map<std::string, std::string, std::less<>> bytecode;  // "main.luau" -> what we compiled from it, never from outside
};

namespace luau {
namespace {

constexpr std::size_t most_memory = 128 << 20, most_source = 1 << 20;
constexpr int most_depth = 32;
char null_tag, array_tag;  // their addresses: json.null, and the key of the metatable of lists

std::int64_t now_ns() {
#ifdef CLOCK_MONOTONIC_COARSE
    timespec t;
    clock_gettime(CLOCK_MONOTONIC_COARSE, &t);
    return std::int64_t(t.tv_sec) * 1'000'000'000 + t.tv_nsec;
#else
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}

void* allocate(void* state, void* block, std::size_t old, std::size_t size) {
    Call& c = *static_cast<Call*>(state);
    if (!size) {
        std::free(block);
        c.used -= old;
        return nullptr;
    }
    if (size > old && size - old > most_memory - std::min(c.used, most_memory)) return c.full = true, nullptr;
    void* made = std::realloc(block, size);
    if (!made) {
        if (size > old) return c.full = true, nullptr;
        made = block;  // shrinking must not fail
    }
    c.used = c.used - old + size;
    return made;
}

std::string seconds_text(double s) { return s == std::floor(s) ? std::format("{:.0f}", s) : std::format("{}", s); }

// At loop ends, calls and inside pattern matching. Past the deadline it raises every time, so that no pcall goes on.
void interrupt(lua_State* L, int gc) {
    if (gc >= 0) return;  // inside the collector nothing may be thrown
    Call& c = of(L);
    if (!c.late) {
        if (now_ns() < c.deadline) return;
        c.late = true;
    }
    lua_rawcheckstack(L, 4);
    if (!c.failed) c.failed = std::make_exception_ptr(PluginError(where(L) + "took longer than " + seconds_text(c.seconds) + " s"));
    luaL_error(L, "took too long");
}

bool valid_utf8(string_view s) {
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = s[i];
        if (c < 0x80) { ++i; continue; }
        const int n = c >= 0xC2 && c <= 0xDF ? 1 : c >= 0xE0 && c <= 0xEF ? 2 : c >= 0xF0 && c <= 0xF4 ? 3 : 0;
        if (!n || i + n >= s.size()) return false;
        const unsigned char first = s[i + 1];
        if ((c == 0xE0 && first < 0xA0) || (c == 0xED && first > 0x9F) || (c == 0xF0 && first < 0x90) || (c == 0xF4 && first > 0x8F)) return false;
        for (int k = 1; k <= n; ++k)
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        i += n + 1;
    }
    return true;
}

bool is_array_table(lua_State* L, int index) {  // made by json.array, json.decode or given by the program
    if (!lua_getmetatable(L, index)) return false;
    lua_pushlightuserdata(L, &array_tag);
    lua_rawget(L, LUA_REGISTRYINDEX);
    const bool same = lua_rawequal(L, -1, -2);
    lua_pop(L, 2);
    return same;
}

}  // namespace

void mark_list(lua_State* L) {
    lua_pushlightuserdata(L, &array_tag);
    lua_rawget(L, LUA_REGISTRYINDEX);
    lua_setmetatable(L, -2);
}

std::string where(lua_State* L) {
    for (int level = 0; level < 16; ++level) {  // the nearest line of the plugin, past the functions written in C
        luaL_where(L, level);
        std::string at = lua_tostring(L, -1);
        lua_pop(L, 1);
        if (!at.empty()) return at;
    }
    return "";
}

void raise_kept(lua_State* L) {
    std::string text = "failed";
    try {
        std::rethrow_exception(of(L).failed);
    } catch (const std::exception& e) { text = e.what(); } catch (...) {}
    lua_rawcheckstack(L, 2);
    lua_pushlstring(L, text.data(), text.size());
    lua_error(L);
}

void keep(lua_State* L, std::exception_ptr error) {
    Call& c = of(L);
    if (c.failed) return;
    try {
        std::rethrow_exception(error);
    } catch (const PluginError& e) {  // ours get the line of the plugin in front
        c.failed = std::make_exception_ptr(PluginError(where(L) + e.what()));
    } catch (...) { c.failed = error; }
}

void push_text(lua_State* L, string_view text) { lua_pushlstring(L, text.data(), text.size()); }

void push(lua_State* L, const Json& value, bool skip_nulls, int depth) {
    if (depth > most_depth) luaL_error(L, "nested too deeply");
    luaL_checkstack(L, 4, "nested too deeply");
    switch (value.type()) {
        case Json::value_t::boolean: lua_pushboolean(L, value.get<bool>()); break;
        case Json::value_t::number_integer: lua_pushnumber(L, double(value.get<std::int64_t>())); break;
        case Json::value_t::number_unsigned: lua_pushnumber(L, double(value.get<std::uint64_t>())); break;
        case Json::value_t::number_float: lua_pushnumber(L, value.get<double>()); break;
        case Json::value_t::string: push_text(L, value.get_ref<const std::string&>()); break;
        case Json::value_t::array: {
            lua_createtable(L, int(value.size()), 0);
            int n = 0;
            for (const Json& item : value) push(L, item, false, depth + 1), lua_rawseti(L, -2, ++n);
            mark_list(L);
            break;
        }
        case Json::value_t::object:
            lua_createtable(L, 0, int(value.size()));
            for (const auto& [key, item] : value.get_ref<const Json::object_t&>()) {
                if (skip_nulls && item.is_null()) continue;
                push_text(L, key);
                push(L, item, false, depth + 1);
                lua_rawset(L, -3);
            }
            break;
        default: lua_pushlightuserdata(L, &null_tag);
    }
}

Json to_json(lua_State* L, int index, Reading& r, int depth) {
    index = lua_absindex(L, index);
    // No interrupt comes in here, and an empty table with many places is slow to go through and counts little.
    if (Call& c = of(L); c.late || now_ns() >= c.deadline) {
        c.late = true;
        if (!c.failed) c.failed = std::make_exception_ptr(PluginError(where(L) + "took longer than " + seconds_text(c.seconds) + " s"));
        throw PluginError("took too long");
    }
    const auto count = [&](std::size_t bytes) {
        if ((r.bytes += bytes) > most_memory) throw PluginError("more than 128 MB of values");
    };
    const auto text = [&](int at, bool any) {
        std::size_t n = 0;
        const char* s = lua_tolstring(L, at, &n);
        count(n);
        if (!any && !valid_utf8({s, n})) throw PluginError("a text is not valid UTF-8");
        return std::string(s, n);
    };
    count(24);
    switch (lua_type(L, index)) {
        case LUA_TNIL: return nullptr;
        case LUA_TBOOLEAN: return bool(lua_toboolean(L, index));
        case LUA_TNUMBER: {
            const double n = lua_tonumber(L, index);
            if (!std::isfinite(n)) throw PluginError("a number is infinite or not a number");
            if (n == std::floor(n) && std::abs(n) <= 9007199254740992.0) return std::int64_t(n);
            return n;
        }
        case LUA_TSTRING: return text(index, false);
        case LUA_TLIGHTUSERDATA:
            if (lua_touserdata(L, index) == &null_tag) return nullptr;
            break;
        case LUA_TTABLE: {
            if (depth >= most_depth) throw PluginError("a table is nested too deeply, or contains itself");
            if (!lua_checkstack(L, 8)) throw PluginError("a table is nested too deeply");
            std::size_t entries = 0, numbers = 0;
            double last = 0;
            for (int i = 0; (i = lua_rawiter(L, index, i)) >= 0; lua_pop(L, 2)) {
                ++entries;
                if (lua_type(L, -2) != LUA_TNUMBER) continue;
                const double k = lua_tonumber(L, -2);
                if (k >= 1 && k == std::floor(k)) ++numbers, last = std::max(last, k);
            }
            const bool list = numbers == entries && last == double(entries);
            if (is_array_table(L, index) && !list) throw PluginError("a list has holes or other keys");
            if (list && (entries || is_array_table(L, index))) {
                Json out = Json::array();
                for (std::size_t i = 1; i <= entries; ++i) {
                    lua_rawgeti(L, index, int(i));
                    out.push_back(to_json(L, -1, r, depth + 1));
                    lua_pop(L, 1);
                }
                return out;
            }
            std::vector<std::pair<std::string, Json>> members;
            members.reserve(entries);
            for (int i = 0; (i = lua_rawiter(L, index, i)) >= 0; lua_pop(L, 2)) {
                std::string key;
                if (lua_type(L, -2) == LUA_TSTRING) key = text(-2, false);
                else if (lua_type(L, -2) == LUA_TNUMBER) {
                    const double k = lua_tonumber(L, -2);
                    key = k == std::floor(k) && std::abs(k) <= 9007199254740992.0 ? std::to_string(std::int64_t(k)) : std::format("{}", k);
                    count(key.size());
                } else throw PluginError("a key of a table is neither text nor number");
                const bool any = r.binary_file && depth == 0 && key == "file" && lua_type(L, -1) == LUA_TSTRING;  // a download
                Json member = any ? Json(text(-1, true)) : to_json(L, -1, r, depth + 1);
                members.emplace_back(std::move(key), std::move(member));
            }
            std::ranges::sort(members, {}, &std::pair<std::string, Json>::first);
            Json out = Json::object();
            auto& pairs = out.get_ref<Json::object_t&>();  // appended directly: ordered_json searches on every insert
            for (auto& [key, value] : members) {
                if (!pairs.empty() && pairs.back().first == key) throw PluginError("the key " + key + " is there twice");
                pairs.emplace_back(std::move(key), std::move(value));
            }
            return out;
        }
        default: break;
    }
    throw PluginError(std::string("a ") + luaL_typename(L, index) + " cannot be a value here");
}

namespace {

// --- json ---

int json_encode(lua_State* L) {
    luaL_checkany(L, 1);
    std::string out, wrong;
    try {
        Reading r;
        out = to_json(L, 1, r).dump();
    } catch (const std::runtime_error& e) { wrong = e.what(); } catch (const nlohmann::json::exception& e) { wrong = e.what(); }
    if (!wrong.empty()) luaL_error(L, "%s", wrong.c_str());
    push_text(L, out);
    return 1;
}

// Sorted maps, not ordered_json: a text with many keys must not take ages to read.
void push_parsed(lua_State* L, const nlohmann::json& value, int depth) {
    if (depth > most_depth) luaL_error(L, "nested too deeply");
    luaL_checkstack(L, 4, "nested too deeply");
    if (value.is_object()) {
        lua_createtable(L, 0, int(value.size()));
        for (const auto& [key, item] : value.items()) push_text(L, key), push_parsed(L, item, depth + 1), lua_rawset(L, -3);
    } else if (value.is_array()) {
        lua_createtable(L, int(value.size()), 0);
        int n = 0;
        for (const auto& item : value) push_parsed(L, item, depth + 1), lua_rawseti(L, -2, ++n);
        mark_list(L);
    } else if (value.is_string()) push_text(L, value.get_ref<const std::string&>());
    else if (value.is_number()) lua_pushnumber(L, value.get<double>());
    else if (value.is_boolean()) lua_pushboolean(L, value.get<bool>());
    else lua_pushlightuserdata(L, &null_tag);
}

int json_decode(lua_State* L) {
    std::size_t n = 0;
    const char* s = luaL_checklstring(L, 1, &n);
    if (n > 8u << 20) luaL_error(L, "more than 8 MB of JSON");
    const nlohmann::json value = nlohmann::json::parse(s, s + n, nullptr, false);
    if (value.is_discarded()) luaL_error(L, "not valid JSON");
    push_parsed(L, value, 0);
    return 1;
}

int json_array(lua_State* L) {
    if (lua_isnoneornil(L, 1)) lua_settop(L, 0), lua_newtable(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    if (lua_getreadonly(L, 1)) luaL_error(L, "the table is read-only");
    lua_settop(L, 1);
    mark_list(L);
    return 1;
}

// --- nbx: what needs no database ---

void say(lua_State* L, std::string text) {
    if (text.size() > 2000) text.resize(2000);
    for (char& c : text)
        if (static_cast<unsigned char>(c) < 32 || c == 127) c = ' ';  // one line each: the text may come from anybody
    std::println(stderr, "plugin {}: {}", of(L).plugin.name, text);
}

int nbx_log(lua_State* L) {
    std::size_t n = 0;
    const char* s = luaL_tolstring(L, 1, &n);
    say(L, std::string(s, std::min<std::size_t>(n, 2000)));
    return 0;
}

int base_print(lua_State* L) {
    std::string line;
    for (int i = 1, top = lua_gettop(L); i <= top && line.size() < 2000; ++i) {
        std::size_t n = 0;
        const char* s = luaL_tolstring(L, i, &n);
        line.append(i > 1 ? "\t" : "").append(s, std::min<std::size_t>(n, 2000));
        lua_pop(L, 1);
    }
    say(L, std::move(line));
    return 0;
}

int nbx_setting(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    const Json& all = of(L).plugin.settings;
    const auto found = all.is_object() ? all.find(name) : all.end();
    if (!all.is_object() || found == all.end()) luaL_error(L, "there is no setting %s", name);
    push(L, *found);
    return 1;
}

int nbx_refuse(lua_State* L) {
    const std::string text = luaL_checkstring(L, 1), field = luaL_optstring(L, 2, "");
    work(L, [&] { throw PluginRefusal(400, text, field); });
    return 0;
}

int nbx_fail(lua_State* L) {
    const int status = luaL_checkinteger(L, 1);
    if (status < 400 || status > 599) luaL_error(L, "the status is from 400 to 599");
    const std::string text = luaL_optstring(L, 2, "");
    work(L, [&] { throw PluginRefusal(status, text); });
    return 0;
}

int nbx_now(lua_State* L) {
    std::string now;
    work(L, [&] {
        static constexpr Field moment{"now", "now", Type::DateTime, "DateTimeField", 0, 0, 0, "", OnDelete::None, "", {}};
        now = Store::value(moment, now_text()).get<std::string>();
    });
    push_text(L, now);
    return 1;
}

// A file of the plugin's own static/ folder, or nil. Nothing outside it: no "..", no absolute path, no link that leads away.
int nbx_static(lua_State* L) {
    std::size_t n = 0;
    const char* s = luaL_checklstring(L, 1, &n);
    const std::string name(s, n);
    std::string content;
    bool found = false;
    work(L, [&] {
        const fs::path asked(name);
        if (name.empty() || name.size() > 500 || name.contains('\0') || asked.is_absolute() || std::any_of(asked.begin(), asked.end(), [](const fs::path& part) { return part == ".."; }))
            throw PluginError("nbx.static takes a path inside static/");
        std::error_code error;
        const fs::path root = fs::canonical(fs::path(of(L).plugin.folder) / "static", error);
        if (error) return;
        const fs::path file = fs::weakly_canonical(root / asked, error);
        if (error || std::mismatch(root.begin(), root.end(), file.begin(), file.end()).first != root.end() || !fs::is_regular_file(file, error) || error) return;
        const auto size = fs::file_size(file, error);
        if (error) return;
        if (size > most_source) throw PluginError("static/" + name + " is larger than 1 MB");
        std::ifstream in(file, std::ios::binary);
        content.resize(size);
        found = in && (size == 0 || in.read(content.data(), std::streamsize(size)));
    });
    if (found) push_text(L, content);
    else lua_pushnil(L);
    return 1;
}

// --- library functions that never ask for the time limit ---
// Luau looks for a plain text, matches a [set] and sorts without ever looking at the clock, and the time of each grows
// with two sizes at once, so that a page could hold a thread for hours.

int others(lua_State* L) {  // the function of Luau, kept as the upvalue
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}

// Patterns stay with Luau, which asks between the steps, but not while one [set]* runs along the text.
void bounded_pattern(lua_State* L, std::size_t length, string_view pattern) {
    constexpr std::uint64_t most = 200'000'000;  // one such run stays under a second, and then the clock is looked at
    if (pattern.contains('[') && std::uint64_t(length) * pattern.size() > most) luaL_error(L, "the text and the pattern with a [set] are too long together");
}

int string_pattern(lua_State* L) {  // string.match, gmatch, gsub
    std::size_t length = 0, wanted = 0;
    luaL_checklstring(L, 1, &length);
    const char* what = luaL_checklstring(L, 2, &wanted);
    bounded_pattern(L, length, {what, wanted});
    return others(L);
}

// memmem takes one pass over a plain text.
int string_find(lua_State* L) {
    std::size_t length = 0, wanted = 0;
    const char* s = luaL_checklstring(L, 1, &length);
    const char* what = luaL_checklstring(L, 2, &wanted);
    if (!lua_toboolean(L, 4) && string_view(what, wanted).find_first_of("^$*+?.([%-") != string_view::npos) {
        bounded_pattern(L, length, {what, wanted});
        return others(L);
    }
    std::int64_t from = luaL_optinteger(L, 3, 1);
    if (from < 0) from += std::int64_t(length) + 1;
    from = std::max<std::int64_t>(from, 1);
    const char* found = from > std::int64_t(length) + 1 ? nullptr : wanted ? static_cast<const char*>(memmem(s + from - 1, length - std::size_t(from) + 1, what, wanted)) : s + from - 1;
    if (!found) return lua_pushnil(L), 1;
    lua_pushnumber(L, double(found - s + 1));
    lua_pushnumber(L, double(found - s) + double(wanted));
    return 2;
}

int string_split(lua_State* L) {
    std::size_t length = 0, wanted = 0;
    const char* s = luaL_checklstring(L, 1, &length);
    const char* what = luaL_optlstring(L, 2, ",", &wanted);
    if (wanted < 2) return others(L);
    lua_newtable(L);
    const char* const end = s + length;
    int n = 0;
    while (const char* found = static_cast<const char*>(memmem(s, std::size_t(end - s), what, wanted))) {
        lua_pushlstring(L, s, std::size_t(found - s)), lua_rawseti(L, -2, ++n);
        s = found + wanted;
    }
    lua_pushlstring(L, s, std::size_t(end - s)), lua_rawseti(L, -2, ++n);
    return 1;
}

int checked_less(lua_State* L) {  // upvalue: the comparison given to table.sort, or nil for <
    interrupt(L, -1);
    if (lua_isnil(L, lua_upvalueindex(1))) return lua_pushboolean(L, lua_lessthan(L, 1, 2)), 1;
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, 2, 1);
    return 1;
}

// A function of Luau asks for the time when it returns. Where each comparison can take long without one (long texts,
// metamethods, a comparison that is no Luau function), the clock is looked at before each.
int table_sort(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    bool check = lua_iscfunction(L, 2);
    if (lua_isnoneornil(L, 2)) {
        for (int i = 1, n = lua_objlen(L, 1); i <= n && !check; ++i) {
            const int type = lua_rawgeti(L, 1, i);
            check = type != LUA_TNUMBER && (type != LUA_TSTRING || lua_objlen(L, -1) > 1000);
            lua_pop(L, 1);
        }
    }
    if (check) {
        lua_settop(L, 2);
        lua_pushcclosure(L, checked_less, "less", 1);  // takes what is at the top, the comparison
    }
    return others(L);
}

// --- registration ---

bool type_name(string_view s) {
    return !s.empty() && s.size() <= 100 && std::ranges::count(s, '.') == 1 && s.front() != '.' && s.back() != '.' &&
           std::ranges::all_of(s, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.'; });
}
bool page_path(string_view s) { return s.size() <= 200 && !s.starts_with('/') && s.find_first_of("?#\\ \n\r\t") == s.npos && s.find("..") == s.npos; }

// nbx.page(path, options, f), nbx.api(method, path, f), nbx.before_save(type, f) ... : the kind is the upvalue.
int enrol(lua_State* L) {
    Call& c = of(L);
    if (c.inside) luaL_error(L, "pages, tabs and the like are registered at the top of main.luau, not inside a function");
    const auto kind = Handler::Kind(lua_tointeger(L, lua_upvalueindex(1)));
    Handler h{kind, "", "", Json::object(), int(c.handlers.size())};
    int at = 1;
    if (kind == Handler::Api) {
        h.method = luaL_checkstring(L, at++);
        if (h.method != "GET" && h.method != "POST" && h.method != "PUT" && h.method != "PATCH" && h.method != "DELETE") luaL_argerror(L, 1, "GET, POST, PUT, PATCH or DELETE");
    }
    h.target = luaL_checkstring(L, at);
    const bool address = kind == Handler::Page || kind == Handler::Api;
    if (address ? !page_path(h.target) : !type_name(h.target)) luaL_argerror(L, at, address ? "a path such as \"overview/\"" : "a type such as \"dcim.device\"");
    ++at;
    if (lua_istable(L, at)) {
        std::string wrong;
        try {
            Reading r;
            Json options = to_json(L, at, r);
            if (options.is_object()) h.options = std::move(options);
            else if (!options.empty()) wrong = "the options are names with values";
        } catch (const std::runtime_error& e) { wrong = e.what(); }
        if (!wrong.empty()) luaL_argerror(L, at, wrong.c_str());
        ++at;
    } else if (lua_isnil(L, at)) ++at;
    luaL_checktype(L, at, LUA_TFUNCTION);
    if (c.handlers.size() >= 1000) luaL_error(L, "too many functions are registered");
    for (const Handler& other : c.handlers) {
        if (other.kind != kind || other.target != h.target) continue;
        if ((kind == Handler::Page) || (kind == Handler::Api && other.method == h.method) ||
            (kind == Handler::Tab && other.options.value("path", Json()) == h.options.value("path", Json())))
            luaL_error(L, "%s is registered twice", h.target.c_str());
    }
    c.functions.push_back(lua_ref(L, at));
    c.handlers.push_back(std::move(h));
    return 0;
}

// --- require("./name") ---

int require_file(lua_State* L) {
    Call& c = of(L);
    const std::string asked = luaL_checkstring(L, 1);
    string_view name = asked;
    if (!name.starts_with("./")) luaL_error(L, "require takes \"./name\", a file of the plugin's folder");
    name.remove_prefix(2);
    if (name.ends_with(".luau")) name.remove_suffix(5);
    const std::string file = std::string(name) + ".luau";
    const auto found = c.code->bytecode.find(file);
    if (file == "main.luau" || found == c.code->bytecode.end()) luaL_error(L, "there is no file %s", asked.c_str());
    lua_getfield(L, LUA_REGISTRYINDEX, "modules");
    lua_getfield(L, -1, file.c_str());
    if (!lua_isnil(L, -1)) return 1;
    lua_pop(L, 1);
    if (c.loading.contains(file)) luaL_error(L, "%s requires itself", file.c_str());
    if (c.loading.size() >= 20) luaL_error(L, "too many files require each other");
    if (luau_load(L, ("=" + file).c_str(), found->second.data(), found->second.size(), 0) != 0) lua_error(L);
    c.loading.insert(file);
    const struct Done {
        Call& c;
        const std::string& file;
        ~Done() { c.loading.erase(file); }
    } done{c, file};
    lua_call(L, 0, 1);  // an error inside passes through, to the end of the call or to a pcall of the plugin
    if (lua_isnil(L, -1)) lua_pop(L, 1), lua_pushboolean(L, 1);
    lua_pushvalue(L, -1);
    lua_setfield(L, -3, file.c_str());
    return 1;
}

// --- a run ---

class State {
public:
    explicit State(Call& c) : call(c) {
        root = lua_newstate(allocate, &c);
        if (!root) throw PluginError("main.luau: not enough memory");
        lua_callbacks(root)->userdata = &c;
        lua_callbacks(root)->interrupt = interrupt;
    }
    ~State() { lua_close(root); }
    State(const State&) = delete;
    State& operator=(const State&) = delete;

    // The libraries and nbx, all read-only, then a thread with globals of its own on top of them.
    lua_State* open() {
        lua_State* L = root;
        for (lua_CFunction library : {luaopen_base, luaopen_coroutine, luaopen_table, luaopen_os, luaopen_string, luaopen_math, luaopen_utf8, luaopen_bit32, luaopen_buffer})
            lua_pushcfunction(L, library, nullptr), lua_call(L, 0, 0);
        for (const char* name : {"getfenv", "setfenv", "newproxy", "collectgarbage", "gcinfo", "loadstring"}) lua_pushnil(L), lua_setglobal(L, name);
        const auto wrap = [&](const char* library, const char* name, lua_CFunction ours) {
            lua_getglobal(L, library);
            lua_getfield(L, -1, name), lua_pushcclosure(L, ours, name, 1), lua_setfield(L, -2, name);
            lua_pop(L, 1);
        };
        wrap("string", "find", string_find), wrap("string", "split", string_split);
        for (const char* name : {"match", "gmatch", "gsub"}) wrap("string", name, string_pattern);
        wrap("table", "sort", table_sort);
        lua_getglobal(L, "table");  // they call a function written in C for every entry without a pause
        for (const char* name : {"foreach", "foreachi"}) lua_pushnil(L), lua_setfield(L, -2, name);
        lua_pop(L, 1);
        const auto function = [&](const char* name, lua_CFunction f) { lua_pushcfunction(L, f, name), lua_setfield(L, -2, name); };
        lua_pushcfunction(L, base_print, "print"), lua_setglobal(L, "print");
        lua_pushcfunction(L, require_file, "require"), lua_setglobal(L, "require");
        lua_newtable(L), lua_setfield(L, LUA_REGISTRYINDEX, "modules");

        lua_pushlightuserdata(L, &array_tag);
        lua_newtable(L);
        lua_pushliteral(L, "list"), lua_setfield(L, -2, "__metatable");
        lua_setreadonly(L, -1, 1);
        lua_rawset(L, LUA_REGISTRYINDEX);

        lua_newtable(L);
        function("encode", json_encode), function("decode", json_decode), function("array", json_array);
        lua_pushlightuserdata(L, &null_tag), lua_setfield(L, -2, "null");
        lua_setglobal(L, "json");

        lua_newtable(L);
        function("log", nbx_log), function("setting", nbx_setting), function("refuse", nbx_refuse), function("fail", nbx_fail), function("now", nbx_now), function("static", nbx_static);
        for (const auto& [name, kind] : {std::pair{"page", Handler::Page}, {"api", Handler::Api}, {"tab", Handler::Tab}, {"panel", Handler::Panel},
                                         {"before_save", Handler::BeforeSave}, {"after_save", Handler::AfterSave}, {"before_delete", Handler::BeforeDelete}})
            lua_pushinteger(L, kind), lua_pushcclosure(L, enrol, name, 1), lua_setfield(L, -2, name);
        open_objects(L);
        push(L, user());
        lua_setreadonly(L, -1, 1);
        lua_setfield(L, -2, "user");
        lua_setglobal(L, "nbx");

        luaL_sandbox(L);
        lua_State* thread = lua_newthread(L);
        luaL_sandboxthread(thread);
        return thread;
    }

    Json user() const {
        if (!call.request) return {{"id", 0}, {"name", ""}, {"superuser", false}};
        const User& u = call.request->store.viewer;
        return {{"id", u.id}, {"name", u.name}, {"superuser", u.superuser}};
    }

    // Luau has stopped with an error whose value is on the stack of L: what to throw.
    [[noreturn]] void failed(lua_State* L, const std::string& file = "main.luau") {
        if (call.failed) std::rethrow_exception(call.failed);
        if (call.full) throw PluginError(file + ": used more than 128 MB of memory");
        const char* text = lua_isstring(L, -1) ? lua_tostring(L, -1) : nullptr;
        std::string message = text ? std::string(text).substr(0, 2000) : "an error that is not a text";
        if (!message.contains(".luau:")) message = file + ": " + message;
        throw PluginError(message);
    }

    void run_top(lua_State* L) {
        const std::string& main = call.code->bytecode.at("main.luau");
        if (luau_load(L, "=main.luau", main.data(), main.size(), 0) != 0 || lua_pcall(L, 0, 0, 0) != 0 || call.failed || call.full) failed(L);
    }

    Call& call;
    lua_State* root;
};

thread_local int nesting = 0;  // a function that saves can make the program call another one
struct Nested {
    Nested() {
        if (nesting >= 8) throw PluginError("main.luau: plugin functions call each other too deeply");
        ++nesting;
    }
    ~Nested() { --nesting; }
};

void start_clock(Call& c, double seconds) { c.seconds = seconds, c.deadline = now_ns() + std::int64_t(seconds * 1e9); }

// Every error leaves as a PluginError or as what was kept; an error of Luau outside lua_pcall too.
template <class F> auto run(Call& c, F&& f) {
    State state(c);
    try {
        return f(state);
    } catch (const std::runtime_error&) { throw; } catch (const std::exception& e) {
        if (c.failed) std::rethrow_exception(c.failed);
        throw PluginError(c.full ? "main.luau: used more than 128 MB of memory" : std::string("main.luau: ") + e.what());
    }
}

// --- loading ---

bool code_name(const std::string& name) {
    return name.size() > 5 && name.ends_with(".luau") &&
           std::ranges::all_of(string_view(name).substr(0, name.size() - 5), [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-'; });
}

std::vector<PluginCode::File> code_files(const Plugin& plugin) {
    std::vector<PluginCode::File> files;
    std::error_code error;
    for (fs::directory_iterator it(plugin.folder, error), end; !error && it != end; it.increment(error)) {
        const std::string name = it->path().filename().string();
        if (!code_name(name)) continue;
        if (it->symlink_status(error).type() != fs::file_type::regular) {
            if (name == "main.luau") throw PluginError("main.luau: links are not followed");
            continue;
        }
        files.push_back({name, it->file_size(error), it->last_write_time(error)});
        if (files.size() > 200) throw PluginError("main.luau: more than 200 .luau files");
    }
    if (error) throw PluginError("main.luau: the folder of " + plugin.name + " cannot be read: " + error.message());
    std::ranges::sort(files, {}, &PluginCode::File::name);
    return files;
}

std::string compiled(const Plugin& plugin, const PluginCode::File& file) {
    if (file.size > most_source) throw PluginError(file.name + ": larger than 1 MB");
    std::ifstream in(fs::path(plugin.folder) / file.name, std::ios::binary);
    std::string source(file.size, '\0');
    if (!in || !in.read(source.data(), std::streamsize(source.size()))) throw PluginError(file.name + ": cannot be read");
    std::size_t size = 0;
    char* out = luau_compile(source.data(), source.size(), nullptr, &size);
    if (!out) throw PluginError(file.name + ": not enough memory");
    std::string bytecode(out, size);
    std::free(out);
    return bytecode;
}

}  // namespace
}  // namespace luau

std::shared_ptr<const Loaded> load_code(const Plugin& plugin) {
    using namespace luau;
    static std::mutex lock;
    static std::map<std::string, std::shared_ptr<const Loaded>> cache;  // by folder
    std::vector<PluginCode::File> files = code_files(plugin);
    {
        const std::scoped_lock held(lock);
        const auto found = cache.find(plugin.folder);
        if (found != cache.end() && found->second->code && found->second->code->files == files) return found->second;
    }
    auto out = std::make_shared<Loaded>();
    if (std::ranges::any_of(files, [](const auto& f) { return f.name == "main.luau"; })) {
        auto code = std::make_shared<PluginCode>();
        for (const auto& file : files) code->bytecode[file.name] = compiled(plugin, file);
        code->files = std::move(files);
        // A first run of the top of the file: it says what the plugin offers.
        const std::string& main = code->bytecode.at("main.luau");
        if (!main.empty() && main[0] == 0) throw PluginError("main.luau" + main.substr(1));  // does not compile
        Call c{.plugin = plugin};
        c.code = code.get();
        start_clock(c, 1);
        out->handlers = run(c, [&](State& state) {
            state.run_top(state.open());
            return std::move(c.handlers);
        });
        out->code = std::move(code);
    }
    const std::scoped_lock held(lock);
    return cache[plugin.folder] = std::move(out);
}

Json run_handler(const PluginCall& request, const Loaded& loaded, const Handler& handler, const std::vector<Json>& args) {
    using namespace luau;
    if (!loaded.code) throw PluginError("main.luau: " + request.plugin.name + " has none");
    const Nested nested;
    Call c{.plugin = request.plugin};
    c.request = &request;
    c.code = loaded.code.get();
    start_clock(c, request.seconds);
    return run(c, [&](State& state) -> Json {
        lua_State* L = state.open();
        state.run_top(L);
        c.inside = true;

        // The same function again: at its place, else by what it was registered as.
        const auto same = [&](const Handler& h) { return h.kind == handler.kind && h.target == handler.target && h.method == handler.method; };
        std::size_t at = std::size_t(handler.index);
        if (at >= c.handlers.size() || !same(c.handlers[at])) at = std::size_t(std::ranges::find_if(c.handlers, same) - c.handlers.begin());
        if (at >= c.handlers.size()) throw PluginError("main.luau: " + handler.target + " is no longer registered");

        const bool asked = handler.kind == Handler::Page || handler.kind == Handler::Api || handler.kind == Handler::Tab || handler.kind == Handler::Panel;
        const bool saving = handler.kind == Handler::BeforeSave;
        lua_getref(L, c.functions[at]);
        int given = 0;
        bool first = true;
        for (const Json& arg : args) {
            if (first && asked && arg.is_object() && !arg.contains("user")) {
                Json req = arg;
                req["user"] = state.user();
                push(L, req, true);
            } else if (arg.is_null()) lua_pushnil(L);  // no old object: nil, not json.null
            else push(L, arg, true);
            if (first && saving) given = lua_ref(L, -1);
            first = false;
        }
        const int status = lua_pcall(L, int(args.size()), 1, 0);
        if (c.failed || c.full || status != 0) state.failed(L);
        if (saving) {
            if (args.empty()) return nullptr;
            lua_getref(L, given);
        }
        Json out;
        try {
            Reading r{.binary_file = asked};
            out = to_json(L, -1, r);
        } catch (const PluginError& e) {
            if (c.failed) std::rethrow_exception(c.failed);
            throw PluginError(std::string("main.luau: ") + (saving ? "the object left by before_save: " : "the value returned: ") + e.what());
        }
        if (saving && out.is_object() && args[0].is_object()) {  // what was taken away is empty now, and a list stays a list
            for (const auto& [key, was] : args[0].items()) {
                const auto now = out.find(key);
                if (now == out.end()) out[key] = was.is_array() ? Json::array() : Json();
                else if (was.is_array() && now->is_object() && now->empty()) *now = Json::array();
            }
        }
        return out;
    });
}

}  // namespace nbx
