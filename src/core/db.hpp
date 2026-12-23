// Thin SQLite wrapper. Values travel as JSON (BLOBs as binary), rows as JSON objects keyed by column.
#pragma once
#include <memory>
#include <regex>
#include <stdexcept>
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

// std::regex_match uses the stack for every character, so a very long text would end the program. Nothing we have forms for is that long.
inline bool regex_fits(const std::string& s, const std::regex& form) { return s.size() <= 10000 && std::regex_match(s, form); }
inline bool regex_fits(const std::string& s, std::smatch& m, const std::regex& form) { return s.size() <= 10000 && std::regex_match(s, m, form); }

Json parse_json(string_view text);  // from outside: discarded when it is not JSON, or nested so deeply that walking through it would use up the stack

struct BadRequest : std::runtime_error { using std::runtime_error::runtime_error; };  // the request asks for something invalid
struct DbBusy : std::runtime_error { using std::runtime_error::runtime_error; };  // another change held the database past the wait

// A place in the line of those who write to one file; see db.cpp. Throws when it takes longer than five seconds.
struct WriteTurns;
class WriteTurn {
public:
    explicit WriteTurn(std::shared_ptr<WriteTurns> turns);  // null: none is needed
    ~WriteTurn() { release(); }
    WriteTurn(const WriteTurn&) = delete;
    WriteTurn& operator=(const WriteTurn&) = delete;
    void release();

private:
    std::shared_ptr<WriteTurns> turns_;
};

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
    void copy_to(const std::string& path);  // a consistent copy, whatever others write meanwhile
    void update(string_view table, string_view pk, const Json& id, const Json& columns);

private:
    friend class Transaction;
    int depth_ = 0;
    std::shared_ptr<WriteTurns> turns_;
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
    WriteTurn turn_;  // given back last, after the rollback
};

std::string now_text();                               // UTC, as stored
std::string time_text(std::int64_t microseconds);     // since 1970

std::regex compile_regex(const std::string& pattern, bool any_case = false);  // for expressions people give; throws std::regex_error

// NetBox's "natural_sort": numbers by value, case only as a tie-break.
int natural_compare(std::string_view a, std::string_view b);

}  // namespace nbx
