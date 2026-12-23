// Custom scripts: Python runs in its own process (python/nbx_runtime) and reads and writes objects through this server, with the
// rights of the user who runs it. Its requests arrive as JSON lines on a socket pair; nothing listens on the network.
#pragma once
#include <sys/types.h>

#include <atomic>
#include <chrono>
#include <string>
#include <vector>

#include "core/catalog.hpp"
#include "core/db.hpp"
#include "core/auth.hpp"

namespace nbx {

struct ScriptRun {
    const Catalog& cat;
    Db& db;
    const User& user;
    std::string root;             // where python/ is
    std::string python = "python3";
    std::string path, cls;        // the file and the class in it
    Json data = Json::object();   // values for the script's variables
    bool commit = false;          // false: everything the script changed is undone at the end
    int depth = 0;                // script runs behind this one: a change it makes starts rules one deeper
    int time_limit = 300;         // seconds; the process group is killed after this
    int memory = 1024;            // MB of address space for the Python process
    const std::atomic<bool>* stop = nullptr;  // set when the server stops: the process is killed at once
};

// Python as the scripts start it: clean environment, the socket's other end is file descriptor 3 (returned in link), stdout goes to output.
// Returns the process id, or 0 when it cannot start.
pid_t start_runner(const std::string& python, const std::vector<std::string>& args, const std::string& home, const std::string& output, int& link);
// Closes the socket, kills what is left of the process group and reaps the process, in every case.
struct ChildGuard {
    pid_t child;
    int fd;
    ~ChildGuard();
};
bool send_all(int fd, const std::string& line, std::chrono::steady_clock::time_point until);  // false when time is up or the peer is gone

// Runs the script. Returns {"status": "completed" or "errored", "log": [{level, object, message}], "result", "error"}.
// Errors in the script are results, not exceptions; a missing file or Python is an error in "error".
Json run_script(const ScriptRun& run);

}  // namespace nbx
