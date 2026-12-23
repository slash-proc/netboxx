// Custom script modules in the browser: the list with each file's classes or error, the upload, and the delete.
#include <format>
#include <fstream>
#include <iterator>

#include "core/markdown.hpp"
#include "core/query.hpp"
#include "core/settings.hpp"
#include "extras/script_files.hpp"
#include "extras/script_jobs.hpp"
#include "web/parts.hpp"
#include "web/visit.hpp"

namespace nbx {

// Standard base64 of the bytes: a file of a FileVar travels in the run's data this way.
std::string base64_of(const std::string& bytes) {
    static const char* chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        std::uint32_t n = 0;
        for (std::size_t k = 0; k < 3; ++k) n = n << 8 | (i + k < bytes.size() ? std::uint8_t(bytes[i + k]) : 0);
        const std::size_t count = std::min<std::size_t>(bytes.size() - i, 3);
        for (std::size_t k = 0; k < 4; ++k) out += k <= count ? chars[n >> (18 - 6 * k) & 63] : '=';
    }
    return out;
}
namespace {

const std::string list_path = "/extras/scripts/";
const std::string modules_path = "/extras/script-modules/";

// The rights on a model as the catalog has it, as in the API.
bool may(Visit& v, const char* action, const char* key) { return v.store.viewer.can(action, v.store.cat.at(key)); }

Json last_run_of(Visit& v, const std::string& key);
void source_pickers(Visit& v);
std::string raw(Visit& v, const std::string& name);

// What a module's content is: an upload, or a file of a data source the viewer may see. error is the sentence for the form.
struct Content {
    std::string file, body, error;
    Json data_file;  // the data file's row, when the content comes from one
};

bool all_digits(const std::string& text) { return !text.empty() && text.size() < 19 && std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; }); }

Content content_of(Visit& v, const std::string& name, const std::string& body, const std::string& source, const std::string& chosen, const std::string& existing) {
    Content c;
    const bool linked = !source.empty() || !chosen.empty();
    if (linked && !name.empty()) c.error = "Upload a file or choose one from a data source, not both.";
    else if (!linked) {
        c.file = name, c.body = body;
        if (name.empty()) c.error = "Choose a file.";
        else if (!existing.empty() && name != existing) c.error = "The uploaded file name must match the existing file path (" + existing + ").";
    } else {
        const Json source_row = all_digits(source) ? v.store.allowed(v.store.cat.at("core.datasource"), std::stoll(source)) : Json();
        const Json file = all_digits(chosen) ? v.store.allowed(v.store.cat.at("core.datafile"), std::stoll(chosen)) : Json();
        const std::string path = file.is_null() ? std::string() : file["path"].get<std::string>();
        c.file = path.substr(path.rfind('/') + 1);
        if (source_row.is_null()) c.error = "Choose a data source.";
        else if (file.is_null() || file["source_id"] != std::stoll(source)) c.error = "Choose a file in the data source.";
        else if (!existing.empty() && c.file != existing) c.error = "The data file name must match the existing file path (" + existing + ").";
        else {
            const Json data = v.store.db.query("SELECT data FROM core_datafile WHERE id = ?1", {file["id"]}).at(0)["data"];
            if (data.is_binary()) c.body.assign(data.get_binary().begin(), data.get_binary().end());
            c.data_file = file;
        }
    }
    return c;
}

void list_page(Visit& v) {
    const bool on = settings().scripts;
    Json modules = Json::array();
    if (on)
        for (const std::string& file : module_files(v.database)) {
            const std::string stem = file.substr(0, file.size() - 3);
            const Json d = describe_module(v.root, settings().python, v.database, file);
            Json classes = d.value("classes", Json::array());
            for (Json& cls : classes) cls["last"] = last_run_of(v, stem + "." + cls.value("name", std::string()));
            const Json id = v.store.db.scalar("SELECT id FROM core_managedfile WHERE file_root = 'scripts' AND file_path = ?1", {file});
            const bool deletable = may(v, "delete", "extras.scriptmodule") && !id.is_null();
            modules.push_back({{"module", stem}, {"classes", classes}, {"error", d.value("error", "")}, {"delete", deletable ? modules_path + id.dump() + "/delete/" : ""}});
        }
    v.data["on"] = on, v.data["modules"] = modules;
    v.data["add"] = on && may(v, "add", "extras.scriptmodule") ? list_path + "add/" : "";
    v.show(200, "scripts.html", "Scripts");
}

