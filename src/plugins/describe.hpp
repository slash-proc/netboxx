// The types plugins describe in plugin.yaml, made part of the catalog so that everything treats them like built-in ones.
#pragma once
#include <optional>
#include <span>
#include <string>

#include "core/meta.hpp"
#include "plugins/plugin.hpp"

namespace nbx {

struct Entry;
class Catalog;
class Store;
struct User;
struct SearchIndex;

// All types of the plugins that are on, then their join tables. Lives as long as the program; made by describe_plugins().
std::span<const Model> plugin_models();
// Checks the models and menu of every plugin. After use_plugins(), before the first Catalog. Throws std::runtime_error:
// "plugin shop: item.count: ...".
void describe_plugins();
// Puts the types into the "models" and "serializers" of the catalog's root, and into its lists of object types.
void add_plugin_types(Json& root);
// Creates tables, indexes, content types and object types that are missing; never drops or changes data. A column that is new in
// plugin.yaml is added; any other difference throws and names it.
void prepare_plugin_tables(Db& db);

// What import.json, bulk.json and filter_forms.json have for built-in types, for the types of plugins.
void add_plugin_import(Json& all);
void add_plugin_bulk(Json& all);
void add_plugin_filter_forms(Json& models);
std::span<const SearchIndex> plugin_search_indexes();
string_view plugin_searched(string_view key);  // what the search box of a list looks at: "name device__name", or ""
std::optional<std::string> plugin_display(Store& s, const Entry& e, const Json& row);  // by the type's "display"
std::string plugin_type_label(string_view key);  // "Shop: Item" for a type of a plugin, else ""
// A permission as `needs` writes it: "dcim.view_device", "shop.change_item".
bool has_permission(const User& user, const Catalog& cat, string_view needs);

}  // namespace nbx
