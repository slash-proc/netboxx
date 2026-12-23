#include "core/db.hpp"

#include <sqlite3.h>

// A write that waits out the busy timeout is a busy answer for the person (503), not a server error.
[[noreturn]] static void fail_sql(sqlite3* db, const std::string& text) {
    const int code = sqlite3_errcode(db);
    if (code == SQLITE_BUSY || code == SQLITE_LOCKED) throw nbx::DbBusy("The database is busy with another change. Try again in a moment.");
    throw std::runtime_error(text);
}

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>
#include <regex>
#include <stdexcept>

#include "core/ip.hpp"

namespace nbx {

Json parse_json(string_view text) {
    int depth = 0;
    bool quoted = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (c == '\\') ++i;
            else if (c == '"') quoted = false;
        } else if (c == '"') quoted = true;
        else if (c == '[' || c == '{') {
            if (++depth > 200) return Json(Json::value_t::discarded);
        } else if (c == ']' || c == '}') --depth;
    }
    return Json::parse(text, nullptr, false);
}
namespace {

int rank(unsigned char c) {
    if (c >= '0' && c <= '9') return 1;
    if ((c | 32) >= 'a' && (c | 32) <= 'z') return 2;
    return c >= 128 ? 3 : 0;  // punctuation, digits, letters, everything else
}

int collate(void*, int na, const void* a, int nb, const void* b) {
    return natural_compare({static_cast<const char*>(a), static_cast<size_t>(na)},
                           {static_cast<const char*>(b), static_cast<size_t>(nb)});
}

constexpr string_view too_slow = "regular expression too slow";
thread_local std::chrono::steady_clock::time_point regex_until;  // for all rows of a statement together

template <bool AnyCase>
void regex(sqlite3_context* c, int, sqlite3_value** v) {
    const auto text = [&](int i) { return std::string(reinterpret_cast<const char*>(sqlite3_value_text(v[i])), size_t(sqlite3_value_bytes(v[i]))); };
    if (sqlite3_value_type(v[0]) == SQLITE_NULL || sqlite3_value_type(v[1]) == SQLITE_NULL) return sqlite3_result_int(c, 0);
    try {
        thread_local std::pair<std::string, std::regex> last;
        if (const std::string pattern = text(0); last.first != pattern) last = {pattern, compile_regex(pattern, AnyCase)};
        const auto start = std::chrono::steady_clock::now();
        if (start > regex_until) return sqlite3_result_error(c, too_slow.data(), -1);
        sqlite3_result_int(c, std::regex_search(text(1).substr(0, 10000), last.second));
    } catch (const std::regex_error&) {
        sqlite3_result_error(c, "invalid regular expression", -1);
    }
}

// Addresses as text, and compared the way PostgreSQL does: the common network first, then the mask, then the rest.
std::vector<std::uint8_t> bytes(sqlite3_value* v) {
    auto* p = static_cast<const std::uint8_t*>(sqlite3_value_blob(v));
    return {p, p + sqlite3_value_bytes(v)};
}

void address_text(sqlite3_context* c, int, sqlite3_value** v) {
    const std::string text = ip_text(Json::binary(bytes(v[0])));
    if (text.empty()) return sqlite3_result_null(c);
    sqlite3_result_text(c, text.data(), int(text.size()), SQLITE_TRANSIENT);
}

void address_compare(sqlite3_context* c, int, sqlite3_value** v) {
    const auto a = bytes(v[0]), b = bytes(v[1]);
    if (a.empty() || b.empty()) return sqlite3_result_null(c);
    if (a[0] != b[0]) return sqlite3_result_int(c, a[0] < b[0] ? -1 : 1);
    const auto differs = [&](int bits) {
        for (int i = 0; i < bits; ++i) {
            const int x = a[size_t(i / 8 + 1)] >> (7 - i % 8) & 1, y = b[size_t(i / 8 + 1)] >> (7 - i % 8) & 1;
            if (x != y) return x < y ? -1 : 1;
        }
        return 0;
    };
    int order = differs(std::min(a.back(), b.back()));
    if (!order && a.back() != b.back()) order = a.back() < b.back() ? -1 : 1;
    sqlite3_result_int(c, order ? order : differs(int(a.size() - 2) * 8));
}

struct Reset {
    sqlite3_stmt* s;
    ~Reset() { sqlite3_reset(s); sqlite3_clear_bindings(s); }
};

void bind(sqlite3_stmt* s, int i, const Json& v) {
    if (v.is_null()) sqlite3_bind_null(s, i);
    else if (v.is_boolean()) sqlite3_bind_int(s, i, v.get<bool>());
    else if (v.is_number_integer()) sqlite3_bind_int64(s, i, v.get<std::int64_t>());
    else if (v.is_number()) sqlite3_bind_double(s, i, v.get<double>());
    else if (v.is_binary()) sqlite3_bind_blob(s, i, v.get_binary().data(), int(v.get_binary().size()), SQLITE_TRANSIENT);
    else {
        const std::string text = v.is_string() ? v.get<std::string>() : v.dump();
        sqlite3_bind_text(s, i, text.data(), int(text.size()), SQLITE_TRANSIENT);
    }
}

Json column(sqlite3_stmt* s, int i) {
    switch (sqlite3_column_type(s, i)) {
        case SQLITE_INTEGER: return sqlite3_column_int64(s, i);
        case SQLITE_FLOAT: return sqlite3_column_double(s, i);
        case SQLITE_TEXT:
            return std::string(reinterpret_cast<const char*>(sqlite3_column_text(s, i)), size_t(sqlite3_column_bytes(s, i)));
        case SQLITE_BLOB: {
            auto* p = static_cast<const std::uint8_t*>(sqlite3_column_blob(s, i));
            return Json::binary({p, p + sqlite3_column_bytes(s, i)});
        }
        default: return nullptr;
    }
}

}  // namespace

