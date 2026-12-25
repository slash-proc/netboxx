#include "extras/sync.hpp"

#include <fcntl.h>
#include <fnmatch.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>

#include <atomic>
#include <condition_variable>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <print>

#include <httplib.h>

#include "core/auth.hpp"
#include "core/settings.hpp"
#include "core/serialize.hpp"
#include "core/yaml.hpp"
#include "extras/events.hpp"
#include "extras/feeds.hpp"
#include "extras/s3.hpp"
#include "extras/script_jobs.hpp"
#include "web/many.hpp"
#include "web/parts.hpp"

namespace nbx {
namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

constexpr std::uintmax_t largest_file = 32 << 20, largest_source = 512 << 20;
std::atomic<bool> stopping = false;

Json parsed(const Json& v) { return v.is_string() ? Json::parse(v.get_ref<const std::string&>(), nullptr, false) : v; }
std::string field(const Json& parameters, const char* name) { return parameters.is_object() && parameters.contains(name) && parameters[name].is_string() ? parameters[name].get<std::string>() : ""; }
std::string scheme_of(const std::string& url) {
    const auto at = url.find("://");
    std::string s = at == std::string::npos ? "" : url.substr(0, at);
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string base64(const std::string& in) {
    static const char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < in.size(); i += 3) {
        const auto at = [&](size_t k) { return i + k < in.size() ? unsigned(static_cast<unsigned char>(in[i + k])) : 0u; };
        const unsigned n = at(0) << 16 | at(1) << 8 | at(2);
        out += letters[n >> 18], out += letters[n >> 12 & 63], out += i + 1 < in.size() ? letters[n >> 6 & 63] : '=', out += i + 2 < in.size() ? letters[n & 63] : '=';
    }
    return out;
}

struct Folder {  // gone when we are done with it
    fs::path path;
    Folder() {
        std::string name = (fs::temp_directory_path() / "nbx-source-XXXXXX").string();
        if (!::mkdtemp(name.data())) throw SyncError("There is no place for temporary files.");
        path = name;
    }
    ~Folder() { std::error_code ignored; fs::remove_all(path, ignored); }
};

void replace_all(std::string& s, const std::string& what, const std::string& with) {
    if (!what.empty()) for (size_t at = 0; (at = s.find(what, at)) != std::string::npos; at += with.size()) s.replace(at, what.size(), with);
}

void clone(const std::string& url, const Json& parameters, const Folder& to) {
    const std::string branch = field(parameters, "branch"), user = field(parameters, "username"), password = field(parameters, "password"), scheme = scheme_of(url);
    if (branch.starts_with('-')) throw SyncError("The name of the branch is not valid.");
    std::vector<std::string> args{"git", "-c", "credential.helper=", "-c", "core.hooksPath=/dev/null", "-c", "core.fsmonitor=false", "-c", "http.followRedirects=initial", "clone", "--quiet", "--depth", "1", "--single-branch", "--no-tags"};
    if (!branch.empty()) args.insert(args.end(), {"--branch", branch});
    args.insert(args.end(), {"--", url, (to.path / "files").string()});
    // The password goes through the environment, which other users of this computer cannot read.
    std::vector<std::string> env{"GIT_TERMINAL_PROMPT=0", "GIT_CONFIG_NOSYSTEM=1", "GIT_CONFIG_GLOBAL=/dev/null", "GIT_ALLOW_PROTOCOL=http:https:ssh:git:file", "GIT_SSH_COMMAND=ssh -oBatchMode=yes -oConnectTimeout=20", "GIT_LFS_SKIP_SMUDGE=1", "LC_ALL=C"};
    for (const char* keep : {"PATH", "HOME", "SSH_AUTH_SOCK", "http_proxy", "https_proxy", "HTTPS_PROXY", "no_proxy", "NO_PROXY", "SSL_CERT_FILE", "SSL_CERT_DIR", "TMPDIR"})
        if (const char* v = std::getenv(keep)) env.push_back(std::string(keep) + "=" + v);
    const auto start = url.find("://");
    const std::string authority = start == std::string::npos ? "" : url.substr(start + 3, url.find('/', start + 3) - start - 3);
    if ((scheme == "http" || scheme == "https") && !user.empty() && !authority.contains('@'))
        env.insert(env.end(), {"GIT_CONFIG_COUNT=1", "GIT_CONFIG_KEY_0=http." + scheme + "://" + authority + "/.extraHeader", "GIT_CONFIG_VALUE_0=Authorization: Basic " + base64(user + ":" + password)});

    std::vector<char*> argv, envp;
    for (auto& a : args) argv.push_back(a.data());
    for (auto& e : env) envp.push_back(e.data());
    argv.push_back(nullptr), envp.push_back(nullptr);
    const std::string said = (to.path / "said").string();
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attributes;
    posix_spawn_file_actions_init(&files), posix_spawnattr_init(&attributes);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&files, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&files, 2, said.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_addclosefrom_np(&files, 3);
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&attributes, &none), posix_spawnattr_setpgroup(&attributes, 0);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK);
    pid_t child = 0;
    const int failed = posix_spawnp(&child, "git", &files, &attributes, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&files), posix_spawnattr_destroy(&attributes);
    if (failed) throw SyncError("Git is not installed on this server.");
    int status = 0;
    const auto until = std::chrono::steady_clock::now() + 300s;
    for (bool killed = false; ::waitpid(child, &status, WNOHANG) == 0; std::this_thread::sleep_for(50ms))
        if (!killed && (stopping || std::chrono::steady_clock::now() > until)) ::kill(-child, SIGKILL), killed = true;
    if (stopping) throw SyncError("Interrupted because the server was stopping.");
    if (WIFSIGNALED(status)) throw SyncError("Fetching took longer than 5 minutes.");
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return;
    std::ifstream in(said);
    std::string why((std::istreambuf_iterator<char>(in)), {});
    while (why.ends_with('\n')) why.pop_back();
    if (const auto at = authority.find('@'); at != std::string::npos) replace_all(why, authority.substr(0, at), "***");
    replace_all(why, password, "***");
    throw SyncError("Fetching remote data failed: " + why.substr(0, 1000));
}

