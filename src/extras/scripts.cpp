#include "extras/scripts.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <format>
#include <iterator>
#include <optional>

#include "core/query.hpp"
#include "core/serialize.hpp"
#include "core/store.hpp"
#include "core/write.hpp"

namespace nbx {

// One change of a script: a savepoint. Rolled back (refused, or only tried), it leaves nothing in the writer either: no event for
// the rules, no number of a change record that is gone, no object still held as being deleted. (The writer's uploaded files need
// nothing: a script's request is JSON and cannot carry one.)
class Savepoint {
public:
    explicit Savepoint(Writer& w) : w_(w), step_(w.db), logged_(w.logged_), deleting_(w.deleting_), watched_(w.watched_), message_(w.actor.message) {
        for (const Writer::Event& e : w.events) noted_.push_back({e.type, e.data, e.changes});  // what a later change adds to an event
    }
    Savepoint(const Savepoint&) = delete;
    Savepoint& operator=(const Savepoint&) = delete;
    void commit() { step_.commit(), kept_ = true; }
    ~Savepoint() {
        if (kept_) return;
        w_.events.erase(w_.events.begin() + std::ptrdiff_t(noted_.size()), w_.events.end());
        for (size_t i = 0; i < noted_.size(); ++i) w_.events[i].type = std::move(noted_[i].type), w_.events[i].data = std::move(noted_[i].data), w_.events[i].changes = std::move(noted_[i].changes);
        w_.logged_.swap(logged_), w_.deleting_.swap(deleting_), w_.watched_.swap(watched_), w_.actor.message.swap(message_);
        w_.s.forget();  // rows read meanwhile
    }

private:
    struct Noted { std::string type; Json data; std::vector<std::int64_t> changes; };
    Writer& w_;
    Transaction step_;  // rolled back after the writer is put back
    std::vector<Noted> noted_;
    decltype(Writer::logged_) logged_;
    decltype(Writer::deleting_) deleting_;
    decltype(Writer::watched_) watched_;
    std::string message_;
    bool kept_ = false;
};

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;

constexpr size_t max_log = 1 << 20, max_line = 1 << 20, max_output = 64 << 10;
constexpr std::int64_t max_page = 1000;

struct ScriptError : std::runtime_error { using std::runtime_error::runtime_error; };

// Answers the script's requests with the rights of its user. Each request is {"id", "op", ...}; the answer repeats the id.
class Requests {
public:
    Requests(const ScriptRun& run, std::optional<Transaction>& whole) : run_(run), whole_(whole), store_(run.cat, run.db, run.user, Config::load(run.db)), writer_(store_, {run.user, "Custom script " + run.cls + " " + now_text(), "Made by a custom script"}) { writer_.actor.depth = run.depth; }

    // With commit: the changes are kept, after their event rules ran. Otherwise the transaction rolls back when the run ends.
    void keep() {
        if (whole_) writer_.commit(*whole_);  // no change, nothing to keep
    }

    Json reply(const Json& req) {
        Json out = {{"id", req.value("id", 0)}};
        try {
            out["result"] = handle(req);
            out["ok"] = true;
        } catch (const std::exception& e) {
            out["ok"] = false, out["error"] = e.what();
        }
        return out;
    }

    Json log = Json::array();
    Json tests = Json::object();  // a report's test methods: counts per level and their log
    std::string status = "errored", error;
    Json result;
    bool finished = false;

private:
    const Entry& model(const Json& req) const {
        const std::string key = req.value("model", std::string());
        const Entry* e = run_.cat.find(key);
        if (!e) throw ScriptError("There is no model " + key + ".");
        return *e;
    }

