#include "core/write.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <ranges>
#include <regex>

#include "core/ip.hpp"

namespace nbx {
namespace {

std::string q(string_view name) { return "\"" + std::string(name) + "\""; }

bool empty_value(const Json& v) { return v.is_null() || v == "" || (v.is_structured() && v.empty()); }

std::string node_path(const Json& id) {
    const std::string n = id.dump();
    return std::string(19 - n.size(), '0') + n;
}

std::string fixed(const Json& v, int places) {
    return v.is_number() ? std::format("{:.{}f}", v.get<double>(), places) : v.get<std::string>();
}

// CREATE UNIQUE INDEX "name" ON "table" (expr, ...) [WHERE condition]
struct UniqueIndex { std::string name, where; std::vector<std::string> exprs; };
std::vector<UniqueIndex> unique_indexes(Db& db, string_view table) {
    std::vector<UniqueIndex> out;
    for (const Json& r : db.query("SELECT name, sql FROM sqlite_master WHERE type = 'index' AND tbl_name = ?1 AND sql LIKE 'CREATE UNIQUE%' ORDER BY rowid", {std::string(table)})) {
        const std::string sql = r["sql"];
        UniqueIndex u{r["name"], "1", {}};
        size_t i = sql.find('(') + 1, start = i;
        for (int depth = 1; depth; ++i) {
            const char c = sql[i];
            if (c == '(') ++depth;
            if (c == ')') --depth;
            if ((c == ',' && depth == 1) || !depth) u.exprs.push_back(sql.substr(start, i - start)), start = i + 1;
        }
        if (const auto w = sql.find("WHERE ", i); w != std::string::npos) u.where = sql.substr(w + 6);
        out.push_back(std::move(u));
    }
    return out;
}

const std::map<std::string, const char*>& related_field() {  // whose change log also shows a change
    static const std::map<std::string, const char*> all{
        {"circuits.circuittermination", "circuit"}, {"circuits.virtualcircuittermination", "virtual_circuit"}, {"dcim.rackreservation", "rack"}, {"dcim.cabletermination", "termination"},
        {"ipam.vlantranslationrule", "policy"}, {"ipam.ipaddress", "assigned_object"}, {"tenancy.contactassignment", "object"}, {"vpn.tunneltermination", "tunnel"},
        {"extras.imageattachment", "parent"}, {"virtualization.vminterface", "virtual_machine"}, {"virtualization.virtualdisk", "virtual_machine"}};
    return all;
}

// Weights in grams, lengths in metres, diameters in millimetres and flows in litres per minute, for sorting and filtering.
void normalize_units(Object& o) {
    struct Measure { const char *value, *unit, *normal; bool zero_counts, clears_unit; };
    static const Measure all[]{{"weight", "weight_unit", "_abs_weight", false, false}, {"max_weight", "weight_unit", "_abs_max_weight", false, false}, {"distance", "distance_unit", "_abs_distance", true, true},
                               {"length", "length_unit", "_abs_length", true, true}, {"diameter", "diameter_unit", "_abs_diameter", true, true}, {"max_flow", "max_flow_unit", "_abs_max_flow", true, true}};
    static const std::map<std::string, double> factor{{"kg", 1000}, {"g", 1}, {"lb", 453.592}, {"oz", 28.3495}, {"km", 1000}, {"m", 1}, {"cm", 0.01}, {"mi", 1609.344}, {"ft", 0.3048}, {"in", 0.0254},
                                                      {"mm", 1}, {"lpm", 1}, {"m3ph", 1000.0 / 60}, {"gpm", 3.785411784}};
    for (const Measure& m : all) {
        if (!o.has(m.normal) || !o.has(m.value)) continue;
        const Json &v = o[m.value], &unit = o[m.unit];
        if (m.clears_unit && v.is_null()) o[m.unit] = nullptr;
        if (v.is_null() || empty_value(unit) || (!m.zero_counts && v == 0)) { o[m.normal] = nullptr; continue; }
        const std::string u = unit;
        double by = factor.at(u);
        if (std::string_view(m.value) == "diameter") by = u == "cm" ? 10 : u == "in" ? 25.4 : 1;
        const double n = v.get<double>() * by;
        if (std::string_view(m.unit) == "weight_unit") o[m.normal] = std::int64_t(n + 1e-9);
        else {
            const double r = std::nearbyint(n * 1e4) / 1e4;
            o[m.normal] = r == std::trunc(r) ? Json(std::int64_t(r)) : Json(r);
        }
    }
}

}  // namespace

void invalid(const std::string& field, const std::string& message) { throw Rejected(400, {{field, {message}}}); }
void refuse(const std::string& message) { throw Rejected(400, {{"detail", message}}); }

ClassValidator class_validator;
PluginHooks plugin_hooks;
void denied(const std::string& message) { throw Rejected(403, {{"detail", message}}); }

bool Object::truthy(const char* column) const {
    const Json& v = row.at(column);
    return !empty_value(v) && v != 0 && v != 0.0;
}

std::string python_text(const Json& v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_null()) return "None";
    if (v.is_boolean()) return v.get<bool>() ? "True" : "False";
    if (v.is_binary()) return ip_text(v);
    if (v.is_structured()) {
        const auto quoted = [](const Json& x) { return x.is_string() ? "'" + x.get<std::string>() + "'" : python_text(x); };
        std::string out;
        for (const auto& [k, x] : v.items()) out += (out.empty() ? "" : ", ") + (v.is_object() ? "'" + k + "': " : "") + quoted(x);
        return v.is_object() ? "{" + out + "}" : "[" + out + "]";
    }
    return v.dump();
}

Json to_stored(const Field& f, const Json& v) {
    if (v.is_null()) return v;
    switch (f.type) {
        case Type::Boolean: return v.is_boolean() ? Json(v.get<bool>() ? 1 : 0) : v;
        case Type::Json: case Type::Array: return v.dump();
        case Type::IpAddress: case Type::IpNetwork: return v.is_string() ? ip_parse(v).value_or(Json()) : v;
        case Type::Decimal: return v.is_string() ? Json(std::stod(v.get<std::string>())) : v;
        default: return v;
    }
}

