#include "web/sso.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <format>
#include <map>
#include <mutex>
#include <stdexcept>

#include <openssl/evp.h>
#include <httplib.h>

#include "core/auth.hpp"
#include "core/jwt.hpp"
#include "core/settings.hpp"

namespace nbx::sso {

namespace {

const std::vector<std::string> fields = {"kind", "tenant", "issuer", "client_id", "client_secret", "scopes", "title", "username_claim", "groups_claim", "ca_file", "allowed_domains"};

std::vector<std::string> split_names(const std::string& s) {
    std::vector<std::string> out;
    for (size_t at = 0; at <= s.size();) {
        const auto comma = std::min(s.find(',', at), s.size());
        std::string w = s.substr(at, comma - at);
        while (!w.empty() && w.front() == ' ') w.erase(0, 1);
        while (!w.empty() && w.back() == ' ') w.pop_back();
        if (!w.empty()) out.push_back(w);
        at = comma + 1;
    }
    return out;
}

bool local_host(const std::string& host) { return host == "localhost" || host == "127.0.0.1" || host == "[::1]" || host == "::1"; }

// Scheme and host of an address, and the rest of it as the path.
void split_url(const std::string& url, std::string& origin, std::string& path, std::string& host) {
    const auto scheme_end = url.find("://");
    if (scheme_end == std::string::npos) throw std::runtime_error("address without a scheme: " + url);
    const auto host_end = std::min(url.find('/', scheme_end + 3), url.size());
    origin = url.substr(0, host_end);
    path = host_end < url.size() ? url.substr(host_end) : "/";
    host = url.substr(scheme_end + 3, host_end - scheme_end - 3);
    if (const auto colon = host.rfind(':'); colon != std::string::npos && host.find(']') == std::string::npos) host.resize(colon);
    if (host.empty()) throw std::runtime_error("address without a host: " + url);
}

// One request to the provider. Certificates are checked (own CA file possible), redirects are not followed, answers are limited to
// 1 MiB and 10 seconds. The provider's address comes from the owner's settings, so it may be on an internal network.
std::string request(const std::string& url, const std::string& ca_file, const std::string& method, httplib::Headers headers, const std::string& body) {
    std::string origin, path, host;
    split_url(url, origin, path, host);
    const bool https = origin.starts_with("https://");
    if (!https && !(origin.starts_with("http://") && local_host(host))) throw std::runtime_error("the provider must use https: " + origin);
    httplib::Client client(origin);
    if (!client.is_valid()) throw std::runtime_error("this provider address cannot be used");
    if (!ca_file.empty()) client.set_ca_cert_path(ca_file);
    client.enable_server_certificate_verification(true);
    client.set_connection_timeout(10), client.set_read_timeout(10), client.set_write_timeout(10);
    client.set_max_timeout(std::chrono::seconds(10));
    client.set_keep_alive(false), client.set_follow_location(false), client.set_decompress(false);
    constexpr size_t most = 1 << 20;
    httplib::Request req;
    req.method = method, req.path = path, req.headers = std::move(headers), req.body = body;
    req.headers.emplace("User-Agent", "netbox-cxx");
    std::string answer;
    int status = 0;
    req.response_handler = [&](const httplib::Response& r) { return status = r.status, true; };
    req.content_receiver = [&](const char* data, size_t n, size_t, size_t) { return answer.append(data, std::min(n, most + 1 - answer.size())), answer.size() <= most; };
    httplib::Response res;
    httplib::Error error = httplib::Error::Success;
    const bool sent = client.send(req, res, error);
    if (answer.size() > most) throw std::runtime_error("the provider's answer is too long");
    if (!sent) throw std::runtime_error("no answer from the provider at " + origin);
    if (status < 200 || status > 299) throw std::runtime_error("the provider answered with status " + std::to_string(status));
    return answer;
}

Json json_object(const std::string& text, const char* what) {
    const Json v = parse_json(text);
    if (!v.is_object()) throw std::runtime_error(std::string(what) + " is not a JSON object");
    return v;
}

std::string text_field(const Json& o, const char* name, const char* what) {
    if (!o.contains(name) || !o[name].is_string() || o[name].get<std::string>().empty()) throw std::runtime_error(std::string(what) + " has no " + name);
    return o[name].get<std::string>();
}

std::string form_encode(const std::string& s) {
    std::string out;
    for (const unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += char(c);
        else out += std::format("%{:02X}", c);
    }
    return out;
}

std::string form_of(const std::vector<std::pair<std::string, std::string>>& pairs) {
    std::string out;
    for (const auto& [k, v] : pairs) out += (out.empty() ? "" : "&") + form_encode(k) + "=" + form_encode(v);
    return out;
}

// The provider's configuration, kept for an hour. Its issuer must be the configured one.
Json discovery(const Provider& p) {
    static std::mutex lock;  // held only to read and write the cache, never during the request
    static std::map<std::string, std::pair<std::time_t, Json>> cache;
    const std::time_t now = std::time(nullptr);
    {
        const std::lock_guard hold(lock);
        if (const auto it = cache.find(p.name); it != cache.end() && now - it->second.first < 3600) return it->second.second;
    }
    const std::string base = p.issuer.ends_with('/') ? p.issuer.substr(0, p.issuer.size() - 1) : p.issuer;
    const Json d = json_object(request(base + "/.well-known/openid-configuration", p.ca_file, "GET", {}, ""), "the discovery document");
    if (!d.contains("issuer") || d["issuer"] != p.issuer) throw std::runtime_error("the discovery document names another issuer");
    text_field(d, "authorization_endpoint", "the discovery document");
    text_field(d, "token_endpoint", "the discovery document");
    text_field(d, "jwks_uri", "the discovery document");
    const std::lock_guard hold(lock);
    cache[p.name] = {now, d};
    return d;
}

std::string redirect_for(const Provider& p) {
    if (settings().public_url.empty()) throw std::runtime_error("public_url is not set, so sign-in cannot return here");
    return settings().public_url + "/oauth/complete/" + p.name + "/";
}

}  // namespace

std::vector<Provider> providers() {
    std::map<std::string, std::map<std::string, std::string>> by_name;
    for (const auto& [key, value] : settings().sso) {
        const std::string rest = key.substr(4);  // after sso_
        bool known = false;
        for (const auto& field : fields) {
            if (rest.size() > field.size() + 1 && rest.ends_with("_" + field)) {
                by_name[rest.substr(0, rest.size() - field.size() - 1)][field] = value;
                known = true;
                break;
            }
        }
        if (!known) throw std::runtime_error(key + " is not an SSO setting");
    }
    std::vector<Provider> out;
    for (const auto& [name, f] : by_name) {
        const auto get = [&](const char* k, const char* fallback) { return f.contains(k) ? f.at(k) : std::string(fallback); };
        if (name.empty() || name.size() > 40 || name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != std::string::npos)
            throw std::runtime_error("sso_" + name + " has a name that is not lowercase letters, digits and dashes");
        if (name == "ldap" || name == "proxy" || name == "local") throw std::runtime_error("sso_" + name + " uses a name that other sign-in sources own");
        const std::string kind = get("kind", "");
        const std::map<std::string, std::string> labels = {{"oidc", name}, {"google", "Google"}, {"microsoft-entra-id", "Microsoft"}, {"okta", "Okta"}, {"keycloak", "Keycloak"}, {"github", "GitHub"}};
        if (!labels.contains(kind)) throw std::runtime_error("sso_" + name + "_kind must be oidc, google, microsoft-entra-id, okta, keycloak or github");
        Provider p;
        p.name = name;
        p.kind = kind;
        p.title = get("title", labels.at(kind).c_str());
        p.issuer = get("issuer", "");
        if (kind == "google") p.issuer = "https://accounts.google.com";
        if (kind == "github") p.issuer = "https://github.com";  // a name only: GitHub has no discovery document
        if (kind == "microsoft-entra-id") {
            const std::string tenant = get("tenant", "");
            if (tenant == "common" || tenant == "organizations" || tenant == "consumers")
                throw std::runtime_error("sso_" + name + "_tenant must be the id of one directory: " + tenant + " is refused");
            if (tenant.empty() || tenant.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.") != std::string::npos)
                throw std::runtime_error("sso_" + name + "_tenant must be the id of one directory");
            p.issuer = "https://login.microsoftonline.com/" + tenant + "/v2.0";
        }
        p.client_id = get("client_id", "");
        p.client_secret = get("client_secret", "");
        p.scopes = get("scopes", kind == "github" ? "read:user user:email" : "openid profile email");
        p.username_claim = get("username_claim", kind == "google" ? "email" : "preferred_username");
        p.groups_claim = get("groups_claim", "groups");
        p.ca_file = get("ca_file", "");
        p.allowed_domains = split_names(get("allowed_domains", ""));
        for (std::string& d : p.allowed_domains) std::ranges::transform(d, d.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (p.issuer.empty() || p.client_id.empty() || p.client_secret.empty())
            throw std::runtime_error("sso_" + name + " needs _issuer, _client_id and _client_secret");
        out.push_back(std::move(p));
    }
    return out;
}

const Provider* find_provider(const std::vector<Provider>& all, const std::string& name) {
    for (const auto& p : all) if (p.name == name) return &p;
    return nullptr;
}

Started start(Db& db, const Provider& p, const std::string& next) {
    const Json d = p.kind == "github" ? Json() : discovery(p);
    Started out;
    out.cookie = random_text(43);
    const std::string state = random_text(43), nonce = random_text(43), verifier = random_text(64);
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int md_len = 0;
    EVP_Digest(verifier.data(), verifier.size(), md, &md_len, EVP_sha256(), nullptr);
    const std::string challenge = jwt::base64url_encode(std::string(reinterpret_cast<char*>(md), md_len));
    db.query("DELETE FROM nbx_sso_request WHERE expires < datetime('now')");
    if (db.scalar("SELECT count(*) FROM nbx_sso_request") >= 5000) throw std::runtime_error("5000 sign-ins are already open");
    db.query("INSERT INTO nbx_sso_request (key, provider, state, nonce, verifier, next, expires) VALUES (?1, ?2, ?3, ?4, ?5, ?6, datetime('now', '+10 minutes'))",
             {sha256_hex(out.cookie), p.name, state, nonce, verifier, next});
    const std::string endpoint = p.kind == "github" ? "https://github.com/login/oauth/authorize" : text_field(d, "authorization_endpoint", "the discovery document");
    out.url = endpoint + (endpoint.find('?') == std::string::npos ? "?" : "&") +
              form_of({{"response_type", "code"}, {"client_id", p.client_id}, {"redirect_uri", redirect_for(p)}, {"scope", p.scopes},
                       {"state", state}, {"nonce", nonce}, {"code_challenge", challenge}, {"code_challenge_method", "S256"}});
    return out;
}

// GitHub has no id token: the code becomes a token, the token asks for the user and for the verified primary address.
Answer github_answer(const Provider& p, const std::string& code, const std::string& verifier, const std::string& next) {
    httplib::Headers json = {{"Accept", "application/json"}, {"User-Agent", "netbox-cxx"}};
    httplib::Headers post = json;
    post.emplace("Content-Type", "application/x-www-form-urlencoded");
    const Json tokens = json_object(request("https://github.com/login/oauth/access_token", p.ca_file, "POST", post,
                                            form_of({{"grant_type", "authorization_code"}, {"code", code}, {"redirect_uri", redirect_for(p)},
                                                     {"code_verifier", verifier}, {"client_id", p.client_id}, {"client_secret", p.client_secret}})),
                                    "the token answer");
    json.emplace("Authorization", "Bearer " + text_field(tokens, "access_token", "the token answer"));
    const Json user = json_object(request("https://api.github.com/user", p.ca_file, "GET", json, ""), "the user answer");
    if (!user.contains("id") || !user["id"].is_number_integer()) throw std::runtime_error("the user answer has no id");
    Json claims = {{"sub", std::to_string(user["id"].get<std::int64_t>())}, {"preferred_username", text_field(user, "login", "the user answer")}};
    for (const Json& e : Json::parse(request("https://api.github.com/user/emails", p.ca_file, "GET", json, "")))
        if (e.value("primary", false) && e.value("verified", false) && e.contains("email") && e["email"].is_string()) {
            claims["email"] = e["email"], claims["email_verified"] = true;
            break;
        }
    Answer out;
    out.claims = claims;
    out.next = next;
    return out;
}

Answer complete(Db& db, const Provider& p, const std::string& code, const std::string& state, const std::string& cookie) {
    if (cookie.empty() || code.empty()) throw std::runtime_error("the answer has no code, or this browser made no sign-in request");
    const std::string key = sha256_hex(cookie);
    // One statement: used once, even when two answers arrive at the same moment.
    const auto rows = db.query("DELETE FROM nbx_sso_request WHERE key = ?1 AND expires > datetime('now') RETURNING provider, state, nonce, verifier, next", {key});
    if (rows.empty()) throw std::runtime_error("the sign-in request is unknown or more than ten minutes old");
    const Json& r = rows[0];
    if (r["provider"] != p.name) throw std::runtime_error("the sign-in request was made for another provider");
    if (!same_secret(r["state"].get<std::string>(), state)) throw std::runtime_error("the state does not match");

    if (p.kind == "github") return github_answer(p, code, r["verifier"].get<std::string>(), r["next"].get<std::string>());
    const Json d = discovery(p);
    // Basic unless the provider lists only client_secret_post (RFC 6749, 2.3.1: the id and secret are form-encoded first).
    const auto supports = [&](const char* method) {
        if (!d.contains("token_endpoint_auth_methods_supported") || !d["token_endpoint_auth_methods_supported"].is_array()) return true;
        for (const Json& m : d["token_endpoint_auth_methods_supported"])
            if (m == method) return true;
        return false;
    };
    const bool post = !supports("client_secret_basic") && supports("client_secret_post");
    std::vector<std::pair<std::string, std::string>> form = {{"grant_type", "authorization_code"}, {"code", code}, {"redirect_uri", redirect_for(p)},
                                                             {"code_verifier", r["verifier"].get<std::string>()}};
    httplib::Headers headers = {{"Content-Type", "application/x-www-form-urlencoded"}};
    if (post) form.emplace_back("client_id", p.client_id), form.emplace_back("client_secret", p.client_secret);
    else headers.emplace("Authorization", "Basic " + httplib::detail::base64_encode(form_encode(p.client_id) + ":" + form_encode(p.client_secret)));
    const Json tokens = json_object(request(text_field(d, "token_endpoint", "the discovery document"), p.ca_file, "POST", headers, form_of(form)),
                                    "the token answer");
    const std::string id_token = text_field(tokens, "id_token", "the token answer");

    const auto keys = jwt::keys_from_jwks(json_object(request(text_field(d, "jwks_uri", "the discovery document"), p.ca_file, "GET", {}, ""), "the key set"));
    Answer out;
    try {
        out.claims = jwt::verify(id_token, keys);
    } catch (const jwt::Invalid& why) {
        throw std::runtime_error(std::string("the id token is refused: ") + why.what());
    }
    jwt::Expect expect{p.issuer, p.client_id, r["nonce"].get<std::string>(), std::time(nullptr), 60};
    try {
        jwt::check_claims(out.claims, expect);
    } catch (const jwt::Invalid& why) {
        throw std::runtime_error(std::string("the id token is refused: ") + why.what());
    }
    text_field(out.claims, "sub", "the id token");
    // What the id token leaves out (name, e-mail, groups) is asked for at the userinfo address, and taken only when its sub is the same.
    const bool sync = settings().remote_auth_group_sync;
    const bool need = !out.claims.contains(p.username_claim) || !out.claims.contains("email") || (sync && !out.claims.contains(p.groups_claim));
    if (need && d.contains("userinfo_endpoint") && tokens.contains("access_token")) {
        const Json info = json_object(request(text_field(d, "userinfo_endpoint", "the discovery document"), p.ca_file, "GET",
                                              {{"Authorization", "Bearer " + text_field(tokens, "access_token", "the token answer")}}, ""), "the userinfo answer");
        if (text_field(info, "sub", "the userinfo answer") != text_field(out.claims, "sub", "the id token"))
            throw std::runtime_error("the userinfo answer is about another subject");
        const bool mail = out.claims.contains("email");  // an address and whether it is verified come from the same answer
        for (const auto& [k, v] : info.items())
            if (!out.claims.contains(k) && !(mail && k == "email_verified")) out.claims[k] = v;
    }
    out.next = r["next"].get<std::string>();
    return out;
}

namespace {

std::string text_of(const Json& o, const std::string& key) { return o.contains(key) && o[key].is_string() ? o[key].get<std::string>() : std::string(); }

// The verified identity as the shared admission takes it. The e-mail counts only when the provider says it is verified.
Outside identity_of(const Provider& p, const Answer& a) {
    const Json& c = a.claims;
    Outside who;
    who.source = p.name;
    who.subject = (p.kind == "github" ? std::string("github") : p.issuer) + " " + text_of(c, "sub");
    who.username = text_of(c, p.username_claim);
    who.first_name = text_of(c, "given_name");
    who.last_name = text_of(c, "family_name");
    if (c.contains("email_verified") && c["email_verified"] == true) who.email = text_of(c, "email");
    if (who.username.empty()) throw std::runtime_error("the id token has no " + p.username_claim);
    const Settings& s = settings();
    if (s.remote_auth_group_sync) {  // without sync the groups and administrator status stay as they are here
        who.make_groups = s.remote_auth_auto_create_groups;
        // Providers leave the claim out for someone in no group: that means none, else a removed administrator would stay one.
        // GitHub has no groups, and "_claim_names" says that there are too many to list: then nothing is changed.
        const bool listed = c.contains(p.groups_claim) && c[p.groups_claim].is_array();
        if (listed || (p.kind != "github" && !c.contains(p.groups_claim) && !c.contains("_claim_names"))) {
            std::vector<std::string> groups;
            for (const Json& g : listed ? c[p.groups_claim] : Json::array())
                if (g.is_string()) groups.push_back(g.get<std::string>());
            who.groups = groups;
            if (!s.remote_auth_superuser_groups.empty())
                who.superuser = std::ranges::any_of(groups, [&](const std::string& g) {
                    return std::ranges::find(s.remote_auth_superuser_groups, g) != s.remote_auth_superuser_groups.end();
                });
        }
    }
    if (!p.allowed_domains.empty()) {
        const auto at = who.email.rfind('@');
        std::string domain = at == std::string::npos ? std::string() : who.email.substr(at + 1);
        std::ranges::transform(domain, domain.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (domain.empty() || std::ranges::find(p.allowed_domains, domain) == p.allowed_domains.end())
            throw std::runtime_error("the e-mail address is not verified or its domain is not allowed");
    }
    return who;
}

// The name as it is, or with a short suffix when an account has it (compared without regard to case).
std::string free_name(Db& db, const std::string& name) {
    const std::string base = name.size() > 140 ? name.substr(0, 140) : name;
    for (int n = 1; n < 100; ++n) {
        const std::string candidate = n == 1 ? base : base + "-" + std::to_string(n);
        if (db.scalar("SELECT count(*) FROM users_user WHERE lower(username) = lower(?1)", {candidate}) == 0) return candidate;
    }
    throw std::runtime_error("no free name near " + base);
}

}  // namespace

std::int64_t admit_answer(Db& db, const Provider& p, const Answer& a) {
    Outside who = identity_of(p, a);
    who.by_name = false;  // only LDAP may link by name; here a same name is never an existing account
    who.create = settings().oidc_create_users;
    if (db.query("SELECT 1 FROM nbx_identity WHERE source = ?1 AND subject = ?2", {who.source, who.subject}).empty()) {
        // Not known yet: link an existing account only when the settings say so and exactly one account matches.
        const std::string mode = settings().sso_link_existing;
        std::vector<Json> match;
        if (mode == "username") match = db.query("SELECT id FROM users_user WHERE lower(username) = lower(?1)", {who.username});
        else if (mode == "email" && !who.email.empty()) match = db.query("SELECT id FROM users_user WHERE lower(email) = lower(?1)", {who.email});
        if (match.size() == 1) {
            const std::int64_t target = match[0]["id"].get<std::int64_t>();
            if (db.scalar("SELECT count(*) FROM nbx_identity WHERE user_id = ?1 AND source = ?2", {target, who.source}) != 0)
                throw std::runtime_error("the account is already linked to another identity of " + p.name);
            db.query("INSERT INTO nbx_identity (source, subject, user_id, created) VALUES (?1, ?2, ?3, datetime('now'))", {who.source, who.subject, target});
        } else {
            if (!settings().oidc_create_users) throw std::runtime_error("no account is linked and oidc_create_users is off");
            who.username = free_name(db, who.username);  // a same name is never an existing account
        }
    }
    const Admission in = admit(db, who);
    if (!in.refused.empty()) throw std::runtime_error(in.refused);
    return in.user;
}

}  // namespace nbx::sso