struct File { std::string path, data, hash; };
// The same limits for every kind of source: total is what the files of one source add up to.
void check_size(const std::string& path, std::uintmax_t size, std::uintmax_t& total) {
    if (size > largest_file) throw SyncError("The file " + path + " is larger than " + std::to_string(largest_file >> 20) + " MB. An ignore rule can leave it out.");
    if ((total += size) > largest_source) throw SyncError("The files are larger than " + std::to_string(largest_source >> 20) + " MB in all. Ignore rules can leave some out.");
    if (path.size() > 1000) throw SyncError("A path is longer than 1000 characters.");
}

std::vector<File> read_folder(const fs::path& root, const std::string& rules, const std::string& database) {
    std::error_code error;
    const fs::path top = fs::canonical(root, error);
    if (error || !fs::is_directory(top)) throw SyncError("The folder " + root.string() + " does not exist or cannot be read.");
    const std::string own = fs::weakly_canonical(database).string();  // our own database and keys are nobody's data
    std::vector<File> out;
    std::uintmax_t total = 0;
    for (auto it = fs::recursive_directory_iterator(top, fs::directory_options::skip_permission_denied); it != fs::recursive_directory_iterator(); ++it) {
        if (stopping) throw SyncError("Interrupted because the server was stopping.");
        const std::string path = it->path().lexically_relative(top).generic_string();
        if (it->is_directory(error) && !it->is_symlink(error)) {
            if (path.starts_with('.')) it.disable_recursion_pending();
            continue;
        }
        if (ignored(path, rules)) continue;
        const fs::path real = fs::canonical(it->path(), error);
        if (error || !fs::is_regular_file(real)) continue;
        if (!(real.string() + "/").starts_with(top == "/" ? "/" : top.string() + "/")) continue;  // a link that leads out of the source
        if (real.string().starts_with(own)) continue;
        const auto size = fs::file_size(real, error);
        if (error) continue;
        check_size(path, size, total);
        std::ifstream in(real, std::ios::binary);
        if (!in) throw SyncError("The file " + path + " cannot be read.");
        File f{path, std::string((std::istreambuf_iterator<char>(in)), {}), ""};
        f.hash = sha256_hex(f.data), out.push_back(std::move(f));
    }
    return out;
}

// Amazon S3 and compatible servers (MinIO and the like). The address is the bucket and a prefix at the server's own address:
// https://s3.eu-central-1.amazonaws.com/bucket/prefix. Paths of the files are the keys, as the original keeps them.
struct Bucket {
    WebAddress at;                           // origin and the encoded path of the address
    std::string host, header, region, name, prefix;
};
Bucket bucket_of(const std::string& url) {
    Bucket b;
    b.at = web_address(url);
    const std::string path = httplib::decode_uri_component(b.at.path);
    const size_t slash = path.find('/', 1);
    b.name = path.substr(1, slash == std::string::npos ? std::string::npos : slash - 1);
    b.prefix = slash == std::string::npos ? "" : path.substr(slash + 1);
    const bool https = b.at.origin.starts_with("https:");
    const std::string authority = b.at.origin.substr(b.at.origin.find("//") + 2);
    b.host = authority.substr(0, authority.find(':'));
    b.header = authority.ends_with(https ? ":443" : ":80") ? authority.substr(0, authority.rfind(':')) : authority;  // the Host header, as signed
    const std::string suffix = ".amazonaws.com";
    b.region = "us-east-1";  // what the original signs with for other servers
    if (b.host.starts_with("s3.") && b.host.ends_with(suffix) && b.host.size() > 3 + suffix.size()) {
        const std::string region = b.host.substr(3, b.host.size() - 3 - suffix.size());
        if (region.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string::npos) b.region = region;
    }
    return b;
}