Object Writer::blank(const Entry& e) const {
    Object o{.e = &e, .row = Json::object(), .stored = {}, .snapshot = {}, .many = {}};
    for (const Field& f : e.model->fields) {
        Json v;
        if (!f.default_json.empty()) v = to_stored(f, Json::parse(f.default_json));
        else if (f.name == "environment_params") v = "{}";
        else if (e.key == "ipam.vlangroup" && f.name == "vid_ranges") v = "[[1,4094]]";
        else if (e.key == "dcim.powerfeed" && f.name == "voltage") v = s.config.at("POWERFEED_DEFAULT_VOLTAGE");
        else if (e.key == "dcim.powerfeed" && f.name == "amperage") v = s.config.at("POWERFEED_DEFAULT_AMPERAGE");
        else if (e.key == "dcim.powerfeed" && f.name == "max_utilization") v = s.config.at("POWERFEED_DEFAULT_MAX_UTILIZATION");
        else if (f.has(Null) || &f == e.pk) v = nullptr;
        else if (f.type == Type::Text || f.type == Type::Slug) v = "";
        else if (f.type == Type::Json) v = "{}";
        else if (f.type == Type::Array) v = "[]";
        o.row[std::string(f.column)] = v;
    }
    return o;
}

Object Writer::load(const Entry& e, const Json& id) {
    const Json row = s.get(e, id);
    if (row.is_null()) throw Rejected(404, {{"detail", "Not found."}});
    Object o{.e = &e, .row = row, .stored = row, .snapshot = {}, .many = {}};
    if (has_feature(e, "change_logging")) o.snapshot = change_data(e, row);
    return o;
}

// --- permissions ---

void Writer::check_allowed(const Entry& e, const Json& id, string_view action) {
    if (s.allowed(e, id, action).is_null()) denied();
}

// --- the change log ---

// Django's serialised form: decimals as text, arrays as JSON text, relations as ids, tags by name.
Json Writer::change_data(const Entry& e, const Json& row) {
    Json out = Json::object();
    for (const Field& f : e.model->fields) {
        if (&f == e.pk || f.name == "last_updated" || f.name.starts_with("_config_context")) continue;
        const Json& raw = row.at(std::string(f.column));
        Json v = Store::value(f, raw);
        if (!raw.is_null()) {
            if (f.type == Type::Decimal) v = fixed(raw, f.decimal_places);
            else if (f.type == Type::DateTime) {  // milliseconds
                const std::string t = raw;
                v = t.substr(0, 20) == t.substr(0, 19) + "." && t.substr(20, 6) == "000000" ? t.substr(0, 19) + "Z" : t.substr(0, 23) + "Z";
            } else if (f.type == Type::Array && e.key != "dcim.rackreservation" && !f.name.ends_with("positions")) {
                Json items = Json::array();
                for (const Json& x : v) items.push_back(x.is_array() && x.size() == 2 && x[0].is_number() && f.name.ends_with("ranges")
                                                             ? Json(Json{{"bounds", "[)"}, {"lower", x[0].dump()}, {"upper", std::to_string(x[1].get<std::int64_t>() + 1)}}.dump())
                                                         : x.is_string() ? x : x.is_structured() ? Json(x.dump()) : Json(python_text(x)));
                v = items.dump();
            }
        }
        out[f.name == "custom_field_data" ? "custom_fields" : std::string(f.name)] = v;
    }
    const Json id = Store::id(e, row);
    for (const ManyToMany& m : e.model->many_to_many) {
        if (m.name == "tags" && has_feature(e, "tags")) continue;
        const auto r = s.related(e, row, m.name);
        if (!r) continue;
        Json ids = Json::array();
        for (const Json& x : r->rows) ids.push_back(Store::id(*r->entry, x));
        out[std::string(m.name)] = ids;
    }
    if (e.key == "dcim.cable")
        for (const auto& [name, side] : {std::pair{"a_terminations", "A"}, {"b_terminations", "B"}}) {
            out[name] = Json::array();
            for (const Json& r : db.query("SELECT id FROM dcim_cabletermination WHERE cable_id = ?1 AND cable_end = ?2 ORDER BY id", {id, side})) out[name].push_back(r["id"]);
        }
    if (has_feature(e, "tags")) {
        Json names = Json::array();
        if (!id.is_null())
            for (const Json& t : db.query("SELECT t.name FROM extras_taggeditem i JOIN extras_tag t ON t.id = i.tag_id WHERE i.content_type_id = ?1 AND i.object_id = ?2 ORDER BY t.name", {e.content_type, id}))
                names.push_back(t["name"]);
        out["tags"] = names;
    }
    return out;
}

// Passwords and secret keys of data sources do not belong into the change log.
static void censor(const Entry& e, Json& before, Json& after) {
    if (e.key != "core.datasource") return;
    for (const char* name : {"password", "aws_secret_access_key"}) {
        const auto secret = [name](Json& of) -> Json* {
            if (!of.is_object() || !of.contains("parameters")) return nullptr;
            Json& p = of["parameters"];
            return p.is_object() && p.contains(name) && p[name].is_string() && p[name] != "" ? &p[name] : nullptr;
        };
        Json *was = secret(before), *is = secret(after);
        if (is) *is = was && *was == *is ? "********" : "***CHANGED***";
        if (was) *was = "********";
    }
}

// An object that takes its content from a file needs none of its own.
static Json with_file_content(const Entry& e, Json input) {
    if (!has_feature(e, "synced_data") || !input.is_object() || input.value("data_file", Json()).is_null() || input["data_file"] == "") return input;
    const auto lacking = [&](const char* name) { return !input.contains(name) || input[name].is_null() || input[name] == ""; };
    if (find_field(*e.model, "template_code")) { if (lacking("template_code")) input["template_code"] = "-"; }
    else if (e.key == "extras.configcontext" && (lacking("data") || input["data"].empty())) input["data"] = {{"-", nullptr}};
    return input;
}