void add_page(Visit& v) {
    const bool on = settings().scripts;
    std::string error;
    if (v.posted) {
        if (!on) {
            v.message(403, "Scripts are off", "Custom scripts are off: set scripts to on in the settings.");
            return;
        }
        if (!may(v, "add", "extras.scriptmodule") || !may(v, "add", "core.managedfile")) return v.not_allowed();
        const auto file = v.req.form.get_file("file");
        const Content c = content_of(v, file.filename, file.content, raw(v, "var_data_source"), raw(v, "var_data_file"), "");
        error = c.error.empty() ? store_module(v.root, settings().python, v.database, c.file, c.body, false) : c.error;
        if (error.empty()) {
            sync_module(v.store.db, v.store.cat, v.root, settings().python, v.database, c.file);
            link_module(v.store.db, v.store.cat, c.file, c.data_file, raw(v, "auto_sync") == "1");
            return v.go(list_path);
        }
    }
    source_pickers(v);
    v.data["on"] = on, v.data["error"] = error;
    v.data["action"] = list_path + "add/", v.data["list"] = list_path;
    v.show(200, "scripts_add.html", "Upload script");
}

// The module of an id, when it has a file; a null Json when there is none.
Json module_by_id(Visit& v, const std::string& id) {
    if (id.empty() || id.size() > 18 || id.find_first_not_of("0123456789") != std::string::npos) return {};
    const auto rows = v.store.db.query("SELECT id, file_path FROM core_managedfile WHERE file_root = 'scripts' AND id = ?1", {std::stoll(id)});
    return rows.empty() ? Json() : rows[0];
}

Json module_scripts(Visit& v, const Json& module) {
    Json names = Json::array();
    for (const Json& row : v.store.db.query("SELECT name FROM extras_script WHERE module_id = ?1 ORDER BY name", {module["id"]})) names.push_back(row["name"]);
    return names;
}

Json module_jobs(Visit& v, const Json& module) {
    Json jobs = Json::array();
    for (const Json& j : v.store.db.query("SELECT j.id, j.created, j.status FROM core_job j JOIN extras_script s ON s.id = j.object_id WHERE j.object_type_id = ?1 AND s.module_id = ?2 ORDER BY j.id DESC LIMIT 100",
                                          {v.store.cat.at("extras.script").content_type, module["id"]}))
        jobs.push_back({{"time", j["created"].get<std::string>()}, {"state", j["status"].get<std::string>()}, {"href", list_path + "results/" + std::to_string(j["id"].get<std::int64_t>()) + "/"}});
    return jobs;
}

