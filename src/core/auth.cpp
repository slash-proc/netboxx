#include "core/auth.hpp"

#include <fcntl.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <fstream>
#include <print>
#include <sstream>

#include "core/ip.hpp"
#include "core/outside.hpp"
#include "core/settings.hpp"

namespace nbx {
namespace {

constexpr int iterations = 1'500'000;  // as NetBox 4.7

std::string bytes(size_t n) {
    std::string out(n, '\0');
    if (RAND_bytes(reinterpret_cast<unsigned char*>(out.data()), int(n)) != 1) throw std::runtime_error("no randomness available");
    return out;
}

std::string hex(const unsigned char* data, size_t n) {
    std::string out;
    for (size_t i = 0; i < n; ++i) out += std::format("{:02x}", data[i]);
    return out;
}

std::string pbkdf2(const std::string& password, const std::string& salt, int rounds) {
    unsigned char key[32], text[64];
    if (PKCS5_PBKDF2_HMAC(password.data(), int(password.size()), reinterpret_cast<const unsigned char*>(salt.data()), int(salt.size()), rounds, EVP_sha256(), sizeof key, key) != 1)
        throw std::runtime_error("cannot hash password");
    const int n = EVP_EncodeBlock(text, key, sizeof key);
    return {reinterpret_cast<char*>(text), size_t(n)};
}

std::string session_end() {
    const auto t = std::chrono::system_clock::now() + std::chrono::seconds(settings().login_timeout);
    return time_text(std::chrono::duration_cast<std::chrono::microseconds>(t.time_since_epoch()).count());
}

std::string grant_name(string_view action, string_view key) { return std::string(action) + " " + std::string(key); }

}  // namespace

// --- permissions ---

bool User::can(string_view action, const Entry& e) const { return superuser || grants.contains(grant_name(action, e.key)) || (action == "view" && settings().exempt(e.key)); }

void User::restrict(Query& q, string_view action, const Entry& e) const {
    if (superuser || (action == "view" && settings().exempt(e.key))) return;
    const auto it = grants.find(grant_name(action, e.key));
    if (it == grants.end()) return q.where("0");
    std::string any;
    for (const Json& c : it->second) {
        if (c.is_null() || c.empty()) return;  // no constraints: every object
        for (const Json& alternative : c.is_array() ? c : Json::array({c})) {
            std::string sql = "0";
            try {
                sql = alternative.empty() ? "1" : q.match(alternative, id);
            } catch (const std::exception& error) {  // a constraint we cannot apply must not grant anything
                std::println(stderr, "permission of {} on {} ignored: {}", name, e.key, error.what());
            }
            any += (any.empty() ? "" : " OR ") + sql;
        }
    }
    q.where("(" + any + ")");
}

const User& User::system() {
    static const User u{.id = 0, .name = "system", .full_name = {}, .superuser = true, .grants = {}};
    return u;
}

User User::load(Db& db, const Catalog& cat, std::int64_t id) {
    User u;
    const auto rows = db.query("SELECT username, first_name, last_name, is_superuser FROM users_user WHERE id = ?1 AND is_active = 1", {id});
    if (rows.empty()) return u;
    u.id = id, u.name = rows[0]["username"], u.superuser = rows[0]["is_superuser"] == 1;
    u.full_name = rows[0]["first_name"].get<std::string>() + " " + rows[0]["last_name"].get<std::string>();
    if (u.full_name == " ") u.full_name = u.name;
    if (u.superuser) return u;
    for (const char* own : {"extras.bookmark", "extras.notification", "extras.subscription", "users.token"})
        for (const char* action : {"view", "add", "change", "delete"}) u.grants[grant_name(action, own)].push_back({{"user", "$user"}});
    for (const Json& p : db.query("SELECT DISTINCT p.id, p.actions, p.constraints, t.contenttype_id AS type FROM users_objectpermission p "
                                  "JOIN users_objectpermission_object_types t ON t.objectpermission_id = p.id WHERE p.enabled = 1 AND (p.id IN "
                                  "(SELECT objectpermission_id FROM users_user_object_permissions WHERE user_id = ?1) OR p.id IN "
                                  "(SELECT objectpermission_id FROM users_group_object_permissions WHERE group_id IN (SELECT group_id FROM users_user_groups WHERE user_id = ?1)))", {id})) {
        const Entry* e = cat.by_content_type(p["type"]);
        if (!e) continue;
        for (const Json& action : Json::parse(p["actions"].get<std::string>()))
            u.grants[grant_name(action.get<std::string>(), e->key)].push_back(p["constraints"].is_string() ? Json::parse(p["constraints"].get<std::string>()) : Json());
    }
    return u;
}

// --- passwords (Django's format, so accounts carry over) ---

std::string random_text(size_t length) {
    static constexpr string_view letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    std::string out;
    while (out.size() < length)
        for (unsigned char c : bytes(length))
            if (c < 248 && out.size() < length) out += letters[c % 62];  // 248 = 4 * 62, so every letter is equally likely
    return out;
}

std::string sha256_hex(const std::string& text) {
    unsigned char out[32];
    EVP_Digest(text.data(), text.size(), out, nullptr, EVP_sha256(), nullptr);
    return hex(out, sizeof out);
}

bool same_secret(const std::string& a, const std::string& b) { return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0; }

std::string hash_password(const std::string& password) {
    const std::string salt = random_text(22);
    return std::format("pbkdf2_sha256${}${}${}", iterations, salt, pbkdf2(password, salt, iterations));
}

bool check_password(const std::string& password, const std::string& stored) {
    const auto a = stored.find('$'), b = stored.find('$', a + 1), c = stored.find('$', b + 1);
    if (c == std::string::npos || stored.substr(0, a) != "pbkdf2_sha256") return false;
    const int rounds = std::atoi(stored.substr(a + 1, b - a - 1).c_str());
    if (rounds < 1 || rounds > 10'000'000) return false;
    return same_secret(pbkdf2(password, stored.substr(b + 1, c - b - 1), rounds), stored.substr(c + 1));
}

Json password_errors(const std::string& p) {
    Json out = Json::array();
    if (p.size() < 12) out.push_back("This password is too short. It must contain at least 12 characters.");
    const auto any = [&](auto test) { return std::ranges::any_of(p, [&](unsigned char c) { return test(c); }); };
    if (!any([](int c) { return std::isdigit(c); })) out.push_back("Password must have at least one numeral.");
    else if (!any([](int c) { return std::isupper(c); })) out.push_back("Password must have at least one uppercase letter.");
    else if (!any([](int c) { return std::islower(c); })) out.push_back("Password must have at least one lowercase letter.");
    return out;
}
std::string weak_password(const std::string& p) {
    const Json errors = password_errors(p);
    return errors.empty() ? "" : errors[0].get<std::string>();
}

// --- sessions ---

void prepare_database(Db& db) {
    db.exec("PRAGMA journal_mode = WAL;"
            "CREATE TABLE IF NOT EXISTS nbx_session (key TEXT PRIMARY KEY, user_id INTEGER NOT NULL, csrf TEXT NOT NULL, password TEXT NOT NULL, expires TEXT NOT NULL) WITHOUT ROWID;"
            "CREATE TABLE IF NOT EXISTS nbx_identity (source TEXT NOT NULL, subject TEXT NOT NULL, user_id INTEGER NOT NULL REFERENCES users_user (id) ON DELETE CASCADE, "
            "created TEXT NOT NULL, last_login TEXT, PRIMARY KEY (source, subject)) WITHOUT ROWID;"
            "CREATE INDEX IF NOT EXISTS nbx_identity_user ON nbx_identity (user_id);"
            "CREATE TABLE IF NOT EXISTS nbx_sso_request (key TEXT PRIMARY KEY, provider TEXT NOT NULL, state TEXT NOT NULL, nonce TEXT NOT NULL, verifier TEXT NOT NULL, next TEXT NOT NULL, expires TEXT NOT NULL) WITHOUT ROWID;");
}

// Databases made before scripts were stored lack this table; the same definition as generated/schema.sql. Not for new databases,
// which get it from the schema.
void prepare_scripts_table(Db& db) {
    db.exec("CREATE TABLE IF NOT EXISTS extras_script (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL, module_id INTEGER NOT NULL REFERENCES core_managedfile (id) DEFERRABLE INITIALLY DEFERRED, is_executable INTEGER NOT NULL);"
            "CREATE INDEX IF NOT EXISTS extras_script_module_id ON extras_script (module_id);"
            "CREATE UNIQUE INDEX IF NOT EXISTS extras_script_unique_name_module ON extras_script (name, module_id);"
            "CREATE INDEX IF NOT EXISTS extras_scri_module__8bd99c_idx ON extras_script (module_id, name);");
}

std::optional<Session> sign_in(Db& db, const std::string& username, const std::string& password, bool read_only) {
    // An unknown name costs as much time as a wrong password, so it cannot be told apart.
    static const std::string nobody = hash_password(random_text(20));
    const auto rows = db.query("SELECT id, password, is_active FROM users_user WHERE username = ?1", {username});
    const std::string stored = rows.empty() ? nobody : rows[0]["password"].get<std::string>();
    if (!check_password(password, stored) || rows.empty() || rows[0]["is_active"] != 1) return {};
    return sign_in_user(db, rows[0]["id"], read_only);
}

std::optional<Session> sign_in_user(Db& db, std::int64_t user, bool read_only) {
    Transaction t(db);
    Session s = start_session(db, user);
    if (!read_only) db.query("UPDATE users_user SET last_login = ?1 WHERE id = ?2", {now_text(), s.user});
    t.commit();
    return s;
}

Session start_session(Db& db, std::int64_t user) {
    Session s{random_text(43), random_text(43), user};
    db.query("DELETE FROM nbx_session WHERE expires < ?1", {now_text()});
    db.insert("nbx_session", {{"key", sha256_hex(s.key)}, {"user_id", user}, {"csrf", s.csrf}, {"password", sha256_hex(db.scalar("SELECT password FROM users_user WHERE id = ?1", {user}).get<std::string>())}, {"expires", session_end()}});
    return s;
}

std::optional<Session> find_session(Db& db, const std::string& key) {
    if (key.size() != 43) return {};
    const auto rows = db.query("SELECT s.user_id, s.csrf, s.password, s.expires, u.password AS now FROM nbx_session s JOIN users_user u ON u.id = s.user_id AND u.is_active = 1 "
                               "WHERE s.key = ?1 AND s.expires > ?2", {sha256_hex(key), now_text()});
    // Changing the password ends every session opened with the old one.
    if (rows.empty() || rows[0]["password"] != sha256_hex(rows[0]["now"].get<std::string>())) return {};
    if (settings().login_persistence) {
        const std::string until = session_end();
        if (until.substr(0, 16) != rows[0]["expires"].get<std::string>().substr(0, 16)) db.query("UPDATE nbx_session SET expires = ?1 WHERE key = ?2", {until, sha256_hex(key)});  // once a minute at most
    }
    return Session{key, rows[0]["csrf"], rows[0]["user_id"]};
}

void end_session(Db& db, const std::string& key) { db.query("DELETE FROM nbx_session WHERE key = ?1", {sha256_hex(key)}); }

// --- reverse proxy ---

namespace {
bool control_in(const std::string& text) { return std::ranges::any_of(text, [](unsigned char c) { return c < 32 || c == 127; }); }

std::string stripped(const std::string& text) {
    const auto a = text.find_first_not_of(' '), b = text.find_last_not_of(' ');
    return a == std::string::npos ? "" : text.substr(a, b - a + 1);
}
}  // namespace

std::optional<std::int64_t> remote_user(Db& db, const std::string& peer, const std::vector<std::string>& names, const std::vector<std::string>& groups) {
    const Settings& s = settings();
    if (!s.remote_auth || names.empty()) return {};
    if (!in_networks(s.remote_auth_trusted_proxies, peer)) {
        std::println(stderr, "ignored the user header from {}: not a trusted proxy", peer);
        return {};
    }
    // Duplicates and odd values are refused: a proxy that sends them is misconfigured, or someone is probing.
    const auto refuse = [&](const std::string& why) {
        std::println(stderr, "refused the user header from {}: {}", peer, why);
        throw NotAuthenticated("The user header from the proxy is not valid.");
    };
    if (names.size() != 1 || names[0].empty() || names[0].size() > 150 || control_in(names[0])) refuse("name empty, repeated, too long or with control characters");
    if (groups.size() > 1 || (!groups.empty() && (groups[0].size() > 4096 || control_in(groups[0])))) refuse("groups repeated, too long or with control characters");

    Outside who;
    who.source = "proxy";
    who.username = names[0];
    who.create = s.remote_auth_auto_create;
    who.make_groups = s.remote_auth_auto_create_groups;
    if (s.remote_auth_group_sync) {
        std::vector<std::string> wanted;  // the groups named by the proxy, as they are
        for (size_t at = 0; !groups.empty() && at <= groups[0].size();) {
            const size_t cut = std::min(groups[0].find(s.remote_auth_group_separator, at), groups[0].size());
            const std::string g = stripped(groups[0].substr(at, cut - at));
            if (!g.empty() && g.size() <= 150 && std::ranges::find(wanted, g) == wanted.end()) wanted.push_back(g);
            at = cut + s.remote_auth_group_separator.size();
        }
        who.groups = wanted;
    }
    if (!s.remote_auth_auto_create && db.scalar("SELECT count(*) FROM users_user WHERE username = ?1", {who.username}) == 0) return 0;
    const Admission a = admit(db, who);
    if (!a.refused.empty()) refuse(a.refused);
    return a.user;
}

// --- API tokens ---

Peppers load_peppers(const std::string& database) {
    Peppers out;
    if (const char* given = std::getenv("NETBOX_API_TOKEN_PEPPER")) {
        out.keys[1] = given;
        return out;
    }
    const std::string path = database + ".pepper";
    std::string text;
    if (std::ifstream in(path); in) std::getline(in, text);
    if (text.empty()) {
        text = random_text(64);
        const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || ::write(fd, text.data(), text.size()) != ssize_t(text.size())) std::println(stderr, "cannot write {}: tokens made now will stop working after a restart", path);
        if (fd >= 0) ::close(fd);
    }
    out.keys[1] = text;
    return out;
}

