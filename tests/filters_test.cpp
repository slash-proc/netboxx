// Filters NetBox writes by hand, on objects the demo data lacks. Expected results follow NetBox's own filter sets.
#include <map>
#include <sstream>

#include "bench.hpp"

int main(int, char** argv) {
    try {
        Bench b(argv[1]);
        std::map<std::string, std::string> names;  // "type id" -> the name used below
        const auto add = [&](const char* key, const char* name, const Json& in) {
            const Json id = b.add(key, in);
            yes(id.is_number(), std::string("create ") + key + " " + name + ": " + id.dump());
            names[key + (" " + id.dump())] = name;
            return id;
        };
        const auto named = [&](const char* key, const char* name, Json more = Json::object()) {
            more["name"] = name;
            if (find_field(*b.cat_->at(key).model, "slug")) more["slug"] = name;
            return add(key, name, more);
        };
        // The names found by "a=1&b=2", in alphabetical order.
        const auto found = [&](const char* key, const std::string& query) {
            Query::Args args;
            std::istringstream in(query);
            for (std::string part; std::getline(in, part, '&');) args.emplace_back(part.substr(0, part.find('=')), part.substr(part.find('=') + 1));
            const Entry& e = b.cat_->at(key);
            std::vector<std::string> out;
            try {
                Query q = b.store->visible(e);
                q.filter(args);
                const auto rows = q.rows(b.store->db);
                same(q.count(b.store->db), std::int64_t(rows.size()), std::string(key) + "?" + query + ": count");
                for (const Json& row : rows) out.push_back(names[key + (" " + Store::id(e, row).dump())]);
            } catch (const BadRequest&) {
                return std::string("refused");
            }
            std::ranges::sort(out);
            std::string text;
            for (const auto& n : out) text += (text.empty() ? "" : " ") + n;
            return text;
        };
        const char* on = "";
        const auto is = [&](const std::string& query, const char* want) { same(found(on, query), want, std::string(on) + "?" + query); };
        const auto s = [](const Json& id) { return id.dump(); };

        // --- places, devices and a virtual chassis ---
        const Json world = named("dcim.region", "world"), europe = named("dcim.region", "europe", {{"parent", world}});
        const Json group = named("dcim.sitegroup", "offices"), branch = named("dcim.sitegroup", "branches", {{"parent", group}});
        const Json paris = named("dcim.site", "paris", {{"region", europe}, {"group", branch}}), tokyo = named("dcim.site", "tokyo");
        const Json floor = named("dcim.location", "floor", {{"site", paris}}), room = named("dcim.location", "room", {{"site", paris}, {"parent", floor}});
        const Json rack = add("dcim.rack", "rack", {{"name", "r1"}, {"site", paris}, {"location", room}});
        const Json maker = named("dcim.manufacturer", "acme"), other = named("dcim.manufacturer", "other"), role = named("dcim.devicerole", "switch");
        const Json type = add("dcim.devicetype", "s1", {{"model", "S1"}, {"slug", "s1"}, {"manufacturer", maker}}), bare = add("dcim.devicetype", "s2", {{"model", "S2"}, {"slug", "s2"}, {"manufacturer", other}});
        const auto device = [&](const char* name, const Json& site, Json more = Json::object()) {
            more["name"] = name, more["site"] = site, more["role"] = role;
            if (!more.contains("device_type")) more["device_type"] = bare;
            return add("dcim.device", name, more);
        };
        const Json kvm = named("virtualization.clustertype", "kvm"), farms = named("virtualization.clustergroup", "farms");
        const Json farm = add("virtualization.cluster", "farm", {{"name", "farm"}, {"type", kvm}, {"group", farms}, {"scope_type", "dcim.location"}, {"scope_id", room}});
        const Json sw1 = device("sw1", paris, {{"location", room}, {"rack", rack}}), sw2 = device("sw2", paris), alone = device("alone", tokyo, {{"serial", "SN-77"}});
        const Json stack = add("dcim.virtualchassis", "stack", {{"name", "stack"}, {"domain", "lab"}});
        b.change("dcim.device", sw1, {{"virtual_chassis", stack}, {"vc_position", 1}}), b.change("dcim.device", sw2, {{"virtual_chassis", stack}, {"vc_position", 2}});
        same(b.change("dcim.virtualchassis", stack, {{"master", sw1}}), Json(), "set the master");
        const auto port = [&](const char* name, const Json& device, Json more = Json::object()) {
            more["name"] = name, more["device"] = device;
            if (!more.contains("type")) more["type"] = "1000base-t";
            return add("dcim.interface", name, more);
        };
        const Json a1 = port("a1", sw1), a2 = port("a2", sw2), mgmt = port("mgmt", sw2, {{"mgmt_only", true}}), c1 = port("c1", alone), lag = port("lag", alone, {{"type", "lag"}}), wifi = port("wifi", alone, {{"type", "ieee802.11ax"}});

        on = "dcim.interface";
        is("virtual_chassis_member=sw1", "a1 a2"), is("virtual_chassis_member=sw2", "a1 a2 mgmt"), is("virtual_chassis_member=alone", "c1 lag wifi");
        is("virtual_chassis_member_or_master=sw1", "a1 a2"), is("virtual_chassis_member_or_master=sw2", "a2 mgmt"), is("virtual_chassis_member_or_master_id=" + s(sw1) + "&virtual_chassis_member_or_master_id=" + s(alone), "a1 a2 c1 lag wifi");
        is("virtual_chassis_member=nobody", ""), is("virtual_chassis_member_id=x", "refused");
        is("kind=physical", "a1 a2 c1 mgmt"), is("kind=Virtual", "lag"), is("kind=wireless", "wifi"), is("kind=nonsense", "");
        on = "dcim.device";
        is("virtual_chassis_member=true", "sw1 sw2"), is("virtual_chassis_member=false", "alone"), is("interfaces=true", "alone sw1 sw2"), is("interfaces=perhaps", "refused");
        is("q=stack", "sw1 sw2"), is("q= sn-77 ", "alone"), is("q=   ", "alone sw1 sw2"), is("q=nothing", ""), is("nonsense=1", "refused");
        on = "dcim.virtualchassis";
        is("q=sw2", "stack"), is("q=LAB", "stack"), is("q=alone", "");
        add("dcim.virtualdevicecontext", "vdc", {{"name", "vdc"}, {"device", sw1}, {"identifier", 7}, {"status", "active"}});
        on = "dcim.device", is("has_virtual_device_context=true", "sw1"), is("has_virtual_device_context=false", "alone sw2");
        on = "dcim.virtualdevicecontext", is("q=7", "vdc"), is("q=8", ""), is("has_primary_ip=false", "vdc");

        // --- ports of device and module types ---
        const Json rear = add("dcim.rearporttemplate", "r", {{"device_type", type}, {"name", "r"}, {"type", "8p8c"}, {"positions", 1}});
        add("dcim.powerporttemplate", "psu", {{"device_type", type}, {"name", "psu"}});
        on = "dcim.devicetype";
        is("pass_through_ports=true", "s1"), is("pass_through_ports=false", "s1 s2");  // false only leaves out types with both front and rear ports
        is("power_ports=true", "s1"), is("power_ports=false", "s2"), is("inventory_items=true", ""), is("has_front_image=false", "s1 s2"), is("has_rear_image=true", ""), is("q=ACME", "s1");
        named("dcim.platform", "anyos"), named("dcim.platform", "acmeos", {{"manufacturer", maker}}), named("dcim.platform", "otheros", {{"manufacturer", other}});
        on = "dcim.platform", is("available_for_device_type=" + s(type), "acmeos anyos"), is("available_for_device_type=999", "refused");
        const Json profile = add("dcim.moduletypeprofile", "cpu", {{"name", "cpux"}, {"schema", {{"properties", {{"cores", {{"type", "integer"}}}, {"socket", {{"type", "string"}}}, {"ecc", {{"type", "boolean"}}}}}}}});
        add("dcim.moduletype", "small", {{"model", "small"}, {"manufacturer", maker}, {"profile", profile}, {"attributes", {{"cores", 4}, {"socket", "AM5"}, {"ecc", false}}}});
        add("dcim.moduletype", "big", {{"model", "big"}, {"manufacturer", maker}, {"profile", profile}, {"attributes", {{"cores", 64}, {"socket", "SP5"}, {"ecc", true}}}});
        add("dcim.moduletype", "plain", {{"model", "plain"}, {"manufacturer", maker}});
        on = "dcim.moduletype";
        is("attr_cores=4", "small"), is("attr_cores__gt=4", "big"), is("attr_socket=SP5", "big"), is("attr_socket__icontains=p5", "big"), is("attr_ecc=true", "big"), is("attr_ecc=false", "small"), is("attr_cores=\"4\"", ""), is("attr_missing=1", ""), is("attr_cores__isnull=true", "plain");
        is("module_bays=false", "big plain small");

        // --- MAC addresses ---
        const Json vm = add("virtualization.virtualmachine", "vm", {{"name", "vm"}, {"cluster", farm}, {"serial", "VM-9"}}), roaming = add("virtualization.virtualmachine", "roaming", {{"name", "roaming"}, {"site", tokyo}});
        const Json eth = add("virtualization.vminterface", "eth", {{"name", "eth0"}, {"virtual_machine", vm}});
        const Json mac = add("dcim.macaddress", "first", {{"mac_address", "00:11:22:33:44:01"}, {"assigned_object_type", "dcim.interface"}, {"assigned_object_id", a2}});
        add("dcim.macaddress", "second", {{"mac_address", "00:11:22:33:44:02"}, {"assigned_object_type", "virtualization.vminterface"}, {"assigned_object_id", eth}});
        add("dcim.macaddress", "free", {{"mac_address", "00:11:22:33:44:03"}, {"description", "spare"}});
        same(b.change("dcim.interface", a2, {{"primary_mac_address", mac}}), Json(), "set the primary MAC address");
        on = "dcim.macaddress";
        is("device=sw1", "first"), is("device=sw2", "first"), is("device_id=" + s(alone), ""), is("virtual_machine=vm", "second"), is("virtual_machine_id=" + s(roaming), "");
        is("assigned=true", "first second"), is("assigned=false", "free"), is("primary=true", "first"), is("primary=false", "free second");
        is("mac_address=001122334403", "free"), is("mac_address=nonsense", "refused"), is("q=44:03", "free"), is("q=SPARE", "free");

        // --- addresses ---
        const Json red = named("ipam.routetarget", "red"), blue = named("ipam.routetarget", "blue");
        const Json shop = add("ipam.vrf", "shop", {{"name", "shop"}, {"rd", "1:1"}, {"import_targets", {red}}}), hub = add("ipam.vrf", "hub", {{"name", "hub"}, {"rd", "1:2"}, {"export_targets", {red, blue}}});
        add("ipam.prefix", "ten", {{"prefix", "10.0.0.0/8"}}), add("ipam.prefix", "mid", {{"prefix", "10.1.0.0/16"}, {"vrf", hub}}), add("ipam.prefix", "low", {{"prefix", "10.1.2.0/24"}, {"vrf", shop}});
        add("ipam.prefix", "host", {{"prefix", "10.1.2.3/32"}}), add("ipam.prefix", "six", {{"prefix", "2001:db8::/32"}, {"description", "documentation"}});
        on = "ipam.prefix";
        is("within=10.1.0.0/16", "host low"), is("within_include=10.1.0.0/16", "host low mid"), is("within=abc", ""), is("contains=10.1.2.0/24", "low mid ten"), is("contains=10.1.2.3", "low mid ten"), is("contains=10.1.2.3/32", "host low mid ten"), is("contains=2001:db8::1", "six");
        is("prefix=10.0.0.0/8&prefix=abc&prefix=2001:db8::/32", "six ten"), is("prefix=abc", ""), is("family=6", "six"), is("mask_length=16&mask_length=24", "low mid"), is("mask_length__gte=24", "host low six"), is("mask_length__lte=16", "mid ten");
        is("present_in_vrf=1:1", "low mid"), is("present_in_vrf_id=" + s(hub), "mid"), is("present_in_vrf_id=999", "refused"), is("present_in_vrf=null", "refused");
        is("q=10.1.2.0/24", "low mid ten"), is("q=.2.0", "low"), is("q=2001:DB8::5", "six"), is("q=DOCUMENT", "six");
        const Json vip = add("ipam.fhrpgroup", "vip", {{"name", "vip"}, {"protocol", "vrrp2"}, {"group_id", 42}});
        const auto address = [&](const char* name, const char* ip, Json more = Json::object()) { return more["address"] = ip, add("ipam.ipaddress", name, more); };
        const Json on1 = address("on1", "10.1.2.3/24", {{"assigned_object_type", "dcim.interface"}, {"assigned_object_id", a1}});
        address("on2", "10.1.2.4/24", {{"assigned_object_type", "dcim.interface"}, {"assigned_object_id", mgmt}, {"vrf", hub}});
        const Json virt = address("virt", "10.1.3.5/24", {{"assigned_object_type", "virtualization.vminterface"}, {"assigned_object_id", eth}});
        address("shared", "10.1.2.250/24", {{"assigned_object_type", "ipam.fhrpgroup"}, {"assigned_object_id", vip}}), address("loose", "10.1.2.3/32", {{"dns_name", "loose.example"}, {"vrf", shop}});
        on = "ipam.ipaddress";
        is("device=sw1", "on1"), is("device=sw2", "on2"), is("virtual_machine=vm", "virt"), is("assigned=true", "on1 on2 shared virt"), is("assigned=false", "loose"), is("assigned_to_interface=true", "on1 on2 virt"), is("assigned_to_interface=false", "loose shared");
        is("address=10.1.2.3", "loose on1"), is("address=10.1.2.3/24", "on1"), is("address=10.1.2.3/32&address=10.1.3.5", "loose virt"), is("address=abc", ""), is("interface_id=999", "refused"), is("interface_id=" + s(a1), "on1"), is("fhrpgroup_id=" + s(vip), "shared"), is("vminterface=eth0", "virt");
        is("parent=10.1.2.0/28", "loose on1 on2"), is("parent=10.1.2.0/28&parent=10.1.3.0/24", "loose on1 on2 virt"), is("parent=10.1.2.0/28&parent=abc", "");
        is("present_in_vrf=1:1", "loose on2"), is("q=10.1.2.", "loose on1 on2 shared"), is("q=1.2.3", ""), is("q=EXAMPLE", "loose"), is("mask_length=32", "loose"), is("family=4", "loose on1 on2 shared virt");
        b.change("dcim.device", sw1, {{"primary_ip4", on1}});
        on = "dcim.device", is("has_primary_ip=true", "sw1"), is("q=10.1.2.3/8", "sw1"), is("has_oob_ip=true", "");
        add("ipam.iprange", "range", {{"start_address", "10.1.2.10/24"}, {"end_address", "10.1.2.20/24"}});
        on = "ipam.iprange", is("start_address=10.1.2.10", "range"), is("start_address=10.1.2.10/32", ""), is("end_address=10.1.2.20/24", "range"), is("parent=10.1.2.0/27", "range"), is("parent=10.1.2.0/28", ""), is("contains=10.1.2.15/24", "range"), is("contains=10.1.2.21/24", ""), is("q=2.10", "range");
        add("ipam.fhrpgroupassignment", "standby", {{"group", vip}, {"interface_type", "dcim.interface"}, {"interface_id", a2}, {"priority", 10}});
        on = "ipam.fhrpgroupassignment", is("device=sw1", "standby"), is("device=alone", ""), is("virtual_machine=vm", ""), is("q=anything", "standby");
        on = "ipam.fhrpgroup", is("related_ip=" + s(on1), "vip"), is("related_ip=" + s(virt), ""), is("related_ip=999", "refused"), is("q=4", "vip"), is("q=VIP", "vip");
        const Json rir = named("ipam.rir", "rir");
        add("ipam.aggregate", "agg", {{"prefix", "10.0.0.0/8"}, {"rir", rir}}), add("ipam.asn", "private", {{"asn", 64999}, {"rir", rir}});
        on = "ipam.aggregate", is("prefix=10.9.9.9/8", "agg"), is("prefix=10.0.0.0/9", ""), is("prefix=x", ""), is("q=10.5.0.0/16", "agg");
        on = "ipam.asn", is("q=64999", "private"), is("q=6499", "");
        b.change("dcim.site", tokyo, {{"asns", {1}}});
        on = "dcim.site", is("q=64999", "tokyo");

        // --- services ---
        const auto service = [&](const char* name, const char* parent, const Json& id, const Json& ports) { return add("ipam.service", name, {{"name", name}, {"parent_object_type", parent}, {"parent_object_id", id}, {"port_mappings", ports}}); };
        service("web", "dcim.device", sw1, {"tcp/80", "tcp/443"}), service("dns", "virtualization.virtualmachine", vm, {"udp/53", "tcp/53"}), service("mix", "ipam.fhrpgroup", vip, {"udp/80", "tcp/8080"});
        on = "ipam.service";
        is("port=80", "mix web"), is("protocol=tcp&port=80", "web"), is("protocol=udp", "dns mix"), is("port__gte=443&port__lt=8080", "web"), is("port__gt=80&protocol=udp", ""), is("port=53&port=443", "dns web"), is("protocol__n=udp", "web"), is("port__n=80", "dns"), is("port__n=80&protocol=tcp", "dns mix");
        is("port_mappings=TCP/080", "web"), is("port_mappings__n=tcp/80", "dns mix"), is("port_mappings=junk", ""), is("protocol=icmp", "refused"), is("port=x", "refused");
        is("device=sw1", "web"), is("device=sw2", ""), is("virtual_machine_id=" + s(vm), "dns"), is("fhrpgroup=vip", "mix"), is("fhrpgroup_id=" + s(vip), "mix");

        // --- VLANs ---
        const Json all_vids = Json::parse("[[1, 4094]]");
        const auto vlan_group = [&](const char* name, const char* scope, const Json& id) { return named("ipam.vlangroup", name, id.is_null() ? Json{{"vid_ranges", all_vids}} : Json{{"scope_type", scope}, {"scope_id", id}, {"vid_ranges", all_vids}}); };
        const std::vector<std::tuple<const char*, const char*, Json>> scopes{{"anywhere", "", nullptr}, {"g-world", "dcim.region", world}, {"g-offices", "dcim.sitegroup", group}, {"g-paris", "dcim.site", paris}, {"g-tokyo", "dcim.site", tokyo}, {"g-floor", "dcim.location", floor}, {"g-rack", "dcim.rack", rack}, {"g-farm", "virtualization.cluster", farm}, {"g-farms", "virtualization.clustergroup", farms}};
        int vid = 100;
        for (const auto& [name, scope, id] : scopes) add("ipam.vlan", name + (name[0] == 'g' ? 2 : 0), {{"vid", ++vid}, {"name", name}, {"group", vlan_group(name, scope, id)}});
        const Json global = add("ipam.vlan", "global", {{"vid", 200}, {"name", "global"}}), local = add("ipam.vlan", "local", {{"vid", 201}, {"name", "local"}, {"site", paris}}), away = add("ipam.vlan", "away", {{"vid", 202}, {"name", "away"}, {"site", tokyo}});
        on = "ipam.vlan";
        is("available_at_site=" + s(paris), "anywhere global local offices paris world"), is("available_at_site=" + s(tokyo), "anywhere away global tokyo"), is("available_at_site_group=" + s(branch), "anywhere global offices"), is("available_at_site_group=null", "refused");
        is("available_on_device=" + s(sw1), "anywhere floor global local offices paris rack world"), is("available_on_device=" + s(sw2), "anywhere global local offices paris world"), is("available_on_device=999", "refused");
        is("available_on_virtualmachine=" + s(vm), "anywhere farm farms floor global local offices paris world"), is("available_on_virtualmachine=" + s(roaming), "anywhere away global tokyo");
        is("related_to_site=" + s(paris), "local offices paris"), is("related_to_site__n=" + s(paris), "anywhere away farm farms floor global rack tokyo world"), is("related_to_site=" + s(paris) + "&related_to_site=" + s(tokyo), "away local offices paris tokyo"), is("q=201", "local");
        same(b.change("dcim.interface", a1, {{"mode", "tagged"}, {"untagged_vlan", local}, {"tagged_vlans", {global}}}), Json(), "VLANs of an interface");
        same(b.change("virtualization.vminterface", eth, {{"mode", "tagged"}, {"tagged_vlans", {global}}}), Json(), "VLANs of a VM interface");
        is("interface_id=" + s(a1), "global local"), is("vminterface_id=" + s(eth), "global"), is("interface_id=999", "refused"), is("interface_id=null", "refused");
        on = "dcim.interface", is("vlan_id=" + s(local), "a1"), is("vlan=200", "a1"), is("vlan=202", ""), is("vlan=x", "refused");
        on = "virtualization.vminterface", is("vlan=200", "eth"), is("vlan_id=" + s(local), "");
        on = "ipam.vlangroup", is("site=" + s(paris), "g-paris"), is("cluster_group=" + s(farms), "g-farms"), is("site_group=" + s(group) + "&site_group=999", "g-offices"), is("rack=" + s(rack), "g-rack"), is("region=x", "refused"), is("contains_vid=7&location=" + s(floor), "g-floor");

        // --- circuits and VPN ---
        const Json telco = named("circuits.provider", "telco"), rival = named("circuits.provider", "rival"), fibre = named("circuits.circuittype", "fibre"), pool = named("circuits.circuitgroup", "pool");
        const Json line = add("circuits.circuit", "line", {{"cid", "L-1"}, {"provider", telco}, {"type", fibre}}), net = add("circuits.providernetwork", "net", {{"name", "net"}, {"provider", rival}}), pseudo = named("circuits.virtualcircuittype", "pseudo");
        const Json tunnel = add("circuits.virtualcircuit", "wire", {{"cid", "V-1"}, {"provider_network", net}, {"type", pseudo}});
        add("circuits.circuitgroupassignment", "real", {{"group", pool}, {"member_type", "circuits.circuit"}, {"member_id", line}}), add("circuits.circuitgroupassignment", "virtual", {{"group", pool}, {"member_type", "circuits.virtualcircuit"}, {"member_id", tunnel}});
        on = "circuits.circuitgroupassignment";
        is("circuit=L-1", "real"), is("circuit_id=" + s(line), "real"), is("virtual_circuit=V-1", "virtual"), is("provider=telco", "real"), is("provider=rival", "virtual"), is("provider_id=" + s(telco) + "&provider_id=" + s(rival), "real virtual"), is("q=v-1", "virtual"), is("q=POOL", "real virtual");
        const Json end = add("circuits.circuittermination", "end", {{"circuit", line}, {"term_side", "A"}, {"termination_type", "dcim.site"}, {"termination_id", paris}, {"xconnect_id", "XC-5"}});
        on = "circuits.circuit", is("q=xc-5", "line"), on = "circuits.circuittermination", is("q=L-1", "end"), is("occupied=false", "end");
        const Json fabric = named("vpn.l2vpn", "fabric", {{"type", "vxlan"}, {"identifier", 5000}});
        add("vpn.l2vpntermination", "by-vlan", {{"l2vpn", fabric}, {"assigned_object_type", "ipam.vlan"}, {"assigned_object_id", local}}), add("vpn.l2vpntermination", "by-port", {{"l2vpn", fabric}, {"assigned_object_type", "dcim.interface"}, {"assigned_object_id", c1}});
        on = "vpn.l2vpntermination", is("site=paris", "by-vlan"), is("site_id=" + s(tokyo), "by-port"), is("region=europe", "by-vlan"), is("region=world", ""), is("q=fab", "by-port by-vlan");
        on = "vpn.l2vpn", is("q=5000", "fabric");

        // --- cables ---
        const Json cable = add("dcim.cable", "patch", {{"a_terminations", {{{"object_type", "dcim.interface"}, {"object_id", a1}}}}, {"b_terminations", {{{"object_type", "dcim.interface"}, {"object_id", c1}}}}, {"label", "Patch 9"}});
        on = "dcim.cable";
        is("interface_id=" + s(a1), "patch"), is("interface_id=" + s(a2), ""), is("frontport_id=" + s(a1), ""), is("termination_a_id=" + s(a1), "patch"), is("termination_b_id=" + s(a1), ""), is("device=alone", "patch"), is("device_id=" + s(sw2), ""), is("site=tokyo", "patch"), is("rack=r1", "patch"), is("location_id=" + s(room), "patch"), is("unterminated=true", ""), is("unterminated=false", "patch"), is("q=PATCH", "patch");
        b.db_->exec("DELETE FROM dcim_cabletermination WHERE cable_end = 'B'");
        is("unterminated=true", "patch"), is("unterminated=false", "");
        on = "dcim.interface", is("occupied=true", "a1 c1"), is("connected=true", "a1 c1"), is("occupied=false", "a2 lag mgmt wifi");
        b.db_->exec("UPDATE dcim_interface SET mark_connected = 1 WHERE name = 'lag'");
        is("occupied=true", "a1 c1 lag");
        add("dcim.rackreservation", "two", {{"rack", rack}, {"units", {1, 2}}, {"user", 1}, {"description", "x"}}), add("dcim.rackreservation", "one", {{"rack", rack}, {"units", {5}}, {"user", 1}, {"description", "y"}});
        on = "dcim.rackreservation", is("unit=2", "two"), is("unit_count_min=2", "two"), is("unit_count_max=1", "one"), is("unit__gt=1", "one two"), is("unit__lt=5", "two"), is("q=R1", "one two"), is("q=ADMIN", "one two");

        // --- tags, choices, permissions ---
        const Json edge = named("extras.tag", "edge"), core = named("extras.tag", "core", {{"object_types", {"dcim.site"}}}), unused = named("extras.tag", "unused");
        b.change("dcim.site", paris, {{"tags", {{{"slug", "edge"}}, {{"slug", "core"}}}}}), b.change("dcim.site", tokyo, {{"tags", {{{"slug", "edge"}}}}});
        const std::string site_type = std::to_string(b.cat_->at("dcim.site").content_type), rack_type = std::to_string(b.cat_->at("dcim.rack").content_type);
        on = "extras.tag", is("content_type=dcim.site", "core edge"), is("content_type=dcim.rack&content_type=x", ""), is("content_type_id=" + site_type, "core edge"), is("for_object_type_id=" + rack_type, "edge unused"), is("for_object_type_id=" + site_type, "core edge unused");
        on = "dcim.site", is("tag=edge&tag=core", "paris"), is("tag__any=edge&tag__any=core", "paris tokyo"), is("tag__n=core", "tokyo"), is("tag__n=core&tag__n=edge", ""), is("tag=missing", "refused"), is("status=nonsense", "refused"), is("region=world", "paris"), is("region=null", "tokyo"), is("region_id=999", "refused");
        const Json sizes = add("extras.customfieldchoiceset", "sizes", {{"name", "sizes"}, {"extra_choices", Json::parse(R"([["s", "Small"], ["l", "Large"]])")}});
        b.db_->exec("UPDATE extras_customfieldchoiceset SET choice_colors = '{\"s\": \"red\"}'");
        on = "extras.customfieldchoiceset", is("choice=s", "sizes"), is("choice=m", ""), is("choice_colors=red", "sizes"), is("choice_colors=blue", ""), is("choice_colors=aa1409", "refused");
        add("users.objectpermission", "look", {{"name", "look"}, {"object_types", {"dcim.site"}}, {"actions", {"view"}}, {"constraints", {{"name", "paris"}}}});
        on = "users.objectpermission", is("can_view=true", "look"), is("can_change=true", ""), is("can_delete=false", "look");
        on = "dcim.site";
        const std::string request = "00000000-0000-4000-8000-000000000001";
        b.db_->exec("UPDATE core_objectchange SET request_id = '" + request + "' WHERE action = 'update' AND object_repr = 'tokyo'");
        is("updated_by_request=" + request, "tokyo"), is("created_by_request=" + request, ""), is("modified_by_request=" + request, "tokyo"), is("modified_by_request=7", "refused");

        // --- custom fields ---
        const auto field = [&](const char* name, const char* type, Json more = Json::object()) {
            more["name"] = name, more["type"] = type, more["object_types"] = {"dcim.location"};
            return add("extras.customfield", name, more);
        };
        field("note", "text", {{"filter_logic", "loose"}}), field("code", "text", {{"filter_logic", "exact"}}), field("count", "integer"), field("ready", "boolean"), field("day", "date"), field("size", "multiselect", {{"choice_set", sizes}}), field("hidden", "text", {{"filter_logic", "disabled"}}), field("owner_site", "object", {{"related_object_type", "dcim.site"}}), field("weight", "decimal");
        same(b.change("dcim.location", floor, {{"custom_fields", {{"note", "Blue door"}, {"code", "A1"}, {"count", 7}, {"ready", true}, {"day", "2024-05-06"}, {"size", {"s", "l"}}, {"owner_site", paris}, {"weight", 1.5}}}}), Json(), "fill the custom fields");
        on = "dcim.location";
        is("cf_note=blue", "floor"), is("cf_note=red", ""), is("cf_note__empty=true", "room"), is("cf_note__empty=false", "floor"), is("cf_code=A1", "floor"), is("cf_code=a1", ""), is("cf_code__ie=a1", "floor"), is("cf_code__n=A1", "room"), is("cf_code=null", "room"), is("cf_code__n=null", "floor"), is("cf_code__isw=a", "floor"), is("cf_code__nic=1", "room"), is("cf_code__regex=^A", "floor"), is("cf_code__regex=(", "refused"), is("name__regex=(", "refused"), is("name__regex=^fl", "floor");
        is("cf_count=7", "floor"), is("cf_count__gt=6", "floor"), is("cf_count__lte=6", ""), is("cf_count=x", "refused"), is("cf_ready=true", "floor"), is("cf_ready=false", ""), is("cf_day__gte=2024-05-06", "floor"), is("cf_day__lt=2024-05-06", ""), is("cf_size=l", "floor"), is("cf_size=m", ""), is("cf_size__n=m", "floor room"), is("cf_owner_site=" + s(paris), "floor"), is("cf_weight=1.50", "floor");
        is("cf_hidden=x", "refused"), is("cf_unknown=x", "refused"), is("cf_note__ic=x", "refused");

        // --- saved filters, and what depends on the viewer ---
        const Json amy = b.add("users.user", {{"username", "amy"}, {"password", "Correct-Horse-2"}}), look = b.db_->scalar("SELECT id FROM users_objectpermission WHERE name = 'look'");
        same(b.change("users.objectpermission", look, {{"users", {amy}}}), Json(), "give amy the permission");
        const auto save = [&](const char* name, bool shared, bool enabled, const Json& parameters) { return named("extras.savedfilter", name, {{"object_types", {"dcim.site"}}, {"shared", shared}, {"enabled", enabled}, {"parameters", parameters}, {"user", 1}}); };
        const Json mine = save("mine", false, true, {{"name", {"tokyo"}}});
        save("shared", true, true, {{"name__ic", "PAR"}}), save("off", true, false, {{"q", "x"}}), save("broken", true, true, {{"nonsense", 1}});
        on = "dcim.site", is("filter=mine", "tokyo"), is("filter_id=" + s(mine), "tokyo"), is("filter=shared", "paris"), is("filter=mine&filter=shared", ""), is("filter=missing", "paris tokyo"), is("filter=broken", "refused");
        on = "extras.savedfilter", is("usable=true", "broken mine shared"), is("usable=false", "off");
        const User user = User::load(*b.db_, *b.cat_, amy.get<std::int64_t>());
        b.act_as(user);
        on = "dcim.site";
        is("q=", "paris"), is("q=tok", ""), is("region=null", ""), is("tag=edge", "paris"), is("filter=mine", "paris"), is("status__n=planned", "paris");  // a private filter of another user does not apply, and no filter widens what amy sees
        on = "ipam.vlan", is("available_at_site=" + s(paris), "");
        Query all(*b.cat_, b.cat_->at("extras.savedfilter"));
        all.seen_by(*b.db_, user.id, false), all.filter({{"usable", "true"}});
        same(all.count(*b.db_), 2, "amy may use the shared ones only");

        // --- every hand-written filter of every type gives an answer or a clear refusal of the value, never "not supported" or a fault ---
        b.act_as(b.admin);
        int tried = 0;
        for (const auto& [key, e] : b.cat_->entries()) {
            if (!e.spec->contains("filters")) continue;
            for (const Json& f : (*e.spec)["filters"])
                for (bool fine = true; const char* value : {"true", "1", "null", "tcp", "10.0.0.0/8"}) {
                    Query q = b.store->visible(e);
                    try {
                        q.filter({{f[0], value}});
                        q.count(*b.db_), ++tried;
                    } catch (const BadRequest& refused) {
                        const std::string why = refused.what();
                        if (why.contains("supported") || why.contains("unknown filter")) fine = false;
                        if (!std::exchange(fine, true)) yes(false, key + "?" + f[0].get<std::string>() + ": " + why);
                    } catch (const std::exception& error) {
                        yes(false, key + "?" + f[0].get<std::string>() + "=" + value + ": " + error.what());
                    }
                }
        }
        yes(tried > 10000, "filters tried: " + std::to_string(tried));
        (void)rear, (void)core, (void)unused, (void)cable, (void)end, (void)away;
    } catch (const std::exception& error) {
        std::println(stderr, "FAILED: {}", error.what());
        return 1;
    }
    return report();
}