// The pages of one module: delete (a confirmation, then the delete), edit (replace the file), jobs (its runs), sync (read the file again).
void module_page(Visit& v, const Json& module, const std::string& act) {
    const std::string file = module["file_path"].get<std::string>();
    const bool allowed = act == "delete" ? may(v, "delete", "extras.scriptmodule") : act == "jobs" ? may(v, "view", "extras.script") : may(v, "change", "extras.scriptmodule");
    if (!allowed || (act == "edit" && !may(v, "change", "core.managedfile"))) return v.not_allowed();
    std::string error;
    if (v.posted && act != "jobs") {
        if (!settings().scripts) return v.go(list_path);
        if (act == "sync" && !may(v, "sync", "core.managedfile")) return v.not_allowed();
        if (act == "delete") link_module(v.store.db, v.store.cat, file, Json(), false), remove_module(v.database, file);
        if (act == "edit") {
            const auto up = v.req.form.get_file("file");
            const Content c = content_of(v, up.filename, up.content, raw(v, "var_data_source"), raw(v, "var_data_file"), file);
            error = c.error.empty() ? store_module(v.root, settings().python, v.database, c.file, c.body, true) : c.error;
            if (error.empty()) link_module(v.store.db, v.store.cat, file, c.data_file, raw(v, "auto_sync") == "1");
        }
        if (act == "sync") error = refresh_module(v.store.db, v.store.cat, v.root, settings().python, v.database, file);
        else if (error.empty()) sync_module(v.store.db, v.store.cat, v.root, settings().python, v.database, file);
        if (error.empty()) return v.go(list_path);
    }
    if (act == "edit") source_pickers(v);
    v.data["on"] = settings().scripts, v.data["mode"] = act, v.data["error"] = error, v.data["file"] = file;
    v.data["action"] = modules_path + module["id"].dump() + "/" + act + "/", v.data["list"] = list_path;
    if (act == "delete") v.data["scripts"] = module_scripts(v, module);
    if (act == "jobs") v.data["jobs"] = module_jobs(v, module);
    v.show(200, "scripts_module.html", file);
}

// The script a page means: by id or module.name, when the viewer may act on it with this action; null when there is none.
Json page_script(Visit& v, const std::string& key, const char* action) {
    const Entry& e = v.store.cat.at("extras.script");
    Query q(v.store.cat, e);
    if (!key.empty() && key.size() < 19 && key.find_first_not_of("0123456789") == std::string::npos) {
        q.where("o.id = " + q.param(std::stoll(key)));
    } else {
        const auto dot = key.find('.');
        if (dot == std::string::npos) return {};
        q.where("o.name = " + q.param(key.substr(dot + 1)));
        q.where("o.module_id IN (SELECT id FROM core_managedfile WHERE file_root = 'scripts' AND file_path = " + q.param(key.substr(0, dot) + ".py") + ")");
    }
    v.store.viewer.restrict(q, action, e);
    const auto rows = q.rows(v.store.db);
    return rows.empty() ? Json() : rows[0];
}

// The class of the script as describe_module gives it; an empty object when its file is gone.
Json page_class(Visit& v, const Json& row) {
    const std::string file = v.store.db.scalar("SELECT file_path FROM core_managedfile WHERE id = ?1", {row["module_id"]}).get<std::string>();
    for (const Json& cls : describe_module(v.root, settings().python, v.database, file)["classes"])
        if (cls["name"] == row["name"]) return cls;
    return Json::object();
}

std::string raw(Visit& v, const std::string& name) { return v.req.form.has_field(name) ? v.req.form.get_field(name) : std::string(); }

// Every value posted under a name, in order: a picker in many mode and a multiple select post one per choice.
std::vector<std::string> raw_all(Visit& v, const std::string& name) {
    std::vector<std::string> out;
    const auto [first, last] = v.req.params.equal_range(name);
    for (auto it = first; it != last; ++it) out.push_back(it->second);
    return out;
}

std::string text_of(const Json& value) { return value.is_string() ? value.get<std::string>() : std::string(); }

bool is_id(const std::string& text) {
    return !text.empty() && text.size() < 19 && std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; });
}