std::string token_digest(const std::string& pepper, const std::string& token) {
    unsigned char out[32];
    unsigned n = 0;
    HMAC(EVP_sha256(), pepper.data(), int(pepper.size()), reinterpret_cast<const unsigned char*>(token.data()), token.size(), out, &n);
    return hex(out, n);
}

TokenUse use_token(Db& db, const Peppers& peppers, const std::string& header, const std::string& address, bool read_only) {
    std::istringstream words(header);
    std::string scheme, value, rest;
    words >> scheme >> value >> rest;
    std::ranges::transform(scheme, scheme.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (scheme != "token" && scheme != "bearer") return {};  // meant for someone else
    if (value.empty() || !rest.empty()) throw NotAuthenticated("Invalid authorization header: Must be in the form \"Bearer <key>.<token>\" or \"Token <token>\"");
    const bool v1 = !value.starts_with("nbt_");
    if (!v1 && !value.contains('.')) throw NotAuthenticated("Invalid authorization header: Could not parse key from v2 token. Did you mean to use 'Token' instead of 'Bearer'?");
    std::vector<Json> rows;
    if (v1) {
        rows = db.query("SELECT * FROM users_token WHERE version = 1 AND plaintext = ?1", {value});
    } else {
        const auto dot = value.find('.');
        rows = db.query("SELECT * FROM users_token WHERE version = 2 AND key = ?1", {value.substr(4, dot - 4)});
        if (!rows.empty()) {
            const auto pepper = peppers.keys.find(rows[0]["pepper_id"].get<std::int64_t>());
            if (pepper == peppers.keys.end() || !same_secret(token_digest(pepper->second, value.substr(dot + 1)), rows[0]["hmac_digest"])) rows.clear();
        }
    }
    if (rows.empty()) throw NotAuthenticated(v1 ? "Invalid v1 token" : "Invalid v2 token");
    const Json& t = rows[0];
    if (t["allowed_ips"].is_string())
        if (const Json allowed = Json::parse(t["allowed_ips"].get<std::string>()); !allowed.empty()) {
            std::vector<Json> networks;
            for (const Json& net : allowed)
                if (const auto n = ip_parse(net.get<std::string>())) networks.push_back(*n);
            if (!in_networks(networks, address)) throw NotAuthenticated("Source IP " + address + " is not permitted to authenticate using this token.");
        }
    if (t["enabled"] != 1) throw NotAuthenticated("Token disabled");
    const std::string now = now_text();
    if (t["expires"].is_string() && t["expires"].get<std::string>() <= now) throw NotAuthenticated("Token expired");
    if (!read_only && (!t["last_used"].is_string() || t["last_used"].get<std::string>().substr(0, 16) != now.substr(0, 16)))
        db.query("UPDATE users_token SET last_used = ?1 WHERE id = ?2", {now, t["id"]});
    if (db.scalar("SELECT is_active FROM users_user WHERE id = ?1", {t["user_id"]}) != 1) throw NotAuthenticated("User inactive");
    return {t["user_id"], t["write_enabled"] == 1};
}

}  // namespace nbx
