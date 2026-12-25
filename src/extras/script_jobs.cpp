#include "extras/script_jobs.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <regex>
#include <set>
#include <stdexcept>

#include "core/auth.hpp"
#include "core/decimal.hpp"
#include "core/ip.hpp"
#include "core/query.hpp"
#include "core/settings.hpp"
#include "extras/script_files.hpp"
#include "extras/scripts.hpp"

namespace nbx {

struct ScriptRunState {
    std::string database, root;
    std::mutex lock;
    std::condition_variable changed;
    bool work = true, stop = false;  // stop: the thread ends
    std::atomic<bool> halt{false};   // set with stop: a running script is killed
};

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;

std::mutex current_lock;
std::weak_ptr<ScriptRunState> current;

std::string text_of(const Json& value) { return value.is_string() ? value.get<std::string>() : std::string(); }

// A row of core_job for a run. The data column holds {"data": the variables, "commit": bool}, as the run needs them.
std::int64_t queue_row(Db& db, std::int64_t type, std::int64_t script, const std::string& name, const Json& user, const Json& wrapper, const Json& scheduled, const Json& interval) {
    return db.insert("core_job", {{"object_type_id", type}, {"object_id", script}, {"name", name}, {"created", now_text()}, {"scheduled", scheduled}, {"interval", interval}, {"user_id", user},
                                  {"status", scheduled.is_null() ? "pending" : "scheduled"}, {"data", wrapper.dump()}, {"error", ""}, {"job_id", random_text(43)}, {"queue_name", "default"},
                                  {"notifications", "never"}, {"log_entries", "[]"}});
}

// Sets the outcome of a row; a null data or log keeps what the row has.
void finish(Db& db, const Json& job, const std::string& status, const std::string& error, std::int64_t took, const Json& log, const Json& data) {
    db.query("UPDATE core_job SET status = ?1, completed = ?2, error = ?3, execution_time = ?4, data = COALESCE(?5, data), log_entries = COALESCE(?6, log_entries) WHERE id = ?7",
             {status, now_text(), error, took, data.is_null() ? Json() : Json(data.dump()), log.is_null() ? Json() : Json(log.dump()), job});
}

// Microseconds since 1970 of a time as stored (UTC, to the second).
std::int64_t micro_of(const std::string& text) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    std::sscanf(text.c_str(), "%4d-%2d-%2d%*c%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &s);
    std::tm t{};
    t.tm_year = y - 1900, t.tm_mon = mo - 1, t.tm_mday = d, t.tm_hour = h, t.tm_min = mi, t.tm_sec = s;
    return std::int64_t(timegm(&t)) * 1000000;
}

// Runs what the row asks for. Every reason it cannot run is one sentence in "error" and no "ran": such a row gives no next run.
Json execute(ScriptRunState& me, Db& db, const Catalog& cat, const Json& row, const Json& wrapper) {
    const auto refused = [](const std::string& why) { return Json{{"status", "errored"}, {"error", why}, {"log", Json::array()}, {"result", nullptr}, {"ran", false}}; };
    if (!settings().scripts) return refused("Custom scripts are off: set scripts to on in the settings.");
    const User who = row["user_id"].is_null() ? User() : User::load(db, cat, row["user_id"].get<std::int64_t>());
    if (who.id == 0) return refused("The user who started this run is not active or does not exist.");
    const auto found = db.query("SELECT s.name, s.is_executable, m.file_path FROM extras_script s JOIN core_managedfile m ON m.id = s.module_id WHERE s.id = ?1", {row["object_id"]});
    if (found.empty()) return refused("The script no longer exists.");
    const Json& script = found[0];
    const Entry& e = cat.at("extras.script");
    if (wrapper.contains("rule")) {  // started by an event rule: the rule decides, not the user who saved the change
        if (db.scalar("SELECT 1 FROM extras_eventrule WHERE id = ?1 AND enabled = 1 AND action_type = 'script' AND action_object_id = ?2", {wrapper["rule"], row["object_id"]}).is_null())
            return refused("The event rule of this run no longer runs this script.");
    } else {
        Query q(cat, e);
        who.restrict(q, "run", e);
        q.where("o.id = " + q.param(row["object_id"].get<std::int64_t>()));
        if (q.rows(db).empty()) return refused("The user who started this run may no longer run this script.");
    }
    if (script["is_executable"] != 1) return refused("The script is not executable: its class is no longer in its file.");
    const std::string path = module_folder(me.database) + "/" + script["file_path"].get<std::string>();
    if (!fs::exists(path)) return refused("The script file is missing.");
    ScriptRun run{.cat = cat, .db = db, .user = who, .root = me.root, .python = settings().python, .path = path, .cls = script["name"].get<std::string>(),
                  .data = wrapper.value("data", Json::object()), .commit = wrapper.value("commit", false), .depth = wrapper.value("depth", 0), .time_limit = settings().script_time_limit,
                  .memory = settings().script_memory, .stop = &me.halt};
    Json out = run_script(run);
    out["ran"] = true;
    return out;
}

void run_job(ScriptRunState& me, Db& db, const Catalog& cat, const Json& row) {
    const auto begun = std::chrono::steady_clock::now();
    Json wrapper = Json::parse(row["data"].is_null() ? "{}" : row["data"].get<std::string>(), nullptr, false);
    if (!wrapper.is_object()) wrapper = Json::object();
    const Json out = execute(me, db, cat, row, wrapper);
    const std::int64_t took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begun).count();
    // As extras/jobs.py: an exception is errored; a script that finished but logged a failure is failed.
    bool logged_failure = std::any_of(out["log"].begin(), out["log"].end(), [](const Json& l) { return l.value("level", "") == "failure"; });
    const Json tests = out.value("tests", Json::object());  // a failure logged in a test method counts too
    for (const Json& counts : tests) logged_failure = logged_failure || counts.value("failure", 0) > 0;
    const std::string status = out["status"] != "completed" ? "errored" : logged_failure ? "failed" : "completed";
    finish(db, row["id"], status, text_of(out["error"]), took, out["log"], Json{{"log", out["log"]}, {"output", out["result"]}, {"tests", tests}});
    if (!out.value("ran", false) || row["interval"].is_null() || row["interval"].get<std::int64_t>() <= 0) return;
    // As core/jobs.py: the planned time (scheduled, else the start) plus the interval, and never less than a minute from now.
    const std::int64_t now = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const std::int64_t planned = row["scheduled"].is_null() ? now : micro_of(row["scheduled"].get<std::string>());
    const std::int64_t next = std::max(planned + row["interval"].get<std::int64_t>() * 60LL * 1000000, now + 60LL * 1000000);
    queue_row(db, cat.at("extras.script").content_type, row["object_id"], row["name"], row["user_id"], wrapper, time_text(next), row["interval"]);
}