// People may give any expression, so not the engine that tries every way to match, which can take forever: this one's time
// grows with the length of the text only. It knows no references back to a group.
std::regex compile_regex(const std::string& pattern, bool any_case) {
    if (pattern.size() > 1000) throw std::regex_error(std::regex_constants::error_complexity);
    return std::regex(pattern, (any_case ? std::regex::ECMAScript | std::regex::icase : std::regex::ECMAScript) | std::regex_constants::__polynomial);
}

int natural_compare(std::string_view a, std::string_view b) {
    size_t i = 0, j = 0;
    int tie = 0;
    while (i < a.size() && j < b.size()) {
        const unsigned char x = a[i], y = b[j];
        if (rank(x) != rank(y)) return rank(x) < rank(y) ? -1 : 1;
        if (rank(x) == 1) {
            auto number = [](std::string_view s, size_t& p) {
                while (p < s.size() && s[p] == '0') ++p;
                const size_t start = p;
                while (p < s.size() && rank(s[p]) == 1) ++p;
                return s.substr(start, p - start);
            };
            const auto m = number(a, i), n = number(b, j);
            if (m.size() != n.size()) return m.size() < n.size() ? -1 : 1;
            if (const int c = m.compare(n)) return c;
            continue;
        }
        const int lx = rank(x) == 2 ? x | 32 : x, ly = rank(y) == 2 ? y | 32 : y;
        if (lx != ly) return lx < ly ? -1 : 1;
        if (!tie && x != y) tie = x > y ? -1 : 1;  // lower case first
        ++i, ++j;
    }
    if (i < a.size()) return 1;
    if (j < b.size()) return -1;
    return tie ? tie : a.compare(b);
}

// SQLite lets one connection write at a time and makes the others try again now and then: someone who writes often keeps them out.
// Within this process the writers of a file therefore stand in a line, and the next one goes on at once.
struct WriteTurns {
    std::mutex lock;
    std::condition_variable moved;
    std::deque<const WriteTurn*> line;