// The picker of an object variable: the objects chosen as chips, and query_params as filters; "$name" follows the field of that name.
Json object_picker(Store& s, const Json& f, const std::string& name, const Json& data) {
    const std::string field = "var_" + name;
    const bool many = f.value("class", std::string()) == "MultiObjectVar";
    const Entry* to = object_entry(s.cat, f.value("model", std::string()));
    Json chips = Json::array(), filters = Json::object();
    if (to && data.contains(name)) {
        const Json ids = data[name].is_array() ? data[name] : Json::array({data[name]});
        for (const Json& id : ids) {
            if (!id.is_number_integer()) continue;
            const Json row = s.allowed(*to, id);
            const std::string text = row.is_null() ? std::string() : text_of(row.value("name", Json()));
            chips.push_back({{"value", id.dump()}, {"text", text.empty() ? "#" + id.dump() : text}});
        }
    }
    for (const auto& [key, value] : f.value("query_params", Json::object()).items()) {
        const std::string text = text_of(value);
        filters[key] = Json::array({text.starts_with('$') ? Json("$var_" + text.substr(1)) : value});
    }
    const Json null_option = f.value("options", Json::object()).value("null_option", Json(false));
    const std::string placeholder = null_option.is_string() ? null_option.get<std::string>() : null_option == Json(true) ? "---------" : "Search";
    return {{"name", field}, {"id", "f-" + field}, {"to", to ? to->key : std::string()}, {"type_from", ""}, {"many", many}, {"typed", false},
            {"label", f.value("label", name)}, {"filters", filters.empty() ? "" : filters.dump()}, {"chosen", chips},
            {"value", !many && !chips.empty() ? chips[0]["value"] : Json("")}, {"required", f.value("required", true)}, {"describe", ""}, {"quick", ""}, {"placeholder", placeholder}};
}

// The pickers of a data source and of its files, for a module's content from there; the files are those of the source chosen.
void source_pickers(Visit& v) {
    const Json none = Json::object();
    v.data["source_picker"] = object_picker(v.store, {{"class", "ObjectVar"}, {"model", "DataSource"}, {"label", "Data source"}, {"required", false}}, "data_source", none);
    v.data["file_picker"] = object_picker(v.store, {{"class", "ObjectVar"}, {"model", "DataFile"}, {"label", "Data file"}, {"required", false}, {"query_params", {{"source_id", "$data_source"}}}}, "data_file", none);
}

// The options of a choice variable; a null_option (a label, or true for the default one) is the empty first choice of a single one.
Json choice_options(const Json& f, const std::vector<std::string>& chosen, bool many) {
    Json options = Json::array();
    const Json null_option = f.value("options", Json::object()).value("null_option", Json(false));
    if (!many && null_option != Json(false))
        options.push_back({{"value", ""}, {"label", null_option.is_string() ? null_option : Json("---------")}, {"on", chosen.empty() || chosen[0].empty()}});
    for (const Json& c : f.value("choices", Json::array()))
        options.push_back({{"value", text_of(c[0])}, {"label", text_of(c[1])}, {"on", std::ranges::find(chosen, text_of(c[0])) != chosen.end()}});
    return options;
}

// The runs of a script that the viewer may see, the newest first.
Json jobs_of(Visit& v, const Json& row) {
    Json out = Json::array();
    if (row.is_null()) return out;
    const Entry& job = v.store.cat.at("core.job");
    Query q(v.store.cat, job);
    v.store.viewer.restrict(q, "view", job);
    q.where("o.object_type_id = " + q.param(v.store.cat.at("extras.script").content_type));
    q.where("o.object_id = " + q.param(row["id"].get<std::int64_t>()));
    for (const Json& j : q.rows(v.store.db)) out.insert(out.begin(), j);
    return out;
}

// The latest run of the script with this key that the viewer may see: state and time, empty when there is none.
Json last_run_of(Visit& v, const std::string& key) {
    const Json jobs = jobs_of(v, page_script(v, key, "view"));
    if (jobs.empty()) return {{"state", ""}, {"time", ""}, {"href", ""}};
    const Json& j = jobs[0];
    return {{"state", text_of(j["status"])}, {"time", text_of(j["created"])}, {"href", list_path + "results/" + std::to_string(j["id"].get<std::int64_t>()) + "/"}};
}