std::string amz_time() {
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
    ::gmtime_r(&now, &utc);
    char out[17];
    std::strftime(out, sizeof out, "%Y%m%dT%H%M%SZ", &utc);
    return out;
}

// One signed GET. The body of an answer that is a success; anything else is an error that names what S3 said.
std::string bucket_get(const Bucket& b, const std::string& access, const std::string& secret, const std::string& path, const std::string& query, size_t most) {
    httplib::Client client(b.at.origin);
    if (!client.is_valid()) throw SyncError("This address cannot be used.");
    try {
        client.set_hostname_addr_map({{client.host(), checked_address(client.host())}});
    } catch (const std::runtime_error& why) { throw SyncError(why.what()); }
    client.set_connection_timeout(60), client.set_read_timeout(60), client.set_write_timeout(60);
    client.set_keep_alive(false), client.set_follow_location(false), client.set_path_encode(false), client.set_decompress(false);
    const std::string when = amz_time(), payload = sha256_hex("");  // a GET has no body
    const Headers signed_headers{{"host", b.header}, {"x-amz-content-sha256", payload}, {"x-amz-date", when}};
    httplib::Request req;
    req.method = "GET", req.path = query.empty() ? path : path + "?" + query;
    req.headers = {{"Host", b.header}, {"User-Agent", "netbox-cxx"}, {"x-amz-content-sha256", payload}, {"x-amz-date", when},
                   {"Authorization", sign_v4(path, query, signed_headers, payload, access, secret, b.region, when)}};
    int status = 0;
    std::string body;
    req.response_handler = [&](const httplib::Response& r) { return status = r.status, true; };
    req.content_receiver = [&](const char* data, size_t n, size_t, size_t) { return body.append(data, std::min(n, most + 1 - body.size())), body.size() <= most; };
    httplib::Response res;
    httplib::Error error = httplib::Error::Success;
    const bool sent = client.send(req, res, error);
    if (body.size() > most) throw SyncError("An answer of the bucket's server is larger than " + std::to_string(most >> 20) + " MB.");
    if (!sent) throw SyncError("No answer from " + b.host + ".");
    if (status != 200) throw SyncError(s3_error(status, body));
    return body;
}

// Keys whose names are empty, hidden or go up are left out, as hidden folders are in a folder source.
bool usable(const std::string& key) {
    if (key.empty() || key.ends_with('/')) return false;
    for (size_t at = 0; at <= key.size();) {
        const size_t end = std::min(key.find('/', at), key.size());
        const std::string part = key.substr(at, end - at);
        if (part.empty() || part == "." || part == ".." || part.starts_with('.')) return false;
        at = end + 1;
    }
    return true;
}

std::vector<File> read_bucket(const std::string& url, const Json& parameters, const std::string& rules) {
    const Bucket b = bucket_of(url);
    const std::string access = field(parameters, "aws_access_key_id"), secret = field(parameters, "aws_secret_access_key");
    const std::string bucket_path = "/" + uri_encode(b.name, false);
    constexpr size_t largest_listing = 16 << 20, most_pages = 500;
    std::vector<File> out;
    std::uintmax_t total = 0;
    std::string token;
    for (size_t pages = 1;; ++pages) {
        if (stopping) throw SyncError("Interrupted because the server was stopping.");
        if (pages > most_pages) throw SyncError("The bucket's server answered with more than " + std::to_string(most_pages) + " pages of files.");
        const std::string query = (token.empty() ? "" : "continuation-token=" + uri_encode(token, false) + "&") + "list-type=2&prefix=" + uri_encode(b.prefix, false);
        Listing page;
        try {
            page = parse_listing(bucket_get(b, access, secret, bucket_path, query, largest_listing));
        } catch (const std::runtime_error& why) { throw SyncError(why.what()); }
        for (const Listing::Item& item : page.items) {
            if (stopping) throw SyncError("Interrupted because the server was stopping.");
            if (!usable(item.key) || ignored(item.key, rules)) continue;
            const std::string data = bucket_get(b, access, secret, bucket_path + "/" + uri_encode(item.key, true), "", largest_file);
            check_size(item.key, data.size(), total);  // what arrived counts, not what the listing said
            out.push_back(File{item.key, data, sha256_hex(data)});
        }
        if (!page.truncated) return out;
        if (page.next.empty() || page.next == token) throw SyncError("The bucket's server answered with a listing that does not go on.");
        token = page.next;
    }
}