    Json handle(const Json& req) {
        const std::string op = req.value("op", std::string());
        if (op == "start") return {{"script", run_.path}, {"class", run_.cls}, {"data", run_.data}, {"commit", run_.commit}};
        if (op == "models") {
            Json keys = Json::array();
            for (const auto& [key, e] : run_.cat.entries()) keys.push_back(key);
            return keys;
        }
        if (op == "tests") {  // the test methods of a report, in order: each one with its counts and log
            for (const Json& name : req.value("names", Json::array())) tests[name.get<std::string>()] = Json{{"success", 0}, {"info", 0}, {"warning", 0}, {"failure", 0}, {"log", Json::array()}};
            return nullptr;
        }
        if (op == "log") {
            const std::string message = req.value("message", std::string());
            const std::string test = req.value("test", std::string()), level = req.value("level", std::string("info"));
            if (!test.empty()) {  // a message of a test method counts there, and is kept in its log when it has text
                Json& t = tests[test];
                if (t.contains(level)) t[level] = t[level].get<std::int64_t>() + 1;
                Json object = req.value("object", Json());
                if (object.is_object() && object.contains("model"))
                    if (const Entry* e = run_.cat.find(object["model"].get<std::string>())) object["url"] = e->list_path + std::to_string(object["id"].get<std::int64_t>()) + "/";
                if (!message.empty()) t["log"].push_back({{"level", level}, {"object", object}, {"message", message}});
                return nullptr;
            }
            size_t size = 0;
            for (const Json& line : log) size += line["message"].get<std::string>().size();
            if (size + message.size() > max_log) throw ScriptError("The log is full; the rest of the messages are left out.");
            log.push_back({{"level", req.value("level", std::string("info"))}, {"object", req.value("object", Json())}, {"message", message}});
            return nullptr;
        }
        if (op == "end") {
            finished = true, status = req.value("status", std::string("errored")), error = req.value("error", std::string());
            result = req.value("result", Json());
            return nullptr;
        }
        const Entry& e = model(req);
        if (op == "create" || op == "update" || op == "delete" || op == "check") return change(op, e, req);
        if (!run_.user.can("view", e)) throw ScriptError("You do not have permission to view " + e.key + ".");
        if (op == "count" || op == "list") {
            Query q = store_.visible(e);
            for (const Json& c : req.value("where", Json::array())) q.where(q.match(c, run_.user.id));  // each one is ANDed; see nbx.py
            if (op == "count") return q.count(run_.db);
            const std::string order = req.value("order", std::string());
            if (!order.empty()) q.order(order);
            const std::int64_t limit = std::min(req.value("limit", max_page), max_page);
            Serializer ser(store_, "");
            Json out = Json::array();
            for (const Json& row : q.rows(run_.db, limit, req.value("offset", std::int64_t(0)))) out.push_back(ser.full(e, row));
            return out;
        }
        throw ScriptError("Unknown request " + op + ".");
    }

    // Each change is a savepoint of its own: when Writer refuses it, only that change is undone.
    // The run's transaction opens at the first change (BEGIN IMMEDIATE): reads before it see the database as it is then.
    Json change(const std::string& op, const Entry& e, const Json& req) {
        if (!whole_) whole_.emplace(run_.db);
        Savepoint step(writer_);
        if (op == "check") {  // full_clean(): the save as a dry run; never committed
            try {
                if (req.value("pk", Json()).is_null()) writer_.create(e, req.value("data", Json::object()));
                else writer_.update(e, req.at("pk"), req.value("data", Json::object()), true);
            } catch (const Rejected& refused) {
                return refused.body;
            }
            return nullptr;
        }
        Json out;
        if (op == "create") out = writer_.create(e, req.value("data", Json::object()));
        else if (op == "update") writer_.update(e, req.at("pk"), req.value("data", Json::object()), true);
        else writer_.remove(e, req.at("pk"));
        step.commit();
        return out;
    }

    const ScriptRun& run_;
    std::optional<Transaction>& whole_;
    Store store_;
    Writer writer_;
};

// Sends the whole answer; false when the script does not take it before the time limit, or has gone.
}  // namespace

bool send_all(int fd, const std::string& line, std::chrono::steady_clock::time_point until) {
    size_t sent = 0;
    while (sent < line.size()) {
        if (std::chrono::steady_clock::now() > until) return false;
        pollfd out{fd, POLLOUT, 0};
        if (::poll(&out, 1, 100) <= 0) continue;
        const ssize_t n = ::send(fd, line.data() + sent, line.size() - sent, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n < 0 && errno == EAGAIN) continue;
        if (n <= 0) return false;
        sent += size_t(n);
    }
    return true;
}

ChildGuard::~ChildGuard() {
    ::close(fd);
    ::kill(-child, SIGKILL);  // whatever of the script is left, grandchildren included
    int status = 0;
    ::waitpid(child, &status, 0);
}

namespace {

std::string make_folder() {
    std::string name = (fs::temp_directory_path() / "nbx-script-XXXXXX").string();
    if (!::mkdtemp(name.data())) throw ScriptError("There is no place for temporary files.");
    return name;
}

struct Folder {
    fs::path path;
    ~Folder() { std::error_code ignored; fs::remove_all(path, ignored); }
};

}  // namespace

