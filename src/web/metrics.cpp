#include "web/metrics.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <string_view>

#include <unistd.h>

namespace nbx::metrics {
namespace {

constexpr std::array<const char*, 8> methods{"GET", "POST", "PUT", "PATCH", "DELETE", "HEAD", "OPTIONS", "other"};
constexpr std::array<const char*, 3> views{"api", "media", "page"};
// Upper bounds in seconds, those of django-prometheus; the last bucket takes everything.
constexpr std::array<double, 17> bounds{0.01, 0.025, 0.05, 0.075, 0.1, 0.25, 0.5, 0.75, 1, 2.5, 5, 7.5, 10, 25, 50, 75, 1e300};
constexpr int statuses = 600;

using Counter = std::atomic<std::uint64_t>;
struct Histogram {
    std::array<Counter, bounds.size()> le{};  // not cumulative; render adds them up
    Counter sum_us{};
};

std::array<Counter, methods.size()> by_method{};
std::array<std::array<Counter, methods.size()>, views.size()> by_view_method{};
std::array<std::array<std::array<Counter, methods.size()>, views.size()>, statuses> by_status{};
std::array<std::array<Histogram, methods.size()>, views.size()> latency{};

void add(Counter& c, std::uint64_t n = 1) noexcept { c.fetch_add(n, std::memory_order_relaxed); }
std::uint64_t get(const Counter& c) noexcept { return c.load(std::memory_order_relaxed); }

std::size_t method_index(const std::string& method) noexcept {
    for (std::size_t i = 0; i + 1 < methods.size(); ++i)
        if (method == methods[i]) return i;
    return methods.size() - 1;
}

// One series of a histogram; labels are in braces or "".
void write(std::string& out, const std::string& name, const std::string& labels, const std::array<std::uint64_t, bounds.size()>& le, double sum) {
    std::uint64_t running = 0;
    for (std::size_t b = 0; b < bounds.size(); ++b) {
        running += le[b];
        std::string bound = b + 1 == bounds.size() ? "+Inf" : std::format("{}", bounds[b]);
        if (bound.find_first_of(".I") == std::string::npos) bound += ".0";  // as the Python client writes it
        out += std::format("{}_bucket{{{}{}le=\"{}\"}} {}\n", name, labels, labels.empty() ? "" : ",", bound, running);
    }
    const std::string braces = labels.empty() ? "" : "{" + labels + "}";
    out += std::format("{}_sum{} {}\n{}_count{} {}\n", name, braces, sum, name, braces, running);
}

// Label values come from our own lists or the database; still, nothing may break the line.
std::string label(std::string_view text) {
    std::string out;
    for (char c : text) {
        if (c == '\\' || c == '"') out += '\\', out += c;
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out;
}

std::string text(const std::string& name, const char* help, const char* type) {
    return std::format("# HELP {} {}\n# TYPE {} {}\n", name, help, name, type);
}

std::string read_file(const std::string& path) {
    std::ifstream in(path);
    std::ostringstream all;
    all << in.rdbuf();
    return all.str();
}

std::uintmax_t bytes_of(const std::string& path) {  // 0 when there is no such file
    std::error_code error;
    const std::uintmax_t size = std::filesystem::file_size(path, error);
    return error ? 0 : size;
}

}  // namespace

void count(const std::string& method, View view, int status, double seconds) noexcept {
    const std::size_t m = method_index(method), v = std::size_t(view);
    add(by_method[m]);
    add(by_view_method[v][m]);
    if (status >= 0 && status < statuses) add(by_status[status][v][m]);
    Histogram& h = latency[v][m];
    std::size_t b = 0;
    while (seconds > bounds[b]) ++b;
    add(h.le[b]);
    add(h.sum_us, std::uint64_t(seconds * 1e6));
}

std::string render(Db& db, const std::string& database) {
    std::string out;
    out += text("django_http_requests_total_by_method_total", "Requests by method", "counter");
    for (std::size_t m = 0; m < methods.size(); ++m) out += std::format("django_http_requests_total_by_method_total{{method=\"{}\"}} {}\n", methods[m], get(by_method[m]));
    out += text("rest_api_requests_total_by_method_total", "REST API requests by method", "counter");
    for (std::size_t m = 0; m < methods.size(); ++m) out += std::format("rest_api_requests_total_by_method_total{{method=\"{}\"}} {}\n", methods[m], get(by_view_method[0][m]));
    out += text("rest_api_requests_total_by_view_method_total", "REST API requests by view and method", "counter");
    for (std::size_t m = 0; m < methods.size(); ++m) out += std::format("rest_api_requests_total_by_view_method_total{{view=\"api\",method=\"{}\"}} {}\n", methods[m], get(by_view_method[0][m]));
    out += text("django_http_responses_total_by_status_total", "Responses by status code", "counter");
    std::string detail;
    for (int s = 0; s < statuses; ++s) {
        std::uint64_t sum = 0;
        for (std::size_t v = 0; v < views.size(); ++v)
            for (std::size_t m = 0; m < methods.size(); ++m)
                if (const auto n = get(by_status[s][v][m]))
                    sum += n, detail += std::format("django_http_responses_total_by_status_view_method_total{{status=\"{}\",view=\"{}\",method=\"{}\"}} {}\n", s, views[v], methods[m], n);
        if (sum) out += std::format("django_http_responses_total_by_status_total{{status=\"{}\"}} {}\n", s, sum);
    }
    out += text("django_http_responses_total_by_status_view_method_total", "Responses by status code, view and method", "counter") + detail;

    const std::string each = "django_http_requests_latency_seconds_by_view_method", whole = "django_http_requests_latency_including_middlewares_seconds";
    out += text(each, "Request latency by view and method", "histogram");
    std::array<std::uint64_t, bounds.size()> all{};
    double all_sum = 0;
    for (std::size_t v = 0; v < views.size(); ++v)
        for (std::size_t m = 0; m < methods.size(); ++m) {
            std::array<std::uint64_t, bounds.size()> le{};
            std::uint64_t n = 0;
            for (std::size_t b = 0; b < bounds.size(); ++b) le[b] = get(latency[v][m].le[b]), all[b] += le[b], n += le[b];
            if (!n) continue;
            const double sum = get(latency[v][m].sum_us) / 1e6;
            all_sum += sum;
            write(out, each, std::format("view=\"{}\",method=\"{}\"", views[v], methods[m]), le, sum);
        }
    out += text(whole, "Request latency", "histogram");
    write(out, whole, "", all, all_sum);

    // Process figures, as the Prometheus client reports them for Python processes.
    const long page = ::sysconf(_SC_PAGESIZE), ticks = ::sysconf(_SC_CLK_TCK);
    std::istringstream statm(read_file("/proc/self/statm"));
    double pages_total = 0, pages_resident = 0;
    statm >> pages_total >> pages_resident;
    out += text("process_resident_memory_bytes", "Resident memory size", "gauge");
    out += std::format("process_resident_memory_bytes {}\n", pages_resident * page);
    out += text("process_virtual_memory_bytes", "Virtual memory size", "gauge");
    out += std::format("process_virtual_memory_bytes {}\n", pages_total * page);

    // Fields 14 and 15 of /proc/self/stat are user and system time; the name in field 2 may hold spaces, so count from the last ')'.
    const std::string stat = read_file("/proc/self/stat");
    std::istringstream fields(stat.substr(stat.rfind(')') + 1));
    std::string token;
    double cpu_ticks = 0;
    for (int field = 3; fields >> token; ++field) {
        if (field == 14 || field == 15) cpu_ticks += std::stod(token);
        if (field == 15) break;
    }
    out += text("process_cpu_seconds_total", "User and system CPU time", "counter");
    out += std::format("process_cpu_seconds_total {}\n", cpu_ticks / double(ticks));

    std::error_code error;
    std::size_t open_files = 0;
    for (auto it = std::filesystem::directory_iterator("/proc/self/fd", error); !error && it != std::filesystem::directory_iterator(); it.increment(error)) ++open_files;
    out += text("process_open_fds", "Open file descriptors", "gauge");
    out += std::format("process_open_fds {}\n", open_files);

    out += text("database_size_bytes", "Size of the database file and its write-ahead log", "gauge");
    out += std::format("database_size_bytes {}\n", bytes_of(database) + bytes_of(database + "-wal"));

    out += text("jobs_by_status", "Background jobs by state", "gauge");
    for (const Json& row : db.query("SELECT status, count(*) AS n FROM core_job GROUP BY status ORDER BY status"))
        out += std::format("jobs_by_status{{status=\"{}\"}} {}\n", label(row["status"].get<std::string>()), row["n"].dump());
    return out;
}

}  // namespace nbx::metrics