const char* content_field(const Entry& e) { return e.key == "extras.configcontext" ? "data" : e.key == "extras.configcontextprofile" ? "schema" : "template_code"; }
bool is_synced(const Entry& e) {
    const Json f = e.spec->value("features", Json::array());
    return std::ranges::find(f, Json("synced_data")) != f.end();
}

std::string uuid() {
    std::string s = sha256_hex(random_text(32)).substr(0, 32);
    s[12] = '4', s[16] = '8';
    for (const size_t at : {8, 13, 18, 23}) s.insert(at, "-");
    return s;
}

// The objects that follow files of this source take over what changed.
std::vector<std::string> update_followers(Db& db, const Catalog& cat, const Json& source, const std::string& database, const std::string& root) {
    std::vector<std::string> failed;
    Store s(cat, db, User::system(), Config::load(db));
    const std::int64_t module_type = cat.at("core.managedfile").content_type;
    for (const Json& r : db.query("SELECT r.object_type_id AS t, r.object_id AS id, f.last_updated AS at FROM core_autosyncrecord r JOIN core_datafile f ON f.id = r.datafile_id WHERE f.source_id = ?1 ORDER BY r.id", {source})) {
        if (r["t"].get<std::int64_t>() == module_type) {  // a script module: its file is read again; a refused one keeps the old file
            if (!settings().scripts) continue;  // no Python starts; the next sync with scripts on brings it along
            const auto module = db.query("SELECT file_path, data_synced FROM core_managedfile WHERE id = ?1", {r["id"]});
            if (module.empty() || (!module[0]["data_synced"].is_null() && module[0]["data_synced"].get<std::string>() >= r["at"].get<std::string>())) continue;
            const std::string file = module[0]["file_path"].get<std::string>();
            if (const std::string why = refresh_module(db, cat, root, settings().python, database, file); !why.empty()) failed.push_back("script module " + file + ": " + why);
            continue;
        }
        const Entry* e = cat.by_content_type(r["t"]);
        if (!e || !is_synced(*e)) continue;
        Transaction t(db);
        Writer w(s, {s.viewer, uuid(), "Synchronized from its data source"});
        try {
            Object o = w.load(*e, r["id"]);
            if (!o["data_synced"].is_null() && o["data_synced"].get<std::string>() >= r["at"].get<std::string>()) continue;
            w.full_clean(o), w.save(o), w.commit(t);
        } catch (const Rejected& why) { s.forget(); failed.push_back(e->key + " " + r["id"].dump() + ": " + why.what()); }
    }
    return failed;
}

}  // namespace

bool ignored(const std::string& path, const std::string& rules) {
    const std::string name = path.substr(path.rfind('/') + 1);
    if (name.starts_with('.')) return true;
    for (size_t at = 0; at < rules.size();) {
        const auto end = std::min(rules.find('\n', at), rules.size());
        std::string rule = rules.substr(at, end - at);
        if (rule.ends_with('\r')) rule.pop_back();
        if (!rule.empty() && (::fnmatch(rule.c_str(), path.c_str(), FNM_NOESCAPE) == 0 || ::fnmatch(rule.c_str(), name.c_str(), FNM_NOESCAPE) == 0)) return true;
        at = end + 1;
    }
    return false;
}

std::int64_t queue_sync(Db& db, const Catalog& cat, const Json& source, const Json& user, bool scheduled) {
    const Entry& e = cat.at("core.datasource");
    const Json row = db.query("SELECT * FROM core_datasource WHERE id = ?1", {source}).at(0);
    const Json interval = row["sync_interval"];
    // One that waits already will do. The next in a series takes the place of the one before.
    if (!scheduled) if (const Json waiting = db.scalar("SELECT id FROM core_job WHERE object_type_id = ?1 AND object_id = ?2 AND status = 'pending' AND scheduled IS NULL", {e.content_type, source}); !waiting.is_null()) return waiting;
    Json at;
    if (scheduled) at = time_text(std::chrono::duration_cast<std::chrono::microseconds>((std::chrono::system_clock::now() + std::chrono::minutes(interval.get<int>())).time_since_epoch()).count());
    db.query("DELETE FROM core_job WHERE object_type_id = ?1 AND object_id = ?2 AND status IN ('pending', 'scheduled')", {e.content_type, source});
    const auto job = db.insert("core_job", {{"object_type_id", e.content_type}, {"object_id", source}, {"name", "Synchronization"}, {"created", now_text()}, {"scheduled", at}, {"interval", interval}, {"user_id", user}, {"status", scheduled ? "scheduled" : "pending"},
                                            {"error", ""}, {"job_id", uuid()}, {"queue_name", "default"}, {"notifications", "never"}, {"log_entries", "[]"}});
    if (!scheduled) db.query("UPDATE core_datasource SET status = 'queued' WHERE id = ?1", {source});
    return job;
}

