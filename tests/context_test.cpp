// What the serializer works out itself: config contexts, custom field labels, and what it must leave out.
#include <chrono>

#include "bench.hpp"
#include "core/serialize.hpp"

int main(int, char** argv) {
    try {
        Bench b(argv[1]);
        const auto add = [&](const char* key, const Json& in) {
            const Json id = b.add(key, in);
            yes(id.is_number(), std::string("create ") + key + ": " + id.dump());
            return id;
        };
        const auto named = [&](const char* key, const std::string& name, Json more = Json::object()) {
            more["name"] = name, more["slug"] = name;
            return add(key, more);
        };
        const Json world = named("dcim.region", "world"), europe = named("dcim.region", "europe", {{"parent", world}}), asia = named("dcim.region", "asia", {{"parent", world}});
        const Json group = named("dcim.sitegroup", "offices"), branch = named("dcim.sitegroup", "branches", {{"parent", group}});
        const Json paris = named("dcim.site", "paris", {{"region", europe}, {"group", branch}}), tokyo = named("dcim.site", "tokyo", {{"region", asia}});
        const Json floor = named("dcim.location", "floor", {{"site", paris}}), room = named("dcim.location", "room", {{"site", paris}, {"parent", floor}});
        const Json maker = named("dcim.manufacturer", "acme"), type = add("dcim.devicetype", {{"model", "S1"}, {"slug", "s1"}, {"manufacturer", maker}});
        const Json role = named("dcim.devicerole", "network"), access = named("dcim.devicerole", "access", {{"parent", role}});
        const Json os = named("dcim.platform", "linux"), debian = named("dcim.platform", "debian", {{"parent", os}});
        const Json tenants = named("tenancy.tenantgroup", "customers"), inner = named("tenancy.tenantgroup", "gold", {{"parent", tenants}}), tenant = named("tenancy.tenant", "bank", {{"group", inner}});
        const Json tag = named("extras.tag", "edge"), kvm = named("virtualization.clustertype", "kvm"), farm_group = named("virtualization.clustergroup", "farms");
        const Json farm = add("virtualization.cluster", {{"name", "farm"}, {"type", kvm}, {"group", farm_group}});
        const Json sw = add("dcim.device", {{"name", "sw"}, {"site", paris}, {"location", room}, {"role", access}, {"platform", debian}, {"device_type", type}, {"tenant", tenant}, {"tags", {{{"slug", "edge"}}}}});
        const Json far = add("dcim.device", {{"name", "far"}, {"site", tokyo}, {"role", role}, {"device_type", type}});
        const Json vm = add("virtualization.virtualmachine", {{"name", "vm"}, {"cluster", farm}, {"site", paris}, {"role", access}, {"platform", debian}});
        const auto of = [&](const char* key, const Json& id) { return Serializer(*b.store, "").full(b.cat_->at(key), b.row(key, id))["config_context"]; };
        const auto device = [&](const Json& id) { return of("dcim.device", id); };
        const auto machine = [&] { return of("virtualization.virtualmachine", vm); };
        same(device(sw), Json::object(), "nothing without contexts");

        // Weight, then name; objects are merged, lists and values replaced
        add("extras.configcontext", {{"name", "b"}, {"weight", 1000}, {"data", {{"dns", {"1.1.1.1"}}, {"ntp", {{"a", 1}, {"b", {{"x", 1}}}}}, {"from", "b"}}}});
        add("extras.configcontext", {{"name", "a"}, {"weight", 1000}, {"data", {{"from", "a"}, {"only_a", true}}}});
        const Json heavy = add("extras.configcontext", {{"name", "0"}, {"weight", 2000}, {"data", {{"dns", {"9.9.9.9"}}, {"ntp", {{"b", {{"y", 2}}}, {"c", nullptr}}}}}});
        same(device(sw), Json{{"from", "b"}, {"only_a", true}, {"dns", {"9.9.9.9"}}, {"ntp", {{"a", 1}, {"b", {{"x", 1}, {"y", 2}}}, {"c", nullptr}}}}, "merged by weight and name");
        b.change("extras.configcontext", heavy, {{"is_active", false}});
        same(device(sw)["dns"], Json{"1.1.1.1"}, "inactive contexts do not count");
        b.change("dcim.device", sw, {{"local_context_data", {{"from", "here"}, {"ntp", {{"a", 5}}}}}});
        same(Json{device(sw)["from"], device(sw)["ntp"]}, Json{"here", {{"a", 5}, {"b", {{"x", 1}}}}}, "the device's own data comes last");
        add("extras.configcontext", {{"name", "z"}, {"weight", 3000}, {"data", {{"ntp", Json::object()}}}});
        same(device(far)["ntp"], Json::object(), "an empty object replaces");

        // Every kind of limit: whether it applies to sw, far and the machine
        const std::vector<std::tuple<const char*, Json, bool, bool, bool>> limits{
            {"regions", world, true, true, true}, {"regions", europe, true, false, true}, {"site_groups", group, true, false, true}, {"sites", paris, true, false, true}, {"locations", floor, true, false, false},
            {"device_types", type, true, true, false}, {"roles", role, true, true, true}, {"roles", access, true, false, true}, {"platforms", os, true, false, true}, {"cluster_types", kvm, false, false, true},
            {"cluster_groups", farm_group, false, false, true}, {"clusters", farm, false, false, true}, {"tenant_groups", inner, true, false, false}, {"tenant_groups", tenants, false, false, false},  // not inherited, as in NetBox
            {"tenants", tenant, true, false, false}};
        int n = 0;
        for (const auto& [kind, id, on_sw, on_far, on_vm] : limits) {
            const std::string key = "k" + std::to_string(++n);
            add("extras.configcontext", {{"name", key}, {kind, {id}}, {"data", {{key, 1}}}});
            same(Json{device(sw).contains(key), device(far).contains(key), machine().contains(key)}, Json{on_sw, on_far, on_vm}, std::string(kind) + " " + id.dump());
        }
        add("extras.configcontext", {{"name", "tagged"}, {"tags", {"edge"}}, {"data", {{"tagged", 1}}}});
        same(Json{device(sw).contains("tagged"), device(far).contains("tagged")}, Json{true, false}, "tags");
        add("extras.configcontext", {{"name", "both"}, {"sites", {paris, tokyo}}, {"roles", {access}}, {"data", {{"both", 1}}}});
        same(Json{device(sw).contains("both"), device(far).contains("both")}, Json{true, false}, "any of one kind, but every kind");

        // Write-only input is never shown, at any depth
        const auto full = [&](const char* key, const Json& id) { return Serializer(*b.store, "").full(b.cat_->at(key), b.row(key, id)); };
        yes(!full("users.user", 1).dump().contains("pbkdf2") && !full("users.user", 1).contains("password"), "no password hashes");
        for (const auto& [key, e] : b.cat_->entries())
            if (e.serializer >= 0)
                for (const Json& row : b.db_->query("SELECT * FROM \"" + std::string(e.model->table) + "\" LIMIT 2")) {
                    const Json shown = Serializer(*b.store, "").full(e, row);
                    for (const Json& def : b.cat_->serializer(e.serializer))
                        if (def.value("write_only", false)) yes(!shown.contains(def["name"].get<std::string>()), key + " hides " + def["name"].get<std::string>());
                }
        const Json bay = add("dcim.modulebay", {{"device", sw}, {"name", "Slot"}}), module = add("dcim.module", {{"device", sw}, {"module_bay", bay}, {"module_type", add("dcim.moduletype", {{"model", "M"}, {"manufacturer", maker}})}});
        yes(!full("dcim.module", module).contains("replicate_components") && !full("dcim.module", module).contains("adopt_components"), "nor switches");

        // Choices of custom fields
        const Json set = add("extras.customfieldchoiceset", {{"name", "letters"}, {"extra_choices", Json::array({Json::array({"a", "A"}), Json::array({"b", "B"})})}});
        same(full("extras.customfieldchoiceset", set)["choices_count"], 2, "choices are counted");
        const Json one = add("extras.customfield", {{"name", "one"}, {"type", "select"}, {"object_types", {"dcim.site"}}, {"choice_set", set}});
        add("extras.customfield", {{"name", "many"}, {"type", "multiselect"}, {"object_types", {"dcim.site"}}, {"choice_set", set}});
        same(full("extras.customfield", one)["choice_set"]["choices_count"], 2, "also where the set is mentioned");
        same(b.change("dcim.site", paris, {{"custom_fields", {{"one", "b"}, {"many", {"a", "b"}}}}}), Json(), "choose");
        same(full("dcim.site", paris)["custom_fields"], Json{{"many", Json::array({Json{{"value", "a"}, {"label", "A"}}, Json{{"value", "b"}, {"label", "B"}}})}, {"one", {{"value", "b"}, {"label", "B"}}}}, "values with their labels");
        same(full("dcim.site", tokyo)["custom_fields"], Json{{"many", nullptr}, {"one", nullptr}}, "nothing chosen");

        // A primary address, with its NAT address even if there is none
        const Json port = add("dcim.interface", {{"device", sw}, {"name", "eth0"}, {"type", "virtual"}});
        const Json ip = add("ipam.ipaddress", {{"address", "192.0.2.1/24"}, {"assigned_object_type", "dcim.interface"}, {"assigned_object_id", port}});
        same(b.change("dcim.device", sw, {{"primary_ip4", ip}}), Json(), "a primary address");
        const Json shown = full("dcim.device", sw);
        yes(shown["primary_ip"].contains("nat_inside") && shown["primary_ip"]["nat_inside"].is_null(), "nat_inside is named: " + shown["primary_ip"].dump());
        same(shown["primary_ip"], shown["primary_ip4"], "both alike");

        // A page of 1000
        const Json row = b.row("dcim.device", sw);
        const auto page = [&] {
            Serializer out(*b.store, "");
            const auto from = std::chrono::steady_clock::now();
            for (int i = 0; i < 1000; ++i) out.full(b.cat_->at("dcim.device"), row);
            return std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
        };
        const double with = page();
        b.db_->query("UPDATE extras_configcontext SET is_active = 0");
        std::println("1000 devices: {:.2f} s with contexts, {:.2f} s without", with, page());
    } catch (const std::exception& e) {
        std::println(stderr, "STOPPED: {}", e.what());
        ++failures;
    }
    return report();
}