// Waits up to a second for work; true when the thread must end.
bool idle(ScriptRunState& me) {
    std::unique_lock hold(me.lock);
    me.changed.wait_for(hold, 1s, [&] { return me.work || me.stop; });
    if (me.stop) return true;
    me.work = false;
    return false;
}

// One job or round that fails is reported on stderr and the thread goes on. A database that cannot be opened is tried again each second.
void serve(ScriptRunState& me) {
    while (true) {
        try {
            Db db(me.database, Db::Mode::ReadWrite);
            const Catalog cat(me.root + "/spec/connections.json", db);
            const std::int64_t type = cat.at("extras.script").content_type;
            for (const Json& j : db.query("SELECT id FROM core_job WHERE object_type_id = ?1 AND status = 'running'", {type}))
                finish(db, j["id"], "errored", "Interrupted because the server was stopped.", 0, Json(), Json());
            while (true) {
                if (idle(me)) return;
                while (!me.halt.load()) {
                    const auto next = db.query("SELECT * FROM core_job WHERE object_type_id = ?1 AND (status = 'pending' OR (status = 'scheduled' AND scheduled <= ?2)) ORDER BY created, id LIMIT 1", {type, now_text()});
                    if (next.empty()) break;
                    try {
                        db.query("UPDATE core_job SET status = 'running', started = ?1 WHERE id = ?2", {now_text(), next[0]["id"]});
                        run_job(me, db, cat, next[0]);
                    } catch (const std::exception& e) {
                        std::cerr << "script run " << next[0]["id"].dump() << ": " << e.what() << "\n";
                        try {
                            finish(db, next[0]["id"], "errored", std::string("The run stopped: ") + e.what(), 0, Json(), Json());
                        } catch (const std::exception&) {
                        }
                    }
                }
            }
        } catch (const std::exception& e) {
            std::cerr << "script runner: " << e.what() << "\n";
        }
        std::unique_lock hold(me.lock);
        if (me.changed.wait_for(hold, 1s, [&] { return me.stop; })) return;
    }
}

}  // namespace

const Entry* object_entry(const Catalog& cat, const std::string& class_name) {
    for (const auto& [key, e] : cat.entries())
        if (e.model->class_name == class_name) return &e;
    return nullptr;
}

