// Creating, changing and deleting objects: input checks, NetBox's model rules, side effects and the change log.
// Callers open a Transaction and call Store::forget() after rolling back.
#pragma once
#include <functional>
#include <set>

#include "core/store.hpp"

namespace nbx {

// Why a request was not carried out, as the REST API words it.
struct Rejected : std::runtime_error {
    Rejected(int status, Json body) : std::runtime_error(body.dump(-1, ' ', false, Json::error_handler_t::replace)), status(status), body(std::move(body)) {}
    int status;
    Json body;
};
struct Protected : Rejected {  // 409: other objects depend on this one
    using Rejected::Rejected;
    size_t count = 0;
};
inline const std::string all_fields = "__all__";
[[noreturn]] void invalid(const std::string& field, const std::string& message);  // 400, {"field": ["message"]}
[[noreturn]] void refuse(const std::string& message);                             // 400, {"detail": "message"}
[[noreturn]] void denied(const std::string& message = "You do not have permission to perform this action.");

using Ids = std::vector<std::int64_t>;

struct Object {
    const Entry* e = nullptr;
    Json row;                          // as stored, keyed by column
    Json stored;                       // what the database holds; null while adding
    Json snapshot;                     // change log form of the object before the change
    std::map<std::string, Ids> many;   // many-to-many relations to set after saving
    Json special = Json::object();     // input that is not a column: port mappings, cable ends, a MAC address shortcut

    bool adding() const { return stored.is_null(); }
    Json id() const { return row.at(std::string(e->pk->column)); }
    bool has(const char* column) const { return row.contains(column); }
    Json& operator[](const char* column) { return row.at(column); }
    const Json& operator[](const char* column) const { return row.at(column); }
    bool changed(const char* column) const { return adding() || stored.at(column) != row.at(column); }
    const Json& old(const char* column) const { static const Json none; return adding() ? none : stored.at(column); }
    bool truthy(const char* column) const;  // set, and neither empty nor zero
};

// The REST fields of an object, and those NetBox offers only in its form.
inline Json with_form_fields(const Entry& e, Json fields) {
    if (e.key == "extras.eventrule") fields.push_back({{"name", "action_data"}, {"source", "action_data"}, {"class", "JSONField"}, {"null", true}});
    return fields;
}

class Writer;
struct Rules {
    using Step = std::function<void(Writer&, Object&)>;
    Step validate;  // of requests only; the rest also applies to changes made by other rules
    Step clean, before_save, after_save, before_delete, after_delete;
    std::function<void(Writer&, Object&, const std::string& relation, const Ids& added, const Ids& removed)> many_changed;
    std::string refusal;       // set when we cannot yet do everything NetBox does on a change
    bool delete_only = false;  // the refusal does not apply to deleting
};
const Rules& rules_for(const std::string& key);

struct Actor {
    const User& user;
    std::string request, message;
    std::string path = "", method = "";  // of the web request, for event rules
    Json args = Json::object();
};

class Writer {
public:
    Writer(Store& s, Actor actor) : s(s), db(s.db), actor(std::move(actor)) {}

    // As the REST API does it. Each checks the user's permission on the object as it was and as it ends up.
    std::int64_t create(const Entry& e, const Json& input);
    void update(const Entry& e, const Json& id, const Json& input, bool partial);
    void remove(const Entry& e, const Json& id);
    void check_allowed(const Entry& e, const Json& id, string_view action);
    bool defer_check = false;  // bulk requests check all objects at the end

    // For rules
    Object blank(const Entry& e) const;
    Object load(const Entry& e, const Json& id);
    void full_clean(Object& o);                 // throws Rejected
    void save(Object& o, bool log = true);
    void log(Object& o, const char* action);
    void log_result(Object& o);                         // what an update led to, when rules changed more after saving
    Json change_data(const Entry& e, const Json& row);  // an object as the change log keeps it
    void set_many(Object& o, const std::string& relation, const Ids& ids);
    void erase(const Entry& e, const Json& id);
    bool deleting(const std::string& key, std::int64_t id) const { return deleting_.contains({key, id}); }
    void erase_rows(const Entry& e, const std::string& where, const Params& params);
    void touch(const std::string& sql, const Params& params) { db.query(sql, params); s.forget(); }  // unlogged side effects
    const Json& get(const char* key, const Json& id) { return s.get(s.cat.at(key), id); }
    std::string name(const char* key, const Json& id) { return s.display(s.cat.at(key), get(key, id)); }

    [[noreturn]] void protect(std::vector<std::pair<const Entry*, std::int64_t>> by);  // refuses a deletion on behalf of these

    // Event rules see each changed object once per request, as it ends up.
    struct Event { const Entry* e; std::int64_t id; std::string type; Json before, data; std::vector<std::int64_t> changes; };
    std::vector<Event> events;
    void commit(Transaction& t);  // carries out event rules, then commits

    const Peppers* peppers = nullptr;                   // needed to make API tokens
    std::string fresh_token;
    std::map<std::int64_t, std::string> token_secrets;  // of tokens made by this request; shown once

    Store& s;
    Db& db;
    Actor actor;

private:
    void parse(Object& o, const Json& input, bool partial);
    void unique_checks(const Object& o, Json& errors, const std::set<std::string>& skip);
    void custom_validators(Object& o, const char* setting);
    void check_custom_fields(Object& o);
    void place_in_tree(Object& o);
    void count(const Entry& e, const Json& before, const Json& after);
    void notify(const Object& o, const char* event);
    void event(const Object& o, const char* type);
    std::optional<std::set<std::int64_t>> watched_;  // content types that enabled event rules are about
    void save_many(Object& o);
    void apply_tags(Object& o);

    std::map<std::pair<std::string, std::int64_t>, std::int64_t> logged_;  // latest change record per object
    std::set<std::pair<std::string, std::int64_t>> deleting_;
};

Json to_stored(const Field& f, const Json& value);  // the inverse of Store::value
std::optional<std::string> mac_text(const std::string& text, size_t bytes = 6);  // AA:BB:CC:...
std::pair<Json, Json> single_protocol(const Json& mappings);  // the older form: a protocol and its ports, or null for several protocols
Json port_mappings(const Json& list);               // checked and in standard form; throws Rejected for "port_mappings"
std::string python_text(const Json& v);             // how NetBox's messages show a value
Json custom_field_error(Store& s, const Json& field, const Json& value);  // message, or null

}  // namespace nbx
