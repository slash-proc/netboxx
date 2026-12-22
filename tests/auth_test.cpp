// Accounts, sessions, tokens, permissions and versioned settings on a new, empty database.
#include <filesystem>

#include "core/auth.hpp"
#include "core/config.hpp"
#include "core/setup.hpp"
#include "core/store.hpp"
#include "check.hpp"

using namespace nbx;

int main(int, char** argv) {
    const std::string root = argv[1], file = (std::filesystem::temp_directory_path() / ("nbx-auth-" + random_text(8) + ".sqlite")).string();
    create_database(file, root, "admin", "Correct-Horse-1");
    throws<std::runtime_error>([&] { create_database(file, root, "admin", "x"); }, "an existing database is not overwritten");
    {
        Db db(file, Db::Mode::ReadWrite);
        const Catalog cat(root + "/spec/connections.json", db);
        same(db.query("PRAGMA foreign_key_check").size(), 0u, "no broken references");

        // Passwords. The second hash was made by Django itself.
        yes(check_password("secret", "pbkdf2_sha256$1000$saltsalt$" + std::string("")) == false, "an empty hash matches nothing");
        yes(!check_password("x", "!unusable"), "an unusable password");
        yes(!weak_password("short1A").empty() && !weak_password("alllowercase123").empty() && weak_password("Correct-Horse-1").empty(), "password rules");

        // Sessions
        yes(!sign_in(db, "admin", "wrong", false), "wrong password");
        yes(!sign_in(db, "nobody", "Correct-Horse-1", false), "unknown user");
        const auto s = sign_in(db, "admin", "Correct-Horse-1", false);
        yes(s.has_value(), "right password");
        yes(db.scalar("SELECT last_login FROM users_user").is_string(), "login time is recorded");
        same(db.scalar("SELECT count(*) FROM nbx_session WHERE key = ?1", {s->key}), 0, "the session key itself is not stored");
        yes(find_session(db, s->key).has_value() && !find_session(db, random_text(43)), "sessions are found by key");
        same(find_session(db, s->key)->csrf, s->csrf, "form token belongs to the session");
        db.query("UPDATE nbx_session SET expires = '2020-01-01T00:00:00.000000Z'");
        yes(!find_session(db, s->key), "an expired session");
        const auto s2 = sign_in(db, "admin", "Correct-Horse-1", false), s3 = sign_in(db, "admin", "Correct-Horse-1", false);
        end_session(db, s2->key);
        yes(!find_session(db, s2->key) && find_session(db, s3->key), "signing out ends one session");
        db.query("UPDATE users_user SET password = ?1", {hash_password("Another-Horse-2")});
        yes(!find_session(db, s3->key), "a new password ends old sessions");
        const auto s4 = sign_in(db, "admin", "Another-Horse-2", false);
        db.query("UPDATE users_user SET is_active = 0");
        yes(!find_session(db, s4->key) && !sign_in(db, "admin", "Another-Horse-2", false), "a disabled account");
        db.query("UPDATE users_user SET is_active = 1");

        // Tokens
        const Peppers peppers = load_peppers(file);
        same(load_peppers(file).keys.at(1), peppers.keys.at(1), "the pepper is kept");
        same(int(std::filesystem::status(file + ".pepper").permissions()), 0600, "only we may read the pepper");
        const std::string secret = random_text(40);
        const Json base{{"user_id", 1}, {"description", ""}, {"created", now_text()}, {"enabled", 1}, {"write_enabled", 0}};
        Json v2 = base, v1 = base;
        v2.update(Json{{"version", 2}, {"key", "abcdefghijkl"}, {"pepper_id", 1}, {"hmac_digest", token_digest(peppers.keys.at(1), secret)}});
        v1.update(Json{{"version", 1}, {"plaintext", std::string(40, 'a')}, {"write_enabled", 1}, {"allowed_ips", "[\"10.0.0.0/8\", \"2001:db8::/32\"]"}});
        const auto id2 = db.insert("users_token", v2);
        db.insert("users_token", v1);
        const auto use = [&](const std::string& h, const std::string& from = "127.0.0.1") { return use_token(db, peppers, h, from, false); };
        const std::string good = "Bearer nbt_abcdefghijkl." + secret, old = "Token " + std::string(40, 'a');
        same(use(good).user, 1, "a version 2 token");
        yes(!use(good).write, "a read-only token");
        yes(use("bearer nbt_abcdefghijkl." + secret).user == 1, "the scheme ignores case");
        yes(use("Basic YWRtaW4=").user == 0, "other schemes are not ours");
        yes(use(old, "10.1.2.3").write && use(old, "2001:db8::1").user == 1, "a version 1 token from an allowed address");
        for (const auto& [header, from] : {std::pair<std::string, std::string>{old, "11.0.0.1"}, {old, "::1"}, {good + "x", ""}, {"Bearer nbt_abcdefghijkl", ""}, {"Token", ""}, {"Token a b", ""}, {"Bearer nbt_zzzzzzzzzzzz." + secret, ""}})
            throws<NotAuthenticated>([&] { use(header, from); }, "refused: " + header + " from " + from);
        db.query("UPDATE users_token SET expires = '2020-01-01T00:00:00.000000Z' WHERE id = ?1", {id2});
        throws<NotAuthenticated>([&] { use(good); }, "an expired token");
        db.query("UPDATE users_token SET expires = NULL, enabled = 0 WHERE id = ?1", {id2});
        throws<NotAuthenticated>([&] { use(good); }, "a disabled token");

        // Permissions
        const std::string now = now_text();
        const auto site = [&](const std::string& name, const std::string& status) {
            return db.insert("dcim_site", {{"created", now}, {"last_updated", now}, {"custom_field_data", "{}"}, {"description", ""}, {"comments", ""}, {"name", name}, {"slug", name},
                                           {"status", status}, {"facility", ""}, {"physical_address", ""}, {"shipping_address", ""}, {"time_zone", ""}});
        };
        const auto a = site("alpha", "active"), b = site("beta", "planned");
        const auto bob = db.insert("users_user", {{"password", "!"}, {"is_superuser", 0}, {"username", "bob"}, {"first_name", "Bob"}, {"last_name", ""}, {"email", ""}, {"is_active", 1}, {"date_joined", now}});
        const auto group = db.insert("users_group", {{"name", "ops"}, {"description", ""}});
        const Entry &sites = cat.at("dcim.site"), &tokens = cat.at("users.token"), &devices = cat.at("dcim.device");
        const auto allow = [&](const Json& actions, const Json& constraints, bool via_group, bool enabled = true) {
            const auto p = db.insert("users_objectpermission", {{"name", random_text(6)}, {"description", ""}, {"enabled", enabled}, {"actions", actions.dump()}, {"constraints", constraints.is_null() ? Json() : Json(constraints.dump())}});
            db.insert("users_objectpermission_object_types", {{"objectpermission_id", p}, {"contenttype_id", sites.content_type}});
            if (via_group) db.insert("users_group_object_permissions", {{"group_id", group}, {"objectpermission_id", p}});
            else db.insert("users_user_object_permissions", {{"user_id", bob}, {"objectpermission_id", p}});
            return p;
        };
        const auto names = [&](string_view action) {
            const User u = User::load(db, cat, bob);
            Store store(cat, db, u);
            std::string out;
            for (const Json& r : store.visible(sites, action).rows(db)) out += r["name"].get<std::string>() + " ";
            return out;
        };
        same(names("view"), "", "nothing is visible without a permission");
        yes(User::load(db, cat, bob).can("view", tokens), "everyone may see their own tokens");
        {
            const User u = User::load(db, cat, bob);
            same(Store(cat, db, u).visible(tokens).count(db), 0, "but not those of others");
        }
        allow({"view"}, {{"status", "active"}}, false);
        same(names("view"), "alpha ", "a constraint limits what is visible");
        same(names("change"), "", "viewing does not allow changing");
        allow({"view", "change"}, Json::array({{{"name", "beta"}}, {{"slug__startswith", "gam"}}}), true);
        same(names("view"), "alpha ", "a group's permission needs membership");
        db.insert("users_user_groups", {{"user_id", bob}, {"group_id", group}});
        same(names("view"), "alpha beta ", "permissions add up");
        same(names("change"), "beta ", "alternatives in a list");
        allow({"delete"}, Json(), true, false);
        same(names("delete"), "", "a disabled permission");
        allow({"delete"}, {{"no_such_field", 1}}, false);
        same(names("delete"), "", "a constraint that makes no sense grants nothing");
        allow({"delete"}, Json(), false);
        same(names("delete"), "alpha beta ", "no constraint means every object");
        {
            const User u = User::load(db, cat, bob);
            Store store(cat, db, u);
            yes(!u.can("view", devices) && store.allowed(sites, a, "change").is_null() && !store.allowed(sites, b, "change").is_null(), "single objects");
            db.query("UPDATE users_user SET is_active = 0 WHERE id = ?1", {bob});
            yes(!User::load(db, cat, bob).can("view", sites), "a disabled user has no permissions");
        }
        yes(User::load(db, cat, 1).can("delete", devices), "an administrator may do anything");

        // Settings
        same(Config::load(db).number("PAGINATE_COUNT"), 50, "defaults without a revision");
        const auto first = create_revision(db, {{"PAGINATE_COUNT", 20}, {"BANNER_TOP", "Hello"}}, "smaller pages");
        same(Config::load(db).number("PAGINATE_COUNT"), 20, "a new revision takes effect");
        const auto second = create_revision(db, {{"PAGINATE_COUNT", 30}}, "");
        same(Config::load(db).text("BANNER_TOP"), "", "a revision replaces the one before it");
        same(db.scalar("SELECT count(*) FROM core_configrevision WHERE active = 1"), 1, "one is active");
        activate_revision(db, first);
        same(Config::load(db).number("PAGINATE_COUNT"), 20, "going back");
        same(Config::load(db).text("BANNER_TOP"), "Hello", "going back restores everything");
        throws<std::runtime_error>([&] { activate_revision(db, 999); }, "an unknown revision");
        same(Config::load(db).number("PAGINATE_COUNT"), 20, "which changes nothing");
        db.query("UPDATE core_configrevision SET active = 0");
        same(Config::load(db).number("PAGINATE_COUNT"), 30, "the latest is used when none is active");
        yes(second > first, "revisions are kept in order");
        same(config_errors({{"PAGINATE_COUNT", "x"}, {"BANNER_TOP", "ok"}, {"NOPE", 1}}).size(), 2u, "bad settings are named");
    }
    for (const char* tail : {"", "-wal", "-shm", ".pepper"}) std::filesystem::remove(file + tail);
    return report();
}
