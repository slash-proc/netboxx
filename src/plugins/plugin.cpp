#include "plugins/plugin.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

#include "core/yaml.hpp"

namespace nbx {

namespace fs = std::filesystem;

namespace {

std::vector<Plugin> all;

bool plain_name(const std::string& s) {
    return !s.empty() && s.size() <= 60 && s[0] >= 'a' && s[0] <= 'z' &&
           std::ranges::all_of(s, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
}

// A setting takes the kind of its default.
Json as_kind(const Json& usual, const std::string& text) {
    if (usual.is_boolean()) {
        if (text == "on" || text == "true" || text == "yes" || text == "1") return true;
        if (text == "off" || text == "false" || text == "no" || text == "0") return false;
        throw std::runtime_error("must be on or off");
    }
    if (usual.is_number()) {
        const Json n = parse_json(text);
        if (!n.is_number()) throw std::runtime_error("must be a number");
        return n;
    }
    return text;
}

}  // namespace

bool off_limits(string_view type) {
    return type.starts_with("users.") || type.starts_with("account.") || type.starts_with("auth.") || type.starts_with("sessions.") ||
           (type.starts_with("core.") && type != "core.objecttype") || type == "extras.webhook";
}

bool secret_field(string_view name) {
    for (const char* start : {"auth_psk", "auth_key", "preshared_key", "password", "secret"})
        if (name.starts_with(start)) return true;
    return false;
}

bool Plugin::may(string_view action, string_view type) const {
    if (off_limits(type)) return false;
    if (type.starts_with(name + ".")) return true;
    const auto asked = manifest.find("may");
    if (asked == manifest.end()) return false;
    const auto types = asked->find(std::string(action));
    return types != asked->end() && std::ranges::any_of(*types, [&](const Json& t) { return t == type; });
}

std::string Plugin::about(string_view key) const {
    const Json v = manifest.value(std::string(key), Json());
    return v.is_string() ? v.get<std::string>() : v.is_null() ? "" : v.dump();  // "version: 1.2" is a number in YAML
}

Json read_manifest(const std::string& name, const std::string& text) {
    const auto wrong = [&](const std::string& what) { throw std::runtime_error("plugin " + name + ": " + what); };
    Json m;
    try { m = parse_yaml(text); } catch (const YamlError& why) { wrong("plugin.yaml, " + std::string(why.what())); }
    if (!m.is_object()) wrong("plugin.yaml must have keys and values");
    static const std::set<std::string> known{"name", "title", "version", "author", "author_email", "description", "license", "settings", "may", "models", "menu"};
    for (const auto& [key, value] : m.items())
        if (!known.contains(key)) wrong("plugin.yaml does not know " + key);
    if (off_limits(name + ".")) wrong("the name is taken by the program");
    if (m.value("name", Json()) != name) wrong("name in plugin.yaml must be the name of its folder");
    if (!m.contains("title") || !m["title"].is_string()) wrong("title is missing");
    for (const char* key : {"settings", "may", "models"}) {
        if (!m.contains(key) || m[key].is_null()) m[key] = Json::object();
        if (!m[key].is_object()) wrong(std::string(key) + " must have keys and values");
    }
    for (const auto& [action, types] : m["may"].items()) {
        if (action != "view" && action != "add" && action != "change" && action != "delete") wrong("may does not know " + action);
        if (!types.is_array() || !std::ranges::all_of(types, [](const Json& t) { return t.is_string(); })) wrong("may " + action + " must be a list of types");
        for (const Json& type : types)
            if (off_limits(type.get_ref<const std::string&>())) wrong("may " + action + ": " + type.get<std::string>() + " is not for plugins");
    }
    for (const auto& [model, about] : m["models"].items()) {
        if (!plain_name(model) || model.contains('_')) wrong("the type " + model + " must be of small letters and digits");
        if (!about.is_object()) wrong("the type " + model + " must have keys and values");
    }
    if (!m.contains("menu") || m["menu"].is_null()) m["menu"] = Json::array();
    if (!m["menu"].is_array()) wrong("menu must be a list");
    return m;
}

void use_plugins(const std::string& root, const std::string& database, const Settings& settings) {
    std::vector<Plugin> found;
    for (const std::string& name : settings.plugins) {
        if (!plain_name(name)) throw std::runtime_error("plugins: " + name + " is not a name of a plugin");
        if (std::ranges::any_of(found, [&](const Plugin& p) { return p.name == name; })) throw std::runtime_error("plugins: " + name + " is named twice");
        std::string folder = database + ".plugins/" + name;
        if (!fs::exists(folder + "/plugin.yaml")) folder = root + "/plugins/" + name;
        std::ifstream in(folder + "/plugin.yaml");
        if (!in) throw std::runtime_error("plugins: there is no " + name + " in " + database + ".plugins/ or " + root + "/plugins/");
        std::ostringstream text;
        text << in.rdbuf();
        Plugin p{.name = name, .folder = folder, .manifest = read_manifest(name, text.str()), .settings = {}};
        p.settings = p.manifest["settings"];
        for (auto& [key, usual] : p.settings.items()) {
            const std::string full = "plugin_" + name + "_" + key;
            if (const auto given = settings.plugin_values.find(full); given != settings.plugin_values.end())
                try { usual = as_kind(usual, given->second); } catch (const std::exception& why) { throw std::runtime_error(full + " " + why.what()); }
        }
        found.push_back(std::move(p));
    }
    for (const auto& [full, value] : settings.plugin_values)
        if (std::ranges::none_of(found, [&](const Plugin& p) { return full.starts_with("plugin_" + p.name + "_") && p.settings.contains(full.substr(p.name.size() + 8)); }))
            throw std::runtime_error(full + " is not a setting of a plugin that is on");
    all = std::move(found);
}

const std::vector<Plugin>& plugins() { return all; }

const Plugin* find_plugin(string_view name) {
    const auto it = std::ranges::find(all, name, &Plugin::name);
    return it == all.end() ? nullptr : &*it;
}

}  // namespace nbx