pid_t start_runner(const std::string& python, const std::vector<std::string>& args, const std::string& home, const std::string& output, int& link) {
    int pair[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) return 0;
    std::vector<std::string> argv_text{python};
    argv_text.insert(argv_text.end(), args.begin(), args.end());
    // Clean environment: nothing of the server's except the search path and the locale.
    std::vector<std::string> env{"LC_ALL=C.UTF-8", "PYTHONDONTWRITEBYTECODE=1", "HOME=" + home, "TMPDIR=" + home};
    if (const char* path = std::getenv("PATH")) env.push_back(std::string("PATH=") + path);
    std::vector<char*> argv, envp;
    for (auto& a : argv_text) argv.push_back(a.data());
    for (auto& e : env) envp.push_back(e.data());
    argv.push_back(nullptr), envp.push_back(nullptr);

    posix_spawn_file_actions_t files;
    posix_spawnattr_t attributes;
    posix_spawn_file_actions_init(&files), posix_spawnattr_init(&attributes);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&files, 1, output.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_adddup2(&files, 1, 2);
    posix_spawn_file_actions_adddup2(&files, pair[1], 3);  // the requests' socket is file descriptor 3 in the script
    posix_spawn_file_actions_addclosefrom_np(&files, 4);
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&attributes, &none), posix_spawnattr_setpgroup(&attributes, 0);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK);
    pid_t child = 0;
    const int failed = posix_spawnp(&child, python.c_str(), &files, &attributes, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&files), posix_spawnattr_destroy(&attributes);
    ::close(pair[1]);
    if (failed) {
        ::close(pair[0]);
        return 0;
    }
    link = pair[0];
    return child;
}

Json run_script(const ScriptRun& run) {
    const Folder folder{make_folder()};
    const std::string output = (folder.path / "output").string();
    int link = -1;
    const std::string runner = run.root + "/python/nbx_runtime/runner.py";
    const pid_t child = start_runner(run.python, {"-I", runner, std::to_string(run.memory)}, folder.path.string(), output, link);
    if (!child) return {{"status", "errored"}, {"log", Json::array()}, {"result", nullptr}, {"error", "Python is not installed on this server (setting python)."}};

    std::optional<Transaction> whole;  // rolled back unless kept below; opened at the first change
    Requests requests(run, whole);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(run.time_limit);
    std::string buffer, error;
    bool timed_out = false, stopped = false;
    {
        const ChildGuard guard{child, link};  // closed, killed and reaped in every case, also when a request is broken
        for (;;) {
            if (run.stop && run.stop->load()) {
                stopped = true;
                break;
            }
            if (std::chrono::steady_clock::now() > until) {
                timed_out = true;
                break;
            }
            pollfd watch{link, POLLIN, 0};
            if (::poll(&watch, 1, 100) <= 0) continue;
            char chunk[65536];
            const ssize_t got = ::read(link, chunk, sizeof chunk);
            if (got <= 0) break;  // the script ended
            buffer.append(chunk, size_t(got));
            if (buffer.size() > max_line && buffer.find('\n') == std::string::npos) {
                error = "A request from the script is larger than 1 MB.";
                break;
            }
            for (size_t end = buffer.find('\n'); end != std::string::npos; end = buffer.find('\n')) {
                Json req;
                try {
                    req = parse_json(buffer.substr(0, end));
                } catch (const std::exception&) {
                    error = "A request from the script is not JSON.";
                    break;
                }
                buffer.erase(0, end + 1);
                if (!req.is_object()) continue;
                const std::string line = requests.reply(req).dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
                if (!send_all(link, line, until)) {
                    timed_out = std::chrono::steady_clock::now() > until;
                    if (!timed_out) error = "The script stopped before it finished.";
                    break;
                }
            }
            if (timed_out || !error.empty()) break;
        }
    }

    Json log = requests.log;
    std::string text(max_output, '\0');
    std::ifstream in(output, std::ios::binary);
    text.resize(size_t(in.read(text.data(), std::streamsize(max_output)).gcount()));  // at most 64 KB is ever read
    if (!text.empty()) log.push_back({{"level", "output"}, {"object", nullptr}, {"message", text}});

    if (stopped) error = "The script was stopped because the server stopped.";
    else if (timed_out) error = std::format("The script took longer than {} seconds and was stopped.", run.time_limit);
    else if (error.empty() && !requests.finished) error = "The script stopped before it finished.";
    bool completed = error.empty() && requests.status == "completed";
    if (completed && run.commit) {
        try {
            requests.keep();
        } catch (const std::exception& e) {
            completed = false, error = e.what();
        }
    }
    if (error.empty()) error = requests.error;
    return {{"status", completed ? "completed" : "errored"}, {"log", log}, {"result", completed ? requests.result : Json()}, {"error", error}, {"tests", requests.tests}};
}

}  // namespace nbx