// A decimal as posted or sent, checked as Django's forms.DecimalField does it: by its digits and exponent.
static std::string decimal_error(const Json& v, const Json& range) {
    const auto parts = decimal_parts(v);
    if (!parts) return "Enter a number.";
    const std::int64_t e = parts->exponent;
    const std::int64_t digits = e >= 0 ? parts->length + (parts->zero ? 0 : e) : std::max(parts->length, -e), decimals = e >= 0 ? 0 : -e;
    const auto too_many = [](std::int64_t most, const char* what, const char* rest) { return "Ensure that there are no more than " + std::to_string(most) + " " + what + (most == 1 ? "" : "s") + rest; };
    const bool total = range.contains("max_digits"), places = range.contains("decimal_places");
    const std::int64_t most = total ? range["max_digits"].get<std::int64_t>() : 0, after = places ? range["decimal_places"].get<std::int64_t>() : 0;
    if (total && digits > most) return too_many(most, "digit", " in total.");
    if (places && decimals > after) return too_many(after, "decimal place", ".");
    if (total && places && digits - decimals > most - after) return too_many(most - after, "digit", " before the decimal point.");
    const double x = std::strtod(parts->text.c_str(), nullptr);
    if (range.contains("min_value") && x < range["min_value"].get<double>()) return "Ensure this value is greater than or equal to " + range["min_value"].dump() + ".";
    if (range.contains("max_value") && x > range["max_value"].get<double>()) return "Ensure this value is less than or equal to " + range["max_value"].dump() + ".";
    return "";
}

// A date (YYYY-MM-DD) or, with time, a date and time as a browser's datetime-local sends it; the day must exist.
static bool moment_ok(const std::string& text, bool with_time) {
    if (!std::regex_match(text, std::regex(with_time ? R"([0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}(:[0-9]{2})?)" : R"([0-9]{4}-[0-9]{2}-[0-9]{2})"))) return false;
    const std::chrono::year_month_day day{std::chrono::year(std::stoi(text.substr(0, 4))), std::chrono::month(unsigned(std::stoi(text.substr(5, 2)))), std::chrono::day(unsigned(std::stoi(text.substr(8, 2))))};
    if (!day.ok()) return false;
    return !with_time || (std::stoi(text.substr(11, 2)) < 24 && std::stoi(text.substr(14, 2)) < 60 && (text.size() < 17 || std::stoi(text.substr(17, 2)) < 60));
}

// True when the pattern (a Python-style regex) does not find the text; a pattern that does not compile fails every value.
static bool regex_fails(const std::string& text, const std::string& pattern) {
    try {
        return !std::regex_search(text, std::regex(pattern));
    } catch (const std::regex_error&) {
        return true;
    }
}