    static std::shared_ptr<WriteTurns> of(const std::string& path) {
        static std::mutex all_lock;
        static std::map<std::string, std::weak_ptr<WriteTurns>> all;
        const std::lock_guard hold(all_lock);
        std::shared_ptr<WriteTurns> found = all[path].lock();
        if (!found) all[path] = found = std::make_shared<WriteTurns>();
        return found;
    }
};

WriteTurn::WriteTurn(std::shared_ptr<WriteTurns> turns) : turns_(std::move(turns)) {
    if (!turns_) return;
    std::unique_lock hold(turns_->lock);
    turns_->line.push_back(this);
    if (turns_->moved.wait_for(hold, std::chrono::seconds(5), [&] { return turns_->line.front() == this; })) return;
    std::erase(turns_->line, this);
    turns_->moved.notify_all();
    throw DbBusy("The database is busy with another change. Try again in a moment.");
}

void WriteTurn::release() {
    if (!turns_) return;
    {
        const std::lock_guard hold(turns_->lock);
        std::erase(turns_->line, this);
    }
    turns_->moved.notify_all();
    turns_.reset();
}

Db::Db(const std::string& path, Mode mode) : turns_(WriteTurns::of(path)) {
    const int flags = mode == Mode::ReadOnly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
    if (sqlite3_open_v2(path.c_str(), &db_, flags | SQLITE_OPEN_NOMUTEX, nullptr) != SQLITE_OK) {
        const std::string why = db_ ? sqlite3_errmsg(db_) : "out of memory";
        sqlite3_close(db_);
        throw std::runtime_error("cannot open " + path + ": " + why);
    }
    sqlite3_busy_timeout(db_, 5000);
    sqlite3_create_collation(db_, "natural_sort", SQLITE_UTF8, nullptr, collate);
    constexpr int pure = SQLITE_UTF8 | SQLITE_DETERMINISTIC;
    sqlite3_create_function(db_, "regex", 2, pure, nullptr, regex<false>, nullptr, nullptr);
    sqlite3_create_function(db_, "iregex", 2, pure, nullptr, regex<true>, nullptr, nullptr);
    sqlite3_create_function(db_, "ip_text", 1, pure, nullptr, address_text, nullptr, nullptr);
    sqlite3_create_function(db_, "ip_compare", 2, pure, nullptr, address_compare, nullptr, nullptr);
    sqlite3_exec(db_, "PRAGMA foreign_keys = ON; PRAGMA synchronous = NORMAL; PRAGMA cache_size = -1000", nullptr, nullptr, nullptr);
}

Db::~Db() {
    for (auto& [sql, stmt] : cache_) sqlite3_finalize(stmt);
    sqlite3_close(db_);
}

sqlite3_stmt* Db::prepare(const std::string& sql) {
    if (auto it = cache_.find(sql); it != cache_.end()) return it->second;
    if (cache_.size() > 500) {
        for (auto& [text, stmt] : cache_) sqlite3_finalize(stmt);
        cache_.clear();
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK)
        fail_sql(db_, std::string("SQL: ") + sqlite3_errmsg(db_) + " in " + sql);
    return cache_[sql] = stmt;
}

std::vector<Json> Db::query(const std::string& sql, const Params& params) {
    sqlite3_stmt* s = prepare(sql);
    const WriteTurn turn(depth_ == 0 && !sqlite3_stmt_readonly(s) ? turns_ : nullptr);  // a change outside of a transaction
    Reset reset{s};
    regex_until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (size_t i = 0; i < params.size(); ++i) bind(s, int(i) + 1, params[i]);
    std::vector<Json> rows;
    int rc;
    while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
        Json row = Json::object();
        for (int i = 0; i < sqlite3_column_count(s); ++i)
            row.push_back({sqlite3_column_name(s, i), column(s, i)});
        rows.push_back(std::move(row));
    }
    if (rc == SQLITE_ERROR && too_slow == sqlite3_errmsg(db_)) throw BadRequest("This regular expression takes too long.");
    if (rc != SQLITE_DONE) fail_sql(db_, std::string("SQL: ") + sqlite3_errmsg(db_));
    return rows;
}