// The Source and Jobs tabs: the file of the script as text, and its runs with the user and a link to each result.
void tab_page(Visit& v, const std::string& key, const Json& row, const std::string& tab) {
    v.data["name"] = row["name"], v.data["base"] = list_path + key + "/", v.data["tab"] = tab, v.data["can_run"] = false;
    if (tab == "source") {
        const std::string file = v.store.db.scalar("SELECT file_path FROM core_managedfile WHERE id = ?1", {row["module_id"]}).get<std::string>();
        std::ifstream in(module_folder(v.database) + "/" + file, std::ios::binary);
        v.data["source"] = std::string(std::istreambuf_iterator<char>(in), {});
    } else {
        Json jobs = Json::array();
        for (const Json& j : jobs_of(v, row)) {
            const Json user = v.store.db.scalar("SELECT username FROM users_user WHERE id = ?1", {j["user_id"]});
            jobs.push_back({{"time", text_of(j["created"])}, {"state", text_of(j["status"])}, {"user", text_of(user)}, {"href", list_path + "results/" + std::to_string(j["id"].get<std::int64_t>()) + "/"}});
        }
        v.data["jobs"] = jobs;
    }
    v.show(200, "scripts_run.html", "Run " + text_of(row["name"]));
}

// The form of one script: its variables, commit ticked by commit_default, a time and an interval; Run queues the run.
void script_page(Visit& v, const std::string& key, const std::string& tab) {
    const Json row = page_script(v, key, "view");
    if (row.is_null()) return v.not_found();
    if (!settings().scripts) return v.message(200, "Scripts are off", "Custom scripts are off: set scripts to on in the settings.");
    if (!tab.empty()) return tab_page(v, key, row, tab);
    const bool can_run = !page_script(v, key, "run").is_null() && row.value("is_executable", 0) == 1;
    const Json cls = page_class(v, row);
    const Json fields = cls.value("fields", Json::array());
    bool commit = cls.value("meta", Json::object()).value("commit_default", true);
    Json data = Json::object(), errors = Json::object();
    std::string schedule, interval_text;
    if (v.posted) {
        if (!can_run) return v.message(403, "Not allowed", "You may not run this script.");
        for (const Json& f : fields) {
            const std::string name = f["name"].get<std::string>(), kind = f.value("class", std::string()), value = raw(v, "var_" + name);
            if (kind == "BooleanVar") data[name] = v.req.form.has_field("var_" + name);
            else if (kind == "FileVar") {
                const auto file = v.req.form.get_file("var_" + name);
                if (!file.filename.empty()) data[name] = Json{{"name", file.filename}, {"size", file.content.size()}, {"content", base64_of(file.content)}};
            }
            else if (kind == "MultiObjectVar" || kind == "MultiChoiceVar") {
                Json list = Json::array();
                for (const std::string& x : raw_all(v, "var_" + name))
                    if (!x.empty()) list.push_back(kind == "MultiObjectVar" && is_id(x) ? Json(std::stoll(x)) : Json(x));
                if (!list.empty()) data[name] = list;
            } else if (value.empty()) continue;
            else if (kind == "IntegerVar") {
                try {
                    data[name] = std::stoll(value);
                } catch (const std::exception&) {
                    data[name] = value;
                }
            } else if (kind == "ObjectVar") {
                data[name] = is_id(value) ? Json(std::stoll(value)) : Json(value);
            } else data[name] = value;
        }
        errors = script_data_errors(v.store, fields, data);
        commit = v.req.form.has_field("commit");
        schedule = raw(v, "schedule_at"), interval_text = raw(v, "interval");
        std::string at;
        std::int64_t interval = 0;
        if (!schedule.empty()) {
            try {
                at = time_value(schedule);
                if (at < now_text()) errors["schedule_at"] = Json::array({"Scheduled time must be in the future."});
            } catch (const BadRequest&) {
                errors["schedule_at"] = Json::array({"Enter a valid date and time."});
            }
        }
        if (!interval_text.empty()) {
            try {
                interval = std::stoll(interval_text);
            } catch (const std::exception&) {
                interval = 0;
            }
            if (interval < 1) errors["interval"] = Json::array({"Enter a whole number of minutes, 1 or more."});
        }
        for (const Json& f : fields)
            if (interval > 0 && f.value("class", std::string()) == "FileVar" && data.contains(f["name"].get<std::string>())) errors["interval"] = Json::array({"A run with a file cannot repeat."});
        if (interval > 0 && at.empty()) at = now_text();
        if (errors.empty()) {
            const std::int64_t job = start_script(v.store.db, v.store.cat, row["id"].get<std::int64_t>(), v.store.viewer.id, data, commit, at, interval);
            ScriptRunner::wake();
            return v.go(list_path + "results/" + std::to_string(job) + "/");
        }
    }
    Json items = Json::array();
    for (const Json& f : fields) {
        const std::string name = f["name"].get<std::string>(), kind = f.value("class", std::string());
        const std::string field = "var_" + name, posted = v.posted ? raw(v, field) : std::string();
        Json item{{"field", field}, {"label", f.value("label", name)}, {"required", f.value("required", true) && kind != "BooleanVar"},
                  {"checkbox", kind == "BooleanVar"}, {"checked", data.contains(name) && data[name] == true}, {"value", posted},
                  {"error", errors.contains(name) ? text_of(errors[name][0]) : std::string()}, {"kind", "text"}, {"input", "text"}, {"note", f.value("choices_note", std::string())}};
        if (kind == "ObjectVar" || kind == "MultiObjectVar") item["kind"] = "pick", item["picker"] = object_picker(v.store, f, name, data);
        else if (kind == "FileVar") item["input"] = "file";
        else if (kind == "DateVar") item["input"] = "date";
        else if (kind == "DateTimeVar") item["input"] = "datetime-local";
        else if (kind == "DecimalVar") item["input"] = "number";
        else if ((kind == "ChoiceVar" || kind == "MultiChoiceVar") && !f.contains("choices_note"))
            item["kind"] = "select", item["many"] = kind == "MultiChoiceVar", item["options"] = choice_options(f, v.posted ? raw_all(v, field) : std::vector<std::string>(), kind == "MultiChoiceVar");
        items.push_back(item);
    }
    v.data["name"] = row["name"], v.data["description"] = cls.value("meta", Json::object()).value("description", std::string());
    v.data["fields"] = items, v.data["can_run"] = can_run, v.data["commit"] = commit, v.data["schedule_at"] = schedule, v.data["interval"] = interval_text;
    v.data["schedule_error"] = errors.contains("schedule_at") ? text_of(errors["schedule_at"][0]) : std::string();
    v.data["interval_error"] = errors.contains("interval") ? text_of(errors["interval"][0]) : std::string();
    v.data["action"] = list_path + key + "/", v.data["base"] = list_path + key + "/", v.data["tab"] = "";
    v.show(200, "scripts_run.html", "Run " + text_of(row["name"]));
}