Json script_data_errors(Store& s, const Json& fields, const Json& data) {
    Json errors = Json::object();
    for (const Json& f : fields) {
        const std::string name = f["name"].get<std::string>(), cls = f.value("class", std::string());
        const bool given = data.contains(name) && !data[name].is_null() && data[name] != "";
        const Json v = given ? data[name] : Json();
        const Json range = f.value("options", Json::object());
        const Json choices = f.value("choices", Json::array());
        const bool checkable = !f.contains("choices_note");  // an imported choice class is not read: not checked
        const Entry* target = object_entry(s.cat, f.value("model", std::string()));
        const auto offered = [&](const Json& id) { return target && id.is_number_integer() && !s.allowed(*target, id).is_null(); };
        const auto listed = [&](const Json& value) {
            return std::ranges::any_of(choices, [&](const Json& c) { return c[0] == value; });
        };
        std::string bad;
        if (!given) {
            if (f.value("required", true) && cls != "BooleanVar") bad = "This field is required.";
        } else if (cls == "BooleanVar") {
            if (!v.is_boolean()) bad = "Must be true or false.";
        } else if (cls == "IntegerVar") {
            if (!v.is_number_integer()) bad = "Enter a whole number.";
            else if (range.contains("min_value") && v < range["min_value"]) bad = "Ensure this value is greater than or equal to " + range["min_value"].dump() + ".";
            else if (range.contains("max_value") && v > range["max_value"]) bad = "Ensure this value is less than or equal to " + range["max_value"].dump() + ".";
        } else if (cls == "DecimalVar") {
            bad = decimal_error(v, range);
        } else if (cls == "DateVar" || cls == "DateTimeVar") {
            if (!v.is_string() || !moment_ok(v.get<std::string>(), cls == "DateTimeVar")) bad = cls == "DateVar" ? "Enter a valid date (YYYY-MM-DD)." : "Enter a valid date and time.";
        } else if (cls == "StringVar" || cls == "TextVar") {
            const std::string text = v.is_string() ? v.get<std::string>() : std::string();
            if (!v.is_string()) bad = "Must be a string.";
            else if (range.contains("max_length") && text.size() > range["max_length"].get<std::size_t>())
                bad = "Ensure this value has at most " + range["max_length"].dump() + " characters.";
            else if (range.contains("min_length") && text.size() < range["min_length"].get<std::size_t>())
                bad = "Ensure this value has at least " + range["min_length"].dump() + " characters.";
            else if (range.contains("regex") && regex_fails(text, range["regex"].get<std::string>()))
                bad = "Enter a value that matches the pattern.";
        } else if (cls == "FileVar") {
            if (!v.is_object()) bad = "Upload the file in the form.";
            else if (v.value("size", 0) > 1048576) bad = "The file is larger than 1 MB.";
        } else if (cls == "ObjectVar") {
            if (!v.is_number_integer()) bad = "Enter an ID.";
            else if (!offered(v)) bad = "Select a valid choice.";
        } else if (cls == "MultiObjectVar") {
            const Json ids = v.is_array() ? v : Json::array({v});  // a single value is a list of one
            if (std::ranges::any_of(ids, [&](const Json& id) { return !offered(id); })) bad = "Select valid choices.";
        } else if (cls == "ChoiceVar") {
            if (checkable && !listed(v)) bad = "Select a valid choice.";
        } else if (cls == "MultiChoiceVar") {
            const Json items = v.is_array() ? v : Json::array({v});
            if (checkable && std::ranges::any_of(items, [&](const Json& x) { return !listed(x); })) bad = "Select valid choices.";
        } else if (cls == "IPAddressVar") {
            const std::string text = v.is_string() ? v.get<std::string>() : std::string();
            if (!ip_parse(text)) bad = "Enter a valid IP address.";
        } else if (cls == "IPAddressWithMaskVar") {
            const std::string text = v.is_string() ? v.get<std::string>() : std::string();
            if (!ip_parse(text) || text.find('/') == std::string::npos) bad = "Enter a valid address with a mask, e.g. 10.0.0.1/24.";
        } else if (cls == "IPNetworkVar") {
            const std::string text = v.is_string() ? v.get<std::string>() : std::string();
            const auto blob = ip_parse(text);
            const std::vector<std::uint8_t> given = blob ? std::vector<std::uint8_t>(blob->get_binary()) : std::vector<std::uint8_t>();
            const std::vector<std::uint8_t> network = blob ? std::vector<std::uint8_t>(ip_range(*blob).first.get_binary()) : given;  // its last byte is 0: the prefix length is compared apart
            const int length = given.empty() ? 0 : given.back();
            if (!blob || text.find('/') == std::string::npos) bad = "Enter a valid network in CIDR form.";
            else if (!std::equal(network.begin(), network.end() - 1, given.begin())) bad = "Enter a network address: the host bits must be zero.";
            else if (range.contains("min_prefix_length") && length < range["min_prefix_length"].get<int>())
                bad = "Ensure the prefix length is at least " + range["min_prefix_length"].dump() + ".";
            else if (range.contains("max_prefix_length") && length > range["max_prefix_length"].get<int>())
                bad = "Ensure the prefix length is at most " + range["max_prefix_length"].dump() + ".";
        }
        if (!bad.empty()) errors[name] = Json::array({bad});
    }
    return errors;
}

std::int64_t start_script(Db& db, const Catalog& cat, std::int64_t script, std::int64_t user, const Json& data, bool commit, const std::string& schedule_at, std::int64_t interval, std::int64_t rule, int depth) {
    const Json name = db.scalar("SELECT name FROM extras_script WHERE id = ?1", {script});
    if (name.is_null()) throw std::runtime_error("There is no such script.");
    Json wrapper{{"data", data}, {"commit", commit}};
    if (rule > 0) wrapper["rule"] = rule, wrapper["depth"] = depth;
    return queue_row(db, cat.at("extras.script").content_type, script, name.get<std::string>(), user, wrapper,
                     schedule_at.empty() ? Json() : Json(schedule_at), interval > 0 ? Json(interval) : Json());
}

