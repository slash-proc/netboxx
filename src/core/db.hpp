// Thin SQLite wrapper. Values travel as JSON (BLOBs as binary), rows as JSON objects keyed by column.
#pragma once
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

struct sqlite3;
struct sqlite3_stmt;

namespace nbx {

using Json = nlohmann::ordered_json;
using Params = std::vector<Json>;

using std::string_view;

class Db {
public:
    enum class Mode { ReadOnly, ReadWrite };
    explicit Db(const std::string& path, Mode mode = Mode::ReadOnly);
    ~Db();
    Db(const Db&) = delete;
    Db& operator=(const Db&) = delete;

    std::vector<Json> query(const std::string& sql, const Params& params = {});
    Json scalar(const std::string& sql, const Params& params = {});  // first column of first row, or null
    void exec(const std::string& script);  // any number of statements
    std::int64_t insert(string_view table, const Json& row);  // returns the new row id
    void update(string_view table, string_view pk, const Json& id, const Json& columns);

private:
    friend class Transaction;
    int depth_ = 0;
    sqlite3_stmt* prepare(const std::string& sql);
    sqlite3* db_ = nullptr;
    std::unordered_map<std::string, sqlite3_stmt*> cache_;
};

// Rolls back unless committed. Inner ones undo only their own work.
class Transaction {
public:
    explicit Transaction(Db& db);
    ~Transaction();
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    void commit();

private:
    Db& db_;
    std::string name_;
    bool open_ = true;
};

std::string now_text();                               // UTC, as stored
std::string time_text(std::int64_t microseconds);     // since 1970

// NetBox's "natural_sort": numbers by value, case only as a tie-break.
int natural_compare(std::string_view a, std::string_view b);

}  // namespace nbx
