#include "extras/script_files.hpp"

#include <fcntl.h>
#include <cctype>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <system_error>

namespace nbx {
namespace {

namespace fs = std::filesystem;
constexpr size_t max_module_bytes = 1024 * 1024;

std::string shell_quote(const std::string& text) {
    std::string out = "'";
    for (const char c : text) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return out + "'";
}

}  // namespace

bool valid_module_file(const std::string& file) {
    if (file.size() < 4 || file.size() > 104 || !file.ends_with(".py")) return false;
    const std::string stem = file.substr(0, file.size() - 3);
    return std::ranges::all_of(stem, [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-'; });
}

std::string module_folder(const std::string& database) { return database + ".scripts"; }

std::vector<std::string> module_files(const std::string& database) {
    std::vector<std::string> out;
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(module_folder(database), error))
        if (entry.is_regular_file(error) && valid_module_file(entry.path().filename().string())) out.push_back(entry.path().filename().string());
    std::ranges::sort(out);
    return out;
}

std::string store_module(const std::string& root, const std::string& python, const std::string& database, const std::string& file, const std::string& content, bool replace) {
    static std::atomic<unsigned> staged_count{0};
    if (!valid_module_file(file)) return "The file name may only have letters, digits, _ and - before .py.";
    if (content.size() > max_module_bytes) return "The file is larger than 1 MB.";
    std::error_code error;
    fs::create_directories(module_folder(database), error);
    if (error) return "The scripts folder cannot be made.";
    const std::string path = module_folder(database) + "/" + file;
    if (!replace && fs::exists(path, error)) return "A script module with this file name already exists.";
    // The content is written under a hidden name and must load before it takes the file's name; a refused content leaves the old file.
    const std::string staged = "." + std::to_string(::getpid()) + "-" + std::to_string(staged_count++) + ".py";
    const std::string staged_path = module_folder(database) + "/" + staged;
    const int fd = ::open(staged_path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return "The file cannot be written.";
    const bool written = ::write(fd, content.data(), content.size()) == ssize_t(content.size());
    ::close(fd);
    if (!written) { fs::remove(staged_path, error); return "The file cannot be written."; }
    const std::string why = describe_module(root, python, database, staged).value("error", std::string());
    if (!why.empty()) { fs::remove(staged_path, error); return "Error loading script: " + why; }
    // link() fails when the name is taken, so a file that exists is never replaced by a request that raced this one.
    const bool stored = replace ? ::rename(staged_path.c_str(), path.c_str()) == 0 : ::link(staged_path.c_str(), path.c_str()) == 0;
    fs::remove(staged_path, error);
    if (!stored) return replace ? "The file cannot be written." : "A script module with this file name already exists.";
    return "";
}

bool remove_module(const std::string& database, const std::string& file) {
    if (!valid_module_file(file)) return false;
    std::error_code error;
    return fs::remove(module_folder(database) + "/" + file, error);
}

Json describe_module(const std::string& root, const std::string& python, const std::string& database, const std::string& file) {
    // Python runs only when the file's size or time of change differs from the last good answer.
    struct Seen {
        std::uintmax_t size;
        std::int64_t changed;
        Json answer;
    };
    static std::mutex seen_lock;
    static std::map<std::string, Seen> seen;
    const std::string path = module_folder(database) + "/" + file;
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(path, ec);
    const std::int64_t changed = std::filesystem::last_write_time(path, ec).time_since_epoch().count();
    {
        const std::lock_guard hold(seen_lock);
        const auto hit = seen.find(path);
        if (hit != seen.end() && hit->second.size == size && hit->second.changed == changed) return hit->second.answer;
    }
    const std::string command = "timeout 20 " + shell_quote(python) + " -I " + shell_quote(root + "/python/nbx_runtime/runner.py") + " --describe " +
                                shell_quote(module_folder(database) + "/" + file) + " 2>/dev/null";
    std::string out;
    if (FILE* pipe = ::popen(command.c_str(), "r")) {
        char buffer[4096];
        size_t n = 0;
        while (out.size() < max_module_bytes && (n = std::fread(buffer, 1, sizeof buffer, pipe)) > 0) out.append(buffer, n);
        ::pclose(pipe);
    }
    const Json d = Json::parse(out, nullptr, false);
    if (d.is_discarded() || !d.is_object()) return {{"classes", Json::array()}, {"error", "The file could not be described: Python gave no answer."}};
    const std::lock_guard hold(seen_lock);
    seen[path] = {size, changed, d};
    return d;
}

}  // namespace nbx