void sync_module(Db& db, const Catalog& cat, const std::string& root, const std::string& python, const std::string& database, const std::string& file) {
    const bool present = fs::exists(module_folder(database) + "/" + file);
    std::set<std::string> classes;
    const Json described = present ? describe_module(root, python, database, file) : Json();
    if (described.is_object())
        for (const Json& c : described["classes"]) classes.insert(c["name"].get<std::string>());
    const std::int64_t type = cat.at("extras.script").content_type;
    Transaction t(db);
    Json module = db.scalar("SELECT id FROM core_managedfile WHERE file_root = 'scripts' AND file_path = ?1", {file});
    if (module.is_null() && present)  // every file has its row, also one that does not load, so that it can be deleted
        module = db.insert("core_managedfile", {{"data_path", ""}, {"auto_sync_enabled", 0}, {"created", now_text()}, {"file_root", "scripts"}, {"file_path", file}});
    if (!module.is_null()) {
        std::set<std::string> known;
        for (const Json& row : db.query("SELECT id, name FROM extras_script WHERE module_id = ?1", {module})) {
            const std::string name = row["name"].get<std::string>();
            known.insert(name);
            if (classes.contains(name)) db.query("UPDATE extras_script SET is_executable = 1 WHERE id = ?1", {row["id"]});
            else if (db.scalar("SELECT count(*) FROM core_job WHERE object_type_id = ?1 AND object_id = ?2", {type, row["id"]}).get<std::int64_t>() > 0)
                db.query("UPDATE extras_script SET is_executable = 0 WHERE id = ?1", {row["id"]});  // kept for its runs
            else db.query("DELETE FROM extras_script WHERE id = ?1", {row["id"]});
        }
        for (const std::string& name : classes)
            if (!known.contains(name)) db.insert("extras_script", {{"name", name}, {"module_id", module}, {"is_executable", 1}});
        if (!present && db.scalar("SELECT count(*) FROM extras_script WHERE module_id = ?1", {module}).get<std::int64_t>() == 0)
            db.query("DELETE FROM core_managedfile WHERE id = ?1", {module});
    }
    t.commit();
}

// Makes the module take its content from a data file, or from nothing (null) when it is an upload; auto_sync: the data file's sync brings it along.
void link_module(Db& db, const Catalog& cat, const std::string& file, const Json& data_file, bool auto_sync) {
    const Json id = db.scalar("SELECT id FROM core_managedfile WHERE file_root = 'scripts' AND file_path = ?1", {file});
    if (id.is_null()) return;
    const std::int64_t type = cat.at("core.managedfile").content_type;
    if (data_file.is_null()) db.query("UPDATE core_managedfile SET data_source_id = NULL, data_file_id = NULL, data_path = '', auto_sync_enabled = 0, data_synced = NULL WHERE id = ?1", {id});
    else db.query("UPDATE core_managedfile SET data_source_id = ?1, data_file_id = ?2, data_path = ?3, auto_sync_enabled = ?4, data_synced = ?5 WHERE id = ?6",
                  {data_file["source_id"], data_file["id"], data_file["path"], auto_sync ? 1 : 0, now_text(), id});
    db.query("DELETE FROM core_autosyncrecord WHERE object_type_id = ?1 AND object_id = ?2", {type, id});
    if (auto_sync && !data_file.is_null()) db.insert("core_autosyncrecord", {{"datafile_id", data_file["id"]}, {"object_type_id", type}, {"object_id", id}});
}

std::string refresh_module(Db& db, const Catalog& cat, const std::string& root, const std::string& python, const std::string& database, const std::string& file) {
    const auto linked = db.query("SELECT d.data, d.path FROM core_managedfile m JOIN core_datafile d ON d.id = m.data_file_id WHERE m.file_root = 'scripts' AND m.file_path = ?1", {file});
    if (!linked.empty()) {  // a module whose data file is gone keeps its script
        const Json data = linked[0]["data"];
        std::string body;
        if (data.is_binary()) body.assign(data.get_binary().begin(), data.get_binary().end());
        if (const std::string why = store_module(root, python, database, file, body, true); !why.empty()) return why;  // the old file stays
        db.query("UPDATE core_managedfile SET data_synced = ?1, data_path = ?2 WHERE file_root = 'scripts' AND file_path = ?3", {now_text(), linked[0]["path"], file});
    }
    sync_module(db, cat, root, python, database, file);
    return "";
}

ScriptRunner::ScriptRunner(std::string database, std::string root) : state_(std::make_shared<ScriptRunState>()) {
    state_->database = std::move(database), state_->root = std::move(root);
    {
        const std::lock_guard hold(current_lock);
        current = state_;
    }
    thread_ = std::thread([state = state_] { serve(*state); });
}

ScriptRunner::~ScriptRunner() {
    {
        const std::lock_guard hold(state_->lock);
        state_->stop = true;
        state_->halt = true;
    }
    state_->changed.notify_all();
    thread_.join();
}

void ScriptRunner::wake() {
    std::shared_ptr<ScriptRunState> state;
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
