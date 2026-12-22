#include <cstdlib>
#include <exception>
#include <filesystem>
#include <print>
#include <string_view>

#include "core/auth.hpp"
#include "core/meta.hpp"
#include "core/setup.hpp"
#include "web/server.hpp"

using namespace nbx;

// Where spec/, web/ and generated/ are: here while developing, else where "cmake --install" put them.
static std::string root() {
    if (const char* given = std::getenv("NBX_ROOT")) return given;
    if (std::filesystem::exists("spec/connections.json")) return ".";
    return (std::filesystem::read_symlink("/proc/self/exe").parent_path().parent_path() / "share/netbox-cxx").string();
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
    if (cmd == "serve" && argc > 2) {
        ServerOptions o{.database = argv[2], .root = root()};
        if (argc > 3) o.port = std::atoi(argv[3]);
        try {
            return serve(o);
        } catch (const std::exception& e) {
            std::println(stderr, "{}", e.what());
            return 1;
        }
    }
    std::println(stderr, "netbox-cxx (tracks NetBox {})\nusage: netbox-cxx init <database> [admin name] | password <database> <user> | serve <database> [port] | menu | models | model <app.name>", netbox_version);
    return 2;
}