void sync_source(Db& db, const Catalog& cat, const Json& source, const std::string& database, const std::string& root) {
    const auto rows = db.query("SELECT * FROM core_datasource WHERE id = ?1", {source});
    if (rows.empty()) throw SyncError("The data source is gone.");
    const Json& row = rows[0];
    db.query("UPDATE core_datasource SET status = 'syncing' WHERE id = ?1", {source});
    const std::string url = row["source_url"], rules = row["ignore_rules"];
    std::vector<File> files;
    if (row["type"] == "local") files = read_folder(scheme_of(url) == "file" ? url.substr(7) : url, rules, database);
    else if (row["type"] == "git") {
        const Folder folder;
        clone(url, parsed(row["parameters"]), folder);
        files = read_folder(folder.path / "files", rules, database);
    } else if (row["type"] == "amazon-s3") files = read_bucket(url, parsed(row["parameters"]), rules);
    else throw SyncError("This kind of source is not supported.");

    Transaction t(db);
    std::map<std::string, std::pair<Json, std::string>> known;
    for (const Json& f : db.query("SELECT id, path, hash FROM core_datafile WHERE source_id = ?1", {source})) known[f["path"]] = {f["id"], f["hash"]};
    for (const File& f : files) {
        const auto at = known.find(f.path);
        const Json content = Json::binary(std::vector<std::uint8_t>(f.data.begin(), f.data.end()));
        if (at == known.end()) db.insert("core_datafile", {{"created", now_text()}, {"last_updated", now_text()}, {"source_id", source}, {"path", f.path}, {"size", f.data.size()}, {"hash", f.hash}, {"data", content}});
        else {
            if (at->second.second != f.hash) db.query("UPDATE core_datafile SET last_updated = ?1, size = ?2, hash = ?3, data = ?4 WHERE id = ?5", {now_text(), f.data.size(), f.hash, content, at->second.first});
            known.erase(at);
        }
    }
    for (const auto& [path, f] : known) {  // no longer there
        db.query("DELETE FROM core_autosyncrecord WHERE datafile_id = ?1", {f.first});
        db.query("UPDATE core_managedfile SET data_file_id = NULL WHERE data_file_id = ?1", {f.first});  // the script stays as it is
        for (const auto& [key, e] : cat.entries())
            if (is_synced(e) && find_field(*e.model, "data_file")) db.query("UPDATE \"" + std::string(e.model->table) + "\" SET data_file_id = NULL WHERE data_file_id = ?1", {f.first});
        db.query("DELETE FROM core_datafile WHERE id = ?1", {f.first});
    }
    db.query("UPDATE core_datasource SET last_synced = ?1 WHERE id = ?2", {now_text(), source});
    t.commit();
    if (const auto failed = update_followers(db, cat, source, database, root); !failed.empty()) {
        std::string all = "The files are up to date, but some objects could not take them over:";
        for (const auto& f : failed) all += "\n" + f;
        throw SyncError(all);
    }
    db.query("UPDATE core_datasource SET status = 'completed' WHERE id = ?1", {source});  // only now: whoever waits for it finds everything up to date
}

void sync_from_file(Writer& w, Object& o) {
    if (o["data_file_id"].is_null()) {
        o["data_source_id"] = nullptr, o["data_path"] = "", o["auto_sync_enabled"] = 0, o["data_synced"] = nullptr;
        return;
    }
    const Json file = w.get("core.datafile", o["data_file_id"]);
    if (file.is_null()) invalid("data_file", "The selected data file does not exist.");
    if (!w.s.viewer.superuser && o.changed("data_file_id") && w.s.viewer.id && w.s.allowed(w.s.cat.at("core.datafile"), o["data_file_id"]).is_null()) invalid("data_file", "The selected data file does not exist.");
    o["data_source_id"] = file["source_id"], o["data_path"] = file["path"], o["data_synced"] = now_text();
    std::string text;
    if (file["data"].is_binary()) text.assign(file["data"].get_binary().begin(), file["data"].get_binary().end());
    const std::string field = content_field(*o.e);
    try { (void)Json(text).dump(); } catch (const Json::exception&) { text.clear(); }  // not UTF-8
    if (text.empty()) invalid("data_file", "The selected data file is empty or its content could not be read.");
    if (field == "template_code") { o["template_code"] = text; return; }
    try { o[field.c_str()] = parse_yaml(text).dump(); } catch (const YamlError& why) { invalid("data_file", std::string("The file is neither YAML nor JSON: ") + why.what()); }
}
void remember_sync(Writer& w, Object& o) {
    w.db.query("DELETE FROM core_autosyncrecord WHERE object_type_id = ?1 AND object_id = ?2", {o.e->content_type, o.id()});
    if (o.truthy("auto_sync_enabled") && !o["data_file_id"].is_null()) w.db.insert("core_autosyncrecord", {{"datafile_id", o["data_file_id"]}, {"object_type_id", o.e->content_type}, {"object_id", o.id()}});
}

