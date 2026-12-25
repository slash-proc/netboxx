// /api/extras/scripts/: the scripts as NetBox answers them. A POST to a script runs it as a job; the run is carried out in the background.
#include <algorithm>
#include <format>

#include "core/query.hpp"
#include "core/serialize.hpp"
#include "core/settings.hpp"
#include "extras/script_files.hpp"
#include "extras/script_jobs.hpp"
#include "web/parts.hpp"
#include "web/scripts_api.hpp"

namespace nbx {
namespace {
const std::string list_path = "/api/extras/scripts/";

// The script the viewer may act on with this action, by id or by module.name; a null Json when there is none.
Json visible_script(ApiCall& c, const std::string& key, const std::string& action) {
    const Entry& e = c.store.cat.at("extras.script");
    Query q(c.store.cat, e);
    if (!key.empty() && key.size() < 19 && key.find_first_not_of("0123456789") == std::string::npos) {
        q.where("o.id = " + q.param(std::stoll(key)));
    } else {
        const auto dot = key.find('.');
        if (dot == std::string::npos) return {};
        q.where("o.name = " + q.param(key.substr(dot + 1)));
        q.where("o.module_id IN (SELECT id FROM core_managedfile WHERE file_root = 'scripts' AND file_path = " + q.param(key.substr(0, dot) + ".py") + ")");
    }
    c.store.viewer.restrict(q, action, e);
    const auto rows = q.rows(c.store.db);
    return rows.empty() ? Json() : rows[0];
}

// The newest run of the script that the viewer may see; null when there is none.
Json latest_job(ApiCall& c, std::int64_t script) {
    const Entry& job = c.store.cat.at("core.job");
    Query q(c.store.cat, job);
    c.store.viewer.restrict(q, "view", job);
    q.where("o.object_type_id = " + q.param(c.store.cat.at("extras.script").content_type));
    q.where("o.object_id = " + q.param(script));
    q.order("-id");
    const auto rows = q.rows(c.store.db, 1);
    if (rows.empty()) return {};
    return Serializer(c.store, c.req.base).full(job, rows[0]);
}

Json script_json(ApiCall& c, const Json& row, const Json& result) {
    const std::string file = c.store.db.scalar("SELECT file_path FROM core_managedfile WHERE id = ?1", {row["module_id"]}).get<std::string>();
    const std::string name = row["name"].get<std::string>();
    const std::string module_url = c.req.base + "/api/extras/script-modules/" + row["module_id"].dump() + "/";
    Json vars = Json::object(), description;
    for (const Json& cls : describe_module(c.req.root, settings().python, c.req.database, file)["classes"]) {
        if (cls["name"] != name) continue;
        for (const Json& f : cls["fields"]) vars[f["name"].get<std::string>()] = f["class"];
        description = cls["meta"]["description"];
    }
    const std::string base = c.req.base + list_path + row["id"].dump() + "/";
    return {{"id", row["id"]}, {"url", base}, {"display_url", c.req.base + "/extras/scripts/" + row["id"].dump() + "/"},
            {"module", {{"id", row["module_id"]}, {"url", module_url}, {"display", file}}}, {"name", name}, {"description", description}, {"vars", vars},
            {"result", result}, {"display", std::format("{} ({})", name, file)}, {"is_executable", row["is_executable"] == 1}};
}

Reply run(ApiCall& c, const std::string& key) {
    if (!c.req.may_write) return Reply{403, {{"detail", "This token does not permit write operations (running a script)."}}};
    if (c.store.viewer.id == 0) return Reply{403, {{"detail", "This user does not have permission to run this script."}}};
    const Json row = visible_script(c, key, "run");
    if (row.is_null()) return Reply{404, {{"detail", "Not found."}}};
    if (row["is_executable"] != 1) return Reply{400, Json::array({"This script is not currently executable."})};
    const Json in = Json::parse(c.req.body.empty() ? "{}" : c.req.body, nullptr, false);
    if (!in.is_object()) return Reply{400, {{"detail", "JSON parse error - the request body is not valid JSON."}}};
    if (!in.contains("commit") || !in["commit"].is_boolean()) return Reply{400, {{"commit", {"This field is required."}}}};
    Json data = in.value("data", Json::object());
    if (!data.is_object()) return Reply{400, {{"data", {"Expected a dictionary of items but got type \"list\"."}}}};
    const std::string file = c.store.db.scalar("SELECT file_path FROM core_managedfile WHERE id = ?1", {row["module_id"]}).get<std::string>();
    Json fields = Json::array();
    for (const Json& cls : describe_module(c.req.root, settings().python, c.req.database, file)["classes"])
        if (cls["name"] == row["name"]) fields = cls["fields"];
    for (const Json& f : fields)
        if (f.value("class", std::string()) == "FileVar" && data.contains(f["name"].get<std::string>())) {
            Json only = Json::object();
            only[f["name"].get<std::string>()] = Json::array({"Files can be uploaded in the form only."});
            return Reply{400, {{"data", only}}};
        }
    const Json errors = script_data_errors(c.store, fields, data);
    if (!errors.empty()) return Reply{400, {{"data", errors}}};
    std::int64_t interval = 0;
    if (in.contains("interval") && !in["interval"].is_null()) {
        if (!in["interval"].is_number_integer() || in["interval"].get<std::int64_t>() < 1) return Reply{400, {{"interval", {"Ensure this value is greater than or equal to 1."}}}};
        interval = in["interval"].get<std::int64_t>();
    }
    std::string at;
    if (in.contains("schedule_at") && !in["schedule_at"].is_null()) {
        if (!in["schedule_at"].is_string()) return Reply{400, {{"schedule_at", {"Datetime has wrong format."}}}};
        try {
            at = time_value(in["schedule_at"].get<std::string>());
        } catch (const BadRequest&) {
            return Reply{400, {{"schedule_at", {"Datetime has wrong format."}}}};
        }
        if (at < now_text()) return Reply{400, {{"schedule_at", {"Scheduled time must be in the future."}}}};
    }
    else if (interval > 0) at = now_text();  // an interval without a time starts now
    const std::int64_t job = start_script(c.store.db, c.store.cat, row["id"].get<std::int64_t>(), c.store.viewer.id, data, in["commit"].get<bool>(), at, interval);
    ScriptRunner::wake();
    const Json made = c.store.db.query("SELECT * FROM core_job WHERE id = ?1", {job}).at(0);
    return Reply{200, script_json(c, row, Serializer(c.store, c.req.base).full(c.store.cat.at("core.job"), made))};
}
// The module a key means, by id or file name; a null Json when there is none.
Json module_row(ApiCall& c, const std::string& key) {
    const bool by_id = !key.empty() && key.size() < 19 && key.find_first_not_of("0123456789") == std::string::npos;
    const Json value = by_id ? Json(std::stoll(key)) : Json(key);
    const auto rows = c.store.db.query("SELECT id, file_path, created FROM core_managedfile WHERE file_root = 'scripts' AND " + std::string(by_id ? "id" : "file_path") + " = ?1", {value});
    return rows.empty() ? Json() : rows[0];
}

// Upload (POST to upload/) or replace the content (PUT or PATCH to upload/<id or file name>/); the rights and checks are those of the page.
Reply upload(ApiCall& c, const std::string& key) {
    const bool create = key.empty();
    if (!c.req.may_write) return Reply{403, {{"detail", "This token does not permit write operations."}}};
    if (!settings().scripts) return Reply{403, {{"detail", "Custom scripts are off: set scripts to on in the settings."}}};
    const char* action = create ? "add" : "change";
    if (!c.store.viewer.can(action, c.store.cat.at("extras.scriptmodule")) || !c.store.viewer.can(action, c.store.cat.at("core.managedfile")))
        return Reply{403, {{"detail", "You do not have permission to perform this action."}}};
    Json row;
    if (!create) {
        row = module_row(c, key);
        if (row.is_null()) return Reply{404, {{"detail", "Not found."}}};
    }
    const httplib::FormData file = c.req.form ? c.req.form->get_file("file") : httplib::FormData();
    if (file.filename.empty()) return Reply{400, {{"file", {"This field is required."}}}};
    if (!create && file.filename != row["file_path"].get<std::string>())
        return Reply{400, {{"file", {"The uploaded file name must match the existing file path (" + row["file_path"].get<std::string>() + ")."}}}};
    const std::string name = create ? file.filename : row["file_path"].get<std::string>();
    if (const std::string error = store_module(c.req.root, settings().python, c.req.database, name, file.content, !create); !error.empty())
        return Reply{400, {{"non_field_errors", {error}}}};
    sync_module(c.store.db, c.store.cat, c.req.root, settings().python, c.req.database, name);
    const Json made = module_row(c, name);
    return Reply{create ? 201 : 200, {{"id", made["id"]}, {"display", name}, {"file_path", name}, {"created", made["created"]}, {"last_updated", made["created"]}}};
}
}  // namespace

Reply scripts_api(ApiCall& c) {
    std::string key = c.req.path.substr(list_path.size());
    if (key.ends_with('/')) key.pop_back();
    const bool uploading = key == "upload" || key.starts_with("upload/");
    const std::string module = uploading ? key.substr(std::min<std::size_t>(key.size(), 7)) : "";
    const ScriptRouteKind kind = uploading ? (module.empty() ? script_upload : script_replace) : key.empty() ? script_list : script_one;
    const ScriptRoute& route = script_routes[kind];
    const std::string& method = c.req.method;
    const std::string allow = allowed_methods(route);
    if (method == "OPTIONS") {
        const char* name = kind == script_list ? "Script List" : kind == script_one ? "Script" : "Script Module Upload";
        return Reply{200, {{"name", name}, {"description", ""}, {"renders", {"application/json"}}, {"parses", {"application/json", "multipart/form-data"}}}, {{"Allow", allow}}};
    }
    if (!std::ranges::contains(route.methods, method == "HEAD" ? "GET" : std::string_view(method)))
        return Reply{405, {{"detail", std::format("Method \"{}\" not allowed.", method)}}, {{"Allow", allow}}};
    if (uploading) return upload(c, module);  // empty: a new one
    if (method == "POST") return run(c, key);
    if (kind == script_list) {
        const Entry& e = c.store.cat.at("extras.script");
        Query q(c.store.cat, e);
        c.store.viewer.restrict(q, "view", e);
        q.order("id");
        const auto all = q.rows(c.store.db);
        const Paging p = paging(c.store, c.req);
        const auto total = std::int64_t(all.size());
        Json results = Json::array();
        for (std::int64_t i = p.offset; i < total && i < p.offset + p.limit_for(total); ++i) results.push_back(script_json(c, all[i], latest_job(c, all[i]["id"].get<std::int64_t>())));
        return Reply{200, p.reply(c.req, total, results)};
    }
    const Json row = visible_script(c, key, "view");
    if (row.is_null()) return Reply{404, {{"detail", "Not found."}}};
    return Reply{200, script_json(c, row, latest_job(c, row["id"].get<std::int64_t>()))};
}

}  // namespace nbx
