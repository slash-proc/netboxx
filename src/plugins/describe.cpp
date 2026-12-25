// plugin.yaml's "models" become types like the built-in ones: the same structures as generated/ (Model, Field) and the same
// descriptions as spec/*.json, so lists, forms, filters, API, import, export and permissions need no code of their own.
#include "plugins/describe.hpp"

#include <algorithm>
#include <cctype>
#include <deque>
#include <format>
#include <map>
#include <regex>
#include <set>
#include <stdexcept>

#include "core/auth.hpp"
#include "core/search.hpp"
#include "core/write.hpp"

namespace nbx {
namespace {

// Models point into these; a deque never moves what it holds.
string_view keep(std::string s) {
    static std::deque<std::string> all;
    return all.emplace_back(std::move(s));
}
template <class T> std::span<const T> keep_all(std::vector<T> v) {
    static std::deque<std::vector<T>> all;
    return all.emplace_back(std::move(v));
}

struct Own {  // one field of plugin.yaml
    std::string name{}, kind{}, label{}, help{}, to{};
    Json about{};
    bool required = false, unique = false;
    OnDelete on_delete = OnDelete::None;
    bool many() const { return kind == "links"; }
    bool link() const { return kind == "link"; }
    bool long_text() const { return kind == "text" && !about.contains("max"); }
    std::string column() const { return link() ? name + "_id" : name; }
};

struct Kind {
    const Plugin* plugin{};
    std::string name{}, key{}, table{}, path{}, api{}, label{}, plural{}, display{}, searched{};
    bool hidden = false;  // "private": no pages, no API
    std::vector<Own> fields{};
    std::vector<std::vector<std::string>> unique{};  // field names; each field with "unique" first
    std::vector<std::string> columns{}, order{};
    std::vector<std::pair<std::string, int>> search{};
    const Own* field(string_view of) const {
        const auto it = std::ranges::find(fields, of, &Own::name);
        return it == fields.end() ? nullptr : &*it;
    }
};

std::deque<Kind> kinds;
std::vector<Model> models;  // complete once describe_plugins() returns
std::vector<SearchIndex> indexes;

const Kind* kind_of(string_view key) {
    const auto it = std::ranges::find(kinds, key, &Kind::key);
    return it == kinds.end() ? nullptr : &*it;
}

std::string upper(std::string s) {  // "device_roles" -> "Device roles"
    std::ranges::replace(s, '_', ' ');
    if (!s.empty()) s[0] = char(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

bool plain_word(const std::string& s) {
    return !s.empty() && s.size() <= 60 && s[0] >= 'a' && s[0] <= 'z' &&
           std::ranges::all_of(s, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
}

// --- reading plugin.yaml ---

struct Reader {
    std::string where;  // "plugin shop: item.count"
    [[noreturn]] void wrong(const std::string& what) const { throw std::runtime_error(where + ": " + what); }
    void only(const Json& about, std::initializer_list<const char*> known) const {
        if (!about.is_object()) wrong("must have keys and values");
        for (const auto& [key, value] : about.items())
            if (std::ranges::none_of(known, [&](const char* k) { return key == k; })) wrong("does not know " + key);
    }
    std::string text(const Json& about, const char* key, const std::string& usual) const {
        if (!about.contains(key) || about[key].is_null()) return usual;
        if (!about[key].is_string()) wrong(std::string(key) + " must be text (in quotes if YAML reads it otherwise)");
        return about[key];
    }
    bool flag(const Json& about, const char* key) const {
        if (!about.contains(key)) return false;
        if (!about[key].is_boolean()) wrong(std::string(key) + " must be true or false");
        return about[key];
    }
    std::vector<std::string> names(const Json& list, const char* what) const {
        std::vector<std::string> out;
        if (!list.is_array()) wrong(std::string(what) + " must be a list");
        for (const Json& x : list) {
            if (!x.is_string()) wrong(std::string(what) + " must be a list of names");
            out.push_back(x);
        }
        return out;
    }
};

Own read_field(const Reader& r, const std::string& name, const Json& about) {
    // Names that the program, its forms or the parameters of a list already use.
    static const std::set<std::string> taken{"id", "pk", "created", "last_updated", "custom_field_data", "custom_fields", "tags", "rowid", "oid", "display", "url", "display_url",
                                             "add_tags", "remove_tags", "changelog_message", "csrf", "q", "tag", "tag_id", "page", "sort", "per_page", "embed", "exclude", "limit",
                                             "offset", "ordering", "format", "brief", "fields", "omit", "tableconfig_id", "filter", "filter_id", "panel", "export",
                                             "time", "date_joined", "path", "sort_path", "primary_ip4", "primary_ip6", "oob_ip", "master"};
    if (!plain_word(name) || name.contains("__") || name.ends_with('_') || name.starts_with("cf_")) r.wrong("a field's name is small letters, digits and single _");
    if (taken.contains(name)) r.wrong("every type already uses this name");
    if (!about.is_object()) r.wrong("must have keys and values");
    Own f{.name = name, .kind = r.text(about, "type", ""), .label = r.text(about, "label", upper(name)), .help = r.text(about, "help", ""), .to = r.text(about, "to", ""), .about = about};
    f.required = r.flag(about, "required"), f.unique = r.flag(about, "unique");
    static const std::set<std::string> known{"text", "slug", "integer", "decimal", "boolean", "date", "datetime", "choice", "json", "link", "links"};
    if (!known.contains(f.kind)) r.wrong("type must be one of text, slug, integer, decimal, boolean, date, datetime, choice, json, link, links");
    if (f.kind == "text") r.only(about, {"type", "label", "help", "required", "unique", "default", "max"});
    else if (f.kind == "integer" || f.kind == "decimal") r.only(about, {"type", "label", "help", "required", "unique", "default", "min", "max"});
    else if (f.kind == "choice") r.only(about, {"type", "label", "help", "required", "unique", "default", "choices"});
    else if (f.link()) r.only(about, {"type", "label", "help", "required", "unique", "to", "on_delete"});
    else if (f.many()) r.only(about, {"type", "label", "help", "required", "to"});
    else r.only(about, {"type", "label", "help", "required", "unique", "default"});
    if ((f.link() || f.many()) && f.to.empty()) r.wrong("to is missing");
    if (f.unique && (f.kind == "boolean" || f.kind == "json" || f.long_text())) r.wrong("this kind of field cannot be unique");
    for (const char* bound : {"min", "max"})
        if (about.contains(bound) && !(f.kind == "decimal" ? about[bound].is_number() : about[bound].is_number_integer())) r.wrong(std::string(bound) + " must be a number");
    if (f.kind == "text" && about.contains("max") && (about["max"] < 1 || about["max"] > 1000000)) r.wrong("max must be from 1 to 1000000");
    if (f.kind == "choice") {
        if (!about.contains("choices") || !about["choices"].is_object() || about["choices"].empty()) r.wrong("choices must list value: label");
        for (const auto& [value, label] : about["choices"].items())
            if (value.empty() || value == "null" || value.size() > 100 || label.is_structured()) r.wrong("a choice is a short value and its label");
    }
    if (f.link()) {
        const std::string how = r.text(about, "on_delete", f.required ? "protect" : "clear");
        if (how == "cascade") f.on_delete = OnDelete::Cascade;
        else if (how == "protect") f.on_delete = OnDelete::Protect;
        else if (how == "clear" && !f.required) f.on_delete = OnDelete::SetNull;
        else r.wrong(how == "clear" ? "a required link cannot be cleared" : "on_delete must be cascade, protect or clear");
    }
    if (about.contains("default")) {
        Json& d = f.about["default"];
        if ((f.kind == "text" || f.kind == "slug" || f.kind == "choice") && d.is_number()) d = d.dump();
        const bool fits = f.kind == "json" ||
                          (f.kind == "boolean" ? d.is_boolean()
                           : f.kind == "integer" ? d.is_number_integer()
                           : f.kind == "decimal" ? d.is_number()
                           : f.kind == "choice"  ? d.is_string() && about["choices"].contains(d.get<std::string>())
                           : f.kind == "date"    ? d.is_string() && std::regex_match(d.get<std::string>(), std::regex(R"(\d{4}-\d\d-\d\d)"))
                           : f.kind == "datetime" ? d.is_string() && std::regex_match(d.get<std::string>(), std::regex(R"(\d{4}-\d\d-\d\dT\d\d:\d\d(:\d\d(\.\d+)?)?(Z|[+-]\d\d:\d\d))"))
                                                  : d.is_string());
        if (!fits) r.wrong("default is not a value of this field");
    }
    return f;
}

Kind read_kind(const Plugin& p, const std::string& name, const Json& about) {
    Reader r{"plugin " + p.name + ": " + name};
    r.only(about, {"label", "label_plural", "path", "api", "display", "order", "unique", "fields", "columns", "search", "private"});
    Kind k{.plugin = &p, .name = name, .key = p.type(name), .table = p.name + "_" + name};
    k.label = r.text(about, "label", name), k.plural = r.text(about, "label_plural", k.label + "s");
    k.hidden = r.flag(about, "private");
    k.path = r.text(about, "path", name + "s"), k.api = r.text(about, "api", k.path);
    for (const std::string* word : {&k.path, &k.api})
        if (word->empty() || word->size() > 100 || *word == "static" || !std::ranges::all_of(*word, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_'; }))
            r.wrong("path and api are one word of letters, digits, - and _ (not static)");
    const Json fields = about.value("fields", Json::object());
    if (!fields.is_object() || fields.empty()) r.wrong("fields are missing");
    std::set<std::string> columns{"id", "created", "last_updated", "custom_field_data"}, filters;
    for (const auto& [field, what] : fields.items()) {
        const Reader at{r.where + "." + field};
        k.fields.push_back(read_field(at, field, what));
        const Own& f = k.fields.back();
        if (!f.many() && !columns.insert(f.column()).second) at.wrong("there is already a column " + f.column());
        for (const std::string& by : f.link() || f.many() ? std::vector<std::string>{f.name, f.name + "_id"} : std::vector<std::string>{f.name})
            if (!filters.insert(by).second) at.wrong("there is already a filter " + by);
        if (f.unique) k.unique.push_back({f.name});
    }
    if (about.contains("unique")) {
        if (!about["unique"].is_array()) r.wrong("unique is a list of lists of fields");
        for (const Json& set : about["unique"]) {
            k.unique.push_back(r.names(set, "unique"));
            for (const std::string& n : k.unique.back())
                if (const Own* f = k.field(n); !f || f->many()) r.wrong("unique names the field " + n + ", which is not one of its columns");
            if (k.unique.back().empty()) r.wrong("unique has an empty list");
        }
    }
    if (about.contains("columns")) k.columns = r.names(about["columns"], "columns");
    else
        for (const Own& f : k.fields)
            if (!f.long_text() && f.kind != "json") k.columns.push_back(f.name);
    for (const std::string& n : k.columns)
        if (!k.field(n) && n != "id" && n != "created" && n != "last_updated" && n != "tags") r.wrong("columns names " + n + ", which is not a field");
    if (about.contains("order")) k.order = r.names(about["order"], "order");
    else if (k.field("name")) k.order = {"name"};
    else k.order = {"id"};
    for (const std::string& n : k.order) {
        const std::string by = n.starts_with('-') ? n.substr(1) : n;
        if (const Own* f = k.field(by); f ? f->many() || f->kind == "json" : by != "id" && by != "created" && by != "last_updated") r.wrong("order cannot go by " + n);
    }
    k.display = r.text(about, "display", "");
    for (size_t open = 0; (open = k.display.find('{', open)) != std::string::npos; ++open) {
        const size_t close = k.display.find('}', open);
        const std::string n = close == std::string::npos ? "" : k.display.substr(open + 1, close - open - 1);
        if (!k.field(n) && n != "id") r.wrong("display names {" + n + "}, which is not a field");
    }
    if (about.contains("search")) {
        if (!about["search"].is_object()) r.wrong("search is a list of field: weight");
        for (const auto& [n, weight] : about["search"].items()) {
            const Own* f = k.field(n);
            if (!f || f->many() || f->kind == "boolean") r.wrong("search cannot look at " + n);
            if (!weight.is_number_integer() || weight < 1 || weight > 100000) r.wrong("a search weight is a number from 1");
            k.search.push_back({n, weight});
        }
    }
    return k;
}

// The type a link leads to: a built-in one, or one of a plugin read so far.
struct Target {
    std::string table{}, pk = "id";
    const Model* built_in = nullptr;
    const Kind* own = nullptr;
    bool has(const char* field) const { return built_in ? find_field(*built_in, field) != nullptr : own->field(field) != nullptr; }
    bool tree() const { return built_in && std::ranges::any_of(built_in->fields, [](const Field& f) { return f.django_type == "LtreeField"; }); }
    const char* by() const { return has("slug") ? "slug" : has("name") ? "name" : has("username") ? "username" : nullptr; }  // the filter without _id
};
std::optional<Target> target_of(const std::string& key) {
    if (const Kind* k = kind_of(key)) return Target{.table = k->table, .own = k};
    for (const App& app : apps())
        for (const Model& m : app.models)
            if (m.key == key && !m.has(JoinTable))
                for (const Field& f : m.fields)
                    if (f.has(PrimaryKey)) return Target{.table = std::string(m.table), .pk = std::string(f.column), .built_in = &m};
    return {};
}

void check_menu(const Plugin& p) {
    const Reader r{"plugin " + p.name + ": menu"};
    const auto list = [&](const Json& in, const char* key) -> const Json& {
        if (!in.contains(key) || !in[key].is_array()) r.wrong(std::string(key) + " must be a list");
        return in[key];
    };
    for (const Json& menu : p.manifest["menu"]) {
        r.only(menu, {"label", "icon", "groups"});
        if (r.text(menu, "label", "").empty()) r.wrong("a menu needs a label");
        for (const Json& group : list(menu, "groups")) {
            r.only(group, {"label", "items"});
            r.text(group, "label", "");
            for (const Json& item : list(group, "items")) {
                r.only(item, {"label", "page", "model", "needs"});
                const std::string label = r.text(item, "label", ""), page = r.text(item, "page", ""), model = r.text(item, "model", "");
                if (label.empty() || page.empty() == model.empty()) r.wrong("an item needs a label and either page or model");
                if (!model.empty()) {
                    const Kind* k = kind_of(p.type(model));
                    if (!k || k->hidden) r.wrong(label + ": " + model + " is not a type with pages");
                }
                if (page.starts_with('/') || page.contains("..") || page.contains(':')) r.wrong(label + ": page is an address below the plugin's own, like overview/");
                for (const Kind& k : kinds)
                    if (k.plugin == &p && !k.hidden && (page == k.path || page.starts_with(k.path + "/"))) r.wrong(label + ": the page " + page + " is taken by the type " + k.name);
                if (item.contains("needs"))
                    for (const std::string& need : r.names(item["needs"], "needs")) {
                        const size_t dot = need.find('.'), under = need.find('_', dot + 1);
                        static const std::set<std::string> actions{"view", "add", "change", "delete"};
                        if (dot == std::string::npos || under == std::string::npos || !actions.contains(need.substr(dot + 1, under - dot - 1)) ||
                            !target_of(need.substr(0, dot + 1) + need.substr(under + 1))) r.wrong(label + ": needs does not know " + need);
                    }
            }
        }
    }
}

// --- the structures of meta.hpp ---

const Field& standard(const char* name) { return *find_field(*find_model("ipam.role"), name); }

Field field_of(const Own& f) {
    std::uint8_t flags = Editable;
    const auto optional = std::uint8_t(f.required ? 0 : Blank | Null);
    Field out{.name = keep(f.name), .column = keep(f.column()), .type = Type::Text, .django_type = "CharField", .flags = 0, .max_length = 0, .decimal_places = 0,
              .target = "", .on_delete = OnDelete::None, .default_json = "", .choices = {}};
    if (f.kind == "text") {
        flags |= f.required ? 0 : Blank;
        out.django_type = f.long_text() ? "TextField" : "CharField", out.max_length = f.about.value("max", 0);
    } else if (f.kind == "slug") {
        flags |= f.required ? 0 : Blank;
        out.type = Type::Slug, out.django_type = "SlugField", out.max_length = 100;
    } else if (f.kind == "integer") {
        flags |= optional, out.type = Type::Integer, out.django_type = "IntegerField";
    } else if (f.kind == "decimal") {
        flags |= optional, out.type = Type::Decimal, out.django_type = "DecimalField", out.decimal_places = 6;
    } else if (f.kind == "boolean") {
        out.type = Type::Boolean, out.django_type = "BooleanField";
    } else if (f.kind == "date") {
        flags |= optional, out.type = Type::Date, out.django_type = "DateField";
    } else if (f.kind == "datetime") {
        flags |= optional, out.type = Type::DateTime, out.django_type = "DateTimeField";
    } else if (f.kind == "json") {
        flags |= optional, out.type = Type::Json, out.django_type = "JSONField";
    } else if (f.kind == "choice") {
        flags |= f.required ? 0 : Blank;
        std::vector<Choice> choices;
        for (const auto& [value, label] : f.about["choices"].items()) choices.push_back({keep(value), keep(label.is_string() ? label.get<std::string>() : label.dump())});
        out.choices = keep_all(std::move(choices)), out.max_length = 100;
    } else {
        flags |= optional, out.type = Type::ForeignKey, out.django_type = "ForeignKey", out.target = keep(f.to), out.on_delete = f.on_delete;
    }
    if (f.name == "name") flags |= NaturalSort;
    out.flags = flags;
    if (f.about.contains("default")) out.default_json = keep(f.about["default"].dump());
    else if (f.kind == "boolean") out.default_json = "false";
    return out;
}

Model model_of(const Kind& k) {
    const Model& role = *find_model("ipam.role");
    std::vector<Field> fields{standard("id"), standard("created"), standard("last_updated"), standard("custom_field_data")};
    std::vector<ManyToMany> many;
    if (!k.hidden)
        for (const ManyToMany& m : role.many_to_many)
            if (m.name == "tags") many.push_back(m);
    for (const Own& f : k.fields)
        if (f.many()) many.push_back({keep(f.name), keep(f.to), keep(k.key + "_" + f.name), !f.required});
        else fields.push_back(field_of(f));
    std::vector<string_view> order;
    for (const std::string& n : k.order) order.push_back(keep(n));
    static const string_view logged[]{"ChangeLogging"};
    std::string cls = k.table;
    cls[0] = char(std::toupper(static_cast<unsigned char>(cls[0])));
    return {.key = keep(k.key), .app = keep(k.plugin->name), .name = keep(k.name), .class_name = keep(cls), .table = keep(k.table), .label = keep(k.label), .label_plural = keep(k.plural),
            .flags = 0, .fields = keep_all(std::move(fields)), .many_to_many = keep_all(std::move(many)), .generic_fks = {}, .ordering = keep_all(std::move(order)),
            .features = k.hidden ? std::span<const string_view>(logged) : role.features};
}

// The two ends of a join table, named as Django names them: "item" and "site", or "from_item" and "to_item" for a type's links to itself.
std::pair<std::string, std::string> join_ends(const Kind& k, const Own& f) {
    const std::string to = f.to.substr(f.to.find('.') + 1);
    if (to == k.name) return {"from_" + to, "to_" + to};
    return {k.name, to};
}

// The join table of a "links" field: the first end is the type that has the field, the second what it names.
Model join_of(const Kind& k, const Own& f) {
    std::vector<Field> fields{standard("id")};
    const auto [near, far] = join_ends(k, f);
    for (const auto& [name, to] : {std::pair{near, k.key}, std::pair{far, f.to}})
        fields.push_back({.name = keep(name), .column = keep(name + "_id"), .type = Type::ForeignKey, .django_type = "ForeignKey", .flags = Editable, .max_length = 0, .decimal_places = 0,
                          .target = keep(to), .on_delete = OnDelete::Cascade, .default_json = "", .choices = {}});
    const string_view key = keep(k.key + "_" + f.name), table = keep(k.table + "_" + f.name);
    return {.key = key, .app = keep(k.plugin->name), .name = key.substr(k.plugin->name.size() + 1), .class_name = table, .table = table, .label = table, .label_plural = table,
            .flags = JoinTable, .fields = keep_all(std::move(fields)), .many_to_many = {}, .generic_fks = {}, .ordering = {}, .features = {}};
}

// --- the descriptions of spec/*.json ---

void filter(Json& out, const std::string& name, const char* cls, const std::string& path, const char* lookup, bool negated = false, const char* to = nullptr) {
    out.push_back({name, cls, path, lookup, negated, nullptr, to ? Json(to) : Json()});
}
// The lookups of a field with values that are texts, or that have an order.
void text_filters(Json& out, const std::string& name, const char* cls) {
    filter(out, name, cls, name, "exact"), filter(out, name + "__n", cls, name, "exact", true);
    for (const auto& [end, lookup] : {std::pair{"ic", "icontains"}, {"iew", "iendswith"}, {"isw", "istartswith"}, {"ie", "iexact"}})
        filter(out, name + "__" + end, cls, name, lookup), filter(out, name + "__n" + end, cls, name, lookup, true);
    filter(out, name + "__empty", "BooleanFilter", name, "empty");
    filter(out, name + "__regex", cls, name, "regex"), filter(out, name + "__iregex", cls, name, "iregex");
}
void ordered_filters(Json& out, const std::string& name, const char* cls) {
    filter(out, name, cls, name, "exact"), filter(out, name + "__n", cls, name, "exact", true);
    for (const char* lookup : {"lte", "lt", "gte", "gt"}) filter(out, name + "__" + lookup, cls, name, lookup);
    filter(out, name + "__empty", "BooleanFilter", name, "isnull");
}
// A relation is asked for by id (name_id) and by the slug or name of what it names (name).
void object_filters(Json& out, const Own& f) {
    const Target t = *target_of(f.to);
    const char* cls = t.tree() ? "TreeNodeMultipleChoiceFilter" : "ModelMultipleChoiceFilter";
    const char* lookup = t.tree() ? "in" : "exact";
    const std::string by_id = t.tree() ? f.name : f.many() ? f.name + "__id" : f.name + "_id";
    filter(out, f.name + "_id", cls, by_id, lookup), filter(out, f.name + "_id__n", cls, by_id, lookup, true);
    if (const char* by = t.by()) {
        const std::string path = t.tree() ? f.name : f.name + "__" + by;
        filter(out, f.name, cls, path, lookup, false, by), filter(out, f.name + "__n", cls, path, lookup, true, by);
    }
}

Json choice_pairs(const Own& f) {
    Json out = Json::array();
    for (const auto& [value, label] : f.about["choices"].items()) out.push_back({value, label.is_string() ? label : Json(label.dump())});
    return out;
}

// Everything the descriptions say about one field. nested: the serializer of what a link names.
struct Said {
    Json filters = Json::array(), api, form, attr, panel, column, import, filter_form, bulk;
};
Said describe(const Own& f, int nested) {
    Said s;
    const bool many = f.many(), relation = f.link() || many;
    const Json required = f.required && !f.about.contains("default");
    s.api = {{"class", "CharField"}, {"name", f.name}, {"source", f.name}, {"required", required}};
    s.form = {{"class", "CharField"}, {"label", f.label}, {"required", f.required}};
    if (!f.help.empty()) s.form["help"] = f.help;
    s.attr = {{"class", "TextAttr"}, {"name", f.name}, {"accessor", f.name}, {"label", f.label}};
    s.column = {{"name", f.name}, {"label", f.label}, {"accessor", nullptr}, {"class", "Column"}};
    s.import = {{"class", "CharField"}, {"required", f.required && !f.about.contains("default")}, {"label", f.label}};
    s.bulk = {{"class", "CharField"}, {"label", f.label}, {"required", false}};
    const char* panel = "text";

    const auto classes = [&](const char* api, const char* form, const char* import) { s.api["class"] = api, s.form["class"] = form, s.import["class"] = import, s.bulk["class"] = form; };
    const auto bounds = [&] {
        if (f.about.contains("min")) s.api["min_value"] = f.about["min"];
        if (f.about.contains("max")) s.api["max_value"] = f.about["max"];
    };
    const auto nullable = [&] { s.api["null"] = !f.required; };

    if (f.kind == "text") {
        classes("CharField", "CharField", "CharField");
        s.api["blank"] = !f.required;
        if (!f.long_text()) s.api["max_length"] = f.about["max"];
        text_filters(s.filters, f.name, "MultiValueCharFilter");
        if (f.long_text()) s.panel = {{"class", "CommentsPanel"}, {"bases", Json::array({"Panel"})}, {"field_name", f.name}, {"title", f.label}}, s.attr = nullptr, panel = nullptr;
    } else if (f.kind == "slug") {
        classes("SlugField", "SlugField", "SlugField");
        s.api["blank"] = !f.required, s.api["max_length"] = 100;
        s.api["patterns"] = Json::array({Json::array({"^[-a-zA-Z0-9_]+$", "Enter a valid \"slug\" consisting of letters, numbers, underscores or hyphens."})});
        text_filters(s.filters, f.name, "MultiValueCharFilter");
    } else if (f.kind == "integer" || f.kind == "decimal") {
        const bool whole = f.kind == "integer";
        classes(whole ? "IntegerField" : "DecimalField", whole ? "IntegerField" : "DecimalField", whole ? "IntegerField" : "DecimalField");
        nullable(), bounds();
        if (!whole) s.api["max_digits"] = 15, s.api["decimal_places"] = 6;
        ordered_filters(s.filters, f.name, whole ? "MultiValueNumberFilter" : "MultiValueDecimalFilter");
        s.attr["class"] = "NumericAttr", panel = "number";
    } else if (f.kind == "boolean") {
        classes("BooleanField", "BooleanField", "BooleanField");
        s.api["required"] = false, s.import["required"] = false;
        filter(s.filters, f.name, "BooleanFilter", f.name, "exact");
        s.attr["class"] = "BooleanAttr", s.column["class"] = "BooleanColumn", panel = "yesno";
    } else if (f.kind == "date" || f.kind == "datetime") {
        const bool day = f.kind == "date";
        classes(day ? "DateField" : "DateTimeField", day ? "DateField" : "DateTimeField", day ? "DateField" : "DateTimeField");
        nullable();
        ordered_filters(s.filters, f.name, day ? "MultiValueDateFilter" : "MultiValueDateTimeFilter");
        s.attr["class"] = "DateTimeAttr", s.column["class"] = day ? "DateColumn" : "DateTimeColumn", panel = day ? "date" : "datetime";
    } else if (f.kind == "choice") {
        classes("ChoiceField", "ChoiceField", "CSVChoiceField");
        s.api["choices"] = choice_pairs(f), s.api["blank"] = !f.required;
        text_filters(s.filters, f.name, "MultipleChoiceFilter");
        s.attr["class"] = "ChoiceAttr", s.column["class"] = "ChoiceFieldColumn", panel = "choice";
    } else if (f.kind == "json") {
        classes("JSONField", "JSONField", "JSONField");
        nullable();
        s.panel = {{"class", "JSONPanel"}, {"bases", Json::array({"Panel"})}, {"field_name", f.name}, {"title", f.label}}, s.attr = nullptr, panel = nullptr;
    } else {
        classes(many ? "ManyRelatedField" : "NestedSerializer", many ? "DynamicModelMultipleChoiceField" : "DynamicModelChoiceField", many ? "CSVModelMultipleChoiceField" : "CSVModelChoiceField");
        s.api["to"] = f.to, s.api["nested"] = nested, s.form["to"] = f.to;
        if (many) s.api["child"] = "SerializedPKRelatedField", s.api["many"] = true, s.api["required"] = f.required;
        else nullable();
        const Target t = *target_of(f.to);
        if (const char* by = t.has("name") ? "name" : t.by()) s.import["to_field_name"] = by;  // as the built-in types
        object_filters(s.filters, f);
        s.attr["class"] = many ? "RelatedObjectListAttr" : "RelatedObjectAttr", s.column["class"] = many ? "ManyToManyColumn" : "Column", panel = "object";
    }
    if (!f.help.empty()) s.import["help"] = f.help;
    if (panel) {
        s.filter_form = {{"kind", panel}, {"label", f.label}, {"many", relation || f.kind == "choice"}};
        if (relation) s.filter_form["to"] = f.to;
        if (f.kind == "choice") s.filter_form["choices"] = choice_pairs(f);
    }
    return s;
}

std::string unique_index(const Kind& k, const std::vector<std::string>& set) {
    std::string out = k.table;
    for (const std::string& n : set) out += "_" + k.field(n)->column();
    return out + "_uniq";
}
std::string unique_message(const Kind& k, const std::vector<std::string>& set) {
    std::string names;
    for (size_t i = 0; i < set.size(); ++i) names += (i == 0 ? "" : i + 1 == set.size() ? " and " : ", ") + k.field(set[i])->label;
    return upper(k.label) + " with this " + names + " already exists.";
}

// The entry of "models" for one type. role: ipam.role, whose standard parts every type shares.
Json model_spec(const Kind& k, const Json& role, const Json& role_fields, int serializer, const std::vector<int>& nested, Json& api, Json& brief) {
    const auto standard_field = [&](const char* name) {
        for (const Json& d : role_fields)
            if (d["name"] == name) return d;
        throw std::logic_error(std::string("ipam.role has no ") + name);
    };
    const std::set<std::string> everywhere{"id", "created", "last_updated", "created_by_request", "updated_by_request", "modified_by_request", "q", "tag", "tag_id"};
    Json filters = Json::array();
    for (const Json& f : role["filters"]) {
        const std::string name = f[0], base = name.substr(0, name.find("__"));
        if (everywhere.contains(base) && !(k.hidden && base.starts_with("tag"))) filters.push_back(f);
    }
    api = Json::array(), brief = Json::array();
    for (const char* name : {"id", "url", "display_url", "display"})
        if (!k.hidden || std::string_view(name) == "id" || std::string_view(name) == "display") {
            api.push_back(standard_field(name));
            if (std::string_view(name) != "display_url") brief.push_back(standard_field(name));
        }
    Json form = Json::object(), items = Json::array(), attrs = Json::array(), side = Json::array(), columns = Json::array(), clone = Json::array();
    columns.push_back({{"name", "pk"}, {"label", nullptr}, {"accessor", nullptr}, {"class", "ToggleColumn"}});
    columns.push_back({{"name", "id"}, {"label", "ID"}, {"accessor", nullptr}, {"class", "Column"}});
    columns.push_back({{"name", "actions"}, {"label", nullptr}, {"accessor", nullptr}, {"class", "ActionsColumn"}});
    for (size_t i = 0; i < k.fields.size(); ++i) {
        const Own& f = k.fields[i];
        Said s = describe(f, nested[i]);
        for (Json& x : s.filters) filters.push_back(std::move(x));
        api.push_back(s.api);
        if (f.name == "name" || f.name == "slug" || f.name == "description") {
            Json d = s.api;
            d.erase("required");
            brief.push_back(std::move(d));
        }
        form[f.name] = s.form, items.push_back(f.name);
        if (!s.attr.is_null()) attrs.push_back(s.attr);
        if (!s.panel.is_null()) side.push_back(s.panel);
        columns.push_back(s.column);
        if (f.link() || f.kind == "choice") clone.push_back(f.name);
    }
    if (!k.hidden) {
        api.push_back(standard_field("tags"));
        api.push_back(standard_field("custom_fields"));
        form["tags"] = role["form"]["fields"]["tags"], items.push_back("tags");
        columns.push_back({{"name", "tags"}, {"label", "Tags"}, {"accessor", nullptr}, {"class", "TagColumn"}});
    }
    api.push_back(standard_field("created")), api.push_back(standard_field("last_updated"));
    columns.push_back({{"name", "created"}, {"label", "Created"}, {"accessor", "created"}, {"class", "DateTimeColumn"}});
    columns.push_back({{"name", "last_updated"}, {"label", "Last updated"}, {"accessor", "last_updated"}, {"class", "DateTimeColumn"}});
    Json usual = Json::array({"pk"});
    for (const std::string& n : k.columns) usual.push_back(n);
    Json generic = Json::array();  // journal entries, bookmarks, subscriptions and tags go with the object
    if (!k.hidden)
        for (const Json& r : role["reverse"])
            if (r.contains("type_field")) generic.push_back(r);
    Json constraints = Json::array();
    for (const auto& set : k.unique) constraints.push_back({{"name", unique_index(k, set)}, {"message", unique_message(k, set)}});

    Json left = Json::array(), right = Json::array();
    if (!attrs.empty()) left.push_back({{"class", "ObjectAttributesPanel"}, {"bases", Json::array({"Panel"})}, {"title", upper(k.label)}, {"attrs", attrs}});
    left.push_back({{"class", "TagsPanel"}, {"bases", Json::array({"Panel"})}});
    right = side;
    right.push_back({{"class", "CustomFieldsPanel"}, {"bases", Json::array({"Panel"})}});

    const std::string plugin = k.plugin->name;
    return {{"api_path", k.hidden ? "" : "/api/plugins/" + plugin + "/" + k.api + "/"}, {"list_path", k.hidden ? "" : "/plugins/" + plugin + "/" + k.path + "/"},
            {"features", k.hidden ? Json::array({"change_logging", "custom_validation"}) : role["features"]}, {"filters", filters}, {"form", {{"fields", form}, {"fieldsets", Json::array({{{"name", upper(k.label)}, {"items", items}}})}}},
            {"layout", Json::array({Json::array({left, right})})}, {"table", {{"columns", columns}, {"default", usual}}}, {"constraints", constraints}, {"unique", Json::object()},
            {"clone_fields", clone}, {"reverse", generic}, {"serializer", serializer}, {"nested_serializer", serializer + 1}};
}

// --- the tables ---

std::string quoted(const std::string& name) { return "\"" + name + "\""; }

struct SqlColumn {
    std::string name{}, type{}, references{}, on_delete{};
    bool not_null = false;
    std::string sql() const {
        return quoted(name) + " " + type + (not_null ? " NOT NULL" : "") +
               (references.empty() ? "" : " REFERENCES " + quoted(references.substr(0, references.find('.'))) + " (" + quoted(references.substr(references.find('.') + 1)) + ")" +
                                              (on_delete == "NO ACTION" ? "" : " ON DELETE " + on_delete) + " DEFERRABLE INITIALLY DEFERRED");
    }
};

// A link that protects has no REFERENCES: a plugin that is switched off blocks nothing, and while it is on the program protects.
SqlColumn column_of(const Own& f) {
    SqlColumn c{.name = f.column(), .type = "TEXT"};
    if (f.kind == "integer" || f.kind == "boolean" || f.link()) c.type = "INTEGER";
    if (f.kind == "decimal") c.type = "NUMERIC";
    c.not_null = f.kind == "text" || f.kind == "slug" || f.kind == "choice" || f.kind == "boolean";
    if (f.link() && f.on_delete != OnDelete::Protect) {
        const Target t = *target_of(f.to);
        c.references = t.table + "." + t.pk, c.on_delete = f.on_delete == OnDelete::Cascade ? "CASCADE" : "SET NULL";
    }
    return c;
}

bool exists(Db& db, const std::string& table) { return !db.scalar("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?1", {table}).is_null(); }

// The columns of a table that is there, against what plugin.yaml now says. adds: columns it may get.
void check_table(Db& db, const std::string& where, const std::string& table, const std::vector<SqlColumn>& wanted, std::vector<size_t>& missing) {
    std::map<std::string, SqlColumn> there;
    for (const Json& r : db.query("SELECT name, type, \"notnull\" AS n FROM pragma_table_info(?1)", {table})) there[r["name"].get<std::string>()] = {.name = r["name"].get<std::string>(), .type = r["type"].get<std::string>(), .references = "", .on_delete = "", .not_null = r["n"] != 0 && r["name"] != "id"};
    for (const Json& r : db.query("SELECT \"from\" AS f, \"table\" AS t, \"to\" AS c, on_delete AS d FROM pragma_foreign_key_list(?1)", {table}))
        there[r["f"].get<std::string>()].references = r["t"].get<std::string>() + "." + r["c"].get<std::string>(), there[r["f"].get<std::string>()].on_delete = r["d"].get<std::string>();
    for (size_t i = 0; i < wanted.size(); ++i) {
        const SqlColumn& w = wanted[i];
        const auto it = there.find(w.name);
        if (it == there.end()) {
            missing.push_back(i);
            continue;
        }
        const SqlColumn& t = it->second;
        if (t.type != w.type || t.references != w.references || (!w.references.empty() && t.on_delete != w.on_delete) || t.not_null != w.not_null)
            throw std::runtime_error(where + ": the column " + w.name + " of the table " + table + " was made for another kind of field; a column cannot be changed");
        there.erase(it);
    }
    if (!there.empty()) throw std::runtime_error(where + ": the table " + table + " has the column " + there.begin()->first + ", which plugin.yaml no longer describes");
}

struct Index { std::string name, sql; };

void index_table(Db& db, const std::string& where, const std::string& table, const std::vector<Index>& wanted) {
    std::map<std::string, std::string> there;
    for (const Json& r : db.query("SELECT name, sql FROM sqlite_master WHERE type = 'index' AND tbl_name = ?1 AND sql IS NOT NULL", {table})) there[r["name"].get<std::string>()] = r["sql"].get<std::string>();
    for (const Index& i : wanted) {
        const auto it = there.find(i.name);
        if (it != there.end() && it->second == i.sql) {
            there.erase(it);
            continue;
        }
        if (it != there.end()) db.exec("DROP INDEX " + quoted(i.name)), there.erase(it);
        try {
            db.exec(i.sql);
        } catch (const std::exception& why) {
            throw std::runtime_error(where + ": cannot make " + i.name + " (are there objects with equal values?): " + why.what());
        }
    }
    for (const auto& [name, sql] : there)  // no longer unique, or no longer a link
        if (name.ends_with("_uniq") || name.ends_with("_idx")) db.exec("DROP INDEX " + quoted(name));
}

void make_table(Db& db, const Kind& k) {
    const std::string where = "plugin " + k.plugin->name + ": " + k.name;
    std::vector<SqlColumn> columns{{.name = "id", .type = "INTEGER"}, {.name = "created", .type = "TEXT"}, {.name = "last_updated", .type = "TEXT"},
                                   {.name = "custom_field_data", .type = "TEXT", .not_null = true}};
    std::vector<const Own*> own(columns.size(), nullptr);
    for (const Own& f : k.fields)
        if (!f.many()) columns.push_back(column_of(f)), own.push_back(&f);
    if (!exists(db, k.table)) {
        std::string sql = "CREATE TABLE " + quoted(k.table) + " (\"id\" INTEGER PRIMARY KEY AUTOINCREMENT";
        for (size_t i = 1; i < columns.size(); ++i) sql += ", " + columns[i].sql();
        db.exec(sql + ")");
    } else {
        std::vector<size_t> missing;
        check_table(db, where, k.table, columns, missing);
        for (const size_t i : missing) {
            const Own* f = own[i];
            const SqlColumn& c = columns[i];
            if (!f) throw std::runtime_error(where + ": the table " + k.table + " lacks the column " + c.name);
            if (f->required && !f->about.contains("default")) throw std::runtime_error(where + "." + f->name + ": a required field added to a type that already has a table needs a default");
            db.exec("ALTER TABLE " + quoted(k.table) + " ADD COLUMN " + c.sql() + (c.not_null ? c.type == "TEXT" ? " DEFAULT ''" : " DEFAULT 0" : ""));
            if (f->about.contains("default")) db.query("UPDATE " + quoted(k.table) + " SET " + quoted(c.name) + " = ?1", {to_stored(field_of(*f), f->about["default"])});
        }
    }
    std::vector<Index> wanted;
    for (const Own& f : k.fields)
        if (f.link()) wanted.push_back({k.table + "_" + f.column() + "_idx", "CREATE INDEX " + quoted(k.table + "_" + f.column() + "_idx") + " ON " + quoted(k.table) + " (" + quoted(f.column()) + ")"});
    for (const auto& set : k.unique) {
        std::string columns_of, filled;
        for (const std::string& n : set) {
            const Own& f = *k.field(n);
            columns_of += (columns_of.empty() ? "" : ", ") + quoted(f.column());
            if (!f.required && (f.kind == "text" || f.kind == "slug" || f.kind == "choice")) filled += (filled.empty() ? " WHERE " : " AND ") + quoted(f.column()) + " <> ''";
        }
        const std::string name = unique_index(k, set);
        wanted.push_back({name, "CREATE UNIQUE INDEX " + quoted(name) + " ON " + quoted(k.table) + " (" + columns_of + ")" + filled});
    }
    index_table(db, where, k.table, wanted);

    for (const Own& f : k.fields) {
        if (!f.many()) continue;
        const std::string table = k.table + "_" + f.name;
        const Target t = *target_of(f.to);
        const auto [near, far] = join_ends(k, f);
        const std::vector<SqlColumn> join{{.name = "id", .type = "INTEGER"},
                                          {.name = near + "_id", .type = "INTEGER", .references = k.table + ".id", .on_delete = "CASCADE", .not_null = true},
                                          {.name = far + "_id", .type = "INTEGER", .references = t.table + "." + t.pk, .on_delete = "CASCADE", .not_null = true}};
        if (!exists(db, table)) db.exec("CREATE TABLE " + quoted(table) + " (\"id\" INTEGER PRIMARY KEY AUTOINCREMENT, " + join[1].sql() + ", " + join[2].sql() + ")");
        else {
            std::vector<size_t> missing;
            check_table(db, where + "." + f.name, table, join, missing);
            if (!missing.empty()) throw std::runtime_error(where + "." + f.name + ": the table " + table + " was made for something else");
        }
        std::vector<Index> links;
        for (const std::string& c : {join[1].name, join[2].name}) links.push_back({table + "_" + c + "_idx", "CREATE INDEX " + quoted(table + "_" + c + "_idx") + " ON " + quoted(table) + " (" + quoted(c) + ")"});
        index_table(db, where, table, links);
    }
}

}  // namespace

std::span<const Model> plugin_models() { return models; }

void describe_plugins() {
    std::set<std::string> tables, built_in;
    for (const App& app : apps()) {
        built_in.insert(std::string(app.name));
        for (const Model& m : app.models) tables.insert(std::string(m.table));
    }
    std::vector<Model> joins;
    for (const Plugin& p : plugins()) {
        const size_t first = kinds.size();
        for (const auto& [name, about] : p.manifest["models"].items()) {
            if (built_in.contains(p.name)) throw std::runtime_error("plugin " + p.name + ": the program has types of its own under this name");
            kinds.push_back(read_kind(p, name, about));
        }
        std::set<std::string> paths, apis;
        for (size_t i = first; i < kinds.size(); ++i) {
            Kind& k = kinds[i];
            const std::string where = "plugin " + p.name + ": " + k.name;
            if (!k.hidden && (!paths.insert(k.path).second || !apis.insert(k.api).second)) throw std::runtime_error(where + ": another type has this path");
            if (!tables.insert(k.table).second) throw std::runtime_error(where + ": there is already a table " + k.table);
            for (const Own& f : k.fields) {
                if (!f.link() && !f.many()) continue;
                if (!target_of(f.to)) throw std::runtime_error(where + "." + f.name + ": there is no type " + f.to + " to link to");
                if (f.many() && !tables.insert(k.table + "_" + f.name).second) throw std::runtime_error(where + "." + f.name + ": there is already a table " + k.table + "_" + f.name);
            }
            for (const auto& [n, weight] : k.search)
                if (const Own& f = *k.field(n); f.link() && !target_of(f.to)->has("name")) throw std::runtime_error(where + ": search cannot look at " + n + ", which names things without a name");
            // The search box of the list: the fields of "search", else every text.
            const auto look = [&](const Own& f) { k.searched += (k.searched.empty() ? "" : " ") + f.name + (f.link() ? "__name" : ""); };
            for (const auto& [n, weight] : k.search)
                if (const Own& f = *k.field(n); f.link() || f.kind == "text" || f.kind == "slug" || f.kind == "choice") look(f);
            if (k.search.empty())
                for (const Own& f : k.fields)
                    if (f.kind == "text" || f.kind == "slug") look(f);
        }
        check_menu(p);
    }
    for (const Kind& k : kinds) {
        models.push_back(model_of(k));
        for (const Own& f : k.fields)
            if (f.many()) joins.push_back(join_of(k, f));
        if (k.hidden || k.search.empty()) continue;
        std::vector<SearchField> fields;
        std::vector<string_view> attributes;
        for (const auto& [n, weight] : k.search) fields.push_back({keep(n), weight});
        for (const std::string& n : k.columns)
            if (const Own* f = k.field(n); f && !f->many() && attributes.size() < 4 && std::ranges::none_of(k.search, [&](const auto& x) { return x.first == n; })) attributes.push_back(keep(n));
        indexes.push_back({keep(k.key), keep(k.plugin->manifest["title"].get<std::string>()), keep_all(std::move(fields)), keep_all(std::move(attributes))});
    }
    models.insert(models.end(), joins.begin(), joins.end());
}

void add_plugin_types(Json& root) {
    if (kinds.empty()) return;
    // Copies: adding entries moves what is there.
    const Json role = root["models"].at("ipam.role");
    const Json role_fields = root["serializers"].at(role["serializer"].get<size_t>())["fields"];
    const int first = int(root["serializers"].size());
    const auto serializer_of = [&](const Kind& k) { return first + 2 * int(std::ranges::find(kinds, k.key, &Kind::key) - kinds.begin()); };
    std::vector<Json> entries;
    std::vector<Json> serializers;
    for (const Kind& k : kinds) {
        std::vector<int> nested(k.fields.size(), -1);
        for (size_t i = 0; i < k.fields.size(); ++i) {
            const Own& f = k.fields[i];
            if (!f.link() && !f.many()) continue;
            if (const Kind* to = kind_of(f.to)) nested[i] = serializer_of(*to) + 1;
            else if (const auto at = root["models"].find(f.to); at != root["models"].end() && at->contains("nested_serializer") && (*at)["nested_serializer"].is_number()) nested[i] = (*at)["nested_serializer"];
            else throw std::runtime_error("plugin " + k.plugin->name + ": " + k.name + "." + f.name + ": the type " + f.to + " cannot be linked to");
        }
        Json api, brief;
        entries.push_back(model_spec(k, role, role_fields, serializer_of(k), nested, api, brief));
        serializers.push_back({{"class", k.table}, {"fields", std::move(api)}});
        serializers.push_back({{"class", k.table}, {"fields", std::move(brief)}});
    }
    // Every list of object types that has ipam.role gets the types with pages; object permissions get the private ones as well.
    const size_t permissions = root["models"].at("users.objectpermission")["serializer"];
    size_t n = 0;
    for (Json& serializer : root["serializers"]) {
        for (Json& def : serializer["fields"])
            if (def.contains("types") && std::ranges::find(def["types"], Json("ipam.role")) != def["types"].end())
                for (const Kind& k : kinds)
                    if (!k.hidden || (n == permissions && def["name"] == "object_types")) def["types"].push_back(k.key);
        ++n;
    }
    for (Json& s : serializers) root["serializers"].push_back(std::move(s));
    for (size_t i = 0; i < entries.size(); ++i) root["models"][kinds[i].key] = std::move(entries[i]);
}

void prepare_plugin_tables(Db& db) {
    if (kinds.empty()) return;
    Transaction t(db);
    const Json features = db.scalar("SELECT t.features FROM core_objecttype t JOIN django_content_type c ON c.id = t.contenttype_ptr_id WHERE c.app_label = 'ipam' AND c.model = 'role'");
    for (const Kind& k : kinds) {
        make_table(db, k);
        const Params name{k.plugin->name, k.name};
        Json id = db.scalar("SELECT id FROM django_content_type WHERE app_label = ?1 AND model = ?2", name);
        if (id.is_null()) id = db.insert("django_content_type", {{"app_label", k.plugin->name}, {"model", k.name}});
        db.query("INSERT INTO core_objecttype (contenttype_ptr_id, public, features) VALUES (?1, ?2, ?3) ON CONFLICT (contenttype_ptr_id) DO UPDATE SET public = ?2, features = ?3",
                 {id, k.hidden ? 0 : 1, k.hidden ? Json("[]") : features});
    }
    t.commit();
}

void add_plugin_import(Json& all) {
    if (kinds.empty()) return;
    const Json usual = all.at("ipam.role")["fields"];
    for (const Kind& k : kinds) {
        if (k.hidden) continue;
        Json fields = Json::object();
        for (const Own& f : k.fields) fields[f.name] = describe(f, -1).import;
        fields["tags"] = usual["tags"], fields["id"] = usual["id"];
        all[k.key] = {{"form", k.table}, {"fields", fields}};
    }
}

void add_plugin_bulk(Json& all) {
    if (kinds.empty()) return;
    const Json usual = all.at("ipam.role")["fields"];
    for (const Kind& k : kinds) {
        if (k.hidden) continue;
        Json fields = Json::object(), nullable = Json::array();
        for (const char* name : {"changelog_message", "add_tags", "remove_tags"}) fields[name] = usual[name];
        for (const Own& f : k.fields) {
            if (f.unique) continue;  // one value cannot go to several objects
            const Said s = describe(f, -1);
            if (f.many()) {
                for (const auto& [prefix, word] : {std::pair{"add_", "Add "}, {"remove_", "Remove "}}) {
                    Json d = s.bulk;
                    d["label"] = word + f.label;
                    fields[prefix + f.name] = d;
                }
                continue;
            }
            fields[f.name] = s.bulk;
            if (!f.required && f.kind != "boolean") nullable.push_back(f.name);
        }
        all[k.key] = {{"form", k.table}, {"fields", fields}, {"nullable", nullable}};
    }
}

void add_plugin_filter_forms(Json& models_of) {
    if (kinds.empty()) return;
    const Json usual = models_of.at("ipam.role")["fields"];
    for (const Kind& k : kinds) {
        if (k.hidden) continue;
        Json fields = Json::object(), items = Json::array();
        for (const char* name : {"q", "filter_id", "tag"}) fields[name] = usual[name];
        for (const Own& f : k.fields) {
            const Said s = describe(f, -1);
            if (s.filter_form.is_null()) continue;
            const std::string name = f.link() || f.many() ? f.name + "_id" : f.name;
            fields[name] = s.filter_form, items.push_back(name);
        }
        const Json sets = Json::array({{{"name", nullptr}, {"items", Json::array({"q", "filter_id", "tag"})}}, {{"name", upper(k.label)}, {"items", items}}});
        models_of[k.key] = {{"fields", fields}, {"fieldsets", sets}};
    }
}

std::span<const SearchIndex> plugin_search_indexes() { return indexes; }

string_view plugin_searched(string_view key) {
    const Kind* k = kind_of(key);
    return k ? string_view(k->searched) : string_view();
}

std::optional<std::string> plugin_display(Store& s, const Entry& e, const Json& row) {
    const Kind* k = kind_of(e.key);
    if (!k || k->display.empty()) return {};
    static thread_local int depth = 0;  // names that lead back to each other
    if (depth > 3) return {};
    struct Deeper { Deeper() { ++depth; } ~Deeper() { --depth; } } deeper;
    std::string out;
    bool said = false;
    for (size_t at = 0; at < k->display.size();) {
        const size_t open = k->display.find('{', at);
        out += k->display.substr(at, open - at);
        if (open == std::string::npos) break;
        const size_t close = k->display.find('}', open);
        const std::string name = k->display.substr(open + 1, close - open - 1);
        at = close + 1;
        const Own* f = k->field(name);
        std::string value;
        if (f && f->many()) {
            if (const auto r = s.related(e, row, name))
                for (const Json& x : r->rows) value += (value.empty() ? "" : ", ") + s.display(*r->entry, x);
        } else if (f && f->link()) {
            value = s.display(e, row, name);
        } else if (const auto v = row.find(name); v != row.end() && !v->is_null()) {
            if (f && f->kind == "choice") value = Store::label(e, name, *v);
            else if (f && f->kind == "boolean") value = *v != 0 ? "Yes" : "No";
            else value = v->is_string() ? v->get<std::string>() : v->dump();
        }
        said |= !value.empty();
        out += value;
    }
    if (!said) return {};
    return out;
}

std::string plugin_type_label(string_view key) {
    const Kind* k = kind_of(key);
    return k ? k->plugin->manifest["title"].get<std::string>() + ": " + upper(k->label) : std::string();
}

bool has_permission(const User& user, const Catalog& cat, string_view needs) {
    const size_t dot = needs.find('.'), under = needs.find('_', dot + 1);
    if (dot == string_view::npos || under == string_view::npos) return false;
    const Entry* e = cat.find(std::string(needs.substr(0, dot + 1)) + std::string(needs.substr(under + 1)));
    return e && user.can(needs.substr(dot + 1, under - dot - 1), *e);
}

}  // namespace nbx