void Writer::log(Object& o, const char* action) {
    const Entry& e = *o.e;
    if (!has_feature(e, "change_logging")) return;
    const bool deleting = std::string_view(action) == "delete";
    Json after = deleting ? Json() : change_data(e, o.row), before = o.snapshot;
    if (!deleting && before == after) return;
    censor(e, before, after);
    Json type, id;
    const char* relation = nullptr;
    if (const auto it = related_field().find(e.key); it != related_field().end()) relation = it->second;
    else if (e.key.ends_with("template") && e.key != "dcim.configtemplate" && o.has("device_type_id")) relation = o.has("module_type_id") && o["device_type_id"].is_null() ? "module_type" : "device_type";
    else if (e.key.starts_with("dcim.") && o.has("_site_id") && o.has("device_id")) relation = "device";
    if (relation)
        if (const auto r = s.related(e, o.row, relation, 1); r && !r->rows.empty()) type = r->entry->content_type, id = Store::id(*r->entry, r->rows[0]);
    std::string repr = s.display(e, o.row);
    if (repr.size() > 200) {
        repr.resize(200);
        while (!repr.empty() && (repr.back() & 0xC0) == 0x80) repr.pop_back();
        if (!repr.empty() && (repr.back() & 0x80)) repr.pop_back();
    }
    const auto text = [](const Json& v) { return v.is_null() ? v : Json(v.dump(-1, ' ', false, Json::error_handler_t::replace)); };
    logged_[{e.key, o.id().get<std::int64_t>()}] = db.insert("core_objectchange", {
        {"time", now_text()}, {"user_id", actor.user.id ? Json(actor.user.id) : Json()}, {"user_name", actor.user.name}, {"request_id", actor.request}, {"action", action},
        {"changed_object_type_id", e.content_type}, {"changed_object_id", o.id()}, {"related_object_type_id", type}, {"related_object_id", id}, {"object_repr", repr},
        {"message", actor.message}, {"prechange_data", text(before)}, {"postchange_data", text(after)}});
}

void Writer::notify(const Object& o, const char* event) {
    if (!has_feature(*o.e, "notifications")) return;
    const Params object{o.e->content_type, o.id()};
    const auto users = db.query("SELECT user_id FROM extras_subscription WHERE object_type_id = ?1 AND object_id = ?2 ORDER BY id", object);
    for (const Json& u : users) {
        db.query("DELETE FROM extras_notification WHERE object_type_id = ?1 AND object_id = ?2 AND user_id = ?3", {object[0], object[1], u["user_id"]});
        db.insert("extras_notification", {{"created", now_text()}, {"read", nullptr}, {"user_id", u["user_id"]}, {"object_type_id", object[0]}, {"object_id", object[1]},
                                          {"object_repr", s.display(*o.e, o.row).substr(0, 200)}, {"event_type", event}});
    }
}

// --- checks ---

void Writer::unique_checks(const Object& o, Json& errors, const std::set<std::string>& skip) {
    const Entry& e = *o.e;
    const auto conflict = [&](const std::string& condition, Params params) {
        std::string sql = "SELECT 1 FROM " + q(e.model->table) + " WHERE " + condition;
        if (!o.adding()) params.push_back(o.id()), sql += " AND " + q(e.pk->column) + " <> ?" + std::to_string(params.size());
        return !db.scalar(sql + " LIMIT 1", params).is_null();
    };
    for (const Field& f : e.model->fields) {
        if (!f.has(Unique) || &f == e.pk || skip.contains(std::string(f.name))) continue;
        const Json& v = o.row.at(std::string(f.column));
        if (v.is_null() || !conflict(q(f.column) + " = ?1", {v})) continue;
        std::string message = e.spec->contains("unique") ? (*e.spec)["unique"].value(std::string(f.name), "") : "";
        if (message.starts_with("['") || message.starts_with("[\"")) message = message.substr(2, message.size() - 4);
        errors[std::string(f.name)].push_back(message.empty() ? "This value is already in use." : message);
    }
    const auto indexes = unique_indexes(db, e.model->table);
    if (indexes.empty()) return;
    std::string given;  // the new row as a one-line table, so index expressions can be worked out on it
    Params values;
    for (const auto& [k, v] : o.row.items()) values.push_back(v), given += (given.empty() ? "?" : ", ?") + std::to_string(values.size()) + " AS " + q(k);
    for (const UniqueIndex& u : indexes) {
        std::string columns, condition = "(" + u.where + ")";
        Json keys = Json::array();
        bool skipped = false;
        for (const Field& f : e.model->fields)
            if (std::ranges::any_of(u.exprs, [&](const std::string& x) { return x.contains(q(f.column)); })) {
                keys.push_back(f.name);
                skipped |= skip.contains(std::string(f.name));
            }
        if (skipped) continue;
        for (size_t i = 0; i < u.exprs.size(); ++i) columns += u.exprs[i] + " AS k" + std::to_string(i) + ", ", condition += " AND " + u.exprs[i] + " = ?" + std::to_string(i + 1);
        const Json key = db.query("WITH n AS (SELECT " + given + ") SELECT " + columns + "(" + u.where + ") AS applies FROM n", values).at(0);
        if (key["applies"].is_null() || key["applies"] == 0) continue;
        Params params;
        bool null = false;
        for (size_t i = 0; i < u.exprs.size(); ++i) params.push_back(key["k" + std::to_string(i)]), null |= params.back().is_null();
        if (null || !conflict(condition, params)) continue;
        std::string message = "Constraint “" + u.name + "” is violated.";
        if (e.spec->contains("constraints"))
            for (const Json& c : (*e.spec)["constraints"])
                if (c["name"] == u.name && c["message"].is_string()) message = c["message"];
        errors[keys.size() == 1 && u.exprs.size() == 1 && u.exprs[0].starts_with('"') ? keys[0].get<std::string>() : all_fields].push_back(message);
    }
}

