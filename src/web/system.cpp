// The state of this installation: versions, sizes, settings, and what works in the background.
#include <sqlite3.h>
#include <unistd.h>

#include <filesystem>
#include <format>

#include "core/config.hpp"
#include "core/housekeeping.hpp"
#include "core/settings.hpp"
#include "extras/script_jobs.hpp"
#include "extras/sync.hpp"
#include "web/parts.hpp"

namespace nbx {
namespace {

const std::string started = now_text();

std::string size_text(double bytes) {
    const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    size_t i = 0;
    for (; bytes >= 1024 && i < 4; ++i) bytes /= 1024;
    return std::format("{:.{}f} {}", bytes, i && bytes < 100 ? 1 : 0, units[i]);
}
std::uintmax_t on_disk(const std::string& path) {
    std::error_code error;
    std::uintmax_t all = 0;
    if (std::filesystem::is_directory(path, error)) {
        for (auto it = std::filesystem::recursive_directory_iterator(path, error); !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error))
            if (it->is_regular_file(error)) all += it->file_size(error);
    } else if (std::filesystem::exists(path, error)) all = std::filesystem::file_size(path, error);
    return all;
}
double memory() {  // of this process
    long pages = 0, resident = 0;
    if (FILE* f = std::fopen("/proc/self/statm", "r")) { if (std::fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0; std::fclose(f); }
    return double(resident) * double(::sysconf(_SC_PAGESIZE));
}

Json counts(Store& s) {
    Json out = Json::object();
    for (const auto& [key, e] : s.cat.entries())
        if (!e.model->has(JoinTable) && !e.model->has(Proxy) && !e.list_path.empty()) out[key] = s.db.scalar("SELECT count(*) FROM \"" + std::string(e.model->table) + "\"");
    return out;
}

// --- What works in the background ---

const char* const queues[] = {"high", "default", "low"};
std::vector<Json> queue_list(Store& s, const std::string& base) {
    std::vector<Json> out;
    int index = 0;
    for (const char* name : queues) {
        const Json r = s.db.query("SELECT count(*) FILTER (WHERE status = 'pending') AS waiting, min(created) FILTER (WHERE status = 'pending') AS oldest, count(*) FILTER (WHERE status = 'running') AS running, count(*) FILTER (WHERE status = 'completed') AS done, "
                                  "count(*) FILTER (WHERE status IN ('errored', 'failed')) AS failed, count(*) FILTER (WHERE status = 'scheduled') AS planned FROM core_job WHERE queue_name = ?1", {name}).at(0);
        out.push_back({{"name", name}, {"url", base + "/api/core/background-queues/" + name + "/"}, {"jobs", r["waiting"]}, {"oldest_job_timestamp", r["oldest"].is_null() ? Json("-") : Json(time_for_people(r["oldest"]))}, {"index", index++}, {"scheduler_pid", std::to_string(::getpid())},
                       {"workers", 1}, {"finished_jobs", r["done"]}, {"started_jobs", r["running"]}, {"deferred_jobs", 0}, {"failed_jobs", r["failed"]}, {"scheduled_jobs", r["planned"]}});
    }
    return out;
}
Json worker(Store& s, const std::string& base) {
    const Json r = s.db.query("SELECT count(*) FILTER (WHERE status = 'completed') AS done, count(*) FILTER (WHERE status IN ('errored', 'failed')) AS failed, count(*) FILTER (WHERE status = 'running') AS busy, coalesce(sum(execution_time), 0) AS took FROM core_job").at(0);
    return {{"name", "netbox-cxx"}, {"url", base + "/api/core/background-workers/netbox-cxx/"}, {"state", r["busy"] > 0 ? "busy" : "idle"}, {"birth_date", time_for_api(started)}, {"queue_names", {"high", "default", "low"}}, {"pid", std::to_string(::getpid())},
            {"successful_job_count", r["done"]}, {"failed_job_count", r["failed"]}, {"total_working_time", r["took"].get<std::int64_t>() / 1000000}};
}
Json task(Store& s, const Json& j, const std::string& base) {
    const std::string status = j["status"];
    const auto time = [](const Json& t) { return t.is_null() ? Json() : Json(time_for_api(t)); };
    const Entry* of = j["object_type_id"].is_null() ? nullptr : s.cat.by_content_type(j["object_type_id"]);
    return {{"id", j["job_id"]}, {"url", base + "/api/core/background-tasks/" + j["job_id"].get<std::string>() + "/"}, {"description", j["name"]}, {"origin", j["queue_name"]}, {"func_name", j["name"]}, {"args", Json::array()},
            {"kwargs", of ? Json{{"object_type", of->key}, {"object_id", j["object_id"].dump()}} : Json::object()}, {"result", ""}, {"timeout", 300}, {"result_ttl", nullptr}, {"created_at", time(j["created"])}, {"enqueued_at", time(j["created"])},
            {"started_at", time(j["started"])}, {"ended_at", time(j["completed"])}, {"worker_name", status == "running" ? "netbox-cxx" : ""}, {"position", nullptr},
            {"status", status == "completed" ? "finished" : status == "errored" || status == "failed" ? "failed" : status == "running" ? "started" : status == "scheduled" ? "scheduled" : "queued"}, {"meta", Json::object()}, {"last_heartbeat", nullptr},
            {"is_finished", status == "completed"}, {"is_queued", status == "pending"}, {"is_failed", status == "errored" || status == "failed"}, {"is_started", status == "running"}, {"is_deferred", false}, {"is_canceled", false}, {"is_scheduled", status == "scheduled"}, {"is_stopped", false}};
}

Reply paged(const ApiRequest& r, const std::string& path, std::int64_t count, const std::function<std::vector<Json>(std::int64_t, std::int64_t)>& part) {
    std::int64_t limit = 50, offset = 0;
    for (const auto& [k, v] : r.args) if (all_digits(v)) { if (k == "limit" && v != "0") limit = std::min<std::int64_t>(std::stoll(v), 1000); if (k == "offset") offset = std::stoll(v); }
    const auto link = [&](std::int64_t at) { return Json(r.base + path + std::format("?limit={}&offset={}", limit, at)); };
    return {200, {{"count", count}, {"next", offset + limit < count ? link(offset + limit) : Json()}, {"previous", offset > 0 ? link(std::max<std::int64_t>(0, offset - limit)) : Json()}, {"results", part(limit, offset)}}};
}

std::optional<Reply> api(ApiCall& c) {
    const std::string& path = c.req.path;
    // Python scripts and plugins cannot run here. Clients that look for them find none.
    if (path.starts_with("/api/extras/scripts/")) return scripts_api(c);
    const bool none = path == "/api/plugins/" || path == "/api/plugins/installed-plugins/";
    if (!none && !path.starts_with("/api/core/background-")) return {};
    if (!none && !c.store.viewer.superuser) return Reply{403, {{"detail", "You do not have permission to perform this action."}}};
    if (path == "/api/plugins/installed-plugins/" && !c.store.viewer.superuser) return Reply{403, {{"detail", "You do not have permission to perform this action."}}};
    const auto [list, name] = split_id(path);
    const bool one_task = list == "/api/core/background-tasks/";
    const auto job = [&]() -> Json {
        const auto rows = c.store.db.query("SELECT * FROM core_job WHERE job_id = ?1", {name});
        return rows.empty() ? Json() : rows[0];
    };
    if (c.req.method != "GET" && c.req.method != "HEAD") return Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
    if (path == "/api/plugins/installed-plugins/") return Reply{200, Json::array()};
    if (path == "/api/plugins/") return Reply{200, {{"installed-plugins", c.req.base + "/api/plugins/installed-plugins/"}}};
    if (path == "/api/core/background-queues/") return paged(c.req, path, 3, [&](auto limit, auto offset) { auto all = queue_list(c.store, c.req.base); all.erase(all.begin(), all.begin() + std::min<std::ptrdiff_t>(offset, 3)); if (std::int64_t(all.size()) > limit) all.resize(size_t(limit)); return all; });
    if (list == "/api/core/background-queues/") { for (const Json& q : queue_list(c.store, c.req.base)) if (q["name"] == name) return Reply{200, q}; }
    if (path == "/api/core/background-workers/") return paged(c.req, path, 1, [&](auto, auto offset) { return offset ? std::vector<Json>{} : std::vector<Json>{worker(c.store, c.req.base)}; });
    if (list == "/api/core/background-workers/" && name == "netbox-cxx") return Reply{200, worker(c.store, c.req.base)};
    if (path == "/api/core/background-tasks/") return paged(c.req, path, c.store.db.scalar("SELECT count(*) FROM core_job"), [&](auto limit, auto offset) {
        std::vector<Json> out;
        for (const Json& j : c.store.db.query("SELECT * FROM core_job ORDER BY id DESC LIMIT ?1 OFFSET ?2", {limit, offset})) out.push_back(task(c.store, j, c.req.base));
        return out;
    });
    if (one_task) if (const Json j = job(); !j.is_null()) return Reply{200, task(c.store, j, c.req.base)};
    return Reply{404, {{"detail", "Not found."}}};
}

// --- Pages ---

void system_page(Visit& v) {
    Store& s = v.store;
    const std::string sqlite = s.db.scalar("SELECT sqlite_version()");
    const Json all = counts(s);
    const double database = double(on_disk(v.database) + on_disk(v.database + "-wal")), uploads = double(on_disk(v.database + ".media"));
    if (v.req.has_param("export")) {
        Json config = Json::object();
        for (const auto& p : params()) config[std::string(p.name)] = s.config.at(p.name);
        Json schema = Json::object();
        for (const Json& t : s.db.query("SELECT name, sql FROM sqlite_schema WHERE type = 'table' AND name NOT LIKE 'sqlite_%' ORDER BY name")) schema[t["name"].get<std::string>()] = t["sql"];
        const Json out{{"netbox_release", netbox_version}, {"software", "netbox-cxx"}, {"sqlite_version", sqlite}, {"database_size", database}, {"config", config}, {"objects", all}, {"db_schema", schema}};
        return v.send(out.dump(4, ' ', false, Json::error_handler_t::replace), "application/json", "netbox.json");
    }
    Json groups = Json::array();
    std::string app;
    std::int64_t total = 0;
    for (const auto& [key, n] : all.items()) {
        const Entry& e = s.cat.at(key);
        total += n.get<std::int64_t>();
        if (n == 0) continue;
        if (app != e.model->app) app = e.model->app, groups.push_back({{"app", app == "dcim" || app == "ipam" || app == "vpn" ? [&] { std::string u = app; for (char& c : u) c = char(std::toupper(c)); return u; }() : capital(app)}, {"items", Json::array()}});
        groups.back()["items"].push_back({{"label", capital(e.model->label_plural)}, {"href", e.list_path}, {"count", n}});
    }
    Json given = Json::array();
    for (const Json& x : settings().shown) if (x["from"].is_string() && x["from"] != "") given.push_back({{"name", x["name"]}, {"value", x["value"].is_string() ? x["value"].get<std::string>() : x["value"].dump()}, {"from", x["from"]}});
    v.data["system"] = {{"facts", {{{"label", "NetBox"}, {"value", netbox_version}}, {{"label", "SQLite"}, {"value", sqlite}}, {{"label", "Database"}, {"value", size_text(database)}}, {{"label", "Uploads"}, {"value", size_text(uploads)}},
                                   {{"label", "Memory"}, {"value", size_text(memory())}}, {{"label", "Running since"}, {"value", time_for_people(started)}}, {{"label", "Objects"}, {"value", std::to_string(total)}}}},
                        {"file", v.database}, {"settings", given}, {"settings_file", settings().file}, {"groups", groups}};
    v.show(200, "system.html", "System");
}

void background_page(Visit& v) {
    Store& s = v.store;
    Json jobs = Json::array();
    for (const Json& j : s.db.query("SELECT id, name, status, created, scheduled, completed, execution_time, error, object_type_id, object_id FROM core_job ORDER BY (status IN ('running', 'pending')) DESC, (status = 'scheduled') DESC, id DESC LIMIT 50")) {
        const Entry* of = j["object_type_id"].is_null() ? nullptr : s.cat.by_content_type(j["object_type_id"]);
        const Json row = of ? s.get(*of, j["object_id"]) : Json();
        const Json when = j["status"] == "scheduled" ? j["scheduled"] : j["completed"].is_null() ? j["created"] : j["completed"];
        jobs.push_back({{"name", j["name"]}, {"href", "/core/jobs/" + j["id"].dump() + "/"}, {"status", j["status"]}, {"label", Store::label(s.cat.at("core.job"), "status", j["status"])}, {"when", when.is_null() ? "" : time_for_people(when)}, {"error", j["error"].get<std::string>().substr(0, 200)},
                        {"took", j["execution_time"].is_null() ? "" : std::format("{:.2f} s", j["execution_time"].get<double>() / 1e6)}, {"object", row.is_null() ? "" : s.display(*of, row)}, {"object_href", row.is_null() || of->list_path.empty() ? "" : of->list_path + j["object_id"].dump() + "/"}});
    }
    std::map<std::string, std::int64_t> n;
    for (const Json& r : s.db.query("SELECT status, count(*) AS n FROM core_job GROUP BY status")) n[r["status"]] = r["n"];
    v.data["background"] = {{"jobs", jobs}, {"counts", {{{"label", "Waiting"}, {"value", std::to_string(n["pending"])}}, {{"label", "Running"}, {"value", std::to_string(n["running"])}}, {{"label", "Planned"}, {"value", std::to_string(n["scheduled"])}}, {{"label", "Done"}, {"value", std::to_string(n["completed"])}},
                                                        {{"label", "Failed"}, {"value", std::to_string(n["failed"] + n["errored"])}}}}};
    v.show(200, "background.html", "Background tasks");
}

bool page(Visit& v) {
    const std::string& path = v.req.path;
    const bool system = path == "/core/system/", background = path == "/core/background-queues/", tidy = path == "/core/system/housekeeping/";
    if (!system && !background && !tidy) return false;
    if (!v.store.viewer.superuser) return v.not_allowed(), true;
    if (tidy) {
        if (v.posted) keep_house(v.store.db);
        return v.go("/core/background-queues/"), true;
    }
    if (v.posted) return false;
    return system ? system_page(v) : background_page(v), true;
}

}  // namespace

extern const Part system_part;
const Part system_part{page, api, nullptr, nullptr};

}  // namespace nbx
