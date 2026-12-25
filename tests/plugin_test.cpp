// plugin.yaml and the settings of plugins: what is accepted, and what a mistake is told as.
#include <filesystem>
#include <fstream>

#include "plugins/plugin.hpp"

#include "check.hpp"  // needs Json

using namespace nbx;

static std::string problem(const auto& what) {
    try { what(); } catch (const std::exception& why) { return why.what(); }
    return "";
}

int main() {
    const std::string good = "name: shop\ntitle: Shop\nsettings: {open: false, size: 3, word: hi}\nmay: {view: [dcim.device]}\nmodels: {item: {}}\n";
    same(read_manifest("shop", good)["title"], Json("Shop"), "a good manifest");
    const auto refused = [](const std::string& text) { return problem([&] { read_manifest("shop", text); }); };
    same(refused("name: other\ntitle: x"), std::string("plugin shop: name in plugin.yaml must be the name of its folder"), "another name");
    same(refused("name: shop\ntitle: x\ncolour: red"), std::string("plugin shop: plugin.yaml does not know colour"), "an unknown key");
    same(refused("name: shop\ntitle: x\nmay: {eat: [a.b]}"), std::string("plugin shop: may does not know eat"), "an unknown action");
    same(refused("name: shop\ntitle: x\nmodels: {Big: {}}"), std::string("plugin shop: the type Big must be of small letters and digits"), "a type's name");
    same(refused("name: shop\ntitle: x\nmay: {view: [users.user]}"), std::string("plugin shop: may view: users.user is not for plugins"), "accounts");
    same(refused("name: shop\ntitle: x\nmay: {change: [extras.webhook]}"), std::string("plugin shop: may change: extras.webhook is not for plugins"), "secrets of webhooks");
    same(secret_field("auth_psk") && secret_field("preshared_key") && !secret_field("name"), true, "secret fields");
    same(refused("- 1").empty(), false, "not keys and values");

    const std::string db = (std::filesystem::temp_directory_path() / ("nbx-plugin-test-" + std::to_string(::getpid()))).string();
    std::filesystem::create_directories(db + ".plugins/shop");
    std::ofstream(db + ".plugins/shop/plugin.yaml") << good;
    Settings s;
    s.plugins = {"shop"};
    s.plugin_values = {{"plugin_shop_open", "on"}, {"plugin_shop_size", "5"}};
    use_plugins("/nowhere", db, s);
    same(find_plugin("shop")->settings, Json({{"open", true}, {"size", 5}, {"word", "hi"}}), "settings take the kind of their default");
    same(find_plugin("shop")->may("view", "dcim.device"), true, "what it asked for");
    same(find_plugin("shop")->may("change", "dcim.device"), false, "what it did not ask for");
    same(find_plugin("shop")->may("delete", "shop.item"), true, "its own types");
    same(find_plugin("shop")->may("view", "shopping.item"), false, "a name that only begins alike");
    s.plugin_values["plugin_shop_open"] = "perhaps";
    same(problem([&] { use_plugins("/nowhere", db, s); }), std::string("plugin_shop_open must be on or off"), "a wrong value");
    s.plugin_values = {{"plugin_shop_colour", "red"}};
    same(problem([&] { use_plugins("/nowhere", db, s); }), std::string("plugin_shop_colour is not a setting of a plugin that is on"), "an unknown setting");
    s.plugin_values.clear();
    s.plugins = {"../shop"};
    same(problem([&] { use_plugins("/nowhere", db, s); }), std::string("plugins: ../shop is not a name of a plugin"), "a path instead of a name");
    s.plugins = {"none"};
    same(problem([&] { use_plugins("/nowhere", db, s); }).starts_with("plugins: there is no none in"), true, "a plugin that is not there");
    std::filesystem::remove_all(db + ".plugins");
    return report();
}