Json custom_field_error(Store& s, const Json& f, const Json& v) {
    const std::string type = f["type"], shown = python_text(v);
    if (empty_value(v) && !v.is_structured()) return f["required"] == 1 ? Json("Required field cannot be empty.") : Json();
    const auto matches = [&]() -> Json {
        const std::string pattern = f["validation_regex"];
        if (!pattern.empty() && s.db.scalar("SELECT regex(?1, ?2)", {"^(?:" + pattern + ")", v}) != 1) return "Value must match regex '" + pattern + "'";
        return nullptr;
    };
    const auto within = [&]() -> Json {
        const Json &low = f["validation_minimum"], &high = f["validation_maximum"];
        if (!low.is_null() && v.get<double>() < low.get<double>()) return "Value must be at least " + python_text(low);
        if (!high.is_null() && v.get<double>() > high.get<double>()) return "Value must not exceed " + python_text(high);
        return nullptr;
    };
    if (type == "text" || type == "longtext" || type == "url") {
        if (!v.is_string()) return "Value must be a string.";
        if (type == "url") {
            static const std::set<std::string> schemes{"file", "ftp", "ftps", "http", "https", "irc", "mailto", "sftp", "ssh", "tel", "telnet", "tftp", "vnc", "xmpp"};
            const std::string url = v;
            const auto colon = url.find(':');
            std::string scheme = url.substr(0, colon == std::string::npos ? 0 : colon);
            std::ranges::transform(scheme, scheme.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            if (!scheme.empty() && !scheme.contains('/') && !schemes.contains(scheme)) return "URLs must use a scheme permitted by ALLOWED_URL_SCHEMES.";
        }
        return matches();
    }
    if (type == "integer") return v.is_number_integer() ? within() : Json("Value must be an integer.");
    if (type == "decimal") return v.is_number() ? within() : Json("Value must be a decimal.");
    if (type == "boolean") return v.is_boolean() || v == 0 || v == 1 ? Json() : Json("Value must be true or false.");
    if (type == "date" || type == "datetime") {
        static const std::regex day(R"(\d{4}-(0[1-9]|1[0-2])-(0[1-9]|[12]\d|3[01]))"), moment(R"(\d{4}-(0[1-9]|1[0-2])-(0[1-9]|[12]\d|3[01])([T ]([01]\d|2[0-3]):[0-5]\d(:[0-5]\d(\.\d+)?)?(Z|[+-]\d\d:?\d\d)?)?)");
        const bool ok = v.is_string() && regex_fits(v.get_ref<const std::string&>(), type == "date" ? day : moment);
        return ok ? Json() : Json(type == "date" ? "Date values must be in ISO 8601 format (YYYY-MM-DD)." : "Date and time values must be in ISO 8601 format (YYYY-MM-DD HH:MM:SS).");
    }
    if (type == "select" || type == "multiselect") {
        const Entry& sets = s.cat.at("extras.customfieldchoiceset");
        const Json& set = s.get(sets, f["choice_set_id"]);
        const auto known = [&](const Json& x) { return s.cat.choice_label(set, x).has_value(); };  // built-in lists included
        if (type == "select") return known(v) ? Json() : Json("Invalid choice (" + shown + ") for choice set " + s.display(sets, set) + ".");
        return v.is_array() && std::ranges::all_of(v, known) ? Json() : Json("Invalid choice(s) (" + shown + ") for choice set " + s.display(sets, set) + ".");
    }
    const auto type_name = [&] { return v.is_string() ? "str" : v.is_boolean() ? "bool" : v.is_array() ? "list" : v.is_object() ? "dict" : "float"; };
    if (type == "object") return v.is_number_integer() ? Json() : Json(std::string("Value must be an object ID, not ") + type_name());
    if (type == "multiobject") {
        if (!v.is_array()) return std::string("Value must be a list of object IDs, not ") + type_name();
        for (const Json& x : v)
            if (!x.is_number_integer()) return "Found invalid object ID: " + python_text(x);
    }
    return nullptr;
}

void Writer::check_custom_fields(Object& o) {
    if (!o.has("custom_field_data")) return;
    const auto fields = db.query("SELECT * FROM extras_customfield WHERE status = 'active' AND id IN (SELECT customfield_id FROM extras_customfield_object_types WHERE contenttype_id = ?1) ORDER BY group_name, weight, name", {o.e->content_type});
    const Json given = Json::parse(o["custom_field_data"].get<std::string>());
    Json data = Json::object();
    for (const auto& [name, v] : given.items()) {
        const auto f = std::ranges::find_if(fields, [&](const Json& x) { return x["name"] == name; });
        if (f == fields.end()) continue;
        data[name] = v;
    }
    for (const auto& [name, v] : data.items()) {
        const Json& f = *std::ranges::find_if(fields, [&](const Json& x) { return x["name"] == name; });
        if (const Json why = custom_field_error(s, f, v); !why.is_null()) invalid(all_fields, "Invalid value for custom field '" + name + "': " + why.get<std::string>());
        if (f["unique"] == 1 && !empty_value(v) &&
            !db.scalar("SELECT 1 FROM " + q(o.e->model->table) + " WHERE json_extract(custom_field_data, ?1) = json_extract(?2, '$') AND " + q(o.e->pk->column) + " IS NOT ?3 LIMIT 1", {"$.\"" + name + "\"", v.dump(), o.id()}).is_null())
            invalid(all_fields, "Custom field '" + name + "' must have a unique value.");
    }
    for (const Json& f : fields)
        if (f["required"] == 1 && !data.contains(f["name"].get<std::string>())) invalid(all_fields, "Missing required custom field '" + f["name"].get<std::string>() + "'.");
    o["custom_field_data"] = data.dump();
}

// The CUSTOM_VALIDATORS and PROTECTION_RULES settings: {"dcim.site": [{"name": {"min_length": 5}}]}
void Writer::custom_validators(Object& o, const char* setting) {
    const Entry& e = *o.e;
    Json rules = Json::array();
    for (const auto& [model, r] : s.config.at(setting).items()) {
        std::string key = model;
        std::ranges::transform(key, key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (key == e.key) rules = r.is_array() ? r : Json::array({r});
    }
    const bool deleting = std::string_view(setting) == "PROTECTION_RULES";
    const auto fail = [&](const std::string& why) {
        if (deleting) refuse("Deletion is prevented by a protection rule: ['" + why + "']");
        invalid(all_fields, why);
    };
    for (const Json& rule : rules) {
        if (rule.is_string()) {
            const std::optional<ClassRefusal> refused = class_validator ? class_validator(*this, o, rule.get<std::string>(), deleting) : std::nullopt;
            if (refused && deleting) fail(refused->message);
            if (refused) invalid(refused->field.empty() ? all_fields : refused->field, refused->message);
            if (!class_validator) fail("Custom validator classes are not supported: " + rule.get<std::string>());
            continue;
        }
        if (!rule.is_object()) fail("Custom validator classes are not supported: " + python_text(rule));
        for (const auto& [path, tests] : rule.items()) {
            // Follow "site.region.name" to a value.
            const Entry* at = &e;
            Json row = o.row, value;
            std::string rest = path;
            if (path.starts_with("request.")) {
                if (path != "request.user.username" && path != "request.user.is_superuser") fail("Invalid attribute \"" + path.substr(8) + "\" for request");
                value = path.ends_with("username") ? Json(actor.user.name) : Json(actor.user.superuser);
            } else {
                while (true) {
                    const auto dot = rest.find('.');
                    const std::string step = rest.substr(0, dot);
                    const Field* f = nullptr;
                    for (const Field& x : at->model->fields)
                        if (x.name == step || x.column == step) f = &x;
                    if (!f) {
                        const auto many = std::ranges::find(at->model->many_to_many, step, &ManyToMany::name);
                        if (many == at->model->many_to_many.end() && step != "tags") fail("Invalid attribute \"" + path + "\" for " + std::string(e.model->class_name));
                        value = Json::array();
                        if (const auto given = o.many.find(step); at == &e && given != o.many.end()) value = given->second;
                        else if (!row.is_null() && !Store::id(*at, row).is_null())
                            if (const auto r = s.related(*at, row, step))
                                for (const Json& x : r->rows) value.push_back(Store::id(*r->entry, x));
                        break;
                    }
                    value = row.is_null() ? Json() : Store::value(*f, row.at(std::string(f->column)));
                    if (f->target.empty() || f->column == step) break;
                    at = &s.cat.at(f->target), row = s.get(*at, value);
                    if (dot == std::string::npos) { value = row.is_null() ? Json() : Json(s.display(*at, row)); break; }
                    rest = rest.substr(dot + 1);
                }
            }
            for (const auto& [test, limit] : tests.items()) {
                const auto length = [&] { return value.is_string() ? std::int64_t(std::ranges::count_if(value.get_ref<const std::string&>(), [](char c) { return (c & 0xC0) != 0x80; })) : std::int64_t(value.size()); };
                std::string why;
                const std::string shown = python_text(limit);
                if (test == "eq") { if (value != limit) why = "Ensure this value is equal to " + shown + "."; }
                else if (test == "neq") { if (value == limit) why = "Ensure this value does not equal " + shown + "."; }
                else if (test == "min") { if (!value.is_number() || value.get<double>() < limit.get<double>()) why = "Ensure this value is greater than or equal to " + shown + "."; }
                else if (test == "max") { if (!value.is_number() || value.get<double>() > limit.get<double>()) why = "Ensure this value is less than or equal to " + shown + "."; }
                else if (test == "min_length" || test == "max_length") {
                    const std::int64_t n = value.is_null() ? 0 : length();
                    const bool least = test == "min_length";
                    if (least ? n < limit.get<std::int64_t>() : n > limit.get<std::int64_t>())
                        why = std::format("Ensure this value has at {} {} character{} (it has {}).", least ? "least" : "most", shown, limit == 1 ? "" : "s", n);
                } else if (test == "regex") { if (db.scalar("SELECT regex(?1, ?2)", {limit, value.is_null() ? Json("") : Json(python_text(value))}) != 1) why = "Enter a valid value."; }
                else if (test == "required") { if (limit == true && empty_value(value)) why = "This field must not be empty."; }
                else if (test == "prohibited") { if (limit == true && !empty_value(value)) why = "This field must be empty."; }
                else fail("Unknown validation type for CustomValidator: '" + test + "'");
                if (!why.empty()) fail("Custom validation failed for " + path + ": ['" + why + "']");
            }
        }
    }
}

void Writer::full_clean(Object& o) {
    const Entry& e = *o.e;
    if (plugin_hooks)  // before the checks, so what a hook changed is checked too
        if (const Json changed = plugin_hooks(*this, Hook::BeforeSave, o); !changed.is_null()) parse(o, changed, true);
    Json errors = Json::object();
    std::set<std::string> wrong;
    for (const Field& f : e.model->fields) {
        if (&f == e.pk || !f.has(Editable) || f.name.starts_with('_') || f.type == Type::DateTime || f.type == Type::TreePath || f.name == "path" || f.name == "sort_path") continue;
        const Json& v = o.row.at(std::string(f.column));
        const bool blank = v == "" || ((f.type == Type::Json || f.type == Type::Array) && (v == "[]" || v == "{}" || v == "\"\""));
        if (v.is_null() ? f.has(Null) : f.has(Blank) || !blank) continue;
        if (v.is_null() && f.has(Blank) && f.type == Type::Json) continue;
        errors[std::string(f.name)].push_back(v.is_null() ? "This field cannot be null." : "This field cannot be blank.");
        wrong.insert(std::string(f.name));
    }
    try {
        check_custom_fields(o);
        if (e.tree_path && !o.adding() && o.has("parent_id") && !o["parent_id"].is_null()) {
            const std::string own = o.stored[std::string(e.tree_path->column)], parent = s.get(e, o["parent_id"])[std::string(e.tree_path->column)];
            if (parent == own || parent.starts_with(own + ".")) invalid("parent", "Cannot assign self or a descendant as parent.");
        }
        if (o.has("sort_path") && o["name"].is_string() && o["name"].get_ref<const std::string&>().contains('\t')) invalid("name", "Name cannot contain tab characters.");
        custom_validators(o, "CUSTOM_VALIDATORS");
        if (o.has("weight_unit") && o.truthy("weight") && !o.truthy("weight_unit")) invalid(all_fields, "Must specify a unit when setting a weight");
        if (o.has("distance_unit") && o.truthy("distance") && !o.truthy("distance_unit")) invalid(all_fields, "Must specify a unit when setting a distance");
        static const std::set<std::string_view> unchecked{"extras.bookmark", "extras.notification", "extras.subscription", "extras.taggeditem"};
        for (const GenericFk& g : e.model->generic_fks) {
            if (unchecked.contains(e.key)) break;
            const Json &type = o.row.at(std::string(find_field(*e.model, g.type_field)->column)), &id = o.row.at(std::string(find_field(*e.model, g.id_field)->column));
            if (type.is_null() && !id.is_null()) invalid(std::string(g.type_field), "This field cannot be null.");
            if (type.is_null() || (id.is_null() && g.name == "scope")) continue;  // for a scope, its own rule words this
            if (id.is_null()) invalid(std::string(g.id_field), "This field cannot be null.");
            if (const Entry* t = s.cat.by_content_type(type); t && s.get(*t, id).is_null()) invalid(std::string(g.id_field), "Related object not found using the provided value: " + id.dump() + ".");
        }
        if (const Rules& r = rules_for(e.key); r.clean) r.clean(*this, o);
    } catch (const Rejected& why) {
        if (why.status != 400 || why.body.contains("detail")) throw;
        for (const auto& [k, messages] : why.body.items()) {
            wrong.insert(k);
            for (const Json& m : messages) errors[k].push_back(m);
        }
    }
    unique_checks(o, errors, wrong);
    if (!errors.empty()) throw Rejected(400, errors);
}

// --- saving ---

void Writer::count(const Entry& e, const Json& before, const Json& after) {
    const Json& all = s.cat.root()["counters"];
    const auto it = all.find(e.key);
    if (it == all.end()) return;
    for (const auto& [column, counter] : it->items()) {
        const Json was = before.is_null() ? Json() : before.at(column), is = after.is_null() ? Json() : after.at(column);
        if (was == is) continue;
        const Entry* target = nullptr;
        for (const Field& f : e.model->fields)
            if (f.column == column) target = &s.cat.at(f.target);
        for (const auto& [id, by] : {std::pair(was, "- 1"), std::pair(is, "+ 1")}) {
            if (id.is_null()) continue;
            db.query(std::format("UPDATE \"{0}\" SET \"{1}\" = \"{1}\" {2} WHERE \"{3}\" = ?1", target->model->table, counter.get<std::string>(), by, target->pk->column), {id});
            s.forget(*target, id);
        }
    }
}

void Writer::place_in_tree(Object& o) {
    const Entry& e = *o.e;
    if (!e.tree_path || !o.has("parent_id")) return;
    const bool sorted = o.has("sort_path");
    if (!o.adding() && !o.changed("parent_id") && !(sorted && o.changed("name"))) return;
    const std::string column(e.tree_path->column);
    const Json parent = s.get(e, o["parent_id"]);
    const std::string path = (parent.is_null() ? "" : parent[column].get<std::string>() + ".") + node_path(o.id());
    const Json sort = !sorted ? Json() : Json((parent.is_null() ? "" : parent["sort_path"].get<std::string>() + "\t") + o["name"].get<std::string>());
    const auto t = q(e.model->table), c = q(column);
    if (!o.adding()) {
        const std::string was = o.stored[column];
        if (sorted) db.query("UPDATE " + t + " SET sort_path = ?1 || substr(sort_path, ?2) WHERE " + c + " LIKE ?3 || '.%'", {sort, std::int64_t(db.scalar("SELECT length(?1)", {o.stored["sort_path"]})) + 1, was});
        db.query("UPDATE " + t + " SET " + c + " = ?1 || substr(" + c + ", ?2) WHERE " + c + " LIKE ?3 || '.%'", {path, was.size() + 1, was});
    }
    Json set{{column, path}};
    if (sorted) set["sort_path"] = sort;
    db.update(e.model->table, e.pk->column, o.id(), set);
    o.row.update(set);
    s.forget();
}

void Writer::log_result(Object& o) {
    const auto it = logged_.find({o.e->key, o.id().get<std::int64_t>()});
    if (it != logged_.end() && db.scalar("SELECT action FROM core_objectchange WHERE id = ?1", {it->second}) == "update")
        db.query("UPDATE core_objectchange SET postchange_data = ?1 WHERE id = ?2", {change_data(*o.e, o.row).dump(-1, ' ', false, Json::error_handler_t::replace), it->second});
    else log(o, "update");
}
void Writer::save(Object& o, bool logged) {
    const Entry& e = *o.e;
    const Rules& rules = rules_for(e.key);
    if (rules.before_save) rules.before_save(*this, o);
    if (o.has("custom_field_data")) {
        Json data = Json::parse(o["custom_field_data"].get<std::string>());
        for (const Json& f : db.query("SELECT name, \"default\" AS d FROM extras_customfield WHERE \"default\" IS NOT NULL AND status = 'active' AND id IN (SELECT customfield_id FROM extras_customfield_object_types WHERE contenttype_id = ?1)", {e.content_type}))
            if (const Json d = Json::parse(f["d"].get<std::string>()); !d.is_null() && !data.contains(f["name"].get<std::string>())) data[f["name"].get<std::string>()] = d;
        o["custom_field_data"] = data.dump();
    }
    normalize_units(o);
    const std::string now = now_text();
    if (o.has("last_updated")) o["last_updated"] = now;
    const bool adding = o.adding();
    const std::string pk(e.pk->column);
    if (adding) {
        for (const char* c : {"created", "time", "date_joined"})
            if (o.has(c) && o[c].is_null()) o[c] = now;
        Json row = o.row;
        if (row[pk].is_null()) row.erase(pk);
        if (e.tree_path) row[std::string(e.tree_path->column)] = "";  // needs the id; filled in below
        if (row.contains("sort_path")) row["sort_path"] = "";
        o.row[pk] = db.insert(e.model->table, row);
    } else {
        Json changes = Json::object();
        for (const auto& [k, v] : o.row.items())
            if (v != o.stored[k]) changes[k] = v;
        db.update(e.model->table, pk, o.id(), changes);
    }
    s.forget(e, o.id());
    place_in_tree(o);
    count(e, o.stored, o.row);
    if (logged) log(o, adding ? "create" : "update"), event(o, adding ? "object_created" : "object_updated");
    if (!adding) notify(o, "object_updated");
    if (rules.after_save) rules.after_save(*this, o);
    if (plugin_hooks) plugin_hooks(*this, Hook::AfterSave, o);
    // Rules may have changed the row directly; keep counters and caches they touched.
    o.stored = s.get(e, o.id());
    o.row = o.stored;
}

// Sets one many-to-many relation; the change joins the record this request already made for the object, if any.
void Writer::set_many(Object& o, const std::string& relation, const Ids& ids) {
    const Entry& e = *o.e;
    const bool tags = relation == "tags" && has_feature(e, "tags");
    std::string table = "extras_taggeditem", near = "object_id", far = "tag_id";
    if (!tags) {
        const auto link = find_link(s.cat, e, relation);
        if (link && link->kind == Link::Reverse) {  // these belong to us from now on
            const Entry& t = s.cat.at(link->target);
            for (const auto id : ids) touch("UPDATE " + q(t.model->table) + " SET " + q(link->column) + " = ?1 WHERE " + q(t.pk->column) + " = ?2", {o.id(), id});
            return;
        }
        if (!link || link->kind != Link::Through) throw std::logic_error("not a many-to-many relation: " + relation);
        table = link->table, near = link->near, far = link->far;
    }
    const std::string own = q(near) + " = ?1" + (tags ? " AND content_type_id = " + std::to_string(e.content_type) : "");
    std::set<std::int64_t> now, wanted(ids.begin(), ids.end());
    for (const Json& r : db.query("SELECT " + q(far) + " AS f FROM " + q(table) + " WHERE " + own, {o.id()})) now.insert(r["f"].get<std::int64_t>());
    if (now == wanted) return;
    if (tags)
        for (const auto id : wanted)
            if (!now.contains(id) && !db.scalar("SELECT 1 FROM extras_tag_object_types WHERE tag_id = ?1", {id}).is_null() &&
                db.scalar("SELECT 1 FROM extras_tag_object_types WHERE tag_id = ?1 AND contenttype_id = ?2", {id, e.content_type}).is_null())
                refuse("Tag " + name("extras.tag", id) + " cannot be assigned to " + std::string(e.model->name) + " objects.");
    for (const auto id : now)
        if (!wanted.contains(id)) db.query("DELETE FROM " + q(table) + " WHERE " + own + " AND " + q(far) + " = ?2", {o.id(), id});
    for (const auto id : wanted) {
        if (now.contains(id)) continue;
        Json row{{near, o.id()}, {far, id}};
        if (tags) row["content_type_id"] = e.content_type;
        db.insert(table, row);
    }
    if (const Rules& r = rules_for(e.key); r.many_changed) {
        Ids added, removed;
        std::ranges::set_difference(wanted, now, std::back_inserter(added));
        std::ranges::set_difference(now, wanted, std::back_inserter(removed));
        r.many_changed(*this, o, relation, added, removed);
    }
    if (!has_feature(e, "change_logging")) return;
    if (!tags && std::ranges::find(e.model->many_to_many, relation, &ManyToMany::name) == e.model->many_to_many.end()) return;
    if (const auto it = logged_.find({e.key, o.id().get<std::int64_t>()}); it != logged_.end())
        db.query("UPDATE core_objectchange SET postchange_data = ?1 WHERE id = ?2", {change_data(e, o.row).dump(-1, ' ', false, Json::error_handler_t::replace), it->second});
    else log(o, "update");
    event(o, "object_updated");
}

void Writer::apply_tags(Object& o) {
    const auto now = [&] {
        Ids ids;
        for (const Json& r : db.query("SELECT tag_id FROM extras_taggeditem WHERE content_type_id = ?1 AND object_id = ?2", {o.e->content_type, o.id()})) ids.push_back(r["tag_id"]);
        return ids;
    };
    if (const auto t = o.many.find("tags"); t != o.many.end()) return set_many(o, "tags", t->second);
    if (const auto t = o.many.find("add_tags"); t != o.many.end()) {
        Ids ids = now();
        ids.insert(ids.end(), t->second.begin(), t->second.end());
        set_many(o, "tags", ids);
    }
    if (const auto t = o.many.find("remove_tags"); t != o.many.end()) {
        Ids ids = now();
        std::erase_if(ids, [&](auto id) { return std::ranges::contains(t->second, id); });
        set_many(o, "tags", ids);
    }
}

void Writer::save_many(Object& o) {
    for (const auto& [name, ids] : o.many)
        if (!name.ends_with("tags") || !has_feature(*o.e, "tags")) set_many(o, name, ids);
    if (has_feature(*o.e, "tags")) apply_tags(o);
}

std::int64_t Writer::create(const Entry& e, const Json& input) {
    const bool free = std::exchange(unchecked, nullptr) == &e;  // this one only, not what rules and hooks change
    if (!free && !s.viewer.can("add", e)) denied();
    if (const Rules& r = rules_for(e.key); !r.refusal.empty()) refuse(r.refusal);
    Object o = blank(e);
    parse(o, with_file_content(e, input), false);
    if (const Rules& r = rules_for(e.key); r.validate) r.validate(*this, o);
    full_clean(o);
    save(o);
    save_many(o);
    if (!defer_check && !free) check_allowed(e, o.id(), "add");
    return o.id();
}

Json Writer::input_errors(const Entry& e, const Json& input) {
    Object o = blank(e);
    try { parse(o, input, true); } catch (const Rejected& why) { return why.body; }
    return nullptr;
}

void Writer::update(const Entry& e, const Json& id, const Json& input, bool partial) {
    const bool free = std::exchange(unchecked, nullptr) == &e;
    if (!free && !s.viewer.can("change", e)) denied();
    if ((free ? s.get(e, id) : s.allowed(e, id, "change")).is_null()) throw Rejected(404, {{"detail", "No " + std::string(e.model->class_name) + " matches the given query."}});
    if (const Rules& r = rules_for(e.key); !r.refusal.empty()) refuse(r.refusal);
    Object o = load(e, id);
    parse(o, with_file_content(e, input), partial);
    if (const Rules& r = rules_for(e.key); r.validate) r.validate(*this, o);
    full_clean(o);
    save(o);
    save_many(o);
    if (!defer_check && !free) check_allowed(e, o.id(), "change");
}

void Writer::remove(const Entry& e, const Json& id) {
    const bool free = std::exchange(unchecked, nullptr) == &e;
    if (!free && !s.viewer.can("delete", e)) denied();
    if ((free ? s.get(e, id) : s.allowed(e, id, "delete")).is_null()) throw Rejected(404, {{"detail", "No " + std::string(e.model->class_name) + " matches the given query."}});
    if (const Rules& r = rules_for(e.key); !r.refusal.empty() && !r.delete_only) refuse(r.refusal);
    erase(e, id);
}

// --- deleting ---

void Writer::erase_rows(const Entry& e, const std::string& where, const Params& params) {
    for (const Json& r : db.query("SELECT " + q(e.pk->column) + " AS id FROM " + q(e.model->table) + " WHERE " + where, params)) erase(e, r["id"]);
}

void Writer::protect(std::vector<std::pair<const Entry*, std::int64_t>> by) {
    std::ranges::sort(by);
    const auto dup = std::ranges::unique(by);
    by.erase(dup.begin(), dup.end());
    std::string text;
    size_t hidden = 0;
    for (const auto& [e, id] : by) {
        if (s.allowed(*e, id).is_null()) ++hidden;
        else text += (text.empty() ? "" : ", ") + s.display(*e, s.get(*e, id)) + " (" + std::to_string(id) + ")";
    }
    if (hidden) text += (text.empty() ? "" : ", ") + std::to_string(hidden) + (hidden == 1 ? " object" : " objects") + " you do not have permission to view";
    Protected why(409, {{"detail", std::format("Unable to delete object. {} dependent objects were found: {}", by.size(), text)}});
    why.count = by.size();
    throw why;
}

void Writer::erase(const Entry& root, const Json& root_id) {
    using Key = std::pair<const Entry*, std::int64_t>;
    if (deleting_.contains({root.key, root_id.get<std::int64_t>()}) || s.get(root, root_id).is_null()) return;
    std::vector<Key> order{{&root, root_id.get<std::int64_t>()}}, blocked, restricted;
    std::set<Key> found(order.begin(), order.end());
    struct Release { const Entry* e; std::int64_t id; const Field* f; };
    std::vector<Release> releases;
    const auto add = [&](const Entry& e, std::int64_t id) {
        if (!deleting_.contains({e.key, id}) && found.insert({&e, id}).second) order.push_back({&e, id});
    };
    for (size_t i = 0; i < order.size(); ++i) {
        const auto [e, id] = order[i];
        for (const auto& [key, other] : s.cat.entries()) {
            if (other.model->has(Proxy) || !other.pk) continue;
            for (const Field& f : other.model->fields) {
                if (f.target != e->key) continue;
                for (const Json& r : db.query(std::format("SELECT \"{}\" AS id FROM \"{}\" WHERE \"{}\" = ?1 ORDER BY 1", other.pk->column, other.model->table, f.column), {id})) {
                    const std::int64_t rid = r["id"];
                    switch (f.on_delete) {
                        case OnDelete::Cascade: add(other, rid); break;
                        case OnDelete::Protect: blocked.push_back({&other, rid}); break;
                        case OnDelete::Restrict: restricted.push_back({&other, rid}); break;
                        default: releases.push_back({&other, rid, &f});
                    }
                }
            }
        }
        if (e->spec->contains("reverse"))
            for (const Json& r : (*e->spec)["reverse"]) {  // generic relations go with the object
                if (!r.contains("type_field")) continue;
                const Entry& other = s.cat.at(r["from"].get<std::string>());
                for (const Json& x : db.query(std::format("SELECT \"{}\" AS id FROM \"{}\" WHERE \"{}\" = ?1 AND \"{}\" = ?2 ORDER BY 1", other.pk->column, other.model->table,
                                                          find_field(*other.model, r["type_field"].get<std::string>())->column, find_field(*other.model, r["id_field"].get<std::string>())->column),
                                              {e->content_type, id}))
                    add(other, x["id"].get<std::int64_t>());
            }
    }
    for (const Key& k : restricted)
        if (!found.contains(k)) blocked.push_back(k);
    if (!blocked.empty()) protect(blocked);

    for (const Key& k : order) deleting_.insert({k.first->key, k.second});
    std::vector<Object> objects;
    for (const auto& [e, id] : order) objects.push_back(load(*e, id));
    for (Object& o : objects) custom_validators(o, "PROTECTION_RULES");
    for (Object& o : objects)
        if (const Rules& r = rules_for(o.e->key); r.before_delete) r.before_delete(*this, o);
    if (plugin_hooks)
        for (Object& o : objects) plugin_hooks(*this, Hook::BeforeDelete, o);

    // Let go of the references that others hold, each with its own change record.
    for (const Release& r : releases) {
        if (deleting_.contains({r.e->key, r.id})) continue;
        if (r.f->name.starts_with('_') || !has_feature(*r.e, "change_logging")) {
            db.update(r.e->model->table, r.e->pk->column, r.id, {{std::string(r.f->column), nullptr}});
            s.forget(*r.e, r.id);
            continue;
        }
        Object o = load(*r.e, r.id);
        if (o.row.at(std::string(r.f->column)).is_null()) continue;
        o.row[std::string(r.f->column)] = nullptr;
        save(o);
    }
    for (const Object& o : objects)
        for (const auto& [key, other] : s.cat.entries())
            for (const ManyToMany& m : other.model->many_to_many) {
                if (m.target != o.e->key || (m.name == "tags" && has_feature(other, "tags"))) continue;
                const auto link = find_link(s.cat, other, m.name);
                if (!link || link->kind != Link::Through) continue;
                for (const Json& r : db.query(std::format("SELECT \"{}\" AS id FROM \"{}\" WHERE \"{}\" = ?1", link->near, link->table, link->far), {o.id()})) {
                    if (deleting_.contains({key, r["id"].get<std::int64_t>()})) continue;
                    Object holder = load(other, r["id"]);
                    Ids ids;
                    for (const Json& x : db.query(std::format("SELECT \"{}\" AS id FROM \"{}\" WHERE \"{}\" = ?1", link->far, link->table, link->near), {r["id"]}))
                        if (x["id"] != o.id()) ids.push_back(x["id"]);
                    set_many(holder, std::string(m.name), ids);
                }
            }

    // Dependents first, so the log can be read backwards.
    for (Object& o : std::views::reverse(objects)) {
        s.forget(*o.e, o.id());
        if (const Json now = s.get(*o.e, o.id()); !now.is_null()) o.row = now;
        log(o, "delete");
        event(o, "object_deleted");
        notify(o, "object_deleted");
    }
    for (Object& o : std::views::reverse(objects)) {
        const Entry& e = *o.e;
        for (const auto& [key, other] : s.cat.entries())  // rows of join tables
            if (other.model->has(JoinTable))
                for (const Field& f : other.model->fields)
                    if (f.target == e.key) db.query("DELETE FROM " + q(other.model->table) + " WHERE " + q(f.column) + " = ?1", {o.id()});
        if (has_feature(e, "tags")) db.query("DELETE FROM extras_taggeditem WHERE content_type_id = ?1 AND object_id = ?2", {e.content_type, o.id()});
        db.query("DELETE FROM " + q(e.model->table) + " WHERE " + q(e.pk->column) + " = ?1", {o.id()});
        s.forget(e, o.id());
        count(e, o.row, nullptr);
    }
    s.forget();
    for (Object& o : std::views::reverse(objects))
        if (const Rules& r = rules_for(o.e->key); r.after_delete) r.after_delete(*this, o);
    for (const Key& k : order) deleting_.erase({k.first->key, k.second});
}

}  // namespace nbx
