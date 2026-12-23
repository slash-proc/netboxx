// Accounts for identities from outside: the parts the reverse proxy, LDAP and OpenID Connect share.
#include "core/outside.hpp"

#include <algorithm>
#include <print>
#include <sstream>

#include "core/auth.hpp"
#include "core/settings.hpp"

namespace nbx {
namespace {
bool clean(const std::string& text, size_t max) {
    return text.size() <= max && !std::ranges::any_of(text, [](unsigned char c) { return c < 32 || c == 127; });
}

std::vector<std::int64_t> groups_of(Db& db, std::int64_t user) {
    std::vector<std::int64_t> have;
    for (const Json& row : db.query("SELECT group_id FROM users_user_groups WHERE user_id = ?1 ORDER BY group_id", {user})) have.push_back(row["group_id"]);
    return have;
}

// remote_auth_default_permissions: "dcim.view_site, dcim.add_site" gives one object permission per entry, as NetBox does. Unknown names are logged and skipped.
void grant_defaults(Db& db, std::int64_t user) {
    std::istringstream in(settings().remote_auth_default_permissions);
    for (std::string name; std::getline(in, name, ',');) {
        name.erase(0, name.find_first_not_of(' '));
        name.erase(name.find_last_not_of(' ') + 1);
        if (name.empty()) continue;
        const size_t dot = name.find('.'), under = dot == std::string::npos ? std::string::npos : name.find('_', dot);
        const auto type = under == std::string::npos ? std::vector<Json>{}
                                                     : db.query("SELECT id FROM django_content_type WHERE app_label = ?1 AND model = ?2", {name.substr(0, dot), name.substr(under + 1)});
        if (type.empty()) {
            std::println(stderr, "default permission {} is not a permission of this server; skipped", name);
            continue;
        }
        const std::int64_t perm = db.insert("users_objectpermission", {{"name", name}, {"description", ""}, {"enabled", 1},
                                                                       {"actions", Json(std::vector<std::string>{name.substr(dot + 1, under - dot - 1)}).dump()}, {"constraints", Json()}});
        db.insert("users_objectpermission_object_types", {{"objectpermission_id", perm}, {"contenttype_id", type[0]["id"]}});
        db.insert("users_user_object_permissions", {{"user_id", user}, {"objectpermission_id", perm}});
    }
}
}  // namespace

Admission admit(Db& db, const Outside& who) {
    const Settings& s = settings();
    const auto refuse = [](std::string why) { return Admission{0, std::move(why)}; };
    if (who.source.empty() || who.username.empty() || !clean(who.username, 150) || !clean(who.subject, 1000) || !clean(who.first_name, 150) ||
        !clean(who.last_name, 150) || !clean(who.email, 254))
        return refuse("a name is empty, too long or has control characters");
    if (who.groups)
        for (const std::string& g : *who.groups)
            if (g.empty() || !clean(g, 150)) return refuse("a group name is empty, too long or has control characters");
    const bool proxy = who.source == "proxy";
    const bool make_groups = who.make_groups;

    // Found by the subject when there is one; a name alone links only an account that no source has claimed and that has no usable password.
    const std::string select = "SELECT id, is_active, is_superuser, password, first_name, last_name, email FROM users_user WHERE ";
    std::vector<Json> rows;
    if (!who.subject.empty()) {
        const auto link = db.query("SELECT user_id FROM nbx_identity WHERE source = ?1 AND subject = ?2", {who.source, who.subject});
        if (!link.empty()) rows = db.query(select + "id = ?1", {link[0]["user_id"]});
        else {
            rows = db.query(select + "username = ?1 COLLATE NOCASE ORDER BY username = ?1 DESC", {who.username});
            if (!rows.empty()) {
                if (!who.by_name) return refuse("name taken");
                // The same source may claim the account again (its subject changed, e.g. the entry moved); another source may not.
                const bool other = db.scalar("SELECT count(*) FROM nbx_identity WHERE user_id = ?1 AND source <> ?2", {rows[0]["id"], who.source}) != 0;
                if (other || rows[0]["password"].get<std::string>().rfind('!', 0) != 0)
                    return refuse("a local account with this name is not linked to " + who.source);
            }
        }
    } else rows = db.query(select + "username = ?1 COLLATE NOCASE ORDER BY username = ?1 DESC", {who.username});

    if (!rows.empty() && rows[0]["is_active"] != 1) return refuse("account is inactive");
    if (rows.empty() && !who.create) return refuse("no account has this name and creating accounts is off");
    if (who.active && !*who.active) return refuse("the source says the account is not active");

    // Administrator status: explicit from the source; from the proxy's superuser groups only when it syncs groups.
    std::optional<bool> admin = who.superuser;
    if (!admin && proxy && s.remote_auth_group_sync && std::ranges::find(s.remote_auth_superusers, who.username) != s.remote_auth_superusers.end()) admin = true;
    if (!admin && proxy && who.groups && s.remote_auth_group_sync && !s.remote_auth_superuser_groups.empty())
        admin = std::ranges::any_of(*who.groups, [&](const std::string& g) {
            return std::ranges::find(s.remote_auth_superuser_groups, g) != s.remote_auth_superuser_groups.end();
        });

    // Read-only check first: a change is the only reason to take the database's write lock.
    const std::int64_t existing = rows.empty() ? 0 : rows[0]["id"].get<std::int64_t>();
    bool changed = rows.empty();
    std::vector<std::int64_t> ids;  // groups that exist, as wanted
    if (who.groups) {
        for (const std::string& g : *who.groups) {
            const auto found = db.query("SELECT id FROM users_group WHERE name = ?1", {g});
            if (!found.empty()) ids.push_back(found[0]["id"]);
            else if (make_groups) changed = true;
            else std::println(stderr, "group {} from {} does not exist", g, who.source);
        }
        std::ranges::sort(ids);
        if (!changed && ids != groups_of(db, existing)) changed = true;
    }
    if (!changed && admin && (rows[0]["is_superuser"] == 1) != *admin) changed = true;
    if (!changed && !who.first_name.empty() && who.first_name != rows[0]["first_name"].get<std::string>()) changed = true;
    if (!changed && !who.last_name.empty() && who.last_name != rows[0]["last_name"].get<std::string>()) changed = true;
    if (!changed && !who.email.empty() && who.email != rows[0]["email"].get<std::string>()) changed = true;
    if (!changed && !who.subject.empty()) {
        const auto link = db.query("SELECT user_id FROM nbx_identity WHERE source = ?1 AND subject = ?2", {who.source, who.subject});
        if (link.empty()) changed = true;
        else if (link[0]["user_id"].get<std::int64_t>() != existing) changed = true;
    }
    if (!changed) return {existing, ""};

    Transaction t(db);
    std::int64_t user = existing;
    if (rows.empty()) {
        // A password nobody can type: such accounts sign in only through their source.
        user = db.insert("users_user", {{"password", "!" + random_text(40)}, {"is_superuser", 0}, {"username", who.username}, {"first_name", ""},
                                        {"last_name", ""}, {"email", ""}, {"is_active", 1}, {"date_joined", now_text()}});
        db.insert("users_userconfig", {{"user_id", user}, {"data", "{}"}});
        for (const std::string& g : s.remote_auth_default_groups)
                for (const Json& row : db.query("SELECT id FROM users_group WHERE name = ?1", {g}))
                    db.insert("users_user_groups", {{"user_id", user}, {"group_id", row["id"]}});
        if (!s.remote_auth_group_sync) grant_defaults(db, user);  // with group sync the groups decide
    }
    if (who.groups) {
        std::vector<std::int64_t> wanted;
        for (const std::string& g : *who.groups) {
            auto found = db.query("SELECT id FROM users_group WHERE name = ?1", {g});
            if (found.empty() && make_groups) found.push_back({{"id", db.insert("users_group", {{"name", g}, {"description", ""}})}});
            if (!found.empty()) wanted.push_back(found[0]["id"]);
        }
        std::ranges::sort(wanted);
        if (wanted != groups_of(db, user)) {
            db.query("DELETE FROM users_user_groups WHERE user_id = ?1", {user});
            for (const std::int64_t g : wanted) db.insert("users_user_groups", {{"user_id", user}, {"group_id", g}});
        }
    }
    if (admin && (db.scalar("SELECT is_superuser FROM users_user WHERE id = ?1", {user}) == 1) != *admin)
        db.query("UPDATE users_user SET is_superuser = ?1 WHERE id = ?2", {int(*admin), user});
    if (!who.first_name.empty() || !who.last_name.empty() || !who.email.empty())
        db.query("UPDATE users_user SET first_name = CASE WHEN ?1 = '' THEN first_name ELSE ?1 END, last_name = CASE WHEN ?2 = '' THEN last_name ELSE ?2 END, "
                 "email = CASE WHEN ?3 = '' THEN email ELSE ?3 END WHERE id = ?4",
                 {who.first_name, who.last_name, who.email, user});
    if (!who.subject.empty()) {
        // The link is kept as it is; its last login is written once a day at most.
        const auto link = db.query("SELECT user_id, last_login FROM nbx_identity WHERE source = ?1 AND subject = ?2", {who.source, who.subject});
        const std::string now = now_text();
        if (link.empty()) {
            db.query("DELETE FROM nbx_identity WHERE source = ?1 AND user_id = ?2", {who.source, user});
            db.insert("nbx_identity", {{"source", who.source}, {"subject", who.subject}, {"user_id", user}, {"created", now}, {"last_login", now}});
        }
        else if (!link[0]["last_login"].is_string() || link[0]["last_login"].get<std::string>().substr(0, 10) != now.substr(0, 10))
            db.query("UPDATE nbx_identity SET last_login = ?1 WHERE source = ?2 AND subject = ?3", {now, who.source, who.subject});
    }
    t.commit();
    return {user, ""};
}

}  // namespace nbx
