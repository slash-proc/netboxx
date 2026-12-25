#include <sys/stat.h>

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <print>
#include <string_view>

#include "plugins/describe.hpp"
#include "plugins/plugin.hpp"
#include "core/auth.hpp"
#include "core/housekeeping.hpp"
#include "core/write.hpp"
#include "core/meta.hpp"
#include "core/settings.hpp"
#include "core/setup.hpp"
#include "extras/scripts.hpp"
#include "extras/validators.hpp"
#include "web/server.hpp"

using namespace nbx;

// Where spec/, web/ and generated/ are: here while developing, else where "cmake --install" put them.
static std::string root() {
    if (const char* given = std::getenv("NBX_ROOT")) return given;
    if (std::filesystem::exists("spec/connections.json")) return ".";
    return (std::filesystem::read_symlink("/proc/self/exe").parent_path().parent_path() / "share/netbox-cxx").string();
}

// What a process that changes objects needs, the server and `script` alike, so that neither saves what the other refuses: the
// settings, the validator classes, and the plugins with their types, tables and hooks. Throws when a plugin cannot be loaded.
static void set_up(const std::string& database, Settings given) {
    use_settings(std::move(given));
    use_python_validators(root(), database);
    use_plugins(root(), database, settings());
    describe_plugins();  // before anything reads the content types
    if (!plugins().empty()) {
        Db db(database, Db::Mode::ReadWrite);
        prepare_plugin_tables(db);
    }
    use_plugin_hooks();
}

static int show_model(string_view key) {
    const Model* m = find_model(key);
    if (!m) {
        std::println(stderr, "unknown model: {}", key);
        return 1;
    }
    std::println("{} ({}), table {}", m->key, m->label_plural, m->table);
    for (const Field& f : m->fields)
        std::println("  {:<28} {:<26}{}{}{}", f.name, f.django_type, f.has(Null) ? " null" : "",
                     f.has(Unique) ? " unique" : "", f.target.empty() ? "" : std::format(" -> {}", f.target));
    for (const ManyToMany& r : m->many_to_many) std::println("  {:<28} many-to-many -> {}", r.name, r.target);
    return 0;
}

