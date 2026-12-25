// Plugins: folders with a plugin.yaml that describes types, menus and settings, a main.luau with their logic, and
// templates/ and static/ for their pages. docs/plugins.md is the description for those who write them.
#pragma once
#include <string>
#include <vector>

#include "core/db.hpp"
#include "core/settings.hpp"

namespace nbx {

struct Plugin {
    std::string name;      // as in the address: /plugins/NAME/ and /api/plugins/NAME/
    std::string folder;    // where plugin.yaml is
    Json manifest;         // plugin.yaml, checked
    Json settings;         // its defaults, with plugin_NAME_KEY from the server settings over them
    std::string type(string_view model) const { return name + "." + std::string(model); }  // "coordinate" -> key in the catalog
    bool may(string_view action, string_view type) const;  // what the manifest asked for; its own types always
    std::string about(string_view key) const;  // a text of plugin.yaml such as "version", "" when there is none
};

// Never for plugins, whatever plugin.yaml asks for: accounts, tokens, sessions, the server's settings, and types that hold secrets.
bool off_limits(string_view type);
bool secret_field(string_view name);  // left out wherever a plugin sees an object: keys and passwords such as auth_psk

// Finds and checks the plugins named by the setting "plugins": in "<database>.plugins/NAME", else in "<root>/plugins/NAME".
// Throws std::runtime_error that names the plugin and what is wrong. Before any thread starts.
void use_plugins(const std::string& root, const std::string& database, const Settings& settings);
const std::vector<Plugin>& plugins();
const Plugin* find_plugin(string_view name);

Json read_manifest(const std::string& name, const std::string& text);  // checked; throws std::runtime_error

}  // namespace nbx
