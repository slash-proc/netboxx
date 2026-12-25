// Users and tokens, customisation, tenancy, VPN.
#include <algorithm>
#include <cmath>
#include <format>
#include <regex>

#include "extras/events.hpp"
#include "extras/objects.hpp"
#include "extras/sync.hpp"
#include "core/rules.hpp"

namespace nbx {

std::string type_label(Writer& w, const Json& type) {  // "DCIM | site", as Django names a content type
    const Entry* e = w.s.cat.by_content_type(type);
    if (!e) return python_text(type);
    static const std::map<string_view, string_view> apps{{"dcim", "DCIM"}, {"ipam", "IPAM"}, {"vpn", "VPN"}};
    std::string app(e->model->app);
    app[0] = char(std::toupper(app[0]));
    if (const auto it = apps.find(e->model->app); it != apps.end()) app = it->second;
    return app + " | " + std::string(e->model->label);
}

namespace {

Json parsed(const Json& text) { return text.is_string() ? Json::parse(text.get<std::string>()) : Json(); }

bool supports(Writer& w, const Json& type, const char* feature) {
    const Entry* e = w.s.cat.by_content_type(type);
    if (!e || !e->spec->contains("features")) return false;
    const Json& f = (*e->spec)["features"];
    return std::ranges::find(f, Json(feature)) != f.end();
}
bool exists(Writer& w, const Json& type, const Json& id) {
    const Entry* e = w.s.cat.by_content_type(type);
    return e && !w.s.get(*e, id).is_null();
}

// --- custom fields ---

void update_data(Writer& w, const Json& type, const std::string& change, const Params& params) {
    const Entry* e = w.s.cat.by_content_type(type);
    if (e && find_field(*e->model, "custom_field_data")) w.touch(std::format("UPDATE \"{}\" SET custom_field_data = {}", e->model->table, change), params);
}
std::string key_path(const std::string& name) { return "$.\"" + name + "\""; }
std::vector<Json> field_types(Writer& w, const Json& id) { return w.db.query("SELECT contenttype_id AS t FROM extras_customfield_object_types WHERE customfield_id = ?1", {id}); }

void remove_data(Writer& w, const Json& type, const std::string& name) {
    update_data(w, type, "json_remove(custom_field_data, ?1) WHERE json_type(custom_field_data, ?1) IS NOT NULL", {key_path(name)});
}

void clean_custom_field(Writer& w, Object& o) {
    const std::string type = o["type"];
    const Json standard = parsed(o["default"]);
    if (!standard.is_null()) {
        const Json value = type == "text" || type == "longtext" ? Json(python_text(standard)) : standard;
        if (const Json why = custom_field_error(w.s, o.row, value); !why.is_null()) invalid("default", "Invalid default value \"" + python_text(standard) + "\": " + why.get<std::string>());
    }
    const bool number = type == "integer" || type == "decimal", object = type == "object" || type == "multiobject", choice = type == "select" || type == "multiselect";
    if (!number && o.truthy("validation_minimum")) invalid("validation_minimum", "A minimum value may be set only for numeric fields");
    if (!number && o.truthy("validation_maximum")) invalid("validation_maximum", "A maximum value may be set only for numeric fields");
    if (o.truthy("validation_regex")) {
        if (type != "text" && type != "longtext" && type != "url") invalid("validation_regex", "Regular expression validation is supported only for text and URL fields");
        try { (void)compile_regex(o["validation_regex"].get<std::string>()); } catch (const std::regex_error&) { invalid("validation_regex", o["validation_regex"].get<std::string>() + " is not a valid regular expression."); }
    }
    if (const std::string why = schema_problem(parsed(o["validation_schema"])); !why.empty()) invalid("validation_schema", why);
    if (const Json schema = parsed(o["validation_schema"]); !schema.is_null() && !schema.empty() && type != "json") invalid("validation_schema", "JSON schema validation is supported only for JSON fields");
    if (o["unique"] == 1 && type == "boolean") invalid("unique", "Uniqueness cannot be enforced for boolean fields");
    if (choice && o["choice_set_id"].is_null()) invalid("choice_set", "Selection fields must specify a set of choices.");
    if (!choice && !o["choice_set_id"].is_null()) invalid("choice_set", "Choices may be set only on selection fields.");
    if (object && o["related_object_type_id"].is_null()) invalid("related_object_type", "Object fields must define an object type.");
    if (!object && !o["related_object_type_id"].is_null()) invalid("type", Store::label(*o.e, "type", o["type"]) + " fields may not define an object type.");
    if (const Json filter = parsed(o["related_object_filter"]); !filter.is_null()) {
        if (!object) invalid("related_object_filter", "A related object filter can be defined only for object fields.");
        if (!filter.is_object()) invalid("related_object_filter", "Filter must be defined as a dictionary mapping attributes to values.");
        for (const auto& [k, v] : filter.items())
            if (v.is_object() || (v.is_array() && std::ranges::any_of(v, [](const Json& x) { return x.is_structured(); })))
                invalid("related_object_filter", "Invalid value for filter attribute '" + k + "': values must be a scalar or a list of scalars.");
    }
}

void clean_choice_set(Writer& w, Object& o) {
    const Json extra = parsed(o["extra_choices"]);
    const bool based = o.truthy("base_choices");
    if (!based && extra.empty()) invalid(all_fields, "Must define base or extra choices.");
    if (o["choice_colors"].is_null() || o["choice_colors"] == "null") o["choice_colors"] = "{}";
    std::set<std::string> values, wrong;
    for (const Json& c : extra)
        if (!values.insert(c[0]).second) invalid(all_fields, "Duplicate value '" + c[0].get<std::string>() + "' found in extra choices.");
    const Catalog::Builtin* list = based ? &w.s.cat.builtin(o["base_choices"].get<std::string>()) : nullptr;
    const auto known = [&](const std::string& value) { return values.contains(value) || (list && list->at.contains(value)); };
    for (const auto& [value, color] : parsed(o["choice_colors"]).items())  // the colors themselves are checked with the input
        if (!known(value)) wrong.insert(value);
    std::string listed;
    for (const auto& v : wrong) listed += (listed.empty() ? "" : ", ") + v;
    if (!wrong.empty()) invalid("choice_colors", "Color mappings must reference an existing choice value. Invalid value(s): " + listed + ".");
    if (o.adding()) return;
    for (const Json& c : parsed(o.old("extra_choices"))) {
        if (known(c[0])) continue;
        for (const Json& f : w.db.query("SELECT id, name, type FROM extras_customfield WHERE choice_set_id = ?1", {o.id()}))
            for (const Json& t : field_types(w, f["id"])) {
                const Entry* e = w.s.cat.by_content_type(t["t"]);
                if (e && !w.db.scalar(std::format("SELECT 1 FROM \"{}\" o, json_each(o.custom_field_data, ?1) v WHERE v.value = ?2 LIMIT 1", e->model->table), {key_path(f["name"]), c[0]}).is_null())
                    invalid(all_fields, "Cannot remove choice " + c[0].get<std::string>() + " as there are " + type_label(w, t["t"]) + " objects which reference it.");
            }
    }
}

// --- users ---

void before_user(Writer&, Object& o) {
    std::string mail = o["email"];
    if (const auto at = mail.rfind('@'); at != std::string::npos) std::transform(mail.begin() + long(at), mail.end(), mail.begin() + long(at), [](unsigned char c) { return char(std::tolower(c)); });
    o["email"] = mail;
    if (o.changed("password")) o["password"] = hash_password(o["password"]);
}

void validate_token(Writer& w, Object& o) {
    if (o.adding() && o["user_id"] != w.actor.user.id && !w.actor.user.superuser) {
        // Constraints on this permission are not evaluated: only an unconditional grant counts.
        const auto g = w.actor.user.grants.find("grant users.token");
        if (g == w.actor.user.grants.end() || std::ranges::none_of(g->second, [](const Json& c) { return c.is_null() || c.empty(); })) denied("This user does not have permission to create tokens for other users.");
    }
}
void clean_token(Writer& w, Object& o) {
    if (!o.adding()) {  // a change keeps the rule of the database (enforce_version_dependent_fields): a refusal, not a 500
        const bool v1 = o["version"] == 1;
        if (v1 != !o["plaintext"].is_null()) invalid("plaintext", v1 ? "This field cannot be null." : "Must be empty for version 2 tokens.");
        for (const char* f : {"key", "pepper_id", "hmac_digest"})
            if (v1 != o[f].is_null()) invalid(f, v1 ? "Must be empty for version 1 tokens." : "This field cannot be null.");
        return;
    }
    if (!w.peppers || w.peppers->keys.empty()) invalid(all_fields, "Unable to save v2 tokens: API_TOKEN_PEPPERS is not defined.");
    if (o["expires"].is_string() && o["expires"].get<std::string>() <= now_text()) {
        std::string now = now_text().substr(0, 19);
        now[10] = ' ';
        invalid("expires", "Expiration time must be in the future. Current server time is " + now + " (UTC).");
    }
    w.fresh_token = random_text(40);
    if (o["version"] == 1) {
        o["plaintext"] = w.fresh_token, o["key"] = nullptr, o["pepper_id"] = nullptr, o["hmac_digest"] = nullptr;
        return;
    }
    const auto& [id, pepper] = *w.peppers->keys.rbegin();
    o["plaintext"] = nullptr, o["key"] = random_text(12), o["pepper_id"] = id, o["hmac_digest"] = token_digest(pepper, w.fresh_token);
}

// --- tenancy, VPN ---

void check_group_removal(Writer& w, Object& o) {
    const std::string path = o["path"];
    const auto twins = w.db.query("WITH u AS (SELECT id, name, slug FROM tenancy_tenant WHERE group_id IS NULL OR group_id IN (SELECT id FROM tenancy_tenantgroup WHERE path = ?1 OR path LIKE ?1 || '.%')) "
                                  "SELECT id FROM u WHERE name IN (SELECT name FROM u GROUP BY name HAVING count(*) > 1) OR slug IN (SELECT slug FROM u GROUP BY slug HAVING count(*) > 1)", {path});
    if (twins.empty()) return;
    std::vector<std::pair<const Entry*, std::int64_t>> by;
    for (const Json& t : twins) by.push_back({&w.s.cat.at("tenancy.tenant"), t["id"].get<std::int64_t>()});
    w.protect(by);
}

void clean_l2vpn_end(Writer& w, Object& o) {
    const Entry* e = w.s.cat.by_content_type(o["assigned_object_type_id"]);
    if (e && exists(w, o["assigned_object_type_id"], o["assigned_object_id"]) &&
        !w.db.scalar("SELECT 1 FROM vpn_l2vpntermination WHERE assigned_object_type_id = ?1 AND assigned_object_id = ?2 AND id IS NOT ?3", {o["assigned_object_type_id"], o["assigned_object_id"], o.id()}).is_null())
        invalid(all_fields, "L2VPN Termination already assigned (" + w.s.display(*e, w.s.get(*e, o["assigned_object_id"])) + ")");
    const Entry& vpns = w.s.cat.at("vpn.l2vpn");
    const Json type = w.s.get(vpns, o["l2vpn_id"])["type"];
    if (type != "vpws" && type != "epl" && type != "ep-lan" && type != "ep-tree") return;
    const auto n = w.db.scalar("SELECT count(*) FROM vpn_l2vpntermination WHERE l2vpn_id = ?1 AND id IS NOT ?2", {o["l2vpn_id"], o.id()}).get<int>();
    if (n >= 2) invalid(all_fields, std::format("{} L2VPNs cannot have more than two terminations; found {} already defined.", Store::label(vpns, "type", type), n));
}

void clean_tunnel_end(Writer& w, Object& o) {
    const Json other = w.db.scalar("SELECT tunnel_id FROM vpn_tunneltermination WHERE termination_type_id = ?1 AND termination_id = ?2 AND id IS NOT ?3", {o["termination_type_id"], o["termination_id"], o.id()});
    if (other.is_null()) return;
    const Entry& e = *w.s.cat.by_content_type(o["termination_type_id"]);
    invalid("termination", w.s.get(e, o["termination_id"])["name"].get<std::string>() + " is already attached to a tunnel (" + w.name("vpn.tunnel", other) + ").");
}

}  // namespace

void other_rules(RuleMap& m) {
    source_rules(m);
    m["extras.tag"].before_delete = [](Writer& w, Object& o) {  // whatever carries it gets a line in its history
        for (const Json& r : w.db.query("SELECT content_type_id, object_id FROM extras_taggeditem WHERE tag_id = ?1 ORDER BY id", {o.id()})) {
            const Entry* e = w.s.cat.by_content_type(r["content_type_id"]);
            if (!e || w.s.get(*e, r["object_id"]).is_null()) continue;
            Object x = w.load(*e, r["object_id"]);
            Ids rest;
            for (const Json& t : w.db.query("SELECT tag_id FROM extras_taggeditem WHERE content_type_id = ?1 AND object_id = ?2 AND tag_id <> ?3", {r["content_type_id"], r["object_id"], o.id()})) rest.push_back(t["tag_id"]);
            w.set_many(x, "tags", rest);
            w.log(x, "update");
        }
    };
    Rules& user = m["users.user"];
    user.validate = [](Writer&, Object& o) {
        if (!o.changed("password") || !o.truthy("password")) return;
        if (const Json why = password_errors(o["password"]); !why.empty()) throw Rejected(400, {{all_fields, why}});
    };
    // Stricter than NetBox: with the right to change users, one could otherwise set an administrator's password and sign in as them.
    static const auto only_administrators = [](Writer& w, Object& o) {
        if (!w.actor.user.superuser && (o.truthy("is_superuser") || o.changed("is_superuser"))) throw Rejected(403, {{"detail", "Only an administrator may change or delete an administrator."}});
    };
    user.before_delete = only_administrators;
    user.clean = [](Writer& w, Object& o) {
        only_administrators(w, o);
        if (!w.db.scalar("SELECT 1 FROM users_user WHERE lower(username) = lower(?1) AND id IS NOT ?2", {o["username"], o.id()}).is_null()) invalid(all_fields, "A user with this username already exists.");
    };
    user.before_save = before_user;
    user.after_save = [](Writer& w, Object& o) {
        if (o.adding()) w.db.insert("users_userconfig", {{"user_id", o.id()}, {"data", "{}"}});
    };
    Rules& token = m["users.token"];
    token.validate = validate_token, token.clean = clean_token;
    token.after_save = [](Writer& w, Object& o) {
        if (o.adding()) w.token_secrets[o.id().get<std::int64_t>()] = w.fresh_token;
    };

    Rules& field = m["extras.customfield"];
    field.validate = [](Writer&, Object& o) {
        if (!o.adding() && o.changed("type")) invalid("type", "Changing the type of custom fields is not supported.");
    };
    field.clean = clean_custom_field;
    field.after_save = [](Writer& w, Object& o) {
        if (o.adding() || !o.changed("name")) return;
        for (const Json& t : field_types(w, o.id()))
            update_data(w, t["t"], "json_set(json_remove(custom_field_data, ?1), ?2, json(custom_field_data -> ?1)) WHERE json_type(custom_field_data, ?1) IS NOT NULL", {key_path(o.old("name")), key_path(o["name"])});
    };
    field.many_changed = [](Writer& w, Object& o, const std::string& relation, const Ids& added, const Ids& removed) {
        if (relation != "object_types") return;
        for (const auto t : removed) remove_data(w, t, o["name"]);
        if (parsed(o["default"]).is_null()) return;
        for (const auto t : added) update_data(w, t, "json_set(custom_field_data, ?1, json(?2)) WHERE json_type(custom_field_data, ?1) IS NULL", {key_path(o["name"]), o["default"]});
    };
    field.before_delete = [](Writer& w, Object& o) {
        for (const Json& t : field_types(w, o.id())) remove_data(w, t["t"], o["name"]);
    };
    Rules& choices = m["extras.customfieldchoiceset"];
    choices.clean = clean_choice_set;
    choices.before_save = [](Writer&, Object& o) {
        Json extra = parsed(o["extra_choices"]);
        if (o["order_alphabetically"] != 1 || extra.is_null()) return;
        std::stable_sort(extra.begin(), extra.end(), [](const Json& a, const Json& b) { return a[0].get<std::string>() < b[0].get<std::string>(); });
        o["extra_choices"] = extra.dump();
    };

    m["extras.webhook"].clean = [](Writer&, Object& o) {
        Json errors = Json::object();
        if (o["ssl_verification"] != 1 && o.truthy("ca_file_path")) errors["ca_file_path"] = {"Do not specify a CA certificate file if SSL verification is disabled."};
        const std::string url = o["payload_url"];
        static const std::regex plain("https?://[^/?#]+.*", std::regex::icase), scheme("([a-z][a-z0-9+.-]*)://.*", std::regex::icase);
        std::smatch s;
        const bool templated = url.contains("{{") || url.contains("{%");
        if (templated ? regex_fits(url, s, scheme) && !regex_fits(s[1].str(), std::regex("https?", std::regex::icase)) : !regex_fits(url, plain))
            errors["payload_url"] = {"Enter a valid URL, beginning with http:// or https://."};
        if (!errors.empty()) throw Rejected(400, errors);
        if (o.has("timeout") && !o["timeout"].is_null() && o["timeout"].get<int>() >= 300) invalid("timeout", "Timeout must be less than the background job timeout (300 seconds).");
    };
    m["extras.eventrule"].clean = [](Writer& w, Object& o) {
        if (const Json c = parsed(o["conditions"]); c.is_structured() ? !c.empty() : !c.is_null() && c != "" && c != false && c != 0)
            try { check_conditions(c); } catch (const std::invalid_argument& why) { invalid("conditions", why.what()); }
        if (const Json d = parsed(o["action_data"]); !d.is_null() && !d.is_object()) invalid("action_data", "Action data must be a JSON object or null.");
        const std::string wanted = o["action_type"] == "script" ? "extras.script" : o["action_type"] == "notification" ? "extras.notificationgroup" : "extras.webhook";
        if (o["action_object_id"].is_null()) invalid("action_object_id", "This action requires a target object to be selected.");
        if (o["action_type"] == "script" && !o["action_object_id"].is_null() && w.db.scalar("SELECT is_executable FROM extras_script WHERE id = ?1", {o["action_object_id"]}) != 1)
            invalid("action_object_id", "This script is not currently executable.");
        if (o["action_object_type_id"] != w.s.cat.at(wanted).content_type) invalid("action_object_id", "Selected object is not a valid " + std::string(w.s.cat.at(wanted).model->label) + ".");
    };
    m["extras.exporttemplate"].clean = [](Writer& w, Object& o) {
        sync_from_file(w, o);
        std::string name = o["name"];
        std::ranges::transform(name, name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (const std::string why = o.changed("environment_params") ? environment_problem(o["environment_params"]) : ""; !why.empty()) invalid("environment_params", why);
        if (name == "table") invalid("name", "\"" + o["name"].get<std::string>() + "\" is a reserved name. Please choose a different name.");
    };
    m["extras.configtemplate"].clean = [](Writer& w, Object& o) {
        sync_from_file(w, o);
        if (const std::string why = o.changed("environment_params") ? environment_problem(o["environment_params"]) : ""; !why.empty()) invalid("environment_params", why);
    };
    m["extras.savedfilter"].clean = [](Writer&, Object& o) {
        if (!parsed(o["parameters"]).is_object()) invalid("parameters", "Filter parameters must be stored as a dictionary of keyword arguments.");
    };
    m["extras.configcontext"].clean = [](Writer& w, Object& o) {
        sync_from_file(w, o);
        const Json data = parsed(o["data"]);
        if (!data.is_object()) invalid("data", "JSON data must be in object form. Example: {\"foo\": 123}");
        if (o["profile_id"].is_null()) return;
        if (const std::string why = schema_error(parsed(w.get("extras.configcontextprofile", o["profile_id"])["schema"]), data); !why.empty()) invalid(all_fields, "Data does not conform to profile schema: " + why);
    };
    m["extras.configcontextprofile"].clean = [](Writer& w, Object& o) {
        sync_from_file(w, o);
        if (const std::string why = schema_problem(parsed(o["schema"])); !why.empty()) invalid("schema", why);
    };
    m["extras.journalentry"].validate = [](Writer& w, Object& o) {
        if (!exists(w, o["assigned_object_type_id"], o["assigned_object_id"])) invalid(all_fields, "Invalid assigned_object: " + type_label(w, o["assigned_object_type_id"]) + " ID " + o["assigned_object_id"].dump());
        if (o.adding() && o["created_by_id"].is_null() && w.actor.user.id) o["created_by_id"] = w.actor.user.id;
    };
    m["extras.journalentry"].clean = [](Writer& w, Object& o) {
        if (!supports(w, o["assigned_object_type_id"], "journaling")) invalid(all_fields, "Journaling is not supported for this object type (" + type_label(w, o["assigned_object_type_id"]) + ").");
    };
    m["extras.bookmark"].clean = [](Writer& w, Object& o) {
        if (!supports(w, o["object_type_id"], "bookmarks")) invalid(all_fields, "Bookmarks cannot be assigned to this object type (" + type_label(w, o["object_type_id"]) + ").");
    };
    for (const char* k : {"extras.notification", "extras.subscription"})
        m[k].clean = [](Writer& w, Object& o) {
            if (!supports(w, o["object_type_id"], "notifications")) invalid(all_fields, "Objects of this type (" + type_label(w, o["object_type_id"]) + ") do not support notifications.");
        };
    m["extras.notification"].before_save = [](Writer& w, Object& o) {
        const Entry* e = w.s.cat.by_content_type(o["object_type_id"]);
        if (e && exists(w, o["object_type_id"], o["object_id"])) o["object_repr"] = w.s.display(*e, w.s.get(*e, o["object_id"]));
    };

    m["tenancy.contactassignment"].clean = [](Writer& w, Object& o) {
        if (!supports(w, o["object_type_id"], "contacts")) invalid(all_fields, "Contacts cannot be assigned to this object type (" + type_label(w, o["object_type_id"]) + ").");
    };
    m["tenancy.tenantgroup"].before_delete = check_group_removal;

    m["vpn.ikepolicy"].clean = [](Writer&, Object& o) {
        if (o["version"] == 1 && !o.truthy("mode")) invalid(all_fields, "Mode is required for selected IKE version");
        if (o["version"] == 2 && o.truthy("mode")) invalid(all_fields, "Mode cannot be used for selected IKE version");
    };
    m["vpn.ipsecproposal"].clean = [](Writer&, Object& o) {
        if (!o.truthy("encryption_algorithm") && !o.truthy("authentication_algorithm")) invalid(all_fields, "Encryption and/or authentication algorithm must be defined");
    };
    m["vpn.l2vpntermination"].clean = clean_l2vpn_end;
    m["vpn.tunneltermination"].clean = clean_tunnel_end;
}

std::string schema_problem(const Json& schema) {
    static const std::string bad = "Invalid JSON schema definition";
    static const std::set<std::string> types{"array", "boolean", "integer", "null", "number", "object", "string"};
    if (schema.is_null() || schema == "" || (schema.is_structured() && schema.empty())) return "";
    if (!schema.is_object()) return bad;
    const auto quoted = [](const Json& x) { return x.is_string() ? "'" + x.get<std::string>() + "'" : python_text(x); };
    const auto fails = [&](const char* key, const char* type, auto&& ok) { return schema.contains(key) && !ok(schema[key]) ? bad + ": " + quoted(schema[key]) + " is not of type '" + type + "'" : std::string(); };
    if (schema.contains("type")) {
        const Json &t = schema["type"], all = t.is_array() ? t : Json::array({t});
        if (all.empty() || !std::ranges::all_of(all, [&](const Json& x) { return x.is_string() && types.contains(x.get<std::string>()); })) return bad + ": " + quoted(t) + " is not valid under any of the given schemas";
    }
    for (const char* k : {"properties", "patternProperties", "$defs", "definitions"})
        if (const std::string why = fails(k, "object", [](const Json& x) { return x.is_object(); }); !why.empty()) return why;
    for (const char* k : {"required", "enum", "allOf", "anyOf", "oneOf"})
        if (const std::string why = fails(k, "array", [](const Json& x) { return x.is_array(); }); !why.empty()) return why;
    for (const char* k : {"minimum", "maximum"})
        if (const std::string why = fails(k, "number", [](const Json& x) { return x.is_number(); }); !why.empty()) return why;
    for (const char* k : {"minLength", "maxLength", "minItems", "maxItems"})
        if (const std::string why = fails(k, "integer", [](const Json& x) { return x.is_number_integer(); }); !why.empty()) return why;
    if (schema.contains("required"))
        for (const Json& k : schema["required"])
            if (!k.is_string()) return bad + ": " + python_text(k) + " is not of type 'string'";
    const auto inner = [&](const Json& x) -> std::string { return x.is_boolean() ? "" : x.is_object() ? schema_problem(x) : bad + ": " + quoted(x) + " is not of type 'object', 'boolean'"; };
    if (schema.contains("properties"))
        for (const auto& [k, x] : schema["properties"].items())
            if (const std::string why = inner(x); !why.empty()) return why;
    for (const char* k : {"items", "additionalProperties"})
        if (schema.contains(k))
            if (const std::string why = inner(schema[k]); !why.empty()) return why;
    return "";
}

// The parts of JSON schema that attribute profiles use. Returns the first problem, or "".
std::string schema_error(const Json& schema, const Json& v) {
    if (!schema.is_object()) return "";
    const auto quoted = [](const Json& x) { return x.is_string() ? "'" + x.get<std::string>() + "'" : python_text(x); };
    if (schema.contains("type")) {
        const auto is = [&](const Json& t) {
            return t == "object" ? v.is_object() : t == "array" ? v.is_array() : t == "string" ? v.is_string() : t == "boolean" ? v.is_boolean() : t == "null" ? v.is_null()
                 : t == "integer" ? v.is_number_integer() || (v.is_number() && std::trunc(v.get<double>()) == v.get<double>()) : t == "number" ? v.is_number() : true;
        };
        const Json& t = schema["type"];
        if (t.is_array() ? std::ranges::none_of(t, is) : !is(t)) {
            std::string names;
            for (const Json& x : t.is_array() ? t : Json::array({t})) names += (names.empty() ? "" : ", ") + quoted(x);
            return quoted(v) + " is not of type " + names;
        }
    }
    if (schema.contains("enum") && std::ranges::find(schema["enum"], v) == schema["enum"].end()) return quoted(v) + " is not one of " + python_text(schema["enum"]);
    if (v.is_number()) {
        if (schema.contains("minimum") && v.get<double>() < schema["minimum"].get<double>()) return python_text(v) + " is less than the minimum of " + python_text(schema["minimum"]);
        if (schema.contains("maximum") && v.get<double>() > schema["maximum"].get<double>()) return python_text(v) + " is greater than the maximum of " + python_text(schema["maximum"]);
    }
    if (v.is_string()) {
        const auto n = v.get_ref<const std::string&>().size();
        if (schema.contains("minLength") && n < schema["minLength"].get<size_t>()) return quoted(v) + (schema["minLength"] == 1 ? " should be non-empty" : " is too short");
        if (schema.contains("maxLength") && n > schema["maxLength"].get<size_t>()) return quoted(v) + " is too long";
    }
    if (v.is_object()) {
        if (schema.contains("required"))
            for (const Json& k : schema["required"])
                if (!v.contains(k.get<std::string>())) return quoted(k) + " is a required property";
        const Json none = Json::object(), &known = schema.contains("properties") ? schema["properties"] : none;
        for (const auto& [k, x] : v.items()) {
            if (known.contains(k)) {
                if (const std::string why = schema_error(known[k], x); !why.empty()) return why;
            } else if (schema.contains("additionalProperties") && schema["additionalProperties"] == false) return "Additional properties are not allowed ('" + k + "' was unexpected)";
        }
    }
    if (v.is_array() && schema.contains("items"))
        for (const Json& x : v)
            if (const std::string why = schema_error(schema["items"], x); !why.empty()) return why;
    return "";
}

}  // namespace nbx