int main(int argc, char** argv) {
    const string_view cmd = argc > 1 ? argv[1] : "";
    ::umask(0077);  // the database and what lies beside it are nobody else's business
    if (cmd == "menu") {
        for (const Menu& menu : menus()) {
            std::println("{}", menu.label);
            for (const MenuGroup& g : menu.groups) {
                std::println("  {}", g.label);
                for (const MenuItem& i : g.items) std::println("    {:<28} {}", i.label, i.path);
            }
        }
        return 0;
    }
    if (cmd == "models") {
        for (const App& app : apps())
            for (const Model& m : app.models)
                if (!m.has(JoinTable)) std::println("{}", m.key);
        return 0;
    }
    if (cmd == "model" && argc > 2) return show_model(argv[2]);
    if (cmd == "init" && argc > 2) {
        try {
            const char* given = std::getenv("NBX_ADMIN_PASSWORD");
            const std::string password = given ? given : random_text(16) + "Aa1";
            create_database(argv[2], root(), argc > 3 ? argv[3] : "admin", password);
            std::println("created {}\nuser {}{}", argv[2], argc > 3 ? argv[3] : "admin", given ? "" : ", password " + password);
            return 0;
        } catch (const std::exception& e) {
            std::println(stderr, "{}", e.what());
            return 1;
        }
    }
    if (cmd == "password" && argc > 3) {  // for when nobody can sign in any more
        try {
            Db db(argv[2], Db::Mode::ReadWrite);
            const char* given = std::getenv("NBX_ADMIN_PASSWORD");
            const std::string password = given ? given : random_text(16) + "Aa1";
            if (const std::string why = weak_password(password); !why.empty()) throw std::runtime_error(why);
            if (db.query("UPDATE users_user SET password = ?1 WHERE username = ?2 RETURNING id", {hash_password(password), argv[3]}).empty()) throw std::runtime_error("no such user");
            std::println("user {}{}", argv[3], given ? ": password changed" : ", password " + password);
            return 0;
        } catch (const std::exception& e) {
            std::println(stderr, "{}", e.what());
            return 1;
        }
    }
    if (cmd == "backup" && argc == 4) {
        try {
            back_up(argv[2], argv[3]);
            std::println("saved {}", argv[3]);
            return 0;
        } catch (const std::exception& e) {
            std::println(stderr, "{}", e.what());
            return 1;
        }
    }
    if (cmd == "script" && argc > 4) {  // script <database> <file> <class> [--user NAME] [--data JSON] [--commit] [--time-limit SECONDS]
        try {
            set_up(argv[2], read_settings(argv[2]));
            const Settings& conf = settings();
            if (!conf.scripts) throw std::runtime_error("Custom scripts are off: set scripts to on in the settings to run them.");
            std::string user = "admin", data = "{}";
            bool commit = false;
            int limit = conf.script_time_limit;
            for (int i = 5; i < argc; ++i) {
                const string_view a = argv[i];
                if (a == "--commit") commit = true;
                else if (a == "--user" && i + 1 < argc) user = argv[++i];
                else if (a == "--data" && i + 1 < argc) data = argv[++i];
                else if (a == "--time-limit" && i + 1 < argc) limit = std::stoi(argv[++i]);
                else throw std::runtime_error("unknown option " + std::string(a));
            }
            Db db(argv[2], Db::Mode::ReadWrite);
            const Catalog cat(root() + "/spec/connections.json", db);
            const Json id = db.scalar("SELECT id FROM users_user WHERE username = ?1", {user});
            if (id.is_null()) throw std::runtime_error("no such user: " + user);
            const User who = User::load(db, cat, id.get<std::int64_t>());
            const ScriptRun run{.cat = cat, .db = db, .user = who, .root = root(), .python = conf.python, .path = argv[3], .cls = argv[4], .data = parse_json(data), .commit = commit, .time_limit = limit, .memory = conf.script_memory};
            std::println("{}", run_script(run).dump(2, ' ', false, Json::error_handler_t::replace));
            return 0;
        } catch (const std::exception& e) {
            std::println(stderr, "{}", e.what());
            return 1;
        }
    }
    if (cmd == "serve" && argc > 2) {
        try {
            const std::string third = argc > 3 ? argv[3] : "";
            const bool port = !third.empty() && third.find_first_not_of("0123456789") == std::string::npos;
            if (port) ::setenv("NBX_PORT", third.c_str(), 1);
            set_up(argv[2], read_settings(argv[2], port ? argc > 4 ? argv[4] : "" : third));
            return serve({.database = argv[2], .root = root()});
        } catch (const std::exception& e) {
            std::println(stderr, "{}", e.what());
            return 1;
        }
    }
    std::println(stderr, R"(netbox-cxx, tracks NetBox {}

  init <database> [name]                  make a new database with an administrator (admin)
  serve <database> [port] [settings]      start the server
  backup <database> <file>                copy the database, its keys, settings, uploads and scripts; works while the server runs
  password <database> <user>              set a new password, when nobody can sign in any more
  script <database> <file> <class> [--user NAME] [--data JSON] [--commit] [--time-limit SECONDS]
                                          run a custom script; without --commit every change is undone
  menu, models, model <app.name>          show what is known

NBX_ADMIN_PASSWORD gives init and password the password to use; otherwise one is made up and shown.

Settings are lines of "name = value" in <database>.conf or the file named, or variables such as NBX_LISTEN:
)", netbox_version);
    for (const SettingInfo& s : server_settings()) std::println(stderr, "  {:<24} {:<10} {}", s.name, s.usual, s.help);
    return 2;
}
