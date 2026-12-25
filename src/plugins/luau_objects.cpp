// The objects of the program, for plugin code: with the rights of the person who asks, and only the types the plugin may use.
// A private type of the plugin itself has no rights to ask for: only the plugin's code reaches it, and that code is the guard.
#include <lua.h>
#include <lualib.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <map>

#include "plugins/luau_internal.hpp"

namespace nbx::luau {
namespace {

constexpr std::int64_t most_rows = 50000;
constexpr string_view cable_end = "dcim.cabletermination";  // no rights of its own: those of its cable and its port

struct Use {  // a type as this plugin may use it
    const Entry& e;
    bool free;  // a private type of the calling plugin: no permissions
};

bool is_private(const Plugin& p, string_view model) {
    const auto models = p.manifest.find("models");
    if (models == p.manifest.end() || !models->is_object()) return false;
    const auto found = models->find(std::string(model));
    return found != models->end() && found->is_object() && found->value("private", Json()) == true;
}

// The type of a name, or a refusal. may: what plugin.yaml has to ask for, or null.
Use type_of(const Call& c, const std::string& key, const char* may) {
    const Entry* e = c.request->store.cat.find(key);
    const std::string app = key.substr(0, key.find('.')), model = key.substr(std::min(key.size(), app.size() + 1));
    const bool own = app == c.plugin.name;
    const Plugin* other = own ? nullptr : find_plugin(app);
    if (!e || (other && is_private(*other, model))) throw PluginError("there is no type " + key);
    if (off_limits(key) || (!own && e->serializer < 0)) throw PluginError(key + " is not for plugins");
    if (may && !own && !c.plugin.may(may, key)) throw PluginError(std::string("plugin.yaml does not list ") + key + " under may " + may);
    return {*e, own && is_private(c.plugin, model)};
}

// What a query selects as ids, as SQL inside another one.
std::string seen(Query& outer, const Store& s, const Entry& e) {
    const Query inner = s.visible(e);
    const std::string sql = inner.sql("o.\"" + std::string(e.pk->column) + "\"");
    std::string out;
    bool quoted = false;
    for (std::size_t i = 0; i < sql.size(); ++i) {
        if (sql[i] == '\'') quoted = !quoted;
        if (quoted || sql[i] != '?') {
            out += sql[i];
            continue;
        }
        std::size_t n = 0;
        while (i + 1 < sql.size() && sql[i + 1] >= '0' && sql[i + 1] <= '9') n = n * 10 + std::size_t(sql[++i] - '0');
        out += outer.param(inner.params().at(n - 1));
    }
    return out;
}

// The rows of a type the person may act on.
Query scope(const Store& s, const Use& t, const std::string& action = "view") {
    if (t.free) {
        Query q(s.cat, t.e);
        q.seen_by(s.db, s.viewer.id, s.viewer.superuser);
        return q;
    }
    if (t.e.key == cable_end) {
        if (action != "view") throw PluginError("cable ends can only be viewed; change the cable");
        Query q(s.cat, t.e);
        q.seen_by(s.db, s.viewer.id, s.viewer.superuser);
        if (s.viewer.superuser) return q;
        std::string ports;
        for (const char* key : {"dcim.interface", "dcim.frontport", "dcim.rearport", "dcim.consoleport", "dcim.consoleserverport", "dcim.powerport", "dcim.poweroutlet",
                                "dcim.powerfeed", "circuits.circuittermination"}) {
            const Entry& port = s.cat.at(key);
            const std::string ids = seen(q, s, port);
            ports += std::format("{}(o.termination_type_id = {} AND o.termination_id IN ({}))", ports.empty() ? "" : " OR ", port.content_type, ids);
        }
        q.where("o.cable_id IN (" + seen(q, s, s.cat.at("dcim.cable")) + ")");
        q.where("(" + ports + ")");
        return q;
    }
    Query q = s.visible(t.e);
    if (action != "view") s.viewer.restrict(q, action, t.e);
    return q;
}

void among(Query& q, string_view column, const Json& ids) {  // one parameter, however many
    q.where(std::format("o.\"{}\" IN (SELECT value FROM json_each({}))", column, q.param(ids.dump())));
}

std::map<std::int64_t, Json> load(const Store& s, const Use& t, const Json& ids) {
    std::map<std::int64_t, Json> out;
    if (ids.empty()) return out;
    Query q = scope(s, t);
    among(q, t.e.pk->column, ids);
    for (Json& row : q.select(s.db, "o.*")) {
        const std::int64_t id = row.at(std::string(t.e.pk->column)).get<std::int64_t>();
        out.emplace(id, std::move(row));
    }
    return out;
}

// --- fields ---

const Field* field_of(const Entry& e, string_view name) {
    if (name.starts_with("_") || secret_field(name) || name == "custom_field_data") return nullptr;
    const Field* f = find_field(*e.model, e.key == cable_end && name == "device" ? string_view("_device") : name);
    return f && f->type != Type::TreePath ? f : nullptr;
}

bool to_content_type(const Field& f) { return f.target == "contenttypes.contenttype" || f.target == "core.objecttype"; }

std::vector<std::string> all_fields_of(const Entry& e) {
    if (e.key == cable_end) return {"id", "cable", "cable_end", "termination_type", "termination_id", "device"};
    std::vector<std::string> out{"id", "display"};
    for (const Field& f : e.model->fields)
        if (&f != e.pk && f.name != "id" && field_of(e, f.name)) out.emplace_back(f.name);
    for (const ManyToMany& m : e.model->many_to_many)
        if (m.name != "tags" && !secret_field(m.name)) out.emplace_back(m.name);
    if (has_feature(e, "tags")) out.emplace_back("tags");
    if (find_field(*e.model, "custom_field_data")) out.emplace_back("custom_fields");
    return out;
}

// One field of each row into out[i][key]; a null row has none. given: the links of a change that is not saved yet.
void put(Store& s, const Entry& e, const std::vector<Json>& rows, const std::string& name, std::vector<Json>& out, const std::string& key,
         const std::map<std::string, Ids>* given = nullptr) {
    const std::string pk(e.pk->column);
    const auto each = [&](auto&& value) {
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (!rows[i].is_null()) out[i][key] = value(rows[i]);
    };
    const Field* f = field_of(e, name);
    const bool tags = name == "tags" && has_feature(e, "tags");
    if (name == "id") each([&](const Json& row) { return row.at(pk); });
    else if (name == "display") each([&](const Json& row) { return Json(s.display(e, row)); });
    else if (name == "custom_fields" && find_field(*e.model, "custom_field_data"))
        each([&](const Json& row) {  // those that are set
            const Json raw = row.value("custom_field_data", Json());
            Json all = raw.is_string() ? Json::parse(raw.get_ref<const std::string&>()) : raw;
            Json set = Json::object();
            for (auto& [k, v] : all.items())
                if (!v.is_null()) set[k] = std::move(v);
            return set;
        });
    else if (f) {
        const std::string column(f->column);
        each([&](const Json& row) -> Json {
            const Json raw = row.value(column, Json());
            if (!to_content_type(*f) || !raw.is_number_integer()) return Store::value(*f, raw);
            const Entry* type = s.cat.by_content_type(raw.get<std::int64_t>());
            return type ? Json(type->key) : Json();
        });
    } else if (const auto link = tags || std::ranges::any_of(e.model->many_to_many, [&](const ManyToMany& m) { return m.name == name; }) ? find_link(s.cat, e, name) : std::nullopt;
               link && link->kind == Link::Through && !secret_field(name)) {
        if (given && given->contains(name)) return each([&](const Json&) { return Json(given->at(name)); });
        Json ids = Json::array();
        for (const Json& row : rows)
            if (!row.is_null() && !row.value(pk, Json()).is_null()) ids.push_back(row.at(pk));
        std::map<std::int64_t, Json> found;
        const std::string sql = std::format("SELECT l.\"{0}\" AS k, l.\"{1}\" AS v FROM \"{2}\" l WHERE l.\"{0}\" IN (SELECT value FROM json_each(?1)){3} ORDER BY 1, 2", link->near,
                                            link->far, link->table, link->extra.empty() ? "" : " AND " + link->extra);
        if (!ids.empty())
            for (const Json& r : s.db.query(sql, {ids.dump()})) {
                Json& list = found[r["k"].get<std::int64_t>()];
                if (list.is_null()) list = Json::array();
                list.push_back(r["v"]);
            }
        each([&](const Json& row) {
            const auto mine = row.value(pk, Json()).is_null() ? found.end() : found.find(row.at(pk).get<std::int64_t>());
            return mine == found.end() ? Json::array() : mine->second;
        });
    } else throw PluginError(e.key + " has no field " + name);
}

// Puts the values of these names into out[i][prefix + name], for every row there is (a null row has none).
void fill(const Call& c, const Use& t, const std::vector<Json>& rows, const std::vector<std::string>& names, std::vector<Json>& out, const std::string& prefix, int depth) {
    Store& s = c.request->store;
    const Entry& e = t.e;
    std::map<std::string, std::vector<std::string>> follow;  // link -> the names behind it
    for (const std::string& name : names) {
        if (const auto dot = name.find('.'); dot != name.npos) follow[name.substr(0, dot)].push_back(name.substr(dot + 1));
        else put(s, e, rows, name, out, prefix + name);
    }
    for (const auto& [name, behind] : follow) {
        const Field* f = field_of(e, name);
        if (!f || f->target.empty() || to_content_type(*f)) throw PluginError(e.key + "." + name + " is not a link to one object");
        if (depth >= 4) throw PluginError("too many links in one field: " + prefix + name);
        const Use target = type_of(c, std::string(f->target), "view");
        const std::string column(f->column);
        Json ids = Json::array();
        for (const Json& row : rows)
            if (!row.is_null() && row.at(column).is_number_integer()) ids.push_back(row.at(column));
        const std::map<std::int64_t, Json> found = load(s, target, ids);
        std::vector<Json> next(rows.size());
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (rows[i].is_null() || !rows[i].at(column).is_number_integer()) continue;
            const auto there = found.find(rows[i].at(column).get<std::int64_t>());
            if (there != found.end()) next[i] = there->second;
        }
        fill(c, target, next, behind, out, prefix + name + ".", depth + 1);
    }
}

std::vector<Json> shown(const Call& c, const Use& t, const std::vector<Json>& rows, const std::vector<std::string>& names) {
    std::vector<Json> out(rows.size(), Json::object());
    fill(c, t, rows, names, out, "", 0);
    return out;
}

// --- filters ---

const Json* filter_def(const Entry& e, const std::string& name) {
    if (e.spec->contains("filters"))
        for (const Json& f : (*e.spec)["filters"])
            if (f[0] == name) return &f;
    return nullptr;
}

std::string filter_text(const std::string& name, const Json& v) {
    if (v.is_string()) {
        const std::string& s = v.get_ref<const std::string&>();
        if (s.find_first_not_of(" \t\r\n") == s.npos) throw PluginError("the filter " + name + " is given an empty text");  // the REST API would ignore it
        return s;
    }
    if (v.is_number_integer()) return std::to_string(v.get<std::int64_t>());
    if (v.is_number()) return std::format("{}", v.get<double>());
    if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
    if (v.is_null()) return "null";
    throw PluginError("the filter " + name + " takes texts, numbers and lists of them");
}

void apply(Query& q, const Entry& e, const Json& filter) {
    static const std::set<string_view> ignored{"limit", "offset", "ordering", "sort", "page", "per_page", "format", "brief", "fields", "omit", "embed", "exclude", "tableconfig_id"};
    if (!filter.is_object() && !filter.empty()) throw PluginError("filter takes names with values");
    Query::Args args;
    for (const auto& [name, value] : filter.items()) {
        const Json* def = filter_def(e, name);
        const bool other = name == "q" || name.starts_with("cf_") || name.starts_with("attr_") || name.ends_with("_after") || name.ends_with("_before");
        if (ignored.contains(name) || secret_field(name) || (!def && !other)) throw BadRequest("unknown filter: " + name);
        if (def && (*def)[1] == "DateTimeFromToRangeFilter") throw BadRequest("filter " + name + "_after or " + name + "_before instead of " + name);
        const bool list = value.is_array() || (value.is_object() && value.empty());
        if (list && value.empty()) {  // none of nothing: no rows, not all of them
            q.where("0");
            continue;
        }
        if (value.is_object()) throw PluginError("the filter " + name + " takes texts, numbers and lists of them");
        if (!list) {
            args.push_back({name, filter_text(name, value)});
            continue;
        }
        // Thousands of ids: a filter that just compares a column of ours takes them as one parameter.
        if (value.size() > 100 && def && (*def)[3] == "exact" && !(*def)[4].get<bool>() && (*def)[5].is_null() && (*def)[1] != "TreeNodeMultipleChoiceFilter" &&
            std::ranges::all_of(value, [](const Json& v) { return v.is_number_integer(); })) {
            const std::string path = (*def)[2];
            const auto f = std::ranges::find_if(e.model->fields, [&](const Field& x) { return x.column == path; });
            if (f != e.model->fields.end() && (f->type == Type::Id || f->type == Type::Integer || f->type == Type::ForeignKey || f->type == Type::OneToOne)) {
                among(q, f->column, value);
                continue;
            }
        }
        if (value.size() > 10000) throw PluginError("the filter " + name + " takes at most 10,000 values");
        for (const Json& v : value) args.push_back({name, filter_text(name, v)});
    }
    q.filter(args);
}

// --- arguments ---

Call& inside(lua_State* L) {
    Call& c = of(L);
    if (!c.inside || !c.request) luaL_error(L, "objects can only be used inside a function, not at the top of the file");
    return c;
}

Json argument(lua_State* L, int at) {
    std::string wrong;
    try {
        Reading r;
        return to_json(L, at, r);
    } catch (const std::runtime_error& e) { wrong = e.what(); }
    luaL_argerror(L, at, wrong.c_str());
}

std::int64_t id_argument(lua_State* L, int at) {
    const double n = luaL_checknumber(L, at);
    if (!(n >= 0 && n <= 9007199254740992.0 && n == std::floor(n))) luaL_argerror(L, at, "an id is a whole number");
    return std::int64_t(n);
}

std::int64_t whole_option(const Json& options, const char* name, std::int64_t fallback) {
    const auto found = options.find(name);
    if (found == options.end()) return fallback;
    if (!found->is_number_integer() || found->get<std::int64_t>() < 0) throw PluginError(std::string(name) + " is a whole number");
    return found->get<std::int64_t>();
}

std::vector<std::string> texts(const Json& list, const char* what) {
    std::vector<std::string> out;
    if (list.is_object() && list.empty()) return out;
    if (!list.is_array()) throw PluginError(std::string(what) + " is a list of names");
    for (const Json& v : list) {
        if (!v.is_string()) throw PluginError(std::string(what) + " is a list of names");
        out.push_back(v.get<std::string>());
    }
    return out;
}

// --- reading ---

int nbx_get(lua_State* L) {
    Call& c = inside(L);
    const std::string key = luaL_checkstring(L, 1);
    const std::int64_t id = id_argument(L, 2);
    Json row;
    work(L, [&] {
        const Use t = type_of(c, key, "view");
        const auto found = load(c.request->store, t, Json::array({id}));
        if (found.empty()) return;
        row = shown(c, t, {found.begin()->second}, all_fields_of(t.e)).at(0);
    });
    if (row.is_null()) lua_pushnil(L);
    else push(L, row, true);
    return 1;
}

int nbx_count(lua_State* L) {
    Call& c = inside(L);
    const std::string key = luaL_checkstring(L, 1);
    const Json filter = lua_isnoneornil(L, 2) ? Json::object() : argument(L, 2);
    std::int64_t count = 0;
    work(L, [&] {
        const Use t = type_of(c, key, "view");
        Query q = scope(c.request->store, t);
        apply(q, t.e, filter);
        count = q.count(c.request->store.db);
    });
    lua_pushnumber(L, double(count));
    return 1;
}

int nbx_list(lua_State* L) {
    Call& c = inside(L);
    const std::string key = luaL_checkstring(L, 1);
    const Json options = lua_isnoneornil(L, 2) ? Json::object() : argument(L, 2);
    std::vector<Json> out;
    work(L, [&] {
        static const std::set<string_view> known{"filter", "fields", "order", "limit", "offset", "action"};
        if (!options.is_object() && !options.empty()) throw PluginError("the options of nbx.list are names with values");
        for (const auto& [name, value] : options.items())
            if (!known.contains(name)) throw PluginError("nbx.list does not know " + name);
        const std::string action = options.value("action", "view");
        if (action != "view" && action != "add" && action != "change" && action != "delete") throw PluginError("an action is view, add, change or delete");
        const Use t = type_of(c, key, "view");
        Store& s = c.request->store;
        Query q = scope(s, t, action);
        if (const auto filter = options.find("filter"); filter != options.end()) apply(q, t.e, *filter);
        if (const auto order = options.find("order"); order != options.end()) {
            std::string all;
            for (const std::string& term : order->is_string() ? std::vector{order->get<std::string>()} : texts(*order, "order")) {
                const string_view name = string_view(term).substr(term.starts_with('-') ? 1 : 0);
                if (name.empty() || name.contains(',') || name.contains("__") || name.contains('.') || name.starts_with("_") || secret_field(name)) throw PluginError("cannot order by " + term);
                all += (all.empty() ? "" : ",") + term;
            }
            q.order(all);
        }
        const std::int64_t limit = whole_option(options, "limit", -1), offset = whole_option(options, "offset", 0);
        const std::int64_t most = limit < 0 ? most_rows + 1 : std::min(limit, most_rows + 1);
        const std::vector<Json> rows = q.rows(s.db, most, offset);
        if (std::int64_t(rows.size()) > most_rows) throw PluginError("more than 50,000 rows: give a limit and an offset");
        const auto fields = options.find("fields");
        out = shown(c, t, rows, fields == options.end() ? all_fields_of(t.e) : texts(*fields, "fields"));
    });
    luaL_checkstack(L, 4, "too many rows");
    lua_createtable(L, int(out.size()), 0);
    int n = 0;
    for (const Json& row : out) push(L, row, true, 1), lua_rawseti(L, -2, ++n);
    mark_list(L);
    return 1;
}

// --- cable paths ---

int nbx_paths(lua_State* L) {
    Call& c = inside(L);
    const std::string key = luaL_checkstring(L, 1);
    const Json asked = argument(L, 2);
    std::map<std::int64_t, std::vector<std::pair<std::string, std::int64_t>>> ends;
    work(L, [&] {
        if (!(asked.is_array() || asked.empty()) || !std::ranges::all_of(asked, [](const Json& v) { return v.is_number_integer(); })) throw PluginError("nbx.paths takes a list of ids");
        const Use t = type_of(c, key, "view");
        if (!find_field(*t.e.model, "_path")) throw PluginError(key + " has no cable paths");
        if (asked.empty()) return;
        Store& s = c.request->store;
        Query from = scope(s, t);
        among(from, t.e.pk->column, asked);
        std::map<std::int64_t, std::vector<std::int64_t>> starts;  // path -> the objects asked about
        Json paths = Json::array();
        for (const Json& r : from.select(s.db, std::format("o.\"{}\" AS id, o._path_id AS path", t.e.pk->column)))
            if (!r["path"].is_null()) starts[r["path"].get<std::int64_t>()].push_back(r["id"].get<std::int64_t>()), paths.push_back(r["path"]);
        std::map<std::int64_t, std::vector<std::pair<std::int64_t, std::int64_t>>> last;  // path -> (content type, id)
        std::map<std::int64_t, Json> wanted;                                             // content type -> ids
        for (const Json& r : s.db.query("SELECT id, path FROM dcim_cablepath WHERE is_complete = 1 AND id IN (SELECT value FROM json_each(?1))", {paths.dump()})) {
            const Json steps = Json::parse(r["path"].get_ref<const std::string&>());
            if (steps.empty()) continue;
            for (const Json& node : steps.back()) {
                const std::string text = node;
                const auto cut = text.find(':');
                const std::int64_t type = std::stoll(text.substr(0, cut)), id = std::stoll(text.substr(cut + 1));
                last[r["id"].get<std::int64_t>()].push_back({type, id});
                if (Json& ids = wanted[type]; ids.is_null()) ids = Json::array({id});
                else ids.push_back(id);
            }
        }
        std::map<std::pair<std::int64_t, std::int64_t>, std::string> visible;  // (content type, id) -> type
        for (const auto& [type, ids] : wanted) {
            const Entry* e = s.cat.by_content_type(type);
            if (!e || off_limits(e->key) || !c.plugin.may("view", e->key)) continue;
            const Use end = type_of(c, e->key, "view");
            for (const auto& [id, row] : load(s, end, ids)) visible.emplace(std::pair(type, id), e->key);
        }
        for (const auto& [path, objects] : starts)
            for (const auto& node : last[path])
                if (const auto seen_end = visible.find(node); seen_end != visible.end())
                    for (const std::int64_t id : objects) ends[id].push_back({seen_end->second, node.second});
    });
    luaL_checkstack(L, 6, "too many paths");
    lua_createtable(L, 0, int(ends.size()));
    for (const auto& [id, list] : ends) {
        lua_createtable(L, int(list.size()), 0);
        int n = 0;
        for (const auto& [type, end] : list) {
            lua_createtable(L, 0, 2);
            push_text(L, type), lua_setfield(L, -2, "type");
            lua_pushnumber(L, double(end)), lua_setfield(L, -2, "id");
            lua_rawseti(L, -2, ++n);
        }
        mark_list(L);
        lua_rawseti(L, -2, int(id));
    }
    return 1;
}

// --- writing ---

// The writer for one change of an object of this type: a private type of the plugin needs no permission, for this change only.
class Change {
public:
    Change(const Call& c, const Use& t) : w(*checked(c, t)), deferred(std::exchange(w.defer_check, false)) {  // a bulk request checks only its own objects
        if (t.free) w.unchecked = &t.e;
    }
    ~Change() { w.defer_check = deferred, w.unchecked = nullptr; }
    Change(const Change&) = delete;
    Change& operator=(const Change&) = delete;
    Writer& w;

private:
    static Writer* checked(const Call& c, const Use& t) {
        if (!c.request->writer) throw PluginError("this call may not change anything: only a request that sends data may");
        if (t.e.key == cable_end) throw PluginError("cable ends are changed through their cable");
        if (t.free && !c.request->writer->s.viewer.id) denied();
        return c.request->writer;
    }
    bool deferred;
};

// An empty table says nothing about being a list; for the fields that take one it is.
Json input_for(const Entry& e, Json input) {
    if (input.empty()) return Json::object();
    if (!input.is_object()) throw PluginError("the values of an object are names with values");
    for (auto& [name, value] : input.items()) {
        const bool list = name == "tags" || std::ranges::any_of(e.model->many_to_many, [&](const ManyToMany& m) { return m.name == name; });
        if (list && value.is_object() && value.empty()) value = Json::array();
    }
    return input;
}

int nbx_create(lua_State* L) {
    Call& c = inside(L);
    const std::string key = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    const Json input = argument(L, 2);
    std::int64_t id = 0;
    work(L, [&] {
        const Use t = type_of(c, key, "add");
        const Json values = input_for(t.e, input);
        Change change(c, t);
        id = change.w.create(t.e, values);
    });
    lua_pushnumber(L, double(id));
    return 1;
}

int nbx_update(lua_State* L) {
    Call& c = inside(L);
    const std::string key = luaL_checkstring(L, 1);
    const std::int64_t id = id_argument(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    const Json input = argument(L, 3);
    work(L, [&] {
        const Use t = type_of(c, key, "change");
        const Json values = input_for(t.e, input);
        Change change(c, t);
        change.w.update(t.e, id, values, true);
    });
    return 0;
}

int nbx_delete(lua_State* L) {
    Call& c = inside(L);
    const std::string key = luaL_checkstring(L, 1);
    const std::int64_t id = id_argument(L, 2);
    work(L, [&] {
        const Use t = type_of(c, key, "delete");
        Change change(c, t);
        change.w.remove(t.e, id);
    });
    return 0;
}

// --- the rest ---

int nbx_can(lua_State* L) {  // what the person really may, also for private types
    Call& c = inside(L);
    const std::string action = luaL_checkstring(L, 1), key = luaL_checkstring(L, 2);
    if (action != "view" && action != "add" && action != "change" && action != "delete") luaL_argerror(L, 1, "view, add, change or delete");
    bool can = false;
    work(L, [&] {
        const Store& s = c.request->store;
        const Use t = type_of(c, key, nullptr);
        can = s.viewer.can(action, t.e.key == cable_end ? s.cat.at("dcim.cable") : t.e);
    });
    lua_pushboolean(L, can);
    return 1;
}

int nbx_href(lua_State* L) {
    Call& c = inside(L);
    const std::string key = luaL_checkstring(L, 1);
    const std::int64_t id = id_argument(L, 2);
    std::string href;
    work(L, [&] {
        const Use t = type_of(c, key, nullptr);
        if (!t.free && !t.e.list_path.empty()) href = t.e.list_path + std::to_string(id) + "/";
    });
    if (href.empty()) lua_pushnil(L);
    else push_text(L, href);
    return 1;
}

}  // namespace

void open_objects(lua_State* L) {
    for (const auto& [name, f] : {std::pair<const char*, lua_CFunction>{"get", nbx_get}, {"count", nbx_count}, {"list", nbx_list}, {"paths", nbx_paths},
                                  {"create", nbx_create}, {"update", nbx_update}, {"delete", nbx_delete}, {"can", nbx_can}, {"href", nbx_href}})
        lua_pushcfunction(L, f, name), lua_setfield(L, -2, name);
}

}  // namespace nbx::luau

namespace nbx {

Json object_of(Store& s, const Entry& e, const Json& row, const std::map<std::string, Ids>* given) {
    const bool saved = !row.value(std::string(e.pk->column), Json()).is_null();
    std::vector<Json> out(1, Json::object());
    for (const std::string& name : luau::all_fields_of(e))
        if (saved || (name != "id" && name != "display")) luau::put(s, e, {row}, name, out, name, given);
    return out[0];
}

}  // namespace nbx
