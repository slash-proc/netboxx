// What is decided when the server starts, as opposed to the settings kept in the database (core/config.hpp): where it listens, who
// is let in, how long. Read from a small file of "name = value" lines and from environment variables.
#pragma once
#include <map>
#include <span>
#include <string>
#include <vector>

#include "core/db.hpp"

namespace nbx {

struct Settings {
    std::string listen = "127.0.0.1";
    int port = 8001;
    std::vector<std::string> allowed_hosts;    // besides localhost: names people use to reach this server; "*" is any, ".x.org" all below it
    std::vector<Json> trusted_proxies;         // networks whose X-Forwarded headers count
    bool https = false;                        // people reach this through a proxy that speaks https
    bool login_required = true;
    std::int64_t login_timeout = 14 * 86400;   // seconds
    bool login_persistence = false;            // every request starts the time anew
    std::vector<std::string> exempt_view_permissions;  // "dcim.site", or "*" for all but accounts
    std::int64_t max_upload = 16;              // MiB per request
    bool metrics = false;                      // /metrics answers Prometheus, to anyone who can reach this server
    bool private_feeds = false;                // news feeds and S3 sources may use this computer and internal networks
    bool remote_auth = false;                  // a reverse proxy names the signed-in user in a header
    std::string remote_auth_header = "Remote-User";
    std::vector<Json> remote_auth_trusted_proxies;  // only these addresses may send that header: 127.0.0.1 and ::1
    bool remote_auth_auto_create = false;      // unknown names get an account
    std::vector<std::string> remote_auth_default_groups;  // given to new accounts from the proxy
    std::string remote_auth_group_header = "Remote-User-Group";
    std::string remote_auth_group_separator = "|";
    bool remote_auth_group_sync = false;       // the groups in that header replace the account's groups
    bool remote_auth_auto_create_groups = false;
    std::vector<std::string> remote_auth_superuser_groups;  // with group sync: members are administrators
    std::vector<std::string> remote_auth_superusers;        // accounts with these names are administrators, whatever the source
    std::string remote_auth_default_permissions;            // for new accounts from outside, e.g. "dcim.view_site, dcim.add_site"; for new accounts when group sync is off
    std::string ldap_uri;                    // ldaps://host, ldap://host, several separated by commas; empty: LDAP is off
    bool ldap_start_tls = false;
    bool ldap_ignore_certificate = false;
    bool ldap_allow_plain = false;
    bool ldap_mirror_groups = false;
    bool ldap_create_users = true;
    std::string ldap_user_filter = "(uid=%(user)s)";
    std::string ldap_ca_file = "";
    std::string ldap_bind_dn = "";
    std::string ldap_bind_password = "";
    std::string ldap_user_search_base = "";
    std::string ldap_user_dn_template = "";
    std::string ldap_attributes = "first_name=givenName, last_name=sn, email=mail";
    std::string ldap_group_search_base = "";
    std::string ldap_group_filter = "";
    std::string ldap_group_type = "groupOfNames";
    std::string ldap_require_group = "";
    std::string ldap_active_group = "";
    std::string ldap_superuser_group = "";
    std::string time_zone = "UTC";
    std::map<std::string, std::string> sso;    // sso_NAME_... as given; checked by web/sso.cpp
    bool oidc_create_users = true;             // an identity provider's user without an account gets one
    std::string sso_link_existing = "off";     // off, username or email: an existing account may be linked
    std::vector<std::string> plugins;          // names of the plugins to load, in this order
    std::map<std::string, std::string> plugin_values;  // plugin_NAME_KEY as given; checked by plugins/plugin.cpp
    bool scripts = false;                      // custom scripts may run; whoever may upload one runs code as this server's user
    std::string python = "python3";            // the interpreter for custom scripts
    int script_time_limit = 300;               // seconds a script may run
    int script_memory = 1024;                  // MB a script may use
    bool login_form_hidden = false;            // the password form is not shown; ?local=1 still shows it
    std::string public_url;                    // how people reach this server, e.g. https://nbx.example.org; return addresses are built from it

    std::string file;                          // where it was read from, or ""
    Json shown = Json::array();                // {"name", "value", "from"}: what is not at its default and why

    bool exempt(string_view type) const;       // everyone may see these, signed in or not
};

struct SettingInfo { const char *name, *usual, *help; };
std::span<const SettingInfo> server_settings();

// Defaults, then the file, then NBX_LISTEN and so on. Without a file given, "<database>.conf" is used if there is one.
// Throws std::runtime_error naming what is wrong.
Settings read_settings(const std::string& database, const std::string& file = {});

const Settings& settings();      // of this process
void use_settings(Settings s);   // before any thread starts
bool known_time_zone(const std::string& name);  // a zone or an alias of the time zone database

bool in_networks(const std::vector<Json>& networks, const std::string& address);
std::vector<Json> networks_of(const std::string& text);  // "10.0.0.0/8, ::1"; throws naming the bad one

// Times are stored in UTC and shown in the server's time zone.
std::string time_for_api(const std::string& stored);     // 2026-12-22T09:05:00-05:00
std::string time_for_people(const std::string& stored);  // 2026-12-22 09:05
std::int64_t from_local(std::int64_t microseconds);      // of a time given without a zone

}  // namespace nbx
