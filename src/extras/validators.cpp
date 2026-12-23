// Custom validator classes in Python. One warm process (runner.py --validators) serves every call, one at a time. It reads
// related objects through this server, from the writer's own store and transaction. A call has 2 seconds: a call that runs
// longer kills the process, and so does a changed module file. Whatever fails refuses the change; nothing lets it through.
#include "extras/validators.hpp"

#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <stdexcept>
#include <string>

#include "core/settings.hpp"
#include "core/write.hpp"
#include "extras/scripts.hpp"

namespace nbx {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
constexpr auto time_limit = std::chrono::seconds(2);
constexpr size_t max_line = 1024 * 1024;

std::string root_path, folder_path;  // set by use_python_validators

struct Stamp {
    std::uintmax_t size = 0;
    std::int64_t changed = 0;
    bool operator==(const Stamp&) const = default;
};

// The warm process, its scratch folder and the module files it has loaded, as they were then.
struct Warm {
    std::unique_ptr<ChildGuard> process;  // killed and reaped when reset
    std::string home, buffer;
    std::map<std::string, Stamp> loaded;
    std::int64_t calls = 0;

    ~Warm() { stop(); }
    bool alive() const { return bool(process); }
    void stop() {
        process.reset();
        if (!home.empty()) {
            std::error_code ignored;
            fs::remove_all(home, ignored);
            home.clear();
        }
        loaded.clear(), buffer.clear();
    }
    bool start() {
        stop();
        std::string name = (fs::temp_directory_path() / "nbx-validators-XXXXXX").string();
        if (!::mkdtemp(name.data())) return false;
        home = name;
        int link = -1;
        const pid_t child = start_runner(settings().python, {"-I", root_path + "/python/nbx_runtime/runner.py", std::to_string(settings().script_memory), "--validators", folder_path}, home, home + "/output", link);
        if (!child) return false;
        process = std::make_unique<ChildGuard>(child, link);
        return true;
    }
};

// An object as a validator sees it: its values by name; relations name the model of each related field (instance.site).
Json describe(const Entry& e, const Json& row) {
    Json values = {{"id", row.value(std::string(e.pk->column), Json())}}, relations = Json::object();
    for (const Field& f : e.model->fields) {
        values[std::string(f.name)] = Store::value(f, row.value(std::string(f.column), Json()));
        if (!f.target.empty()) relations[std::string(f.name)] = f.target;
    }
    return {{"model", e.key}, {"values", values}, {"relations", relations}};
}

// The reads of a validator, answered from the writer's store: its transaction, every object.
Json answer(Writer& w, const Json& req) {
    Json out = {{"id", req.value("id", 0)}, {"ok", false}};
    try {
        if (req.value("op", std::string()) != "get") throw std::runtime_error("A custom validator only reads.");
        const std::string model = req.value("model", std::string());
        const Entry* e = w.s.cat.find(model);
        if (!e) throw std::runtime_error("There is no model " + model + ".");
        const Json& row = w.s.get(*e, req.at("pk"));
        out["ok"] = true;
        out["result"] = row.is_null() ? Json() : describe(*e, row);
    } catch (const std::exception& error) {
        out["error"] = error.what();
    }
    return out;
}

std::optional<ClassRefusal> python_validator(Writer& w, const Object& o, const std::string& name, bool deleting) {
    static const std::regex pattern(R"(^[A-Za-z_][A-Za-z0-9_]*(\.[A-Za-z_][A-Za-z0-9_]*)+$)");
    static std::mutex lock;
    static Warm warm;
    const auto refused = [&](const std::string& why) -> std::optional<ClassRefusal> {
        std::cerr << "Custom validator " << name << " could not run: " << why << "\n";
        return ClassRefusal{"", "The custom validator " + name + " could not run, so the change is refused."};
    };
    if (!settings().scripts) return ClassRefusal{"", "Custom validators in Python need scripts to be on in the settings."};
    if (folder_path.empty() || !std::regex_match(name, pattern)) return refused("it is not module.ClassName");

    // The module a.b.C is the file a/b.py in the validators folder; it must resolve inside that folder.
    const std::size_t dot = name.rfind('.');
    std::string relative = name.substr(0, dot);
    std::ranges::replace(relative, '.', '/');
    const std::string file = folder_path + "/" + relative + ".py";
    std::error_code ec, ec2;
    const std::string real = fs::weakly_canonical(file, ec).string(), base = fs::weakly_canonical(folder_path, ec2).string();
    if (ec || ec2 || real.rfind(base + "/", 0) != 0) return refused("the module is not in " + folder_path);
    const Stamp stamp{fs::file_size(file, ec), 0};
    if (ec) return refused("there is no file " + file);
    const Stamp now{stamp.size, std::int64_t(fs::last_write_time(file, ec).time_since_epoch().count())};
    if (ec) return refused("the file " + file + " cannot be read");

    const std::lock_guard hold(lock);
    if (const auto seen = warm.loaded.find(file); seen != warm.loaded.end() && !(seen->second == now)) warm.stop();  // a changed file: a new process
    if (!warm.alive() && !warm.start()) return refused("Python did not start");
    warm.loaded[file] = now;

    const Clock::time_point until = Clock::now() + time_limit;
    const Json request = {{"op", "validate"}, {"id", ++warm.calls}, {"module", name.substr(0, dot)}, {"class", name.substr(dot + 1)},
                          {"instance", describe(*o.e, o.row)}, {"deleting", deleting},
                          {"user", {{"username", w.actor.user.name}, {"is_superuser", w.actor.user.superuser}}}};
    if (!send_all(warm.process->fd, request.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n", until)) {
        warm.stop();
        return refused("it stopped or took longer than 2 seconds");
    }
    for (;;) {
        const size_t end = warm.buffer.find('\n');
        if (end == std::string::npos) {
            if (Clock::now() > until) {
                warm.stop();
                return refused("it took longer than 2 seconds and was stopped");
            }
            pollfd watch{warm.process->fd, POLLIN, 0};
            if (::poll(&watch, 1, 100) <= 0) continue;
            char chunk[65536];
            const ssize_t got = ::read(warm.process->fd, chunk, sizeof chunk);
            if (got <= 0) {
                warm.stop();
                return refused("the process ended");
            }
            warm.buffer.append(chunk, size_t(got));
            if (warm.buffer.size() > max_line) {
                warm.stop();
                return refused("its answer is larger than 1 MB");
            }
            continue;
        }
        const Json message = parse_json(warm.buffer.substr(0, end));  // discarded when it is not JSON
        if (!message.is_object()) {
            warm.stop();
            return refused("its answer is not a JSON object");
        }
        warm.buffer.erase(0, end + 1);
        if (message.value("op", std::string()) != "result") {
            const std::string reply = answer(w, message).dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
            if (!send_all(warm.process->fd, reply, until)) {
                warm.stop();
                return refused("it stopped or took longer than 2 seconds");
            }
            continue;
        }
        if (!message.value("ok", false)) {
            std::cerr << message.value("traceback", std::string());
            return refused(message.value("error", std::string()));
        }
        const Json refusals = message.value("refused", Json());
        if (refusals.is_array() && refusals.empty()) return std::nullopt;
        const Json first = refusals.is_array() ? refusals[0] : Json();
        if (!first.is_array() || first.size() != 2 || !first[0].is_string()) return refused("its answer has another form than expected");
        return ClassRefusal{first[0].get<std::string>(), first[1].is_string() ? first[1].get<std::string>() : first[1].dump()};  // fail(5) is a message too
    }
}

}  // namespace

void use_python_validators(const std::string& root, const std::string& database) {
    root_path = root, folder_path = database + ".validators";
    class_validator = python_validator;
}

}  // namespace nbx
