// Data sources: folders, Git repositories and Amazon S3 buckets whose files are copied into the database, and objects that take their
// content from such a file. Fetching happens in the background, one source at a time; what waits is kept as jobs, so a restart loses
// nothing.
#pragma once
#include <memory>
#include <string>
#include <thread>

#include "core/write.hpp"

namespace nbx {

struct SyncError : std::runtime_error { using std::runtime_error::runtime_error; };

std::int64_t queue_sync(Db& db, const Catalog& cat, const Json& source, const Json& user, bool scheduled = false);  // returns the job
void sync_source(Db& db, const Catalog& cat, const Json& source, const std::string& database, const std::string& root);  // now; throws SyncError
void sync_from_file(Writer& w, Object& o);  // before an object is stored: takes over the content of its file, if it has one
void remember_sync(Writer& w, Object& o);   // after it was stored
bool ignored(const std::string& path, const std::string& rules);  // by a data source's ignore_rules
void source_rules(std::map<std::string, Rules>& m);
bool synced_type(const Entry& e);  // objects of this type can take over the content of a data file

class SourceSyncer {  // the background thread
public:
    explicit SourceSyncer(std::string database, std::string root);
    ~SourceSyncer();
    SourceSyncer(const SourceSyncer&) = delete;
    SourceSyncer& operator=(const SourceSyncer&) = delete;
    static void wake();

private:
    struct State;
    std::shared_ptr<State> state_;
    std::thread thread_;
};

}  // namespace nbx
