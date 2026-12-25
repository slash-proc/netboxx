#include "core/housekeeping.hpp"

#include <chrono>
#include <filesystem>
#include <format>
#include <print>

#include "core/auth.hpp"
#include "core/config.hpp"

namespace nbx {
namespace {

using namespace std::chrono_literals;
namespace fs = std::filesystem;

std::string days_ago(std::int64_t days) {
    const auto now = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    return time_text(now - days * 86400 * 1000000);
}

// In small bites, so people's changes get in between.
std::int64_t erase(Db& db, const std::string& table, const std::string& condition, const Params& params) {
    std::int64_t all = 0;
    while (true) {
        db.query("DELETE FROM " + table + " WHERE rowid IN (SELECT rowid FROM " + table + " x WHERE " + condition + " LIMIT 5000)", params);
        const std::int64_t n = db.scalar("SELECT changes()");
        all += n;
        if (n < 5000) return all;
    }
}

}  // namespace

Cleared keep_house(Db& db) {
    const Config config = Config::load(db);
    if (config.flag("MAINTENANCE_MODE")) return {};
    Cleared done;
    const std::string started = now_text();
    const auto begun = std::chrono::steady_clock::now();
    Json log = Json::array();
    const auto note = [&](const std::string& message) { log.push_back({{"level", "info"}, {"message", message}, {"timestamp", now_text()}}); };

    db.query("DELETE FROM nbx_session WHERE expires < ?1", {started});
    done.sessions = db.scalar("SELECT changes()");
    note(std::format("Deleted {} expired sessions", done.sessions));

    if (const auto days = config.number("CHANGELOG_RETENTION"); days > 0) {
        // The first and the last record of what still exists may be kept for good.
        const std::string keep = !config.flag("CHANGELOG_RETAIN_CREATE_LAST_UPDATE") ? "" :
            " AND (EXISTS (SELECT 1 FROM core_objectchange d WHERE d.changed_object_type_id = x.changed_object_type_id AND d.changed_object_id = x.changed_object_id AND d.action = 'delete') OR NOT (x.action = 'create' OR "
            "(x.action = 'update' AND x.id = (SELECT u.id FROM core_objectchange u WHERE u.changed_object_type_id = x.changed_object_type_id AND u.changed_object_id = x.changed_object_id AND u.action = 'update' ORDER BY u.time DESC, u.id DESC LIMIT 1))))";
        done.changes = erase(db, "core_objectchange", "x.time < ?1" + keep, {days_ago(days)});
        note(std::format("Deleted {} changes older than {} days", done.changes, days));
    }
    if (const auto days = config.number("JOB_RETENTION"); days > 0) {
        done.jobs = erase(db, "core_job", "x.created < ?1 AND x.status NOT IN ('pending', 'scheduled', 'running')", {days_ago(days)});
        note(std::format("Deleted {} jobs older than {} days", done.jobs, days));
    }
    db.query("DELETE FROM extras_notification WHERE object_type_id = (SELECT id FROM django_content_type WHERE app_label = 'core' AND model = 'job') AND object_id NOT IN (SELECT id FROM core_job)");
    db.exec("PRAGMA optimize");

    // One entry a day is enough, unless there was something to do.
    const Json last = db.scalar("SELECT max(created) FROM core_job WHERE name = 'System Housekeeping'");
    if (done.changes || done.jobs || !last.is_string() || last.get<std::string>() < days_ago(1)) {
        const std::string id = sha256_hex(random_text(32));
        const std::string uuid = std::format("{}-{}-4{}-a{}-{}", id.substr(0, 8), id.substr(8, 4), id.substr(12, 3), id.substr(15, 3), id.substr(18, 12));
        db.insert("core_job", {{"name", "System Housekeeping"}, {"created", started}, {"started", started}, {"completed", now_text()}, {"execution_time", std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begun).count()}, {"status", "completed"},
                               {"error", ""}, {"job_id", uuid}, {"queue_name", "default"}, {"notifications", "never"}, {"log_entries", log.dump()}});
    }
    return done;
}

void back_up(const std::string& database, const std::string& to) {
    if (!fs::exists(database)) throw std::runtime_error("there is no database " + database);
    for (const char* also : {"", ".pepper", ".conf", ".media", ".scripts", ".validators", ".plugins"})
        if (fs::exists(to + also)) throw std::runtime_error(to + also + " already exists");
    const auto files = [&] {
        if (fs::exists(database + ".media")) fs::copy(database + ".media", to + ".media", fs::copy_options::recursive | fs::copy_options::skip_existing);
        for (const char* own : {".scripts", ".validators", ".plugins"})  // unlike uploads, these are replaced under the same name
            if (fs::exists(database + own)) fs::copy(database + own, to + own, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    };
    files();  // before, for those deleted meanwhile, and after, for new ones
    Db(database).copy_to(to);
    files();
    for (const char* also : {".pepper", ".conf"})
        if (fs::exists(database + also)) fs::copy_file(database + also, to + also);
}

Housekeeper::Housekeeper(std::string database) : thread_([this, database = std::move(database)] {
    while (true) {
        auto next = 24h;
        try {
            Db db(database, Db::Mode::ReadWrite);
            keep_house(db);
        } catch (const std::exception& why) {
            std::println(stderr, "housekeeping: {}", why.what());
            next = 1h;
        }
        std::unique_lock hold(lock_);
        if (changed_.wait_for(hold, next, [this] { return stop_; })) return;
    }
}) {}

Housekeeper::~Housekeeper() {
    {
        const std::lock_guard hold(lock_);
        stop_ = true;
    }
    changed_.notify_all();
    thread_.join();
}

}  // namespace nbx
