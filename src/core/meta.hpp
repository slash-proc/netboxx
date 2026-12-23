// Static description of everything NetBox manages. The data lives in generated/.
#pragma once
#include <cstdint>
#include <span>
#include <string_view>

namespace nbx {

using std::string_view;

enum class Type : std::uint8_t {
    Id, Text, Slug, Integer, Boolean, Decimal, DateTime, Date, Duration, Json, Array,
    ForeignKey, OneToOne, IpAddress, IpNetwork, Mac, Wwn, Uuid, Binary, TreePath,
};

enum class OnDelete : std::uint8_t { None, Cascade, Protect, Restrict, SetNull };

enum FieldFlag : std::uint8_t { Null = 1, Blank = 2, Unique = 4, PrimaryKey = 8, Editable = 16, NaturalSort = 32 };
enum ModelFlag : std::uint8_t { Proxy = 1, JoinTable = 2 };
enum Method : std::uint8_t { Get = 1, Post = 2, Put = 4, Patch = 8, Delete = 16 };

struct Choice { string_view value, label; };

struct Field {
    string_view name, column;
    Type type;
    string_view django_type;  // original field class, for behaviour the storage type does not capture
    std::uint8_t flags;
    int max_length;           // 0 = unlimited
    int decimal_places;
    string_view target;       // "app.model" for relations
    OnDelete on_delete;
    string_view default_json; // empty = no static default
    std::span<const Choice> choices;
    constexpr bool has(FieldFlag f) const { return flags & f; }
};

struct ManyToMany { string_view name, target, through; bool blank = false; };
struct GenericFk { string_view name, type_field, id_field; };

struct Model {
    string_view key;          // "dcim.site"
    string_view app, name, class_name, table, label, label_plural;
    std::uint8_t flags;
    std::span<const Field> fields;
    std::span<const ManyToMany> many_to_many;
    std::span<const GenericFk> generic_fks;
    std::span<const string_view> ordering;
    std::span<const string_view> features;  // NetBox feature mixins, e.g. "Journaling"
    constexpr bool has(ModelFlag f) const { return flags & f; }
};

struct ApiField { string_view name, type; bool read_only, required; };
struct ApiRoute {
    string_view path, view, model;
    std::uint8_t methods;
    std::span<const string_view> filters;
    std::span<const ApiField> fields;
};
struct UiRoute { string_view path, name, view, model; std::span<const string_view> columns; };

struct MenuItem { string_view label, path, view; std::span<const string_view> permissions; };
struct MenuGroup { string_view label; std::span<const MenuItem> items; };
struct Menu { string_view label, icon; std::span<const MenuGroup> groups; };

struct App { string_view name; std::span<const Model> models; };

extern const string_view netbox_version;
std::span<const App> apps();
std::span<const Menu> menus();
std::span<const ApiRoute> api_routes();
std::span<const UiRoute> ui_routes();

const Model* find_model(string_view key);
const Field* find_field(const Model& model, string_view name);

}  // namespace nbx
