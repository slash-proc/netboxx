// Script runs as jobs: a run is a core_job row on its script; ScriptRunner carries out what is due in the background, one run at a time.
// The classes of a module file are kept as extras_script rows, filled when the file is stored or deleted.
#pragma once
#include <memory>
#include <string>
#include <thread>

#include "core/auth.hpp"
#include "core/catalog.hpp"
#include "core/db.hpp"
#include "core/store.hpp"

namespace nbx {

// Queues a run: a pending row, or a scheduled one when schedule_at (a time as stored) is given. interval in minutes, 0 for none.
// rule: the event rule that starts it (0 for none); depth: the script runs behind it. Both are kept beside the data, never in it.
std::int64_t start_script(Db& db, const Catalog& cat, std::int64_t script, std::int64_t user, const Json& data, bool commit, const std::string& schedule_at, std::int64_t interval, std::int64_t rule = 0, int depth = 0);

// The data of a run checked against the variables of its class (fields as describe_module gives them): {name: [messages]}, empty when all is well.
// The catalog entry of a model by its class name (Site, DeviceType), or null.
const Entry* object_entry(const Catalog& cat, const std::string& class_name);
// The first error of each field the data breaks. Objects must exist and be visible to the viewer of s; choices must be offered.
Json script_data_errors(Store& s, const Json& fields, const Json& data);

// Brings the extras_script rows of one module file up to date with the file; a file that is gone or does not load has no classes.
void sync_module(Db& db, const Catalog& cat, const std::string& root, const std::string& python, const std::string& database, const std::string& file);
// A module takes its content from a data file (null: none, an upload); auto_sync: a sync of the source brings the new content along.
void link_module(Db& db, const Catalog& cat, const std::string& file, const Json& data_file, bool auto_sync);
// Takes the content of the data file again, when there is one, and syncs the module; the reason when the new content is refused, else "".
std::string refresh_module(Db& db, const Catalog& cat, const std::string& root, const std::string& python, const std::string& database, const std::string& file);

struct ScriptRunState;

class ScriptRunner {  // the background thread
public:
    ScriptRunner(std::string database, std::string root);
    ~ScriptRunner();  // stops a running script at once and waits for the thread
    ScriptRunner(const ScriptRunner&) = delete;
    ScriptRunner& operator=(const ScriptRunner&) = delete;
    static void wake();

private:
    std::shared_ptr<ScriptRunState> state_;
    std::thread thread_;
};

}  // namespace nbx