Json Db::scalar(const std::string& sql, const Params& params) {
    const auto rows = query(sql, params);
    return rows.empty() ? Json() : rows[0].begin().value();
}

void Db::exec(const std::string& script) {
    char* why = nullptr;
    if (sqlite3_exec(db_, script.c_str(), nullptr, nullptr, &why) != SQLITE_OK) {
        const std::string text = why ? why : "error";
        sqlite3_free(why);
        fail_sql(db_, "SQL: " + text);
    }
}

std::int64_t Db::insert(string_view table, const Json& row) {
    std::string names, marks;
    Params values;
    for (const auto& [k, v] : row.items()) {
        values.push_back(v);
        names += (names.empty() ? "\"" : ", \"") + k + "\"";
        marks += (marks.empty() ? "?" : ", ?") + std::to_string(values.size());
    }
    query("INSERT INTO \"" + std::string(table) + "\" (" + names + ") VALUES (" + marks + ")", values);
    return sqlite3_last_insert_rowid(db_);
}

void Db::copy_to(const std::string& path) {
    Db to(path, Mode::ReadWrite);
    sqlite3_backup* b = sqlite3_backup_init(to.db_, "main", db_, "main");
    if (!b) throw std::runtime_error(std::string("cannot copy: ") + sqlite3_errmsg(to.db_));
    int rc;
    while ((rc = sqlite3_backup_step(b, -1)) == SQLITE_BUSY || rc == SQLITE_LOCKED) sqlite3_sleep(50);  // all at once, so writers cannot make it start over
    sqlite3_backup_finish(b);
    if (rc != SQLITE_DONE) throw std::runtime_error(std::string("cannot copy: ") + sqlite3_errstr(rc));
    to.exec("PRAGMA journal_mode = DELETE");  // one file, without a log beside it
}

void Db::update(string_view table, string_view pk, const Json& id, const Json& columns) {
    if (columns.empty()) return;
    std::string sets;
    Params values;
    for (const auto& [k, v] : columns.items()) {
        values.push_back(v);
        sets += (sets.empty() ? "\"" : ", \"") + k + "\" = ?" + std::to_string(values.size());
    }
    values.push_back(id);
    query("UPDATE \"" + std::string(table) + "\" SET " + sets + " WHERE \"" + std::string(pk) + "\" = ?" + std::to_string(values.size()), values);
}

Transaction::Transaction(Db& db) : db_(db), name_("s" + std::to_string(db.depth_)), turn_(db.depth_ == 0 ? db.turns_ : nullptr) {
    // Immediate: another process that writes is waited for here, instead of failing halfway.
    db_.exec(db_.depth_ == 0 ? "BEGIN IMMEDIATE" : "SAVEPOINT " + name_);
    ++db_.depth_;
}

void Transaction::commit() {
    db_.exec(db_.depth_ == 1 ? "COMMIT" : "RELEASE " + name_);  // a failed COMMIT leaves the rollback to the destructor
    --db_.depth_;
    open_ = false;
    turn_.release();
}

Transaction::~Transaction() {
    if (!open_) return;
    --db_.depth_;
    try {
        db_.exec(db_.depth_ == 0 ? "ROLLBACK" : "ROLLBACK TO " + name_ + "; RELEASE " + name_);
    } catch (const std::exception&) {}  // SQLite may already have rolled back by itself
}

std::string time_text(std::int64_t us) {
    const std::time_t s = us / 1000000;
    std::tm t{};
    gmtime_r(&s, &t);
    char date[32], out[48];
    std::strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", &t);
    std::snprintf(out, sizeof out, "%s.%06dZ", date, int(us % 1000000));
    return out;
}

std::string now_text() {
    return time_text(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

}  // namespace nbx