void source_rules(std::map<std::string, Rules>& m) {
    for (const char* k : {"extras.configtemplate", "extras.configcontext", "extras.configcontextprofile", "extras.exporttemplate"}) {
        m[k].after_save = remember_sync;
        m[k].after_delete = [](Writer& w, Object& o) { w.db.query("DELETE FROM core_autosyncrecord WHERE object_type_id = ?1 AND object_id = ?2", {o.e->content_type, o.id()}); };
    }
    Rules& r = m["core.datasource"];
    r.clean = [](Writer&, Object& o) {
        const std::string type = o["type"], url = o["source_url"], scheme = scheme_of(url);
        if (type != "local" && type != "git" && type != "amazon-s3") invalid("type", "Unknown backend type: " + type);
        if (type == "local" && !scheme.empty() && scheme != "file") invalid("source_url", "URLs for local sources must start with file:// (or specify no scheme)");
        if (type == "local" && !(scheme == "file" ? url.substr(7) : url).starts_with('/')) invalid("source_url", "Enter a complete path, beginning with /.");
        if (type == "git" && (url.starts_with('-') || url.contains("::") || (!scheme.empty() && scheme != "http" && scheme != "https" && scheme != "ssh" && scheme != "git" && scheme != "file"))) invalid("source_url", "This is not an address Git can fetch from here.");
        const bool git = type == "git", s3 = type == "amazon-s3";
        if (s3) {
            bool ok = false;
            try {
                const Bucket b = bucket_of(url);
                ok = !b.name.empty() && !b.at.has_user && !url.contains('?');  // credentials belong into the parameters
            } catch (const std::runtime_error&) {}
            if (!ok) invalid("source_url", "Enter the address of the bucket, such as https://s3.eu-central-1.amazonaws.com/bucket/prefix, without a query or credentials.");
        }
        const Json p = parsed(o["parameters"]);
        if (!p.is_null() && !p.is_object()) invalid("parameters", "Parameters must be a JSON object.");
        if (p.is_object()) for (const auto& [k, v] : p.items()) {
            const bool known = git ? (k == "username" || k == "password" || k == "branch") : s3 && (k == "aws_access_key_id" || k == "aws_secret_access_key");
            if (!known) invalid("parameters", "Unknown parameter: " + k + (git ? ". Possible are username, password and branch." : s3 ? ". Possible are aws_access_key_id and aws_secret_access_key." : "."));
            if (!v.is_string() && !v.is_null()) invalid("parameters", k + " must be text.");
            if (v.is_string() && v.get<std::string>().find_first_of("\r\n") != std::string::npos) invalid("parameters", k + " must be a single line.");
        }
        if (s3 && (field(p, "aws_access_key_id").empty() || field(p, "aws_secret_access_key").empty())) invalid("parameters", "Enter the AWS access key ID and the secret access key.");
    };
    r.before_save = [](Writer&, Object& o) {
        if (o.adding()) o["status"] = "new";
        else if (o["sync_interval"].is_null() && o["status"] == "queued") o["status"] = o["last_synced"].is_null() ? "new" : "completed";
    };
    r.after_save = [](Writer& w, Object& o) {
        if (!o["sync_interval"].is_null() && o.truthy("enabled") && (o.changed("sync_interval") || o.changed("enabled"))) queue_sync(w.db, w.s.cat, o.id(), w.actor.user.id ? Json(w.actor.user.id) : Json()), w.sync_waits = true;
        else if (!o.adding() && (o["sync_interval"].is_null() || !o.truthy("enabled"))) w.db.query("DELETE FROM core_job WHERE object_type_id = ?1 AND object_id = ?2 AND status IN ('pending', 'scheduled')", {o.e->content_type, o.id()});
        w.s.forget();
    };
    r.after_delete = [](Writer& w, Object& o) { w.db.query("DELETE FROM core_job WHERE object_type_id = ?1 AND object_id = ?2 AND status IN ('pending', 'scheduled')", {o.e->content_type, o.id()}); };
}

// --- In the background ---

struct SourceSyncer::State {
    std::string database, root;
    std::mutex lock;
    std::condition_variable changed;
    bool work = true, stop = false;
};
namespace {
std::mutex current_lock;
std::weak_ptr<void> current;
void (*wake_current)(void*) = nullptr;
}  // namespace

