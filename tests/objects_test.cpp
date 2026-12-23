// NetBox's objects in templates.
#include "bench.hpp"
#include "extras/objects.hpp"

int main(int, char** argv) {
    try {
        Bench b(argv[1]);
        const auto add = [&](const char* key, const Json& in) { const Json id = b.add(key, in); yes(id.is_number(), std::string("create ") + key + ": " + id.dump()); return id; };
        const Json region = add("dcim.region", {{"name", "Europe"}, {"slug", "europe"}}), france = add("dcim.region", {{"name", "France"}, {"slug", "france"}, {"parent", region}});
        const Json site = add("dcim.site", {{"name", "Paris"}, {"slug", "paris"}, {"region", france}, {"status", "active"}, {"latitude", 48.85}});
        const Json maker = add("dcim.manufacturer", {{"name", "Acme"}, {"slug", "acme"}}), type = add("dcim.devicetype", {{"model", "S1"}, {"slug", "s1"}, {"manufacturer", maker}, {"u_height", 1.5}});
        const Json role = add("dcim.devicerole", {{"name", "Core"}, {"slug", "core"}});
        add("extras.tag", {{"name", "Edge"}, {"slug", "edge"}});
        add("extras.customfield", {{"name", "ticket"}, {"type", "integer"}, {"object_types", {"dcim.device"}}});
        const Json sw = add("dcim.device", {{"name", "sw1"}, {"site", site}, {"role", role}, {"device_type", type}, {"tags", {{{"slug", "edge"}}}}, {"custom_fields", {{"ticket", 42}}}, {"local_context_data", {{"ntp", "10.0.0.9"}}}});
        const Json other = add("dcim.device", {{"name", "sw2"}, {"site", site}, {"role", role}, {"device_type", type}, {"status", "planned"}});
        const Json up = add("dcim.interface", {{"device", sw}, {"name", "eth1"}, {"type", "1000base-t"}, {"mtu", 9000}}), lag = add("dcim.interface", {{"device", sw}, {"name", "ae0"}, {"type", "lag"}, {"enabled", false}});
        const Json far = add("dcim.interface", {{"device", other}, {"name", "eth9"}, {"type", "1000base-t"}});
        const Json ip = add("ipam.ipaddress", {{"address", "192.0.2.5/26"}, {"assigned_object_type", "dcim.interface"}, {"assigned_object_id", up}});
        add("ipam.ipaddress", {{"address", "2001:db8::5/64"}, {"assigned_object_type", "dcim.interface"}, {"assigned_object_id", up}});
        add("ipam.prefix", {{"prefix", "192.0.2.0/24"}});
        b.change("dcim.device", sw, {{"primary_ip4", ip}});
        add("dcim.cable", {{"a_terminations", {{{"object_type", "dcim.interface"}, {"object_id", up}}}}, {"b_terminations", {{{"object_type", "dcim.interface"}, {"object_id", far}}}}});
        add("extras.webhook", {{"name", "hook"}, {"payload_url", "http://127.0.0.1/"}, {"secret", "hush-hush"}});
        b.store->forget();

        World w(*b.store);
        const Entry& device = b.cat_->at("dcim.device");
        const auto run = [&](const std::string& source) {
            jinja::Context c;
            add_models(w, c);
            c.emplace_back("device", object_value(w, device, b.row("dcim.device", sw)));
            try { return jinja::render(source, c); } catch (const py::Error& why) { return why.type + ": " + why.what(); }
        };
        const auto is = [&](const std::string& source, const std::string& want) { same(run(source), want, source); };
        is("{{ device }} {{ device.name }} {{ device.id }} {{ device.pk == device.id }} {{ device.get_absolute_url() }}", "sw1 sw1 1 True /dcim/devices/1/");
        is("{{ device.site.region.parent.name }}|{{ device.site.region.get_ancestors(include_self=true)|join('/') }}|{{ device.site.region.level }}", "Europe|Europe/France|1");
        is("{{ device.status }} {{ device.get_status_display() }} {{ device.site.latitude }} {{ device.device_type.u_height }}", "active Active 48.850000 1.5");
        is("{{ device.tenant }}|{{ device.tenant.name }}|{{ device.serial }}|{{ device.nothing }}|{{ device.nothing is defined }}", "None||||False");
        is("{{ device.primary_ip4.address }} {{ device.primary_ip.address.ip }} {{ device.primary_ip.address.prefixlen }} {{ device.primary_ip.address.netmask }} {{ device.primary_ip.address.network }} {{ device.primary_ip.address.broadcast }} {{ device.primary_ip.address.cidr }} {{ device.primary_ip.address.hostmask }} {{ device.primary_ip.family }}",
           "192.0.2.5/26 192.0.2.5 26 255.255.255.192 192.0.2.0 192.0.2.63 192.0.2.0/26 0.0.0.63 4");
        is("{{ device.primary_ip.address.ip + 1 }} {{ device.primary_ip.address.size }} {{ device.primary_ip.address.ip|string|length }}", "192.0.2.6 64 9");
        is("{% for i in device.interfaces.all() %}{{ i.name }}:{{ i.mtu }}:{{ i.enabled }}:{{ i.is_lag }}{% for a in i.ip_addresses.all() %} {{ a.address.ip }}/{{ a.family }}{% endfor %};{% endfor %}", "ae0:None:False:True;eth1:9000:True:False 192.0.2.5/4 2001:db8::5/6;");
        is("{{ device.interfaces.count() }} {{ device.interfaces.filter(enabled=true).count() }} {{ device.interfaces.exclude(type='lag')|join }} {{ device.interfaces.filter(name__startswith='eth', mtu__gte=1500).first() }} {{ device.interfaces.filter(name='x').first() }} {{ device.interfaces.filter(name='x').exists() }}", "2 1 eth1 eth1 None False");
        is("{{ device.interfaces.order_by('-name')|join(',') }} {{ device.interfaces.all().reverse()|map(attribute='name')|list }} {{ device.interfaces.all()|length }} {{ device.interfaces.all()[1] }}", "eth1,ae0 ['eth1', 'ae0'] 2 eth1");
        is("{% for i in device.interfaces %}{{ i }}{% endfor %}", "TypeError: 'Manager' object is not iterable");
        is("{{ device.interfaces.values_list('name', flat=True) }} {{ device.interfaces.values('name', 'device__site__name')[0] }}", "['ae0', 'eth1'] {'name': 'ae0', 'device__site__name': 'Paris'}");
        is("{{ dcim.Device.objects.filter(site__region__slug='france', status='planned') }} {{ dcim.Device.objects.get(name='sw2').status }} {{ dcim.Site.objects.all().count() }}", "<QuerySet [<Device: sw2>]> planned 1");
        is("{{ dcim.Device.objects.filter(site=device.site).count() }} {{ dcim.Device.objects.filter(id__in=[1, 99]).count() }} {{ dcim.Device.objects.filter(tenant=none).count() }} {{ dcim.Device.objects.filter(pk=2) }}", "2 1 2 <QuerySet [<Device: sw2>]>");
        is("{{ dcim.Device.objects.get(name='none') }}", "DoesNotExist: Device matching query does not exist.");
        yes(run("{{ dcim.Device.objects.filter(colour='x').count() }}").starts_with("FieldError: "), "unknown field");
        is("{{ device.tags.all()|join }} {{ device.tags.names() }} {{ device.cf.ticket }} {{ device.custom_field_data }} {{ device.get_config_context().ntp }} {{ device.local_context_data }}", "Edge ['Edge'] 42 {'ticket': 42} 10.0.0.9 {'ntp': '10.0.0.9'}");
        is("{% for i in device.interfaces.filter(name='eth1') %}{{ i.connected_endpoints[0].device.name }} {{ i.link_peers[0] }} {{ i.cable.a_terminations[0] }} {{ i.parent_object }}{% endfor %}", "sw2 eth9 eth1 sw1");
        is("{{ ipam.IPAddress.objects.first().assigned_object.device }} {{ ipam.Prefix.objects.first().prefix }} {{ ipam.Prefix.objects.first().get_child_ips()|join }}", "sw1 192.0.2.0/24 192.0.2.5/26");
        yes(run("{{ device.created.year }} {{ device.created.strftime('%Y') }} {{ device.created }}").starts_with("20"), "times");
        // Nothing can be changed, and secrets stay secret.
        for (const char* s : {"{{ device.delete() }}", "{{ device.save() }}", "{{ device.interfaces.all().delete() }}", "{{ dcim.Device.objects.create(name='x') }}", "{{ extras.Webhook.objects.first().secret }}", "{{ users.User.objects.first().password }}", "{{ device.__class__ }}", "{{ device._meta }}", "{{ device.interfaces._db }}"}) {
            const std::string got = run(s);
            yes(got.starts_with("SecurityError") || got.empty(), std::string(s) + " gave " + got);
        }
        for (const char* s : {"{{ extras.Webhook.objects.values() }}", "{{ extras.Webhook.objects.values_list('secret') }}", "{{ extras.Webhook.objects.all()|map(attribute='secret')|list }}", "{{ users.User.objects.values() }}", "{{ users.User.objects.filter(password__startswith='pbkdf2').count() }}", "{{ users.Group.objects.filter(users__password__contains='a').count() }}"}) {
            const std::string got = run(s);
            yes(!got.contains("hush") && !got.contains("pbkdf2_") && !got.starts_with("1") && !got.starts_with("0"), std::string(s) + " gave " + got);
        }
        same(b.db_->scalar("SELECT count(*) FROM dcim_device"), 2, "still two devices");

        // Which template applies
        const auto tpl = [&](const char* name, const char* code, Json more = Json::object()) { more["name"] = name, more["template_code"] = code; return add("extras.configtemplate", more); };
        const Json own = tpl("own", "hostname {{ device.name }}\r\nntp {{ ntp }}"), roles = tpl("roles", "r");
        const auto chosen = [&] { b.store->forget(); return config_template_of(*b.store, device, b.row("dcim.device", sw)); };
        same(chosen(), nullptr, "none");
        b.change("dcim.devicerole", role, {{"config_template", roles}});
        same(chosen()["name"], "roles", "the role's");
        b.change("dcim.device", sw, {{"config_template", own}});
        same(chosen()["name"], "own", "its own");
        same(render_template(w, b.cat_->at("extras.configtemplate"), chosen(), {{"device", object_value(w, device, b.row("dcim.device", sw))}, {"ntp", "x"}}), "hostname sw1\nntp x", "rendered");
        same(environment_problem({{"trim_blocks", true}, {"undefined", "jinja2.StrictUndefined"}}), "", "fine");
        yes(environment_problem({{"loader", "x"}}).contains("not a permitted"), "not permitted");
        yes(environment_problem({{"undefined", "os.system"}}).contains("Invalid value"), "invalid");
    } catch (const std::exception& e) { std::println("STOPPED: {}", e.what()); return 1; }
    return report();
}
