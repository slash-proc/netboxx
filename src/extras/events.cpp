#include "extras/events.hpp"

#include <sys/socket.h>

#include <algorithm>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <mutex>
#include <print>
#include <regex>

#include <httplib.h>
#include <openssl/hmac.h>

#include "core/serialize.hpp"
#include "core/settings.hpp"
#include "core/write.hpp"
#include "extras/jinja.hpp"
#include "extras/script_jobs.hpp"
#include "extras/sync.hpp"

namespace nbx {
namespace {

using namespace std::chrono_literals;

// --- conditions ---

struct NoSuchPath : std::runtime_error { using runtime_error::runtime_error; };  // the path runs into a plain value

std::string type_name(const Json& v) {
    return v.is_string() ? "str" : v.is_boolean() ? "bool" : v.is_number_integer() ? "int" : v.is_number() ? "float" : v.is_array() ? "list" : v.is_object() ? "dict" : "NoneType";
}
std::string type_text(const Json& v) { return "<class '" + type_name(v) + "'>"; }

Json as_number(const Json& v) {  // to Python, True is 1
    if (v.is_boolean()) return v.get<bool>() ? 1 : 0;
    if (!v.is_structured()) return v;
    Json out = v;
    for (Json& x : out) x = as_number(x);
    return out;
}
bool same(const Json& a, const Json& b) { return nlohmann::json(as_number(a)) == nlohmann::json(as_number(b)); }  // whatever the order of keys

std::vector<std::string> split(const std::string& s, char at) {
    std::vector<std::string> out{""};
    for (char c : s)
        if (c == at) out.emplace_back();
        else out.back() += c;
    return out;
}

std::optional<Json> walk(Json v, std::span<const std::string> keys, bool empty_list_is_absent = false) {
    for (const std::string& key : keys) {
        if (v.is_null()) return {};
        if (v.is_array()) {
            if (v.empty() && empty_list_is_absent) return {};
            Json values = Json::array();
            for (const Json& x : v) {
                if (x.is_null()) return {};
                if (!x.is_object()) throw NoSuchPath("cannot resolve '" + key + "' within " + type_name(x));
                if (!x.contains(key)) return {};
                values.push_back(x[key]);
            }
            v = std::move(values);
        } else if (v.is_object()) {
            if (!v.contains(key)) return {};
            Json next = v[key];
            v = std::move(next);
        } else throw NoSuchPath("cannot resolve '" + key + "' within " + type_name(v));
    }
    return v;
}

const std::string wrong_keys = "Incorrect key(s) informed. Please check documentation.";
bool is_ruleset(const Json& v) { return v.is_object() && v.size() == 1 && (v.contains("and") || v.contains("or")); }
bool compares_snapshots(const std::string& op) { return op == "changed" || op == "unchanged"; }

void check_condition(const Json& c) {
    if (!c.is_object() || !c.contains("attr") || !c["attr"].is_string()) throw std::invalid_argument(wrong_keys);
    for (const auto& [k, v] : c.items())
        if (k != "attr" && k != "value" && k != "op" && k != "negate") throw std::invalid_argument(wrong_keys);
    static const std::map<std::string, std::set<std::string>> fits{
        {"str", {"eq", "contains", "regex"}}, {"bool", {"eq", "contains"}}, {"int", {"eq", "gt", "gte", "lt", "lte", "contains"}},
        {"float", {"eq", "gt", "gte", "lt", "lte", "contains"}}, {"list", {"eq", "in", "contains"}}, {"NoneType", {"eq"}}};
    static const std::set<std::string> known{"eq", "gt", "gte", "lt", "lte", "in", "contains", "regex", "changed", "unchanged"};
    const Json given = c.value("op", Json("eq"));
    const std::string op = given.is_string() ? given.get<std::string>() : python_text(given), attr = c["attr"];
    if (!known.contains(op)) throw std::invalid_argument("Unknown operator: " + op + ". Must be one of: eq, gt, gte, lt, lte, in, contains, regex, changed, unchanged");
    if (compares_snapshots(op)) {
        if (c.contains("value")) throw std::invalid_argument("The '" + op + "' operator compares snapshots and does not accept a value.");
        if (attr.starts_with("snapshots."))
            throw std::invalid_argument("The '" + op + "' operator resolves '" + attr + "' within each snapshot dict, not the top-level condition context. Use the bare attribute name (e.g. 'status') "
                                        "rather than a snapshot path (e.g. 'snapshots.prechange.status'), which is only valid with standard operators.");
        return;
    }
    if (!c.contains("value")) throw std::invalid_argument("A value is required for the '" + op + "' operator.");
    const auto type = fits.find(type_name(c["value"]));
    if (type == fits.end()) throw std::invalid_argument("Unsupported value type: " + type_text(c["value"]));
    if (!type->second.contains(op)) throw std::invalid_argument("Invalid type for " + op + " operation: " + type_text(c["value"]));
}

struct WrongType : std::runtime_error { using runtime_error::runtime_error; };

bool compare(const std::string& op, const Json& value, const Json& wanted) {
    if (op == "eq") return same(value, wanted);
    if (op == "in") return std::ranges::any_of(wanted, [&](const Json& x) { return same(x, value); });
    if (op == "contains") {
        if (value.is_array()) return std::ranges::any_of(value, [&](const Json& x) { return same(x, wanted); });
        if (value.is_object() && !wanted.is_array()) return wanted.is_string() && value.contains(wanted.get<std::string>());
        if (value.is_string() && wanted.is_string()) return value.get_ref<const std::string&>().contains(wanted.get_ref<const std::string&>());
        throw WrongType(type_name(value) + " cannot contain " + type_name(wanted));
    }
    if (op == "regex") {
        if (!value.is_string()) throw WrongType("expected text, got " + type_name(value));
        const std::string& s = value.get_ref<const std::string&>();
        if (s.size() > 10000) throw WrongType("the text is too long to search");  // std::regex uses the stack for every character
        try {
            return std::regex_search(s, compile_regex(wanted), std::regex_constants::match_continuous);
        } catch (const std::regex_error&) { throw WrongType("this regular expression is not supported: " + wanted.get<std::string>()); }
    }
    const Json a = as_number(value);
    if (!a.is_number()) throw WrongType("'" + op + "' not supported between " + type_name(value) + " and " + type_name(wanted));
    const auto order = nlohmann::json(a) <=> nlohmann::json(as_number(wanted));
    return op == "gt" ? order > 0 : op == "gte" ? order >= 0 : op == "lt" ? order < 0 : order <= 0;
}

// Whether the path names a snapshot that this kind of event does not have, for an attribute the other snapshot does have.
bool absent_snapshot(const std::vector<std::string>& path, const Json& data) {
    if (path.size() < 2 || path[0] != "snapshots" || !data.contains("snapshots") || !data["snapshots"].is_object()) return false;
    const Json& snapshots = data["snapshots"];
    if ((path[1] != "prechange" && path[1] != "postchange") || !snapshots.contains(path[1]) || !snapshots[path[1]].is_null()) return false;
    const Json other = snapshots.value(path[1] == "prechange" ? "postchange" : "prechange", Json());
    if (path.size() == 2 || other.is_null()) return true;
    try { return walk(other, std::span(path).subspan(2), true).has_value(); } catch (const NoSuchPath&) { return false; }
}

bool match_condition(const Json& c, const Json& data) {
    const std::string op = c.value("op", "eq"), attr = c["attr"];
    const auto path = split(attr, '.');
    const bool negate = c.contains("negate") && !c["negate"].is_null() && !same(c["negate"], 0) && c["negate"] != "";
    if (compares_snapshots(op)) {
        const Json snapshots = data.value("snapshots", Json());
        std::optional<Json> values[2];
        bool any = false, found = false;
        for (int i = 0; i < 2; ++i) {
            const Json snapshot = snapshots.is_object() ? snapshots.value(i ? "postchange" : "prechange", Json()) : Json();
            if (snapshot.is_null()) continue;
            any = true;
            try { values[i] = walk(snapshot, path, true); } catch (const NoSuchPath&) {}
            found |= values[i].has_value();
        }
        if (!any) throw std::runtime_error("No snapshot data available for '" + op + "' operator: " + attr + ".");
        if (!found) throw std::runtime_error("Invalid key path for '" + op + "' operator: " + attr + ". Snapshots store raw field values, so choice fields have no '.value' suffix.");
        const bool changed = values[0].has_value() != values[1].has_value() || (values[0] && !same(*values[0], *values[1]));
        return (op == "changed") == changed ? !negate : negate;
    }
    const bool absent = absent_snapshot(path, data);
    Json value;
    if (!absent) {
        std::optional<Json> found;
        try { found = walk(data, path); } catch (const NoSuchPath& why) { throw std::runtime_error("Invalid key path: " + attr + " (" + why.what() + ")"); }
        if (!found) throw std::runtime_error("Invalid key path: " + attr);
        value = *found;
    }
    bool result = false;
    try { result = compare(op, value, c["value"]); } catch (const WrongType& why) {
        if (!absent) throw std::runtime_error("Invalid data type at '" + attr + "' for '" + op + "' evaluation: " + why.what());
    }
    return result != negate;
}

// --- carrying out rules ---

Json parsed(const Json& column) { return column.is_string() ? Json::parse(column.get_ref<const std::string&>(), nullptr, false) : Json(); }

std::string cut(std::string s, size_t bytes) {
    if (s.size() <= bytes) return s;
    s.resize(bytes);
    while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();
    if (!s.empty() && (s.back() & 0x80)) s.pop_back();
    return s;
}

std::int64_t add_job(Writer& w, const Json& rule, const std::string& name, const Json& data, const std::string& error) {
    const std::string id = random_text(32);
    std::string uuid;  // of random letters and digits; make it hexadecimal
    for (size_t i = 0; i < 32; ++i) uuid += (i == 8 || i == 12 || i == 16 || i == 20 ? "-" : "") + std::string(1, "0123456789abcdef"[static_cast<unsigned char>(id[i]) % 16]);
    const std::string now = now_text();
    return w.db.insert("core_job", {{"object_type_id", w.s.cat.at("extras.eventrule").content_type}, {"object_id", rule["id"]}, {"name", cut(name, 200)}, {"created", now},
                                    {"completed", error.empty() ? Json() : Json(now)}, {"user_id", w.actor.user.id ? Json(w.actor.user.id) : Json()}, {"status", error.empty() ? "pending" : "failed"},
                                    {"data", data.dump(-1, ' ', false, Json::error_handler_t::replace)}, {"error", error}, {"job_id", uuid}, {"queue_name", "default"}, {"notifications", "never"}, {"log_entries", "[]"}});
}

std::string iso_now() {
    std::string t = now_text();
    t.back() = '+';
    return t + "00:00";
}

const std::map<std::string, std::string> public_names{{"object_created", "created"}, {"object_updated", "updated"}, {"object_deleted", "deleted"}};

constexpr int max_script_depth = 5;  // a run at this depth starts no further script

bool carry_out(Writer& w, const Json& rule, const Writer::Event& ev, const Json& data, const Json& snapshots, bool& script) {
    const std::string action = rule["action_type"], name = rule["name"];
    const Json about{{"event", public_names.at(ev.type)}, {"event_rule", name}, {"object_type", ev.e->key}, {"object_id", ev.id}, {"object", data.value("display", "")}};
    if (const Json conditions = parsed(rule["conditions"]); conditions.is_object() && !conditions.empty()) {
        Json all = data;
        all["snapshots"] = snapshots;
        try {
            if (!conditions_match(conditions, all)) return false;
        } catch (const std::exception& why) {
            add_job(w, rule, "Event rule " + name, about, std::string("The conditions of this rule do not fit the object: ") + why.what());
            return false;
        }
    }
    if (action == "notification") {
        const Json group = rule["action_object_id"];
        if (w.get("extras.notificationgroup", group).is_null()) return add_job(w, rule, "Event rule " + name, about, "The notification group no longer exists."), false;
        for (const Json& u : w.db.query("SELECT user_id AS id FROM extras_notificationgroup_users WHERE notificationgroup_id = ?1 UNION SELECT g.user_id FROM users_user_groups g "
                                        "JOIN extras_notificationgroup_groups n ON n.group_id = g.group_id WHERE n.notificationgroup_id = ?1", {group}))
            w.db.query("INSERT INTO extras_notification (created, read, user_id, object_type_id, object_id, object_repr, event_type) VALUES (?1, NULL, ?2, ?3, ?4, ?5, ?6) "
                       "ON CONFLICT (object_type_id, object_id, user_id) DO UPDATE SET object_repr = excluded.object_repr, event_type = excluded.event_type",
                       {now_text(), u["id"], ev.e->content_type, ev.id, cut(data.value("display", ""), 200), ev.type});
        w.s.forget();
        return false;
    }
    if (action == "script") {
        if (w.actor.depth >= max_script_depth) return add_job(w, rule, "Event rule " + name, about, "Stopped: five script runs have already followed each other, so no further script is started."), false;
        if (!settings().scripts) return add_job(w, rule, "Event rule " + name, about, "Custom scripts are off: set scripts to on in the settings."), false;
        if (w.db.scalar("SELECT id FROM extras_script WHERE id = ?1", {rule["action_object_id"].get<std::int64_t>()}).is_null()) return add_job(w, rule, "Event rule " + name, about, "The script no longer exists."), false;
        Json merged = parsed(rule["action_data"]);  // the object's own fields win, as for webhooks
        if (!merged.is_object()) merged = Json::object();
        merged.update(data);
        start_script(w.db, w.s.cat, rule["action_object_id"].get<std::int64_t>(), w.actor.user.id, merged, true, "", 0, rule["id"].get<std::int64_t>(), w.actor.depth + 1);
        script = true;
        return false;
    }
    if (action != "webhook") return add_job(w, rule, "Event rule " + name, about, "Skipped: unknown action type \"" + action + "\"."), false;
    const Json hook = w.get("extras.webhook", rule["action_object_id"]);
    if (hook.is_null()) return add_job(w, rule, "Event rule " + name, about, "The webhook no longer exists."), false;

    Json merged = parsed(rule["action_data"]);  // the object's own fields win
    if (!merged.is_object()) merged = Json::object();
    merged.update(data);
    Json context{{"event", public_names.at(ev.type)}, {"timestamp", iso_now()}, {"object_type", ev.e->key}, {"data", merged}};
    Json request{{"id", w.actor.request}, {"path", w.actor.path}, {"path_info", w.actor.path}, {"method", w.actor.method}, {"GET", w.actor.args}, {"user", w.actor.user.name}};
    context["request"] = request, context["snapshots"] = snapshots;
    if (!ev.changes.empty()) context["object_change_ids"] = ev.changes;
    const auto job = add_job(w, rule, "Webhook " + hook["name"].get<std::string>(), about, "");
    w.db.insert("nbx_webhook", {{"job_id", job}, {"webhook_id", hook["id"]}, {"context", context.dump(-1, ' ', false, Json::error_handler_t::replace)}});
    return true;
}

bool run_rules(Writer& w, bool& scripts) {
    bool queued = false;
    Store all(w.s.cat, w.db, User::system(), w.s.config);  // receivers get the whole object, not what this user may see
    for (const Writer::Event& ev : w.events) {
        const auto rules = w.db.query("SELECT r.* FROM extras_eventrule r WHERE r.enabled = 1 AND r.id IN (SELECT eventrule_id FROM extras_eventrule_object_types WHERE contenttype_id = ?1) "
                                      "AND EXISTS (SELECT 1 FROM json_each(r.event_types) WHERE value = ?2) ORDER BY r.name", {ev.e->content_type, ev.type});
        if (rules.empty()) continue;
        all.forget(), w.s.forget();
        Json data = ev.data, after;
        if (ev.type != "object_deleted") {
            const Json row = all.get(*ev.e, ev.id);
            if (row.is_null()) continue;
            data = Serializer(all, "").full(*ev.e, row), after = w.change_data(*ev.e, row);
        }
        for (const Json& rule : rules) {
            // Whatever goes wrong with a rule, the change itself stands.
            try {
                Transaction one(w.db);
                bool script = false;
                const bool sends = carry_out(w, rule, ev, data, {{"prechange", ev.before}, {"postchange", after}}, script);
                one.commit();
                queued |= sends;
                scripts |= script;
            } catch (const std::exception& why) {
                std::println(stderr, "event rule {}: {}", rule["name"].get<std::string>(), why.what());
            }
        }
    }
    return queued;
}

}  // namespace

void prepare_events(Db& db) { db.exec("CREATE TABLE IF NOT EXISTS nbx_webhook (job_id INTEGER PRIMARY KEY, webhook_id INTEGER NOT NULL, context TEXT NOT NULL);"); }

void check_conditions(const Json& rules) {
    if (!rules.is_object()) throw std::invalid_argument("Ruleset must be a dictionary, not " + type_text(rules) + ".");
    if (rules.size() != 1) return check_condition(rules);
    if (!is_ruleset(rules)) throw std::invalid_argument("Invalid logic type: must be 'AND' or 'OR'. Please check documentation.");
    const Json& all = rules.begin().value();
    if (!all.is_array()) throw std::invalid_argument(wrong_keys);
    for (const Json& r : all) is_ruleset(r) ? check_conditions(r) : check_condition(r);
}

bool conditions_match(const Json& rules, const Json& data) {
    check_conditions(rules);
    if (!is_ruleset(rules)) return match_condition(rules, data);
    const auto one = [&](const Json& r) { return is_ruleset(r) ? conditions_match(r, data) : match_condition(r, data); };
    const Json& all = rules.begin().value();
    return rules.contains("or") ? std::ranges::any_of(all, one) : std::ranges::all_of(all, one);
}

// Notes what happened to an object, once per request however often it is saved.
void Writer::event(const Object& o, const char* type) {
    const auto& features = o.e->spec->value("features", Json::array());
    if (std::ranges::find(features, Json("event_rules")) == features.end()) return;
    if (o.e->key == "extras.eventrule") watched_.reset();  // may well be about itself
    else {
        if (!watched_) {
            watched_.emplace();
            for (const Json& t : db.query("SELECT DISTINCT t.contenttype_id AS id FROM extras_eventrule_object_types t JOIN extras_eventrule r ON r.id = t.eventrule_id WHERE r.enabled = 1")) watched_->insert(t["id"].get<std::int64_t>());
        }
        if (!watched_->contains(o.e->content_type)) return;
    }
    const std::int64_t id = o.id();
    auto it = std::ranges::find_if(events, [&](const Event& x) { return x.e == o.e && x.id == id; });
    if (it == events.end()) it = events.insert(it, Event{o.e, id, type, o.snapshot, nullptr, {}});
    if (std::string_view(type) == "object_deleted") {
        Store all(s.cat, db, User::system(), s.config);
        it->type = type, it->data = Serializer(all, "").full(*o.e, o.row);
    }
    if (const auto change = logged_.find({o.e->key, id}); change != logged_.end() && !std::ranges::contains(it->changes, change->second)) it->changes.push_back(change->second);
}

void Writer::commit(Transaction& t) {
    bool queued = false, scripts = false;
    try {
        queued = !events.empty() && run_rules(*this, scripts);
    } catch (const std::exception& why) { std::println(stderr, "event rules: {}", why.what()); }
    t.commit();
    files.keep(db);
    events.clear();
    if (queued) WebhookSender::wake();
    if (scripts) ScriptRunner::wake();
    if (sync_waits) SourceSyncer::wake(), sync_waits = false;
}

// --- webhooks ---

namespace {

std::string trim(const std::string& s) {
    const auto a = s.find_first_not_of(" \t\r\n\v\f"), b = s.find_last_not_of(" \t\r\n\v\f");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// Drops what cannot travel in a header: anything but printable ASCII and U+00A0 to U+00FF.
py::Value header_safe(jinja::Engine&, const py::Value& v, py::Args&) {
    std::string out;
    for (const char32_t c : py::decode(py::str(v)))
        if ((c >= 0x20 && c < 0x7F) || (c >= 0xA0 && c <= 0xFF)) out += py::encode({c});
    return out;
}

}  // namespace

std::string render_text(const std::string& source, const Json& context) {
    if (!source.contains("{{") && !source.contains("{%") && !source.contains("{#")) return source.ends_with('\n') ? source.substr(0, source.size() - 1) : source;
    jinja::Options o;
    o.filters["header_safe"] = header_safe;
    o.filters["env"] = [](jinja::Engine&, const py::Value&, py::Args&) { return py::Value(); };
    jinja::Context all;
    for (const auto& [k, v] : context.items()) all.emplace_back(k, py::from_json(v));
    try { return jinja::render(source, all, o); } catch (const py::Error& why) { throw std::runtime_error("Error in the template: " + jinja::error_text(why)); }
}

std::string signature(const std::string& body, const std::string& secret) {
    unsigned char mac[EVP_MAX_MD_SIZE];
    unsigned size = 0;
    if (!HMAC(EVP_sha512(), secret.data(), int(secret.size()), reinterpret_cast<const unsigned char*>(body.data()), body.size(), mac, &size)) throw std::runtime_error("cannot sign the request");
    std::string out;
    for (unsigned i = 0; i < size; ++i) out += std::format("{:02x}", mac[i]);
    return out;
}

WebAddress web_address(const std::string& url) {
    static const std::regex shape(R"((https?)://(?:([^/?#@]*)@)?([^/?#@]+)([^#]*)(?:#.*)?)", std::regex::icase);
    std::smatch m;
    const std::string text = trim(url);
    if (text.size() > 8000 || !regex_fits(text, m, shape)) throw std::runtime_error("The URL is not a valid http:// or https:// address.");
    WebAddress t;
    std::string scheme = m[1], host = m[3];
    std::ranges::transform(scheme, scheme.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (std::ranges::any_of(host, [](unsigned char c) { return c <= 0x20 || c == 0x7F || c == '\\'; })) throw std::runtime_error("The URL is not a valid http:// or https:// address.");
    t.origin = scheme + "://" + host;
    if (m[2].matched) {
        const std::string who = m[2];
        const auto colon = who.find(':');
        t.has_user = true, t.user = httplib::decode_uri_component(who.substr(0, colon)), t.password = colon == std::string::npos ? "" : httplib::decode_uri_component(who.substr(colon + 1));
    }
    std::string rest = m[4];
    if (!rest.starts_with('/')) rest = "/" + rest;
    for (unsigned char c : rest) t.path += c <= 0x20 || c >= 0x7F || std::string_view("\"<>\\^`{|}").contains(char(c)) ? std::format("%{:02X}", c) : std::string(1, char(c));
    return t;
}

WebAddress redirected(const WebAddress& from, const std::string& to) {
    if (to.starts_with("//")) return web_address(from.origin.substr(0, from.origin.find(':') + 1) + to);
    if (to.starts_with('/')) return web_address(from.origin + to);
    if (to.contains("://")) return web_address(to);
    const std::string folder = from.path.substr(0, from.path.find('?'));
    return web_address(from.origin + folder.substr(0, folder.rfind('/') + 1) + to);
}

struct WebhookSender::State {
    std::string database;
    std::mutex lock;
    std::condition_variable changed;
    bool work = true, stop = false, aborted = false, done = false;
    int socket = -1;  // of the webhook being sent
};

namespace {

std::mutex current_lock;
std::weak_ptr<WebhookSender::State> current;

// Header values travel as Latin-1.
std::string header_value(const std::string& name, const std::string& value) {
    std::string out;
    for (size_t i = 0; i < value.size(); ++i) {
        const unsigned char c = value[i], d = i + 1 < value.size() ? value[i + 1] : 0;
        if (c == '\t' || (c >= 0x20 && c < 0x7F)) out += char(c);
        else if ((c == 0xC2 || c == 0xC3) && (d & 0xC0) == 0x80) out += char(((c & 3) << 6) | (d & 0x3F)), ++i;
        else throw std::runtime_error("The header " + name + " contains characters that cannot be sent.");
    }
    return out;
}

using Headers = std::vector<std::pair<std::string, std::string>>;
bool same_name(const std::string& a, const std::string& b) { return std::ranges::equal(a, b, [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); }); }
void drop(Headers& all, const char* name) { std::erase_if(all, [&](const auto& h) { return same_name(h.first, name); }); }

Headers parse_headers(const std::string& text, Headers out) {
    for (const std::string& line : split(text, '\n')) {
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string name = trim(line.substr(0, colon));
        if (name.empty() || name.find_first_not_of("!#$%&'*+-.^_`|~0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string::npos) throw std::runtime_error("The additional headers contain an invalid name.");
        drop(out, name.c_str());
        if (same_name(name, "Content-Length") || same_name(name, "Transfer-Encoding")) continue;  // ours to say
        out.push_back({name, header_value(name, trim(line.substr(colon + 1)))});
    }
    return out;
}

// A receiver's answer, safe to store and show.
std::string excerpt(std::string s) {
    s = cut(std::move(s), 500);
    for (char& c : s)
        if (static_cast<unsigned char>(c) < 0x20 && c != '\n') c = ' ';
    try { (void)Json(s).dump(); } catch (const Json::exception&) {
        for (char& c : s)
            if (c & 0x80) c = '?';
    }
    return s;
}

Delivery deliver(WebhookSender::State& state, const Json& hook, const Json& context) {
    std::string body, method = hook["http_method"];
    WebAddress to;
    Headers headers;
    try {
        headers = parse_headers(render_text(hook["additional_headers"], context), {{"Content-Type", header_value("Content-Type", hook["http_content_type"])}});
        const std::string source = hook["body_template"];
        body = source.empty() ? context.dump(-1, ' ', true, Json::error_handler_t::replace) : render_text(source, context);
        to = web_address(render_text(hook["payload_url"], context));
    } catch (const std::exception& why) { return {false, std::string("Nothing was sent. ") + why.what(), nullptr}; }
    if (to.has_user) drop(headers, "Authorization"), headers.push_back(httplib::make_basic_authentication_header(to.user, to.password));
    if (const std::string secret = hook["secret"]; !secret.empty()) drop(headers, "X-Hook-Signature"), headers.push_back({"X-Hook-Signature", signature(body, secret)});

    const std::string ca = hook["ca_file_path"].is_string() ? hook["ca_file_path"].get<std::string>() : "";
    if (!ca.empty() && !std::filesystem::is_regular_file(ca)) return {false, "Nothing was sent. The CA file " + ca + " does not exist.", nullptr};
    const int timeout = hook["timeout"].is_number_integer() ? hook["timeout"].get<int>() : 60;
    for (int hops = 0; hops <= 30; ++hops) {
        httplib::Client client(to.origin);
        if (!client.is_valid()) return {false, "The URL is not a valid http:// or https:// address.", nullptr};
        client.set_connection_timeout(timeout), client.set_read_timeout(timeout), client.set_write_timeout(timeout);
        client.set_max_timeout(300s);  // in all, however slowly an answer trickles in
        client.set_keep_alive(false), client.set_follow_location(false), client.set_path_encode(false), client.set_decompress(false);
        client.enable_server_certificate_verification(hook["ssl_verification"] == 1 || !ca.empty());
        if (!ca.empty()) client.set_ca_cert_path(ca);
        client.set_socket_options([&](socket_t s) {
            const std::lock_guard hold(state.lock);
            state.socket = s;
            if (state.aborted) ::shutdown(s, SHUT_RDWR);
        });
        httplib::Request req;
        req.method = method, req.path = to.path, req.body = body;
        for (const auto& [k, v] : headers) req.headers.emplace(k, v);
        if (!req.has_header("User-Agent")) req.headers.emplace("User-Agent", "netbox-cxx");
        int status = 0;
        std::string answer, location;
        req.response_handler = [&](const httplib::Response& r) { return status = r.status, location = r.get_header_value("Location"), true; };
        req.content_receiver = [&](const char* data, size_t n, size_t, size_t) { return answer.append(data, std::min(n, size_t(65536) - answer.size())), answer.size() < 65536; };
        httplib::Response res;
        httplib::Error error = httplib::Error::Success;
        const bool sent = client.send(req, res, error);
        {
            const std::lock_guard hold(state.lock);
            state.socket = -1;
            if (state.aborted) return {false, "Cut off because the server was stopping. It may or may not have arrived.", nullptr};
        }
        if (!sent && !(error == httplib::Error::Canceled && status)) {  // stopping at a very long answer is fine
            using enum httplib::Error;
            const bool late = error == ConnectionTimeout || error == Read || error == Timeout;
            const std::string where = to.origin + ": ";
            if (error == SSLServerVerification || error == SSLServerHostnameVerification) return {false, where + "the server's certificate could not be verified.", nullptr};
            return {false, where + (error == Connection ? "could not connect." : late ? std::format("no complete answer within {} seconds, or the connection was dropped.", timeout) : httplib::to_string(error)), nullptr};
        }
        if (const bool moved = status == 301 || status == 302 || status == 303 || status == 307 || status == 308; moved && !location.empty()) {
            WebAddress next;
            try {
                next = redirected(to, location);
            } catch (const std::exception&) { return {false, std::format("Status {} pointed to an address that cannot be used.", status), status}; }
            if (next.origin != to.origin) drop(headers, "Authorization"), drop(headers, "Cookie"), drop(headers, "Host");
            if ((status == 303 && method != "HEAD") || status == 302 || (status == 301 && method == "POST")) method = "GET";
            if (status != 307 && status != 308) body.clear(), drop(headers, "Content-Type");
            to = next;
            continue;
        }
        if (status >= 200 && status <= 299) return {true, "", status};
        return {false, std::format("Status {} returned with content '{}'", status, excerpt(answer)), status};
    }
    return {false, "Too many redirects.", nullptr};
}

void finish(Db& db, const Json& job, const Delivery& d) {
    Transaction t(db);
    Json data = parsed(db.scalar("SELECT data FROM core_job WHERE id = ?1", {job}));
    if (!data.is_object()) data = Json::object();
    if (!d.status.is_null()) data["response_status"] = d.status;
    db.query("UPDATE core_job SET status = ?1, completed = ?2, error = ?3, data = ?4 WHERE id = ?5", {d.ok ? "completed" : "failed", now_text(), d.error, data.dump(-1, ' ', false, Json::error_handler_t::replace), job});
    db.query("DELETE FROM nbx_webhook WHERE job_id = ?1", {job});
    t.commit();
}

void send_all(WebhookSender::State& state) {
    Db db(state.database, Db::Mode::ReadWrite);
    prepare_events(db);
    for (const Json& r : db.query("SELECT q.job_id FROM nbx_webhook q LEFT JOIN core_job j ON j.id = q.job_id WHERE j.status IS NOT 'pending'"))
        finish(db, r["job_id"], {false, "Interrupted before the result was known, probably because the server stopped. It may or may not have arrived.", nullptr});
    while (true) {
        {
            std::unique_lock hold(state.lock);
            state.changed.wait(hold, [&] { return state.work || state.stop; });
            if (state.stop) return;
            state.work = false;
        }
        while (true) {
            {
                const std::lock_guard hold(state.lock);
                if (state.stop) return;
            }
            const auto next = db.query("SELECT q.job_id, q.webhook_id, q.context FROM nbx_webhook q JOIN core_job j ON j.id = q.job_id WHERE j.status = 'pending' ORDER BY q.job_id LIMIT 1");
            if (next.empty()) break;
            const Json& q = next[0];
            // Taken before it is sent: whatever happens now, it is not sent again.
            if (db.query("UPDATE core_job SET status = 'running', started = ?1 WHERE id = ?2 AND status = 'pending' RETURNING id", {now_text(), q["job_id"]}).empty()) continue;
            const auto hook = db.query("SELECT * FROM extras_webhook WHERE id = ?1", {q["webhook_id"]});
            Delivery d{false, "Nothing was sent. The webhook no longer exists.", nullptr};
            if (!hook.empty()) try { d = deliver(state, hook[0], Json::parse(q["context"].get<std::string>())); } catch (const std::exception& why) { d.error = why.what(); }
            finish(db, q["job_id"], d);
        }
    }
}

void run(std::shared_ptr<WebhookSender::State> state) {
    while (true) {
        try { send_all(*state); } catch (const std::exception& why) { std::println(stderr, "webhooks: {}", why.what()); }
        std::unique_lock hold(state->lock);
        if (!state->stop) state->changed.wait_for(hold, 10s, [&] { return state->stop; }), state->work = true;  // the database was busy, or worse
        if (!state->stop) continue;
        state->done = true;
        state->changed.notify_all();
        return;
    }
}

}  // namespace

WebhookSender::WebhookSender(std::string database) : state_(std::make_shared<State>()) {
    state_->database = std::move(database);
    {
        const std::lock_guard hold(current_lock);
        current = state_;
    }
    thread_ = std::thread(run, state_);
}

WebhookSender::~WebhookSender() {
    {
        std::unique_lock hold(state_->lock);
        state_->stop = true;
        state_->changed.notify_all();
        const auto done = [&] { return state_->done; };
        if (!state_->changed.wait_for(hold, 5s, done)) {
            state_->aborted = true;
            if (state_->socket >= 0) ::shutdown(state_->socket, SHUT_RDWR);
            if (!state_->changed.wait_for(hold, 3s, done)) {  // stuck looking up a name; the thread owns all it uses
                thread_.detach();
                return;
            }
        }
    }
    thread_.join();
}

void WebhookSender::wake() {
    std::shared_ptr<State> state;
    {
        const std::lock_guard hold(current_lock);
        state = current.lock();
    }
    if (!state) return;
    {
        const std::lock_guard hold(state->lock);
        state->work = true;
    }
    state->changed.notify_all();
}

}  // namespace nbx
