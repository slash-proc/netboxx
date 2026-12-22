// Consistency of the generated metadata.
#include <print>
#include <set>
#include <string>

#include "core/meta.hpp"

using namespace nbx;

static int failures = 0;
static void check(bool ok, const std::string& what) {
    if (!ok) { ++failures; std::println(stderr, "FAIL {}", what); }
}

int main() {
    std::set<string_view> ui, keys;
    for (const UiRoute& r : ui_routes()) ui.insert(r.path);

    for (const App& app : apps())
        for (const Model& m : app.models) {
            check(keys.insert(m.key).second, std::format("duplicate model {}", m.key));
            check(find_model(m.key) == &m, std::format("lookup {}", m.key));
            int primary = 0;
            for (const Field& f : m.fields) {
                primary += f.has(PrimaryKey);
                const bool relation = f.type == Type::ForeignKey || f.type == Type::OneToOne;
                check(relation == !f.target.empty(), std::format("{}.{} relation target", m.key, f.name));
                if (relation) check(find_model(f.target), std::format("{}.{} -> {}", m.key, f.name, f.target));
                if (f.on_delete == OnDelete::SetNull) check(f.has(Null), std::format("{}.{} SET_NULL but not null", m.key, f.name));
            }
            check(primary == 1, std::format("{} has {} primary keys", m.key, primary));
            for (const ManyToMany& r : m.many_to_many) {
                check(find_model(r.target), std::format("{}.{} -> {}", m.key, r.name, r.target));
                check(find_model(r.through), std::format("{}.{} through {}", m.key, r.name, r.through));
            }
            for (const GenericFk& g : m.generic_fks)
                check(find_field(m, g.type_field) && find_field(m, g.id_field), std::format("{}.{} generic key", m.key, g.name));
        }

    int items = 0;
    for (const Menu& menu : menus())
        for (const MenuGroup& g : menu.groups)
            for (const MenuItem& i : g.items) {
                ++items;
                check(ui.contains(i.path), std::format("menu item {} has no route {}", i.label, i.path));
            }
    for (const ApiRoute& r : api_routes()) {
        check(r.methods != 0, std::format("{} has no methods", r.path));
        if (!r.model.empty()) check(find_model(r.model), std::format("{} model {}", r.path, r.model));
    }
    for (const UiRoute& r : ui_routes())
        if (!r.model.empty()) check(find_model(r.model), std::format("{} model {}", r.path, r.model));
    check(find_model("dcim.site") && find_field(*find_model("dcim.site"), "slug")->has(Unique), "dcim.site.slug unique");
    std::println("{} models, {} menu items, {} API routes, {} UI routes, {} failures", keys.size(), items,
                 api_routes().size(), ui_routes().size(), failures);
    return failures != 0;
}