// The run with this id as the viewer may see it; null when there is none.
Json visible_job(Visit& v, const std::string& id) {
    if (id.empty() || id.size() > 18 || id.find_first_not_of("0123456789") != std::string::npos) return {};
    const Entry& job = v.store.cat.at("core.job");
    Query q(v.store.cat, job);
    v.store.viewer.restrict(q, "view", job);
    q.where("o.id = " + q.param(std::stoll(id)));
    q.where("o.object_type_id = " + q.param(v.store.cat.at("extras.script").content_type));
    const auto rows = q.rows(v.store.db);
    return rows.empty() ? Json() : rows[0];
}

// The output of a run as a text file to download; only for a viewer who may see the run.
void output_file(Visit& v, const std::string& id) {
    const Json j = visible_job(v, id);
    if (j.is_null()) return v.not_found();
    const Json data = Json::parse(text_of(j["data"]).empty() ? "{}" : text_of(j["data"]), nullptr, false);
    const Json out = data.is_object() ? data.value("output", Json()) : Json();
    v.send(out.is_string() ? out.get<std::string>() : out.is_null() ? std::string() : out.dump(2), "text/plain; charset=utf-8", "script-output-" + id + ".txt");
}

// One run: its state, times, log and output. Only a viewer who may view the job sees it.
void result_page(Visit& v, const std::string& id) {
    const Json j = visible_job(v, id);
    if (j.is_null()) return v.not_found();
    Json log = Json::parse(text_of(j["log_entries"]), nullptr, false);
    if (!log.is_array()) log = Json::array();
    const Json data = Json::parse(text_of(j["data"]).empty() ? "{}" : text_of(j["data"]), nullptr, false);
    const Json out = data.is_object() ? data.value("output", Json()) : Json();
    v.data["name"] = text_of(j["name"]), v.data["status"] = text_of(j["status"]), v.data["created"] = text_of(j["created"]);
    v.data["started"] = text_of(j["started"]), v.data["completed"] = text_of(j["completed"]), v.data["error"] = text_of(j["error"]);
    std::string rows;
    for (const Json& l : log) rows += "<tr><td>" + escape_html(text_of(l.value("level", Json()))) + "</td><td>" + markdown_html(text_of(l.value("message", Json()))) + "</td></tr>\n";
    std::string tests;  // a report: each test method with its counts, above the log
    const Json tests_data = data.value("tests", Json::object());
    for (const auto& [name, t] : tests_data.items()) {
        tests += "<section><h2>" + escape_html(name) + "</h2><p>" + std::format("success {}, info {}, warning {}, failure {}", t.value("success", 0), t.value("info", 0), t.value("warning", 0), t.value("failure", 0)) + "</p>\n<table>";
        for (const Json& l : t.value("log", Json::array())) {
            const Json obj = l.value("object", Json());
            std::string who = obj.is_object() ? escape_html(text_of(obj["display"])) : escape_html(text_of(obj));
            if (obj.is_object() && obj.contains("url")) who = "<a href=\"" + escape_html(text_of(obj["url"])) + "\">" + who + "</a>";
            tests += "<tr><td>" + escape_html(text_of(l.value("level", Json()))) + "</td><td>" + who + "</td><td>" + markdown_html(text_of(l.value("message", Json()))) + "</td></tr>\n";
        }
        tests += "</table></section>\n";
    }
    v.slots["tests"] = tests;
    v.slots["log"] = rows, v.data["output"] = out.is_null() ? std::string() : out.is_string() ? out.get<std::string>() : out.dump(2);
    const std::string state = text_of(j["status"]);  // while the run is due or going, the part refreshes itself
    v.data["live"] = state == "pending" || state == "scheduled" || state == "running", v.data["action"] = list_path + "results/" + id + "/";
    v.show(200, "scripts_result.html", "Result");
}

