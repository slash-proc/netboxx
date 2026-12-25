// The code of plugins: main.luau, compiled and run in a sandbox. docs/plugins.md says what it can do.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "core/write.hpp"
#include "plugins/plugin.hpp"

namespace nbx {

struct Handler {  // what a plugin registered
    enum Kind { Page, Api, Tab, Panel, BeforeSave, AfterSave, BeforeDelete } kind;
    std::string target;              // the path (Page, Api) or the type (the others)
    std::string method;              // Api: "GET" ...
    Json options = Json::object();   // title, needs, label, path, place
    int index = 0;                   // which function
};

struct PluginCode;  // one compiled state of the files; stays usable while calls run, also after a newer one took its place
struct Loaded {
    std::shared_ptr<const PluginCode> code;
    std::vector<Handler> handlers;
};

struct PluginError : std::runtime_error { using std::runtime_error::runtime_error; };  // a mistake in a plugin: "main.luau:12: ..."
struct PluginRefusal : std::runtime_error {                                             // nbx.refuse, nbx.fail
    PluginRefusal(int status, const std::string& text, std::string field = {}) : std::runtime_error(text), status(status), field(std::move(field)) {}
    int status;
    std::string field;
};

// Compiles again when a file has changed. A plugin without main.luau has no handlers. Any thread. Throws PluginError.
std::shared_ptr<const Loaded> load_code(const Plugin& plugin);

// An object as plugin code sees it everywhere: the names and kinds of values of nbx.get, the empty ones null. given: the
// links of a change that is not saved yet; an object that is not saved yet has no id and no display.
Json object_of(Store& s, const Entry& e, const Json& row, const std::map<std::string, Ids>* given = nullptr);

struct PluginCall {
    const Plugin& plugin;
    Store& store;               // of the person who asks
    Writer* writer = nullptr;   // null: nbx.create and the like are refused
    double seconds = 5;
};
// Runs one function. Returns what it returned (null for nothing); for BeforeSave the first argument as the function left it.
// Throws PluginError, PluginRefusal, and what Store and Writer throw (Rejected, BadRequest, DbBusy).
Json run_handler(const PluginCall& call, const Loaded& code, const Handler& handler, const std::vector<Json>& args);

}  // namespace nbx
