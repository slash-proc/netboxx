#include "core/settings.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <set>

#include "core/ip.hpp"

namespace nbx {
namespace {

Settings current;
const std::chrono::time_zone* zone = nullptr;  // null for UTC

std::string trim(const std::string& s) {
    const auto a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::vector<std::string> words(const std::string& s) {
    std::vector<std::string> out(1);
    for (char c : s)
        if (c == ',' || c == ' ' || c == '\t') { if (!out.back().empty()) out.emplace_back(); }
        else out.back() += char(std::tolower(static_cast<unsigned char>(c)));
    if (out.back().empty()) out.pop_back();
    return out;
}

bool flag(const std::string& v) {
    const auto w = words(v);
    if (w.size() == 1 && (w[0] == "on" || w[0] == "true" || w[0] == "yes" || w[0] == "1")) return true;
    if (w.size() == 1 && (w[0] == "off" || w[0] == "false" || w[0] == "no" || w[0] == "0")) return false;
    throw std::runtime_error("must be on or off");
}

std::int64_t number(const std::string& v, std::int64_t low, std::int64_t high) {
    const bool digits = !v.empty() && v.size() < 12 && v.find_first_not_of("0123456789") == std::string::npos;
    const std::int64_t n = digits ? std::stoll(v) : -1;
    if (n < low || n > high) throw std::runtime_error(std::format("must be a whole number from {} to {}", low, high));
    return n;
}

// Names as given, separated by commas only: group names may have spaces.
std::vector<std::string> names(const std::string& s) {
    std::vector<std::string> out;
    for (size_t at = 0; at <= s.size();) {
        const auto comma = std::min(s.find(',', at), s.size());
        if (const std::string w = trim(s.substr(at, comma - at)); !w.empty()) out.push_back(w);
        at = comma + 1;
    }
    return out;
}

std::string ldap_uris(const std::string& v) {  // ldap:// or ldaps:// addresses, separated by commas or spaces
    for (size_t at = 0; at < v.size();) {
        const size_t cut = std::min(v.find_first_of(", ", at), v.size());
        const std::string u = v.substr(at, cut - at);
        if (!u.empty() && !u.starts_with("ldap://") && !u.starts_with("ldaps://")) throw std::runtime_error("must be ldap:// or ldaps:// addresses");
        at = cut + 1;
    }
    return v;
}
std::string ldap_user_pattern(const std::string& v) {
    if (v.find("%(user)s") == std::string::npos) throw std::runtime_error("must contain %(user)s");
    return v;
}
std::string ldap_group_kind(const std::string& v) {
    if (v != "groupOfNames" && v != "groupOfUniqueNames" && v != "posixGroup" && v != "nested") throw std::runtime_error("must be groupOfNames, groupOfUniqueNames, posixGroup or nested");
    return v;
}

void take(Settings& s, const std::string& name, const std::string& v) {
    if (name == "listen") {
        if (v.empty()) throw std::runtime_error("must be an address, such as 0.0.0.0 for all");
        s.listen = v;
    } else if (name == "port") s.port = int(number(v, 1, 65535));
    else if (name == "allowed_hosts") s.allowed_hosts = words(v);
    else if (name == "trusted_proxies") s.trusted_proxies = networks_of(v);
    else if (name == "https") s.https = flag(v);
    else if (name == "login_required") s.login_required = flag(v);
    else if (name == "login_timeout") s.login_timeout = number(v, 60, 10 * 365 * 86400LL);
    else if (name == "login_persistence") s.login_persistence = flag(v);
    else if (name == "exempt_view_permissions") s.exempt_view_permissions = words(v);
    else if (name == "max_upload") s.max_upload = number(v, 1, 1024);
    else if (name == "metrics") s.metrics = flag(v);
    else if (name == "scripts") s.scripts = flag(v);
    else if (name == "plugins") s.plugins = words(v);
    else if (name.starts_with("plugin_")) s.plugin_values[name] = v;  // plugins/plugin.cpp checks each one
    else if (name == "python") {
        if (v.empty()) throw std::runtime_error("must be the interpreter, such as python3");
        s.python = v;
    } else if (name == "script_time_limit") s.script_time_limit = int(number(v, 1, 86400));
    else if (name == "script_memory") s.script_memory = int(number(v, 64, 65536));
    else if (name == "private_feeds") s.private_feeds = flag(v);
    else if (name == "remote_auth") s.remote_auth = flag(v);
    else if (name == "remote_auth_header" || name == "remote_auth_group_header") {
        if (v.empty() || v.find_first_of(" \t:;,") != std::string::npos || std::ranges::any_of(v, [](unsigned char c) { return c < 33 || c > 126; }))
            throw std::runtime_error("must be the name of an HTTP header, such as Remote-User");
        std::string header = v;
        if (header.starts_with("HTTP_")) header.erase(0, 5), std::ranges::replace(header, '_', '-');  // as NetBox's configuration writes it
        (name == "remote_auth_header" ? s.remote_auth_header : s.remote_auth_group_header) = header;
    } else if (name == "remote_auth_trusted_proxies") s.remote_auth_trusted_proxies = networks_of(v);
    else if (name == "remote_auth_auto_create") s.remote_auth_auto_create = flag(v);
    else if (name == "remote_auth_default_groups") s.remote_auth_default_groups = names(v);
    else if (name == "remote_auth_group_separator") {
        if (v.size() != 1 || v[0] == ' ' || v[0] == '\t') throw std::runtime_error("must be one character, not a space");
        s.remote_auth_group_separator = v;
    } else if (name == "remote_auth_group_sync") s.remote_auth_group_sync = flag(v);
    else if (name == "remote_auth_auto_create_groups") s.remote_auth_auto_create_groups = flag(v);
    else if (name == "remote_auth_superuser_groups") s.remote_auth_superuser_groups = names(v);
    else if (name == "remote_auth_superusers") s.remote_auth_superusers = names(v);
    else if (name == "remote_auth_default_permissions") s.remote_auth_default_permissions = v;
    else if (name == "time_zone") {
        try { if (v != "UTC") std::chrono::locate_zone(v); } catch (const std::exception&) { throw std::runtime_error("there is no time zone " + v); }
        s.time_zone = v;
    } else if (name == "public_url") {
        if (!v.starts_with("https://") && !v.starts_with("http://")) throw std::runtime_error("must start with https:// or http://");
        s.public_url = v.ends_with('/') ? v.substr(0, v.size() - 1) : v;
    }
    else if (name == "ldap_uri") s.ldap_uri = ldap_uris(v);
    else if (name == "ldap_user_filter") s.ldap_user_filter = ldap_user_pattern(v);
    else if (name == "ldap_user_dn_template") s.ldap_user_dn_template = ldap_user_pattern(v);
    else if (name == "ldap_group_type") s.ldap_group_type = ldap_group_kind(v);
    else if (name == "ldap_start_tls") s.ldap_start_tls = flag(v);
    else if (name == "ldap_ignore_certificate") s.ldap_ignore_certificate = flag(v);
    else if (name == "ldap_allow_plain") s.ldap_allow_plain = flag(v);
    else if (name == "ldap_mirror_groups") s.ldap_mirror_groups = flag(v);
    else if (name == "ldap_create_users") s.ldap_create_users = flag(v);
    else if (name == "ldap_ca_file") s.ldap_ca_file = v;
    else if (name == "ldap_bind_dn") s.ldap_bind_dn = v;
    else if (name == "ldap_bind_password") s.ldap_bind_password = v;
    else if (name == "ldap_user_search_base") s.ldap_user_search_base = v;
    else if (name == "ldap_user_dn_template") s.ldap_user_dn_template = v;
    else if (name == "ldap_attributes") s.ldap_attributes = v;
    else if (name == "ldap_group_search_base") s.ldap_group_search_base = v;
    else if (name == "ldap_group_filter") s.ldap_group_filter = v.empty() ? v : ldap_user_pattern(v);  // without the user it would find every group
    else if (name == "ldap_require_group") s.ldap_require_group = v;
    else if (name == "ldap_active_group") s.ldap_active_group = v;
    else if (name == "ldap_superuser_group") s.ldap_superuser_group = v;
    else if (name == "oidc_create_users") s.oidc_create_users = flag(v);
    else if (name == "login_form_hidden") s.login_form_hidden = flag(v);
    else if (name == "sso_link_existing") {
        if (v != "off" && v != "username" && v != "email") throw std::runtime_error("must be off, username or email");
        s.sso_link_existing = v;
    } else if (name.starts_with("sso_")) s.sso[name] = v;  // web/sso.cpp checks each one
    else throw std::runtime_error("is not a setting");
}

std::string text_of(std::int64_t us, const char* offset, int seconds_east) {
    std::string t = time_text(us + seconds_east * 1000000LL);
    t.pop_back();
    if (t.ends_with(".000000")) t.resize(t.size() - 7);
    return t + offset;
}

std::int64_t microseconds_of(const std::string& stored) {
    std::tm t{};
    if (!strptime(stored.c_str(), "%Y-%m-%dT%H:%M:%S", &t)) return 0;
    const auto dot = stored.find('.');
    return std::int64_t(timegm(&t)) * 1000000 + (dot == std::string::npos ? 0 : std::atoll(stored.substr(dot + 1, 6).c_str()));
}

int east_of(std::int64_t us) { return int(zone->get_info(std::chrono::sys_seconds(std::chrono::seconds(us / 1000000))).offset.count()); }

}  // namespace

std::span<const SettingInfo> server_settings() {
    static constexpr SettingInfo all[]{
        {"listen", "127.0.0.1", "Address to listen on; 0.0.0.0 or :: for all"},
        {"port", "8001", ""},
        {"allowed_hosts", "", "Names people use for this server, besides localhost; * for any, .example.com for all below it"},
        {"trusted_proxies", "", "Addresses or networks of reverse proxies whose X-Forwarded-For, -Host and -Proto count"},
        {"https", "off", "People reach this through a proxy that speaks https"},
        {"login_required", "on", "Off lets anyone see what exempt_view_permissions lists"},
        {"login_timeout", "1209600", "Seconds until people must sign in again"},
        {"login_persistence", "off", "Every visit starts that time anew"},
        {"exempt_view_permissions", "", "Types everyone may see, such as dcim.site; * for all but accounts"},
        {"max_upload", "16", "Largest request, in MiB"},
        {"metrics", "off", "Prometheus metrics at /metrics, without login; off answers 404"},
        {"plugins", "", "Plugins to load, by name, from <database>.plugins/ or those that come with the program; their own settings are plugin_NAME_KEY"},
        {"scripts", "off", "Custom scripts may run; whoever may upload one runs code as this server's user"},
        {"python", "python3", "Interpreter for custom scripts"},
        {"script_time_limit", "300", "Seconds a script may run before it is stopped"},
        {"script_memory", "1024", "MB a script may use"},
        {"private_feeds", "off", "News feeds and S3 sources may use this computer and internal networks; everyone with an account can then reach those"},
        {"remote_auth", "off", "A reverse proxy names the signed-in user in remote_auth_header; only from remote_auth_trusted_proxies"},
        {"remote_auth_header", "Remote-User", "HTTP header that carries the user name, as the proxy sends it"},
        {"remote_auth_trusted_proxies", "127.0.0.1, ::1", "Addresses or networks that may send the user header; judged by the address that connected"},
        {"remote_auth_auto_create", "off", "Create an account for a name the proxy sends that does not exist yet"},
        {"remote_auth_default_groups", "", "Groups given to new accounts from the proxy, separated by commas"},
        {"remote_auth_group_header", "Remote-User-Group", "HTTP header that carries the groups of the user"},
        {"remote_auth_group_separator", "|", "Separates the groups in remote_auth_group_header, for example a comma"},
        {"remote_auth_group_sync", "off", "The groups in the header replace the account's groups; with superuser groups, also administrator status"},
        {"remote_auth_auto_create_groups", "off", "Create a group for a name in the header that does not exist yet"},
        {"remote_auth_superuser_groups", "", "Members of these groups are administrators; needs remote_auth_group_sync"},
        {"remote_auth_superusers", "", "Accounts with these names are administrators, whatever the source; separated by commas"},
        {"remote_auth_default_permissions", "", "Permissions for new accounts from outside, e.g. dcim.view_site, dcim.add_site; for new accounts when group sync is off"},
        {"ldap_uri", "", "LDAP servers, ldaps://host or ldap://host, tried in order; empty turns LDAP off"},
        {"ldap_start_tls", "off", "Upgrade an ldap:// connection with StartTLS before anything is sent"},
        {"ldap_ca_file", "", "Certificate authority file for the LDAP server; empty uses the system certificates"},
        {"ldap_ignore_certificate", "off", "Do not check the LDAP server certificate (logged as a warning)"},
        {"ldap_allow_plain", "off", "Allow ldap:// without TLS to a server other than this computer: passwords are sent in clear"},
        {"ldap_bind_dn", "", "Account used to search for users and groups; empty searches anonymously"},
        {"ldap_bind_password", "", "Password of ldap_bind_dn; never shown"},
        {"ldap_user_search_base", "", "Where users are searched, e.g. ou=people,dc=example,dc=org"},
        {"ldap_user_filter", "(uid=%(user)s)", "Finds the user by name; %(user)s is the name, escaped. (sAMAccountName=%(user)s) for Active Directory"},
        {"ldap_user_dn_template", "", "Builds the user DN without a search, e.g. uid=%(user)s,ou=people,dc=example,dc=org"},
        {"ldap_attributes", "first_name=givenName, last_name=sn, email=mail", "Which LDAP attributes fill first name, last name and email"},
        {"ldap_group_search_base", "", "Where groups are searched; needed for group rules"},
        {"ldap_group_filter", "", "Finds the groups of a user, e.g. (&(objectClass=groupOfNames)(member=%(user)s)); empty uses the one for ldap_group_type"},
        {"ldap_group_type", "groupOfNames", "groupOfNames, groupOfUniqueNames, posixGroup or nested (groups in groups)"},
        {"ldap_require_group", "", "Only members of the group with this name (cn) may sign in"},
        {"ldap_mirror_groups", "off", "The LDAP groups of a user replace its NetBox groups; missing groups are created"},
        {"ldap_active_group", "", "Only members of the group with this name (cn) are active accounts"},
        {"ldap_superuser_group", "", "Members of the group with this name (cn) are administrators"},
        {"ldap_create_users", "on", "Create an account for an LDAP user that has none"},
        {"time_zone", "UTC", "Such as Europe/Paris"},
    };
    return all;
}

bool Settings::exempt(string_view type) const {
    static const std::set<string_view> accounts{"core.configrevision", "users.group", "users.objectpermission", "users.token", "users.user"};  // never by "*"
    return std::ranges::any_of(exempt_view_permissions, [&](const std::string& x) { return x == type || (x == "*" && !accounts.contains(type)); });
}

Settings read_settings(const std::string& database, const std::string& given) {
    Settings s;
    s.remote_auth_trusted_proxies = networks_of("127.0.0.1, ::1");
    std::map<std::string, std::pair<std::string, std::string>> set;  // name -> value, where from
    const auto apply = [&](const std::string& name, const std::string& value, const std::string& from) {
        try { take(s, name, value); } catch (const std::exception& why) { throw std::runtime_error(from + ": " + name + " " + why.what()); }
        set[name] = {value, from};
    };
    s.file = !given.empty() ? given : std::filesystem::exists(database + ".conf") ? database + ".conf" : "";
    if (!s.file.empty()) {
        std::ifstream in(s.file);
        if (!in) throw std::runtime_error("cannot read " + s.file);
        int n = 0;
        for (std::string line; std::getline(in, line);) {
            ++n;
            if (line = trim(line); line.empty() || line[0] == '#') continue;
            const auto is = line.find('=');
            const std::string from = std::format("{}, line {}", s.file, n);
            if (is == std::string::npos) throw std::runtime_error(from + ": expected name = value");
            apply(trim(line.substr(0, is)), trim(line.substr(is + 1)), from);
        }
    }
    for (const SettingInfo& x : server_settings()) {
        std::string variable = "NBX_" + std::string(x.name);
        std::ranges::transform(variable, variable.begin(), [](unsigned char c) { return char(std::toupper(c)); });
        if (const char* v = std::getenv(variable.c_str())) apply(x.name, trim(v), variable);
    }
    for (const SettingInfo& x : server_settings()) {
        const auto at = set.find(x.name);
        const bool secret = std::string_view(x.name) == "ldap_bind_password";
        const std::string value = secret ? (at == set.end() ? "" : "(set)") : at == set.end() ? x.usual : at->second.first;
        s.shown.push_back({{"name", x.name}, {"value", value}, {"from", at == set.end() ? "" : at->second.second}});
    }
    for (const auto& [name, given] : set)
        if (name.starts_with("plugin_")) s.shown.push_back({{"name", name}, {"value", given.first}, {"from", given.second}});
        else if (name.starts_with("sso_")) s.shown.push_back({{"name", name}, {"value", name.ends_with("_client_secret") ? "(set)" : given.first}, {"from", given.second}});
    return s;
}

const Settings& settings() { return current; }

// Names and aliases the time zone database knows (Africa/Asmera too); the choices show only the usual names.
bool known_time_zone(const std::string& name) {
    try {
        return !name.empty() && std::chrono::locate_zone(name) != nullptr;
    } catch (const std::runtime_error&) {
        return false;
    }
}
void use_settings(Settings s) {
    zone = s.time_zone == "UTC" ? nullptr : std::chrono::locate_zone(s.time_zone);
    current = std::move(s);
}

std::vector<Json> networks_of(const std::string& text) {
    std::vector<Json> out;
    for (const auto& w : words(text)) {
        const auto net = ip_parse(w);
        if (!net) throw std::runtime_error(w + " is not an address or network");
        out.push_back(*net);
    }
    return out;
}

bool in_networks(const std::vector<Json>& networks, const std::string& address) {
    const auto from = ip_parse(address.starts_with("::ffff:") && address.contains('.') ? address.substr(7) : address);
    return from && std::ranges::any_of(networks, [&](const Json& net) {
        const IpRange r = ip_range(net);
        return from->get_binary() >= r.first.get_binary() && from->get_binary() <= r.last.get_binary();
    });
}

std::string time_for_api(const std::string& stored) {
    if (!zone) return stored.ends_with(".000000Z") ? stored.substr(0, stored.size() - 8) + "Z" : stored;
    const std::int64_t us = microseconds_of(stored);
    const int east = east_of(us), minutes = std::abs(east) / 60;
    return text_of(us, std::format("{}{:02}:{:02}", east < 0 ? '-' : '+', minutes / 60, minutes % 60).c_str(), east);
}

std::string time_for_people(const std::string& stored) {
    std::string t = zone ? time_for_api(stored) : stored;
    t.resize(std::min<size_t>(t.size(), 16));
    std::ranges::replace(t, 'T', ' ');
    return t;
}

std::int64_t from_local(std::int64_t us) {
    if (!zone) return us;
    const auto local = std::chrono::local_seconds(std::chrono::floor<std::chrono::seconds>(std::chrono::microseconds(us)));
    const auto utc = zone->to_sys(local, std::chrono::choose::earliest);
    return us + (utc.time_since_epoch() - local.time_since_epoch()).count() * 1000000;
}

}  // namespace nbx
