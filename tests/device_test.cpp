// Racks, devices, their parts, cabling and virtual machines.
#include "bench.hpp"

int main(int, char** argv) {
    try {
        Bench b(argv[1]);
        Db& db = *b.db_;
        const auto add = [&](const char* key, const Json& in) {
            const Json id = b.add(key, in);
            yes(id.is_number(), std::string("create ") + key + " " + in.dump() + ": " + id.dump());
            return id;
        };
        const auto error = [](const Json& r) { return r.is_object() ? r["body"] : r; };
        const Json site = add("dcim.site", {{"name", "HQ"}, {"slug", "hq"}}), other = add("dcim.site", {{"name", "Lab"}, {"slug", "lab"}});
        const Json room = add("dcim.location", {{"name", "Room"}, {"slug", "room"}, {"site", site}});
        const Json shape = add("dcim.racktype", {{"model", "R42"}, {"slug", "r42"}, {"form_factor", "4-post-cabinet"}, {"manufacturer", add("dcim.manufacturer", {{"name", "Acme"}, {"slug", "acme"}})}, {"max_weight", 500}, {"weight_unit", "kg"}});
        const Json rack = add("dcim.rack", {{"name", "A1"}, {"site", site}, {"location", room}, {"rack_type", shape}, {"u_height", 10}});
        same(Json{b.row("dcim.rack", rack)["u_height"], b.row("dcim.rack", rack)["_abs_max_weight"]}, Json{42, 500000}, "a rack takes its type's shape");
        const Json role = add("dcim.devicerole", {{"name", "Switch"}, {"slug", "switch"}});
        const Json type = add("dcim.devicetype", {{"model", "S1"}, {"slug", "s1"}, {"manufacturer", 1}, {"u_height", 2}, {"airflow", "front-to-rear"}});

        // A type's templates become a device's parts
        for (const char* n : {"eth10", "eth2"}) add("dcim.interfacetemplate", {{"device_type", type}, {"name", n}, {"type", "1000base-t"}});
        const Json lag = add("dcim.interfacetemplate", {{"device_type", type}, {"name", "ae0"}, {"type", "lag"}});
        add("dcim.interfacetemplate", {{"device_type", type}, {"name", "ae0.1"}, {"type", "virtual"}, {"parent", lag}});
        const Json inlet = add("dcim.powerporttemplate", {{"device_type", type}, {"name", "PSU"}, {"maximum_draw", 100}});
        same(error(b.add("dcim.powerporttemplate", {{"device_type", type}, {"name", "P2"}, {"maximum_draw", 10}, {"allocated_draw", 20}})), Json{{"allocated_draw", {"Allocated draw cannot exceed the maximum draw (10W)."}}}, "power beyond the maximum");
        add("dcim.poweroutlettemplate", {{"device_type", type}, {"name", "OUT"}, {"power_port", inlet}});
        const Json back = add("dcim.rearporttemplate", {{"device_type", type}, {"name", "R1"}, {"type", "lc"}, {"positions", 2}});
        add("dcim.frontporttemplate", {{"device_type", type}, {"name", "F1"}, {"type", "lc"}, {"rear_ports", {{{"position", 1}, {"rear_port", back}, {"rear_port_position", 2}}}}});
        add("dcim.modulebaytemplate", {{"device_type", type}, {"name", "Slot 1"}, {"position", "1"}});
        same(Json{b.row("dcim.devicetype", type)["interface_template_count"], b.row("dcim.devicetype", type)["front_port_template_count"]}, Json{4, 1}, "templates are counted");
        const auto device = [&](const char* name, Json more = Json::object()) {
            Json in{{"name", name}, {"site", site}, {"role", role}, {"device_type", type}};
            in.update(more);
            return b.add("dcim.device", in);
        };
        const Json d1 = device("sw1", {{"rack", rack}, {"position", 10}, {"face", "front"}});
        yes(d1.is_number(), "create a device: " + d1.dump());
        const Json r1 = b.row("dcim.device", d1);
        same(Json{r1["interface_count"], r1["location_id"], r1["airflow"]}, Json{4, room, "front-to-rear"}, "parts, place and airflow");
        const auto part = [&](const char* table, const Json& d, const char* name) { return db.scalar(std::string("SELECT id FROM dcim_") + table + " WHERE device_id = ?1 AND name = ?2", {d, name}); };
        same(b.row("dcim.interface", part("interface", d1, "ae0.1"))["parent_id"], part("interface", d1, "ae0"), "parent interfaces");
        same(b.row("dcim.poweroutlet", part("poweroutlet", d1, "OUT"))["power_port_id"], part("powerport", d1, "PSU"), "outlets know their inlet");
        same(db.query("SELECT front_port_id, rear_port_id, rear_port_position FROM dcim_portmapping").at(0), Json{{"front_port_id", part("frontport", d1, "F1")}, {"rear_port_id", part("rearport", d1, "R1")}, {"rear_port_position", 2}}, "patch panels are wired");
        same(db.scalar("SELECT group_concat(name) FROM (SELECT name FROM dcim_interface ORDER BY _name)"), "ae0,ae0.1,eth2,eth10", "interfaces in natural order");
        same(b.changes_now(), db.scalar("SELECT 12"), "one record per object made");

        // Rack space
        same(error(device("sw2", {{"rack", rack}, {"position", 11}, {"face", "front"}})), Json{{"position", {"U11.0 is already occupied or does not have sufficient space to accommodate this device type: S1 (2.0U)"}}}, "an occupied unit");
        same(error(device("sw2", {{"rack", rack}, {"position", 42}, {"face", "front"}})), Json{{"position", {"U42.0 is already occupied or does not have sufficient space to accommodate this device type: S1 (2.0U)"}}}, "too close to the top");
        same(error(device("sw2", {{"position", 3}})), Json{{"position", {"Cannot select a rack position without assigning a rack."}}}, "a position without a rack");
        same(error(device("sw2", {{"site", other}, {"rack", rack}})), Json{{"rack", {"Rack A1 does not belong to site Lab."}}}, "a rack elsewhere");
        const Json d2 = device("sw2", {{"rack", rack}, {"position", 12}, {"face", "front"}});
        same(error(b.change("dcim.racktype", shape, {{"u_height", 5}})), Json(), "a rack type may shrink");
        same(b.row("dcim.rack", rack)["u_height"], 5, "and its racks with it");
        b.change("dcim.racktype", shape, {{"u_height", 42}});
        same(error(b.add("dcim.rackreservation", {{"rack", rack}, {"units", {1, 99}}, {"user", 1}, {"description", "x"}})), Json{{"units", {"Invalid unit(s) for 42U rack: 99"}}}, "reserving units that do not exist");
        same(error(b.change("dcim.location", room, {{"site", other}})), Json(), "move a room");
        same(Json{b.row("dcim.rack", rack)["site_id"], b.row("dcim.device", d1)["site_id"], b.row("dcim.interface", part("interface", d1, "eth2"))["_site_id"]}, Json{other, other, other}, "everything in it moves along");

        // Cables: sw1 eth2 - sw2 F1 | R1 - sw1 eth10
        const auto type_of = [&](const char* key) { return Json(key); };
        const auto end = [&](const char* key, const Json& id) { return Json::array({Json{{"object_type", type_of(key)}, {"object_id", id}}}); };
        const Json e2 = part("interface", d1, "eth2"), e10 = part("interface", d1, "eth10"), f = part("frontport", d2, "F1"), r = part("rearport", d2, "R1");
        const auto cable = [&](const Json& a, const Json& z, Json more = Json::object()) { more["a_terminations"] = a, more["b_terminations"] = z; return b.add("dcim.cable", more); };
        same(error(cable(end("dcim.interface", e2), end("dcim.powerport", part("powerport", d2, "PSU")))), Json{{all_fields, {"Incompatible termination types: interface and powerport"}}}, "power into a network port");
        same(error(cable(end("dcim.interface", part("interface", d1, "ae0")), end("dcim.interface", e2))), Json{{all_fields, {"Cables cannot be terminated to Link Aggregation Group (LAG) interfaces"}}}, "a cable into a LAG");
        const Json c1 = cable(end("dcim.interface", e2), end("dcim.frontport", f), {{"length", 3}, {"length_unit", "ft"}});
        yes(c1.is_number(), "connect a cable: " + c1.dump());
        same(b.changes_now(), 6, "the cable, its two ends and both ports are recorded");
        same(b.row("dcim.cable", c1)["_abs_length"], 0.9144, "length in metres");
        same(b.row("dcim.interface", e2)["cable_id"], c1, "the port knows its cable");
        same(error(cable(end("dcim.interface", e2), end("dcim.interface", part("interface", d2, "eth2")))), Json{{all_fields, {"Duplicate termination found for dcim.interface " + e2.dump() + ": cable " + c1.dump()}}}, "a port in use");
        const auto path = [&](const Json& i) { return db.query("SELECT is_complete, is_active, is_split, json_array_length(path) AS hops FROM dcim_cablepath p JOIN dcim_interface i ON i._path_id = p.id WHERE i.id = ?1", {i}); };
        same(path(e2).at(0), Json{{"is_complete", 0}, {"is_active", 1}, {"is_split", 0}, {"hops", 4}}, "the path ends at the panel");
        const Json c2 = cable(end("dcim.rearport", r), end("dcim.rearport", part("rearport", d1, "R1")));
        const Json c3 = cable(end("dcim.frontport", part("frontport", d1, "F1")), end("dcim.interface", e10));
        same(path(e2).at(0), Json{{"is_complete", 1}, {"is_active", 1}, {"is_split", 0}, {"hops", 9}}, "end to end through two panels");
        same(path(e10).at(0)["is_complete"], 1, "and back");
        b.change("dcim.cable", c2, {{"status", "planned"}});
        same(path(e2).at(0)["is_active"], 0, "a planned cable carries nothing");
        same(error(b.drop("dcim.cable", c2)), Json(), "pull a cable");
        same(Json{path(e2).at(0)["is_complete"], b.row("dcim.rearport", r)["cable_id"]}, Json{0, nullptr}, "the path is broken and the port is free");
        same(error(b.drop("dcim.frontport", f)), Json(), "delete a port that has a cable");
        same(db.scalar("SELECT count(*) FROM dcim_cabletermination WHERE cable_id = ?1", {c1}), 1, "the cable hangs loose");
        same(error(b.change("dcim.cable", c1, {{"b_terminations", end("dcim.interface", part("interface", d2, "eth2"))}})), Json(), "plug it in elsewhere");
        same(path(e2).at(0)["is_complete"], 1, "connected again");

        // Addresses, MAC addresses and VLANs on interfaces
        const Json ip = add("ipam.ipaddress", {{"address", "192.0.2.10/24"}, {"assigned_object_type", "dcim.interface"}, {"assigned_object_id", e2}});
        same(error(b.add("ipam.ipaddress", {{"address", "192.0.2.0/24"}, {"assigned_object_type", "dcim.interface"}, {"assigned_object_id", e2}})), Json{{all_fields, {"192.0.2.0 is a network ID, which may not be assigned to an interface."}}}, "the network's own address");
        same(error(b.change("dcim.device", d2, {{"primary_ip4", ip}})), Json{{"primary_ip4", {"The specified IP address (192.0.2.10/24) is not assigned to this device."}}}, "another device's address");
        same(error(b.change("dcim.device", d1, {{"primary_ip4", ip}})), Json(), "a primary address");
        same(error(b.change("ipam.ipaddress", ip, {{"assigned_object_id", part("interface", d2, "eth2")}})), Json{{all_fields, {"Cannot reassign IP address while it is designated as the primary IP for the parent object"}}}, "moving a primary address");
        same(error(b.drop("ipam.ipaddress", ip)), Json(), "delete it");
        same(b.row("dcim.device", d1)["primary_ip4_id"], Json(), "the device has no primary address left");
        same(error(b.change("dcim.interface", e2, {{"mac_address", "00-11-22-aa-bb-cc"}})), Json(), "set a MAC address");
        same(b.row("dcim.macaddress", b.row("dcim.interface", e2)["primary_mac_address_id"])["mac_address"], "00:11:22:AA:BB:CC", "in standard form");
        const Json vlan = add("ipam.vlan", {{"name", "Data"}, {"vid", 10}});
        same(error(b.change("dcim.interface", e2, {{"tagged_vlans", {vlan}}})), Json{{"tagged_vlans", {"Interface mode does not support tagged vlans"}}}, "VLANs need a mode");
        same(error(b.change("dcim.interface", e2, {{"mode", "tagged"}, {"tagged_vlans", {vlan}}})), Json(), "tag a VLAN");
        b.change("dcim.interface", e2, {{"mode", "access"}, {"untagged_vlan", vlan}, {"tagged_vlans", Json::array()}});
        same(db.scalar("SELECT count(*) FROM dcim_interface_tagged_vlans"), 0, "an access port has no tagged VLANs");

        // Modules, chassis, machines
        const Json card = add("dcim.moduletype", {{"model", "Card"}, {"manufacturer", 1}});
        add("dcim.interfacetemplate", {{"module_type", card}, {"name", "xe-{module}/0"}, {"type", "10gbase-x-sfpp"}});
        const Json module = add("dcim.module", {{"device", d1}, {"module_bay", part("modulebay", d1, "Slot 1")}, {"module_type", card}});
        yes(!part("interface", d1, "xe-1/0").is_null(), "a card brings its ports");
        same(error(b.drop("dcim.module", module)), Json(), "pull the card");
        yes(part("interface", d1, "xe-1/0").is_null(), "and they go with it");
        const Json stack = add("dcim.virtualchassis", {{"name", "Stack"}, {"master", d1}});
        same(Json{b.row("dcim.device", d1)["vc_position"], b.row("dcim.virtualchassis", stack)["master_id"], b.row("dcim.virtualchassis", stack)["member_count"]}, Json{1, d1, 1}, "the master joins its chassis");
        same(error(b.change("dcim.device", d1, {{"virtual_chassis", nullptr}})), Json{{"virtual_chassis", {"Device cannot be removed from virtual chassis Stack because it is currently designated as its master."}}}, "a master may not leave");
        same(error(b.drop("dcim.virtualchassis", stack)), Json(), "dissolve the chassis");
        same(b.row("dcim.device", d1)["vc_position"], Json(), "members are free");
        same(error(b.add("virtualization.virtualmachine", {{"name", "vm1"}})), Json{{all_fields, {"A virtual machine must be assigned to a site, cluster, or device."}}}, "a machine must be somewhere");
        const Json farm = add("virtualization.cluster", {{"name", "Farm"}, {"type", add("virtualization.clustertype", {{"name", "KVM"}, {"slug", "kvm"}})}, {"scope_type", "dcim.site"}, {"scope_id", site}});
        const Json vm = add("virtualization.virtualmachine", {{"name", "vm1"}, {"cluster", farm}});
        same(b.row("virtualization.virtualmachine", vm)["site_id"], site, "it is where its cluster is");
        for (const char* n : {"a", "b"}) add("virtualization.virtualdisk", {{"virtual_machine", vm}, {"name", n}, {"size", 20}});
        same(b.row("virtualization.virtualmachine", vm)["disk"], 40, "disks add up");

        // Accounts that may do less
        const Json bob = add("users.user", {{"username", "bob"}, {"password", "Correct-Horse-2"}});
        yes(check_password("Correct-Horse-2", b.row("users.user", bob)["password"]), "passwords are stored as hashes");
        same(error(b.add("users.user", {{"username", "BOB"}, {"password", "Correct-Horse-2"}})), Json{{all_fields, {"A user with this username already exists."}}}, "a name in other letters");
        add("users.objectpermission", {{"name", "Lab only"}, {"object_types", {"dcim.site"}}, {"actions", {"view", "add", "change", "delete"}}, {"constraints", {{"name__startswith", "L"}}}, {"users", {bob}}});
        const User as_bob = User::load(db, *b.cat_, bob);
        b.act_as(as_bob);
        same(b.change("dcim.site", site, {{"description", "x"}})["status"], 404, "someone else's site");
        same(b.change("dcim.site", other, {{"description", "x"}}), Json(), "his own site");
        same(b.change("dcim.site", other, {{"name", "Mine"}})["status"], 403, "he may not rename it out of his reach");
        same(b.row("dcim.site", other)["name"], "Lab", "and nothing was saved");
        same(b.add("dcim.site", {{"name", "Rome"}, {"slug", "rome"}})["status"], 403, "nor add what he could not see");
        same(b.add("dcim.region", {{"name", "R"}, {"slug", "r"}})["status"], 403, "nor other types");
        same(b.add("users.token", {{"user", 1}})["status"], 403, "nor a key to the administrator's account");
        b.act_as(b.admin);
        Json secret;
        const Json token = b.attempt([&](Writer& w) -> Json { const auto id = w.create(b.cat_->at("users.token"), {{"user", bob}}); secret = w.token_secrets.at(id); return id; });
        same(use_token(db, b.peppers, "Bearer nbt_" + b.row("users.token", token)["key"].get<std::string>() + "." + secret.get<std::string>(), "127.0.0.1", true).user, bob, "a new token works");

        // Everything goes
        for (const Json& d : {d1, d2}) same(error(b.drop("dcim.device", d)), Json(), "delete a device");
        same(db.scalar("SELECT (SELECT count(*) FROM dcim_interface) + (SELECT count(*) FROM dcim_cablepath) + (SELECT count(*) FROM dcim_cabletermination) + (SELECT count(*) FROM dcim_portmapping)"), 0, "nothing of them is left");
        same(b.row("dcim.devicetype", type)["device_count"], 0, "counters are back");
        same(db.query("PRAGMA foreign_key_check").size(), 0u, "no broken references");
        // Modules: adopting parts, and moving to another bay
        {
            const Json frame = add("dcim.devicetype", {{"model", "Frame"}, {"slug", "frame"}, {"manufacturer", 1}});
            for (const char* n : {"1", "2"}) add("dcim.modulebaytemplate", {{"device_type", frame}, {"name", std::string("Bay ") + n}, {"position", n}});
            const Json line = add("dcim.moduletype", {{"model", "Line"}, {"manufacturer", 1}}), optic = add("dcim.moduletype", {{"model", "Optic"}, {"manufacturer", 1}});
            add("dcim.interfacetemplate", {{"module_type", line}, {"name", "xe-{module}/0"}, {"label", "L{module}"}, {"type", "10gbase-x-sfpp"}});
            add("dcim.modulebaytemplate", {{"module_type", line}, {"name", "Sub {module}"}, {"position", "{module}/9"}});
            add("dcim.interfacetemplate", {{"module_type", optic}, {"name", "opt-{module}"}, {"type", "10gbase-x-sfpp"}});
            const auto make = [&](const char* name) { return add("dcim.device", {{"name", name}, {"site", site}, {"role", role}, {"device_type", frame}}); };
            const Json f1 = make("f1"), f2 = make("f2");
            const Json old = add("dcim.interface", {{"device", f1}, {"name", "xe-1/0"}, {"type", "10gbase-x-sfpp"}, {"description", "kept"}});
            Json in{{"device", f1}, {"module_bay", part("modulebay", f1, "Bay 1")}, {"module_type", line}};
            same(error(b.add("dcim.module", in)), Json{{all_fields, {"A Interface named xe-1/0 already exists"}}}, "a part with that name is in the way");
            in["adopt_components"] = true;
            const Json card = add("dcim.module", in);
            same(error(b.add("dcim.module", in)).contains("module_bay"), true, "an occupied bay is reported before the parts");
            same(Json{b.row("dcim.interface", old)["module_id"], b.row("dcim.interface", old)["description"], db.scalar("SELECT count(*) FROM dcim_interface WHERE device_id = ?1", {f1})}, Json{card, "kept", 1}, "unless the module adopts it");
            const Json sub = db.scalar("SELECT id FROM dcim_modulebay WHERE module_id = ?1", {card});
            same(Json{b.row("dcim.modulebay", sub)["name"], b.row("dcim.modulebay", sub)["position"]}, Json{"Sub 1", "1/9"}, "bays inside are made as well");
            const Json bare = add("dcim.module", {{"device", f2}, {"module_bay", part("modulebay", f2, "Bay 2")}, {"module_type", line}, {"replicate_components", false}});
            same(db.scalar("SELECT count(*) FROM dcim_interface WHERE module_id = ?1", {bare}), 0, "or without any parts");
            const Json plug = add("dcim.module", {{"device", f1}, {"module_bay", sub}, {"module_type", optic}});
            same(db.scalar("SELECT name FROM dcim_interface WHERE module_id = ?1", {plug}), "opt-1/9", "named by where it sits");

            b.change("dcim.interface", old, {{"label", "L1"}});
            same(error(b.change("dcim.module", card, {{"module_bay", part("modulebay", f1, "Bay 2")}})), Json(), "move the card within its device");
            same(Json{b.row("dcim.interface", old)["name"], b.row("dcim.interface", old)["label"], b.row("dcim.modulebay", sub)["name"], db.scalar("SELECT name FROM dcim_interface WHERE module_id = ?1", {plug})}, Json{"xe-2/0", "L2", "Sub 2", "opt-2/9"}, "names follow, inner modules included");
            const Json outer = b.row("dcim.modulebay", part("modulebay", f1, "Bay 2"));
            same(b.row("dcim.modulebay", sub)["path"].get<std::string>().starts_with(outer["path"].get<std::string>() + "."), true, "and so does the tree");
            same(b.changes_now(), 4, "with a record for each thing changed");
            same(error(b.change("dcim.module", card, {{"module_bay", sub}})).contains("module_bay"), true, "not into a bay in use");
            const Json spare = add("dcim.modulebay", {{"device", f1}, {"module", card}, {"name", "Spare"}});
            same(error(b.change("dcim.module", card, {{"module_bay", spare}})), Json{{all_fields, {"A module bay cannot belong to a module installed within it."}}}, "not into itself");
            b.drop("dcim.modulebay", spare);
            same(error(b.change("dcim.module", card, {{"module_bay", part("modulebay", f2, "Bay 2")}}))[all_fields].is_null(), true, "nor into an occupied bay");
            same(error(b.change("dcim.module", card, {{"module_bay", part("modulebay", f1, "Bay 1")}, {"module_type", optic}})).contains("module_type"), true, "nor with another type at the same time");
            const Json vrf = add("ipam.vrf", {{"name", "red"}});
            b.change("dcim.interface", old, {{"vrf", vrf}});
            same(error(b.change("dcim.module", card, {{"module_bay", part("modulebay", f2, "Bay 1")}})),
                 Json{{all_fields, {"This module cannot be moved to a different device because the moved components have active related objects: 1 interfaces with a VRF assignment (e.g. xe-2/0)."}}}, "nor to another device while tied to this one");
            b.change("dcim.interface", old, {{"vrf", nullptr}});
            const Json clash = add("dcim.interface", {{"device", f2}, {"name", "xe-1/0"}, {"type", "virtual"}});
            same(error(b.change("dcim.module", card, {{"module_bay", part("modulebay", f2, "Bay 1")}})), Json{{all_fields, {"Moving this module would conflict with 1 existing interfaces on device f2 (e.g. xe-1/0)."}}}, "nor where a name is taken");
            b.drop("dcim.interface", clash);
            same(error(b.change("dcim.module", card, {{"module_bay", part("modulebay", f2, "Bay 1")}})), Json(), "move it to another device");
            same(Json{b.row("dcim.module", card)["device_id"], b.row("dcim.module", plug)["device_id"], b.row("dcim.interface", old)["device_id"], b.row("dcim.modulebay", sub)["device_id"], b.row("dcim.interface", old)["name"]}, Json{f2, f2, f2, f2, "xe-1/0"}, "everything in it comes along");
            same(Json{b.row("dcim.device", f1)["interface_count"], b.row("dcim.device", f2)["interface_count"], b.row("dcim.device", f1)["module_bay_count"], b.row("dcim.device", f2)["module_bay_count"]},
                 Json{db.scalar("SELECT count(*) FROM dcim_interface WHERE device_id = ?1", {f1}), db.scalar("SELECT count(*) FROM dcim_interface WHERE device_id = ?1", {f2}), 2, db.scalar("SELECT count(*) FROM dcim_modulebay WHERE device_id = ?1", {f2})}, "both devices count again");
        }

        // One port split into channels, each with a path of its own
        {
            const auto nic = [&](const Json& d, const char* name, Json more = Json::object()) {
                Json in{{"device", d}, {"name", name}, {"type", "40gbase-x-qsfpp"}};
                in.update(more);
                return add("dcim.interface", in);
            };
            const Json bare = add("dcim.devicetype", {{"model", "Bare"}, {"slug", "bare"}, {"manufacturer", 1}});
            const Json x = add("dcim.device", {{"name", "x"}, {"site", site}, {"role", role}, {"device_type", bare}}), y = add("dcim.device", {{"name", "y"}, {"site", site}, {"role", role}, {"device_type", bare}});
            const Json port = nic(x, "q0", {{"channels", 4}});
            std::vector<Json> channels, ends;
            for (int i = 1; i <= 3; ++i) channels.push_back(nic(x, ("q0:" + std::to_string(i)).c_str(), {{"type", "channel"}, {"parent", port}, {"channel_id", i}}));
            for (int i = 1; i <= 4; ++i) ends.push_back(nic(y, ("e" + std::to_string(i)).c_str(), {{"type", "10gbase-x-sfpp"}}));
            Json far = Json::array();
            for (const Json& e : ends) far.push_back({{"object_type", "dcim.interface"}, {"object_id", e}});
            const Json cable = add("dcim.cable", {{"profile", "breakout-1c4p-4c1p"}, {"a_terminations", {{{"object_type", "dcim.interface"}, {"object_id", port}}}}, {"b_terminations", far}});
            const auto reaches = [&](const Json& from) -> Json {  // where its path ends
                const Json path = b.row("dcim.interface", from)["_path_id"];
                if (path.is_null()) return nullptr;
                const Json hops = Json::parse(db.scalar("SELECT path FROM dcim_cablepath WHERE id = ?1", {path}).get<std::string>());
                if (hops.back().empty()) return nullptr;
                const std::string last = hops.back()[0];
                return std::stoll(last.substr(last.find(':') + 1));
            };
            same(Json{reaches(channels[0]), reaches(channels[1]), reaches(channels[2])}, Json{ends[0], ends[1], ends[2]}, "each channel reaches its own end");
            same(Json{reaches(ends[0]), reaches(ends[2]), reaches(ends[3])}, Json{channels[0], channels[2], nullptr}, "and back; a channel nobody made leads nowhere");
            same(Json{b.row("dcim.interface", port)["_path_id"], b.row("dcim.interface", channels[1])["cable_id"], b.row("dcim.interface", channels[1])["cable_positions"]}, Json{nullptr, cable, "[2]"}, "the port itself has no path");
            channels.push_back(nic(x, "q0:4", {{"type", "channel"}, {"parent", port}, {"channel_id", 4}}));
            same(Json{reaches(channels[3]), reaches(ends[3])}, Json{ends[3], channels[3]}, "a channel added to a connected port");
            same(error(b.change("dcim.interface", channels[3], {{"description", "still fine"}})), Json(), "channels can be edited");
            same(reaches(channels[3]), ends[3], "without losing their path");
            same(error(b.drop("dcim.interface", channels[0])), Json(), "remove a channel");
            same(Json{reaches(ends[0]), reaches(ends[1])}, Json{nullptr, channels[1]}, "only its path is gone");
            same(error(b.change("dcim.interface", channels[1], {{"channel_id", 1}})), Json(), "renumber a channel");
            same(Json{reaches(channels[1]), reaches(ends[0]), reaches(ends[1])}, Json{ends[0], channels[1], nullptr}, "it follows its number");
            same(error(b.add("dcim.cable", {{"a_terminations", {{{"object_type", "dcim.interface"}, {"object_id", channels[2]}}}}, {"b_terminations", {{{"object_type", "dcim.interface"}, {"object_id", part("interface", d1, "eth2")}}}}})).is_object(), true, "channels have no cable of their own");
            same(error(b.drop("dcim.cable", cable)), Json(), "unplug");
            same(Json{b.row("dcim.interface", channels[2])["cable_id"], b.row("dcim.interface", channels[2])["_path_id"], b.row("dcim.interface", ends[2])["_path_id"]}, Json{nullptr, nullptr, nullptr}, "nothing is left behind");
        }
    } catch (const std::exception& e) {
        std::println(stderr, "STOPPED: {}", e.what());
        ++failures;
    }
    return report();
}