bool page(Visit& v) {
    const std::string& path = v.req.path;
    if (path == list_path) {
        if (v.posted) return false;
        if (!may(v, "view", "extras.script")) return v.not_allowed(), true;
        return list_page(v), true;
    }
    if (path == list_path + "add/") return add_page(v), true;
    if (path.starts_with(modules_path)) {
        const std::string rest = path.substr(modules_path.size());
        const auto slash = rest.find('/');
        std::string act = slash == std::string::npos ? "" : rest.substr(slash + 1);
        if (act.ends_with('/')) act.pop_back();
        if (act == "delete" || act == "edit" || act == "jobs" || act == "sync") {
            const Json module = module_by_id(v, rest.substr(0, slash));
            if (module.is_null()) return v.not_found(), true;
            return module_page(v, module, act), true;
        }
    }
    const std::string results = list_path + "results/";
    if (path.starts_with(results) && path.ends_with("/output/") && path.size() > results.size() + 8) return output_file(v, path.substr(results.size(), path.size() - results.size() - 8)), true;
    if (path.starts_with(results) && path.ends_with("/") && path.size() > results.size() + 1) return result_page(v, path.substr(results.size(), path.size() - results.size() - 1)), true;
    if (path.starts_with(list_path) && path.ends_with("/") && path.size() > list_path.size() + 1) {
        const std::string key = path.substr(list_path.size(), path.size() - list_path.size() - 1);
        const auto slash = key.find('/');
        if (slash == std::string::npos) return script_page(v, key, ""), true;
        if (key.substr(slash + 1) == "source" || key.substr(slash + 1) == "jobs") return script_page(v, key.substr(0, slash), key.substr(slash + 1)), true;
    }
    return false;
}

}  // namespace

extern const Part scripts_page_part;
const Part scripts_page_part{.page = page};

}  // namespace nbx