SourceSyncer::SourceSyncer(std::string database, std::string root) : state_(std::make_shared<State>()) {
    state_->database = std::move(database), state_->root = std::move(root), stopping = false;
    {
        const std::lock_guard hold(current_lock);
        current = state_, wake_current = [](void* p) {
            State& s = *static_cast<State*>(p);
            { const std::lock_guard hold(s.lock); s.work = true; }
            s.changed.notify_all();
        };
    }
    thread_ = std::thread([state = state_] {
        State& me = *state;
        std::string cut_off = "Interrupted because the server was stopped.";  // of a job found running when the thread starts
        // As the script runner: a round that fails (a locked database, say) is reported on stderr and tried again a second later.
        while (true) {
            try {
                Db db(me.database, Db::Mode::ReadWrite);
                const Catalog cat(me.root + "/spec/connections.json", db);
                const std::int64_t type = cat.at("core.datasource").content_type;
                const auto finish = [&](const Json& job, const Json& source, const std::string& error, std::int64_t took) {
                    Transaction all(db);  // all of it, or the job stays running and is found again
                    db.query("UPDATE core_job SET status = ?1, completed = ?2, error = ?3, execution_time = ?4 WHERE id = ?5", {error.empty() ? "completed" : "errored", now_text(), error, took, job});
                    if (!error.empty()) db.query("UPDATE core_datasource SET status = 'failed' WHERE id = ?1", {source});
                    if (db.scalar("SELECT 1 FROM core_datasource WHERE id = ?1 AND enabled = 1 AND sync_interval > 0", {source}) == 1) queue_sync(db, cat, source, db.scalar("SELECT user_id FROM core_job WHERE id = ?1", {job}), true);
                    all.commit();
                };
                for (const Json& j : db.query("SELECT id, object_id FROM core_job WHERE object_type_id = ?1 AND status = 'running'", {type})) finish(j["id"], j["object_id"], cut_off, 0);
                cut_off = "Interrupted before its result could be recorded.";
                while (true) {
                    {
                        std::unique_lock hold(me.lock);
                        me.changed.wait_for(hold, 20s, [&] { return me.work || me.stop; });
                        if (me.stop) return;
                        me.work = false;
                    }
                    while (!stopping) {
                        const auto next = db.query("SELECT id, object_id FROM core_job WHERE object_type_id = ?1 AND (status = 'pending' OR (status = 'scheduled' AND scheduled <= ?2)) ORDER BY created LIMIT 1", {type, now_text()});
                        if (next.empty()) break;
                        const Json job = next[0]["id"], source = next[0]["object_id"];
                        db.query("UPDATE core_job SET status = 'running', started = ?1 WHERE id = ?2", {now_text(), job});
                        const auto begun = std::chrono::steady_clock::now();
                        std::string error;
                        try { sync_source(db, cat, source, me.database, me.root); } catch (const std::exception& why) { error = why.what(); }
                        finish(job, source, error, std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begun).count());
                    }
                }
            } catch (const std::exception& why) { std::println(stderr, "data sources: {}", why.what()); }
            std::unique_lock hold(me.lock);
            if (me.changed.wait_for(hold, 1s, [&] { return me.stop; })) return;
            me.work = true;  // what waited is looked at again at once
        }
    });
}
SourceSyncer::~SourceSyncer() {
    stopping = true;
    { const std::lock_guard hold(state_->lock); state_->stop = true; }
    state_->changed.notify_all();
    thread_.join();
}
void SourceSyncer::wake() {
    const std::lock_guard hold(current_lock);
    if (const auto s = current.lock()) wake_current(s.get());
}

// --- Pages and API ---

