// Accounts from outside sources: creation, linking by subject, refusals, groups and administrator status.
#include <filesystem>

#include "core/auth.hpp"
#include "core/catalog.hpp"
#include "core/outside.hpp"
#include "core/settings.hpp"
#include "core/setup.hpp"
#include "check.hpp"

using namespace nbx;

int main(int, char** argv) {
    const std::string root = argv[1], file = (std::filesystem::temp_directory_path() / ("nbx-outside-" + random_text(8) + ".sqlite")).string();
    create_database(file, root, "admin", "Correct-Horse-1");
    Db db(file, Db::Mode::ReadWrite);
    Settings s;
    use_settings(s);
    const auto count = [&](const std::string& sql) { return db.scalar(sql).get<std::int64_t>(); };

    const Outside alice{"ldap", "uid=alice,dc=example", "alice", "Alice", "Liddell", "alice@example.com"};
    const Admission first = admit(db, alice);
    yes(first.user > 0 && first.refused.empty(), "a new account from LDAP");
    yes(admit(db, alice).user == first.user, "the same entry gets the same account");
    yes(count("SELECT count(*) FROM users_user WHERE username = 'alice'") == 1, "one account for the name");
    yes(count("SELECT count(*) FROM nbx_identity") == 1, "the identity is recorded");
    yes(db.scalar("SELECT password FROM users_user WHERE username = 'alice'").get<std::string>().rfind('!', 0) == 0, "no password can be typed for it");

    Outside bad = alice;
    bad.username = std::string("a\x01", 2);
    yes(!admit(db, bad).refused.empty(), "a control character in the name is refused");
    bad.username = std::string(151, 'b');
    yes(!admit(db, bad).refused.empty(), "a name over 150 characters is refused");
    yes(count("SELECT count(*) FROM users_user") == 2, "nothing is created for a refused name");

    db.query("UPDATE users_user SET is_active = 0 WHERE username = 'alice'");
    yes(admit(db, alice).refused == "account is inactive", "an inactive account is never let in");
    db.query("UPDATE users_user SET is_active = 1 WHERE username = 'alice'");

    db.query("UPDATE users_user SET username = 'renamed' WHERE username = 'alice'");
    yes(admit(db, alice).user == first.user, "the subject finds the account after a rename");
    yes(count("SELECT count(*) FROM users_user") == 2, "no second account after a rename");

    db.insert("users_user", {{"password", hash_password("Correct-Horse-2")}, {"is_superuser", 0}, {"username", "carol"}, {"first_name", ""},
                             {"last_name", ""}, {"email", ""}, {"is_active", 1}, {"date_joined", now_text()}});
    const Outside carol{"ldap", "uid=carol,dc=example", "carol", "", "", ""};
    yes(!admit(db, carol).refused.empty(), "a local password account is not taken over");
    yes(count("SELECT count(*) FROM nbx_identity WHERE subject = 'uid=carol,dc=example'") == 0, "and no link is made to it");

    db.insert("users_group", {{"name", "staff"}, {"description", ""}});
    Outside staffer = alice;
    staffer.groups = std::vector<std::string>{"staff", "nosuch"};
    staffer.superuser = true;
    yes(admit(db, staffer).user == first.user, "groups and administrator status are applied");
    const std::string id = std::to_string(first.user);
    yes(count("SELECT count(*) FROM users_user_groups WHERE user_id = " + id) == 1, "the group that exists, and not the unknown one");
    yes(count("SELECT is_superuser FROM users_user WHERE id = " + id) == 1, "administrator when the source says so");
    staffer.superuser = false;
    admit(db, staffer);
    yes(count("SELECT is_superuser FROM users_user WHERE id = " + id) == 0, "administrator taken away again");

    Outside proxied{"proxy", "", "dave", "", "", ""};
    proxied.create = false;
    yes(admit(db, proxied).refused == "no account has this name and creating accounts is off", "proxy names are not created by default");
    proxied.create = true;
    yes(admit(db, proxied).user > 0, "a proxy name is created when that is allowed");

    // remote_auth_superusers counts only for the proxy with group sync: a keycloak "boss" with no account is an ordinary account.
    s.remote_auth_superusers = {"boss"};
    s.remote_auth_group_sync = true;
    use_settings(s);
    Outside kc_boss;
    kc_boss.source = "keycloak";
    kc_boss.subject = "https://kc.example/realms/r sub-0";
    kc_boss.username = "boss";
    const std::int64_t kc_boss_id = admit(db, kc_boss).user;
    yes(kc_boss_id > 0 && count("SELECT is_superuser FROM users_user WHERE id = " + std::to_string(kc_boss_id)) == 0, "a keycloak name in the superuser list is an ordinary account");
    for (const char* table : {"users_userconfig", "users_user_groups", "nbx_identity"})
        db.query(std::string("DELETE FROM ") + table + " WHERE user_id IN (SELECT id FROM users_user WHERE username = 'boss')");
    db.query("DELETE FROM users_user WHERE username = 'boss'");
    s.remote_auth_superusers = {};
    use_settings(s);

    // Two accounts whose names differ only in case: the proxy's exact name takes the exact account.
    for (const char* name : {"Bob", "bob"})
        db.insert("users_user", {{"password", "!" + random_text(40)}, {"is_superuser", 0}, {"username", name}, {"first_name", ""},
                                 {"last_name", ""}, {"email", ""}, {"is_active", 1}, {"date_joined", now_text()}});
    Outside bob_proxy{"proxy", "", "bob", "", "", ""};
    yes(admit(db, bob_proxy).user == count("SELECT id FROM users_user WHERE username = 'bob'"), "the exact name wins over another case");

    // A name made by the proxy cannot be taken over from another source; LDAP may link it only with by_name.
    Outside boss_proxy;
    boss_proxy.source = "proxy";
    boss_proxy.username = "boss";
    boss_proxy.superuser = true;
    const std::int64_t boss_id = admit(db, boss_proxy).user;
    yes(boss_id > 0, "the proxy makes an administrator");
    Outside impostor;
    impostor.source = "keycloak";
    impostor.subject = "https://kc.example/realms/r sub-1";
    impostor.username = "boss";
    yes(admit(db, impostor).refused == "name taken", "another source cannot take over a name");
    yes(count("SELECT is_superuser FROM users_user WHERE username = 'boss'") == 1 && count("SELECT count(*) FROM nbx_identity WHERE user_id = " + std::to_string(boss_id)) == 0,
        "and nothing changed");
    Outside ldap_boss;
    ldap_boss.source = "ldap";
    ldap_boss.subject = "uid=boss,dc=example";
    ldap_boss.username = "boss";
    ldap_boss.by_name = true;
    yes(admit(db, ldap_boss).user == boss_id, "with by_name, LDAP links an unclaimed account of that name");

    // New accounts from outside get the default groups; create off makes none.
    s.remote_auth_default_groups = {"staff"};
    use_settings(s);
    Outside newbie;
    newbie.source = "keycloak";
    newbie.subject = "https://kc.example/realms/r sub-2";
    newbie.username = "newbie";
    const std::int64_t newbie_id = admit(db, newbie).user;
    yes(newbie_id > 0 && count("SELECT count(*) FROM users_user_groups WHERE user_id = " + std::to_string(newbie_id)) == 1, "default groups for a new account from outside");
    newbie.subject = "https://kc.example/realms/r sub-3";
    newbie.username = "nobody";
    newbie.create = false;
    yes(admit(db, newbie).refused == "no account has this name and creating accounts is off", "create off makes no account");

    // Default permissions apply to a new account when group sync is off: it may view a site and may not delete one.
    s.remote_auth_group_sync = false;
    s.remote_auth_default_permissions = "dcim.view_site, dcim.add_site, dcim.view_nosuch";
    use_settings(s);
    Outside visitor{"keycloak", "https://kc.example/realms/r sub-5", "visitor", "", "", ""};
    const std::int64_t visitor_id = admit(db, visitor).user;
    const Catalog cat(root + "/spec/connections.json", db);
    const User v = User::load(db, cat, visitor_id);
    yes(v.can("view", cat.at("dcim.site")) && !v.can("delete", cat.at("dcim.site")), "a new account may view a site and may not delete one");

    for (const char* table : {"users_userconfig", "users_user_groups"})
        db.query(std::string("DELETE FROM ") + table + " WHERE user_id IN (SELECT id FROM users_user WHERE username = 'renamed')");
    db.query("DELETE FROM users_user WHERE username = 'renamed'");
    yes(count("SELECT count(*) FROM nbx_identity WHERE subject = 'uid=alice,dc=example'") == 0, "the identity goes with its account");
    for (const char* tail : {"", "-wal", "-shm", ".pepper"}) std::filesystem::remove(file + tail);
    return report();
}