namespace {

struct Target { const Entry* e = nullptr; std::int64_t id = 0; };
Target target(const Catalog& cat, const std::string& path, bool api) {  // ".../ID/sync/"
    if (!path.ends_with("/sync/")) return {};
    const auto [list, id] = split_id(path.substr(0, path.size() - 5));
    const Entry* e = api ? cat.by_api_path(list) : cat.by_list_path(list);
    return e && all_digits(id) && (e->key == "core.datasource" || is_synced(*e)) ? Target{e, std::stoll(id)} : Target{};
}
void take_over(Writer& w, const Entry& e, std::int64_t id) {
    Object o = w.load(e, id);
    if (o["data_file_id"].is_null()) return;
    w.full_clean(o), w.save(o);
}

std::optional<Reply> api(ApiCall& c) {
    const Target t = target(c.store.cat, c.req.path, true);
    if (!t.e) return {};
    if (c.req.method != "POST") return Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
    const bool source = t.e->key == "core.datasource";
    if (c.store.config.flag("MAINTENANCE_MODE")) return Reply{503, {{"detail", maintenance_text}}};
    if (!c.req.may_write || !c.store.viewer.can("sync", *t.e)) return Reply{403, {{"detail", "You do not have permission to perform this action."}}};
    if (c.store.allowed(*t.e, t.id, "sync").is_null()) return Reply{404, {{"detail", "No " + std::string(t.e->model->class_name) + " matches the given query."}}};
    Transaction tr(c.store.db);
    if (source) queue_sync(c.store.db, c.store.cat, t.id, c.store.viewer.id), tr.commit(), SourceSyncer::wake();
    else {
        Writer w(c.store, {c.store.viewer, new_request_id(), "", c.req.path, c.req.method});
        take_over(w, *t.e, t.id), w.commit(tr);
    }
    c.store.forget();
    Serializer out(c.store, c.req.base);
    const Json& row = c.store.get(*t.e, t.id);
    return Reply{200, c.store.allowed(*t.e, t.id).is_null() ? out.nested(*t.e, row) : out.full(*t.e, row)};
}

// The ticked objects of a list, synchronized as the single sync does; those without a data file stay as they are.
bool bulk_sync(Visit& v, const Entry& e) {
    if (!v.posted) return v.go(e.list_path), true;
    if (!v.store.viewer.can("sync", e)) return v.not_allowed(), true;
    Transaction tr(v.store.db);
    Writer w = v.writer();
    try {
        for (const std::int64_t id : chosen_ids(v, e, "sync")) take_over(w, e, id);
        w.commit(tr);
    } catch (const Rejected& why) {
        v.store.forget();
        return v.message(400, "Not synchronized", first_error(why.body)), true;
    }
    return v.go(e.list_path), true;
}

bool page(Visit& v) {
    const auto [base, last] = split_id(v.req.path);
    if (const Entry* list = last == "sync" ? v.store.cat.by_list_path(base) : nullptr; list && is_synced(*list)) return bulk_sync(v, *list);
    const Target t = target(v.store.cat, v.req.path, false);
    if (!t.e) return false;
    const std::string back = t.e->list_path + std::to_string(t.id) + "/";
    if (!v.posted) return v.go(back), true;
    if (!v.store.viewer.can("sync", *t.e)) return v.not_allowed(), true;
    if (v.store.allowed(*t.e, t.id, "sync").is_null()) return v.not_found(), true;
    Transaction tr(v.store.db);
    if (t.e->key == "core.datasource") queue_sync(v.store.db, v.store.cat, t.id, v.store.viewer.id), tr.commit(), SourceSyncer::wake();
    else {
        Writer w = v.writer();
        try { take_over(w, *t.e, t.id), w.commit(tr); } catch (const Rejected& why) { v.store.forget(); return v.message(400, "Not synchronized", why.body.is_object() && !why.body.empty() && why.body.begin()->is_array() ? (*why.body.begin())[0].get<std::string>() : why.what()), true; }
    }
    return v.go(back), true;
}

void object(Visit& v, const Entry& e, const Json& row, Extras& x) {
    const Json id = Store::id(e, row);
    if (e.key == "core.datafile") {
        const Json file = v.store.db.scalar("SELECT data FROM core_datafile WHERE id = ?1", {id});
        std::string text;
        if (file.is_binary() && file.get_binary().size() <= 200'000) text.assign(file.get_binary().begin(), file.get_binary().end());
        try { (void)Json(text).dump(); } catch (const Json::exception&) { text.clear(); }
        x.bottom.push_back(v.text("_data_file.html", {{"text", text}}));
        return;
    }
    if (e.key == "core.datasource") {
        const auto jobs = v.store.db.query("SELECT status, error FROM core_job WHERE object_type_id = ?1 AND object_id = ?2 AND status NOT IN ('pending', 'scheduled') ORDER BY id DESC LIMIT 1", {e.content_type, id});
        if (row["status"] == "failed" && !jobs.empty() && jobs[0]["error"] != "") x.top.push_back(v.text("_sync_error.html", {{"error", jobs[0]["error"]}}));
        if (row["enabled"] != 1 || row["status"] == "queued" || row["status"] == "syncing") {
            if (row["enabled"] == 1) x.top.push_back("<div hx-get=\"" + e.list_path + id.dump() + "/\" hx-trigger=\"every 2s\" hx-target=\"body\"></div>");
            return;
        }
    } else if (!is_synced(e) || row["data_file_id"].is_null()) return;
    if (!v.store.allowed(e, id, "sync").is_null()) x.actions.push_back({{"label", "Sync"}, {"href", e.list_path + id.dump() + "/sync/"}, {"post", true}});
}

}  // namespace

bool synced_type(const Entry& e) { return is_synced(e); }

extern const Part sync_part;
const Part sync_part{page, api, object, nullptr};

}  // namespace nbx
