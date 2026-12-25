// Edit forms, driven the way a browser would: render the page, read its fields back, change some, submit.
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

#include <inja/inja.hpp>

#include "bench.hpp"
#include "web/forms.hpp"

using Args = Query::Args;
static std::string root;

static std::string render(const std::string& name, Json data) {
    static inja::Environment env = [] {
        inja::Environment e(root + "/web/templates/");
        e.set_html_autoescape(true), e.set_trim_blocks(true), e.set_lstrip_blocks(true);
        return e;
    }();
    static std::map<std::string, inja::Template> cache;
    if (!cache.contains(name)) {
        std::ifstream in(root + "/web/templates/" + name);
        std::string text((std::istreambuf_iterator<char>(in)), {});
        text = std::regex_replace(text, std::regex(R"(\{% extends "layout.html" %\}\n|\{% (block content|endblock) %\})"), "");  // without the page around it
        cache.emplace(name, env.parse(text));
    }
    data["csrf"] = "secret";
    return env.render(cache.at(name), nlohmann::json(data));
}

static std::string decode(std::string s) {
    for (const auto& [from, to] : {std::pair{"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&#39;", "'"}, {"&#x27;", "'"}, {"&amp;", "&"}})
        for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; ++at) s.replace(at, std::string_view(from).size(), to);
    return s;
}
static std::string attribute(const std::string& tag, const std::string& name) {
    const auto at = tag.find(" " + name + "=\"");
    if (at == std::string::npos) return "";
    const auto from = at + name.size() + 3;
    return decode(tag.substr(from, tag.find('"', from) - from));
}
// What a browser would send for this page.
static Args posted(const std::string& html) {
    Args out;
    std::string select;
    bool chosen = false;
    for (size_t at = html.find("<form"); (at = html.find('<', at)) != std::string::npos;) {
        const size_t end = html.find('>', at);
        std::string tag = html.substr(at, end - at);
        std::ranges::replace(tag, '\n', ' ');
        const std::string name = attribute(tag, "name"), type = attribute(tag, "type");
        at = end;
        if (tag.starts_with("<input") && !name.empty() && ((type != "checkbox") || tag.contains(" checked"))) out.push_back({name, attribute(tag, "value")});
        if (tag.starts_with("<textarea")) {
            std::string text = decode(html.substr(end + 1, html.find("</textarea>", end) - end - 1)), crlf;
            if (text.starts_with('\n')) text.erase(0, 1);  // HTML drops the first line break
            for (char c : text) crlf += c == '\n' ? "\r\n" : std::string(1, c);
            out.push_back({name, crlf});
        }
        if (tag.starts_with("<select")) select = name, chosen = false;
        if (tag.starts_with("<option") && !select.empty()) {
            if (tag.contains(" selected")) {
                if (chosen) out.back().second = attribute(tag, "value");
                else out.push_back({select, attribute(tag, "value")});
                chosen = true;
            } else if (!chosen && (out.empty() || out.back().first != select)) out.push_back({select, attribute(tag, "value")});  // the first one, unless another is selected
            else continue;
            chosen = chosen || tag.contains(" selected");
        }
        if (tag.starts_with("</select")) select.clear();
    }
    return out;
}
static Args with(Args args, const Args& changes) {
    std::set<std::string> done;
    for (const auto& [k, v] : changes) {
        if (done.insert(k).second) std::erase_if(args, [&](const auto& a) { return a.first == k; });
        args.push_back({k, v});
    }
    return args;
}
static Json field(const Json& page, const std::string& name) {
    for (const Json& s : page["sections"])
        for (const Json& f : s["items"])
            if (f["name"] == name) return f;
    return nullptr;
}

// Every stored object must come back unchanged from its own form.
static void round_trip(const Catalog& cat, Db& db, int most) {
    int objects = 0;
    for (const auto& [key, e] : cat.entries()) {
        if (!editable(e)) continue;
        Store s(cat, db, User::system(), Config::load(db));
        for (const Json& row : Query(cat, e).rows(db, most)) {
            const Json got = form_input(s, e, row, posted(render("form.html", {{"form", form_page(s, e, row, {}, nullptr)}})));
            if (++objects, got != Json::object()) same(got, Json::object(), "unchanged " + key + " " + Store::id(e, row).dump());
        }
    }
    yes(objects > 0, "objects went through their forms");
    std::println("{} objects went through their forms", objects);
}

int main(int argc, char** argv) {
    root = argv[1];
    try {
        if (argc > 2) {  // on real data: a database that may be read
            Db db(argv[2]);
            const Catalog cat(root + "/spec/connections.json", db);
            round_trip(cat, db, argc > 3 ? std::atoi(argv[3]) : 40);
            return report();
        }
        Bench b(root);
        Db& db = *b.db_;
        const Catalog& cat = *b.cat_;
        const auto page = [&](const char* key, const Json& row = nullptr, const Args& given = {}, const Json& errors = nullptr) { return form_page(*b.store, cat.at(key), row, given, errors); };
        const auto html = [&](const Json& p) { return render("form.html", {{"form", p}}); };
        // Fills in the add form and saves it.
        const auto add = [&](const char* key, const Args& values) -> Json {
            const Args args = with(posted(html(page(key))), values);
            return b.attempt([&](Writer& w) -> Json { return w.create(cat.at(key), form_input(*b.store, cat.at(key), nullptr, args)); });
        };
        const auto edit = [&](const char* key, const Json& id, const Args& values) -> Json {
            const Json row = b.row(key, id);
            const Args args = with(posted(html(page(key, row))), values);
            return b.attempt([&](Writer& w) -> Json { w.update(cat.at(key), id, form_input(*b.store, cat.at(key), row, args), true); return nullptr; });
        };
        const auto made = [&](const char* key, const Args& values) {
            const Json id = add(key, values);
            yes(id.is_number(), std::string("add ") + key + ": " + id.dump());
            return id;
        };
        const auto id = [](const Json& v) { return v.dump(); };

        int forms = 0;
        for (const auto& [key, e] : cat.entries()) {
            if (!editable(e)) continue;
            ++forms;
            try {
                const Json p = form_page(*b.store, e, nullptr, {}, nullptr);
                const Args sent = posted(html(p));
                yes(!sent.empty(), key + " has fields");
                for (const Json& s : p["sections"])
                    for (const Json& f : s["items"]) {
                        yes(f["label"] != "", key + "." + f["name"].get<std::string>() + " has a label");
                        const std::string first = f["kind"] == "typed" || f["kind"] == "ends" ? f["type_name"] : f["kind"] == "mappings" ? f["parts"][0] : f["name"];
                        yes(std::ranges::contains(sent, first, &Args::value_type::first), key + "." + first + " is sent");
                    }
            } catch (const std::exception& why) { same(std::string(why.what()), "", "the add form of " + key); }
        }
        yes(forms > 100, "there are forms: " + std::to_string(forms));
        yes(!editable(cat.at("core.objectchange")), "the change log cannot be edited");

        // Ordinary fields
        const Json tag = made("extras.tag", {{"name", "Core"}, {"slug", "core"}, {"color", "#FF7F57"}});
        same(b.row("extras.tag", tag)["color"], "ff7f57", "a colour from the browser");
        const Json region = made("dcim.region", {{"name", "Europe"}, {"slug", "europe"}});
        const Json site = made("dcim.site", {{"name", "HQ \"1\" <a>"}, {"slug", "hq"}, {"region", id(region)}, {"time_zone", "Europe/Zurich"}, {"latitude", "47.5"}, {"comments", "\r\none\r\ntwo\r\n"}, {"tags", ""}, {"tags", id(tag)}});
        const Json row = b.row("dcim.site", site);
        same(Json{row["status"], row["region_id"], row["latitude"], row["comments"], row["name"]}, Json{"active", region, 47.5, "one\ntwo", "HQ \"1\" <a>"}, "a site is stored as entered, with defaults");
        const Json before = b.changes();
        same(form_input(*b.store, cat.at("dcim.site"), row, posted(html(page("dcim.site", row)))), Json::object(), "nothing changed, nothing sent");
        same(form_input(*b.store, cat.at("dcim.site"), row, with(posted(html(page("dcim.site", row))), {{"changelog_message", "why"}})), Json::object(), "not even with a reason");
        same(edit("dcim.site", site, {{"description", "New"}, {"region", ""}, {"tags", ""}, {"changelog_message", "moved"}}), Json(), "edit it");
        same(Json{b.row("dcim.site", site)["description"], b.row("dcim.site", site)["region_id"], b.changes()}, Json{"New", nullptr, before.get<int>() + 1}, "only that changed, in one step");
        same(db.scalar("SELECT message FROM core_objectchange ORDER BY id DESC LIMIT 1"), "moved", "with its reason");
        same(db.scalar("SELECT count(*) FROM extras_taggeditem"), 0, "tags are taken off");
        same(form_input(*b.store, cat.at("dcim.site"), nullptr, {{"name", "X"}, {"slug", "x"}}), Json{{"name", "X"}, {"slug", "x"}}, "fields that were not in the form are not touched");
        same(edit("dcim.site", site, {{"_seen", "2020-01-01T00:00:00.000000Z"}, {"name", "Y"}})["body"]["detail"], "Someone else changed this while you were editing. Save again to keep your version.", "an outdated form");

        // Mistakes
        const Args wrong = with(posted(html(page("dcim.site"))), {{"name", ""}, {"slug", "a b"}, {"latitude", "north"}});
        const Json rejected = b.attempt([&](Writer& w) -> Json { return w.create(cat.at("dcim.site"), form_input(*b.store, cat.at("dcim.site"), nullptr, wrong)); });
        same(rejected["status"], 400, "wrong input is refused");
        const Json again = page("dcim.site", nullptr, wrong, rejected["body"]);
        same(Json{field(again, "name")["error"], field(again, "latitude")["error"], field(again, "latitude")["value"], field(again, "description")["error"]}, Json{"This field is required.", "A valid number is required.", "north", ""}, "each mistake is beside its field, with what was typed");
        yes(field(again, "slug")["error"] != "", "an address with a space");
        yes(html(again).contains("id=\"f-name-error\""), "and is shown");
        same(page("dcim.site", nullptr, {}, {{"detail", "No."}, {all_fields, {"Neither."}}, {"other", {"Hm."}}})["errors"], Json{"No.", "Neither.", "Other: Hm."}, "the rest is at the top");

        // Generic pairs, presets
        const Json prefix = made("ipam.prefix", {{"prefix", "192.0.2.0/24"}, {"scope_type", "dcim.site"}, {"scope_id", id(site)}, {"is_pool", ""}, {"is_pool", "on"}});
        same(Json{b.row("ipam.prefix", prefix)["_site_id"], b.row("ipam.prefix", prefix)["is_pool"]}, Json{site, 1}, "a prefix in a site");
        same(add("ipam.prefix", {{"prefix", "192.0.2.0/25"}, {"scope_type", "dcim.site"}})["body"], Json{{"scope", {"Choose an object."}}}, "a type without an object");
        same(edit("ipam.prefix", prefix, {{"scope_type", ""}, {"scope_id", ""}, {"is_pool", ""}}), Json(), "take it out of the site");
        same(Json{b.row("ipam.prefix", prefix)["scope_id"], b.row("ipam.prefix", prefix)["is_pool"]}, Json{nullptr, 0}, "and unticked");
        const Json preset = page("ipam.prefix", nullptr, {{"scope_type", "dcim.site"}, {"scope_id", id(site)}, {"status", "reserved"}});
        same(field(preset, "scope")["picker"]["chosen"], Json{{{"value", id(site)}, {"text", "HQ \"1\" <a>"}}}, "a preset object is named");
        const Args from_preset = posted(html(preset));
        yes(std::ranges::contains(from_preset, Args::value_type{"scope_type", "dcim.site"}) && std::ranges::contains(from_preset, Args::value_type{"status", "reserved"}), "and sent");
        const Json group = made("ipam.vlangroup", {{"name", "G"}, {"slug", "g"}, {"vid_ranges", "1-10, 20"}});
        same(b.row("ipam.vlangroup", group)["total_vlan_ids"], 11, "number ranges");
        same(field(page("ipam.vlangroup", b.row("ipam.vlangroup", group)), "vid_ranges")["value"], "1-10, 20", "shown the same way");
        same(add("ipam.vlangroup", {{"name", "H"}, {"slug", "h"}, {"vid_ranges", "ten"}})["body"], Json{{"vid_ranges", {"Enter numbers and ranges, such as 1-10, 20."}}}, "not a number");

        // Devices, their parts and cables
        const Json maker = made("dcim.manufacturer", {{"name", "Acme"}, {"slug", "acme"}}), role = made("dcim.devicerole", {{"name", "Switch"}, {"slug", "switch"}});
        const Json type = made("dcim.devicetype", {{"manufacturer", id(maker)}, {"model", "S1"}, {"slug", "s1"}});
        const Json rear_sample = made("dcim.rearporttemplate", {{"device_type", id(type)}, {"name", "R1"}, {"type", "lc"}, {"positions", "2"}});
        made("dcim.frontporttemplate", {{"device_type", id(type)}, {"name", "F1"}, {"type", "lc"}, {"rear_ports.position", "1"}, {"rear_ports.rear_port", id(rear_sample)}, {"rear_ports.rear_port_position", "2"}});
        const auto device = [&](const char* name) { return made("dcim.device", {{"name", name}, {"device_type", id(type)}, {"role", id(role)}, {"site", id(site)}}); };
        const Json d1 = device("sw1"), d2 = device("sw2");
        const Json front = db.scalar("SELECT id FROM dcim_frontport WHERE device_id = ?1", {d1}), rear = db.scalar("SELECT id FROM dcim_rearport WHERE device_id = ?1", {d1});
        const Json f_page = page("dcim.frontport", b.row("dcim.frontport", front));
        same(field(f_page, "rear_ports")["mappings"].size(), 2u, "its one connection, and room for another");
        same(form_input(*b.store, cat.at("dcim.frontport"), b.row("dcim.frontport", front), posted(html(f_page))), Json::object(), "port mappings come back unchanged");
        same(edit("dcim.frontport", front, {{"rear_ports.position", "1"}, {"rear_ports.rear_port", id(rear)}, {"rear_ports.rear_port_position", "1"}}), Json(), "map it elsewhere");
        same(db.scalar("SELECT rear_port_position FROM dcim_portmapping WHERE front_port_id = ?1", {front}), 1, "to position 1");
        const Json v10 = made("ipam.vlan", {{"name", "Ten"}, {"vid", "10"}}), v20 = made("ipam.vlan", {{"name", "Twenty"}, {"vid", "20"}});
        const Json e1 = made("dcim.interface", {{"device", id(d1)}, {"name", "eth1"}, {"type", "1000base-t"}, {"mode", "tagged"}, {"untagged_vlan", id(v10)}, {"tagged_vlans", ""}, {"tagged_vlans", id(v10)}, {"tagged_vlans", id(v20)}, {"mac_address", "001122aabbcc"}});
        same(db.scalar("SELECT count(*) FROM dcim_interface_tagged_vlans WHERE interface_id = ?1", {e1}), 2, "VLANs on an interface");
        same(form_input(*b.store, cat.at("dcim.interface"), b.row("dcim.interface", e1), posted(html(page("dcim.interface", b.row("dcim.interface", e1))))), Json::object(), "an interface comes back unchanged");
        const Json e2 = made("dcim.interface", {{"device", id(d2)}, {"name", "eth1"}, {"type", "1000base-t"}});
        const Json c_page = page("dcim.cable", nullptr, {{"a_terminations", "dcim.interface:" + id(e1)}, {"b_terminations.type", "dcim.frontport"}});
        same(field(c_page, "a_terminations")["picker"]["chosen"], Json{{{"value", "dcim.interface:" + id(e1)}, {"text", "sw1 › eth1"}}}, "one end of a cable from the address");
        yes(std::ranges::contains(posted(html(c_page)), Args::value_type{"b_terminations.type", "dcim.frontport"}), "and the type of the other");
        const Json cable = made("dcim.cable", {{"a_terminations", "dcim.interface:" + id(e1)}, {"b_terminations", "dcim.interface:" + id(e2)}, {"length", "2"}, {"length_unit", "m"}});
        same(form_input(*b.store, cat.at("dcim.cable"), b.row("dcim.cable", cable), posted(html(page("dcim.cable", b.row("dcim.cable", cable))))), Json::object(), "a cable comes back unchanged");
        same(edit("dcim.cable", cable, {{"b_terminations", "dcim.frontport:" + id(front)}}), Json(), "plug it in elsewhere");
        same(b.row("dcim.frontport", front)["cable_id"], cable, "it is there");
        const Json reject = add("dcim.cable", {{"a_terminations", "dcim.interface:" + id(e1)}});
        yes(!page("dcim.cable", nullptr, {}, reject["body"])["errors"].empty(), "half a cable");

        // A module brings its parts, unless the box is cleared
        {
            const Json card = b.add("dcim.moduletype", {{"model", "Card"}, {"manufacturer", db.scalar("SELECT min(id) FROM dcim_manufacturer")}}), holder = device("sw3");
            b.add("dcim.interfacetemplate", {{"module_type", card}, {"name", "card-{module}"}, {"type", "10gbase-x-sfpp"}});
            const Json one = b.add("dcim.modulebay", {{"device", holder}, {"name", "M1"}, {"position", "1"}}), two = b.add("dcim.modulebay", {{"device", holder}, {"name", "M2"}, {"position", "2"}}), three = b.add("dcim.modulebay", {{"device", holder}, {"name", "M3"}, {"position", "3"}});
            const Args blank_form = posted(html(page("dcim.module")));
            yes(std::ranges::contains(blank_form, std::pair<std::string, std::string>("replicate_components", "on")), "ticked to begin with");
            const Args in = with(blank_form, {{"device", id(holder)}, {"module_bay", id(one)}, {"module_type", id(card)}});
            const auto make = [&](const Args& args) { return b.attempt([&](Writer& w) -> Json { return w.create(cat.at("dcim.module"), form_input(*b.store, cat.at("dcim.module"), nullptr, args)); }); };
            const Json full = make(in);
            yes(full.is_number(), "add a module: " + full.dump());
            same(db.scalar("SELECT name FROM dcim_interface WHERE module_id = ?1", {full}), "card-1", "with its port");
            Args without = with(in, {{"module_bay", id(two)}});
            std::erase_if(without, [](const auto& x) { return x.first == "replicate_components" && x.second == "on"; });
            const Json bare = make(without);
            yes(bare.is_number(), "add a bare module: " + bare.dump());
            same(db.scalar("SELECT count(*) FROM dcim_interface WHERE module_id = ?1", {bare}), 0, "without");
            const Json row = b.row("dcim.module", full);
            const std::string edit = html(page("dcim.module", row));
            yes(!edit.contains("replicate_components") && !edit.contains("adopt_components"), "not asked again later");
            const Json moved = b.attempt([&](Writer& w) -> Json { w.update(cat.at("dcim.module"), full, form_input(*b.store, cat.at("dcim.module"), row, with(posted(edit), {{"module_bay", id(three)}})), true); return nullptr; });
            same(moved, Json(), "move it by choosing another bay");
            same(db.scalar("SELECT name FROM dcim_interface WHERE module_id = ?1", {full}), "card-3", "its port is renamed");
        }

        // What an event rule passes on is part of its form only
        {
            const Json hook = made("extras.webhook", {{"name", "Hook"}, {"payload_url", "http://127.0.0.1:9/"}});
            const Args in{{"name", "Rule"}, {"object_types", "dcim.site"}, {"event_types", "object_created"}, {"action_type", "webhook"}, {"action_object_type", "extras.webhook"}, {"action_object_id", id(hook)}, {"enabled", ""}, {"action_data", R"({"team": "core"})"}};
            const Json rule = made("extras.eventrule", in);
            same(Json::parse(b.row("extras.eventrule", rule)["action_data"].get<std::string>()), Json{{"team", "core"}}, "data for the action");
            same(form_input(*b.store, cat.at("extras.eventrule"), b.row("extras.eventrule", rule), posted(html(page("extras.eventrule", b.row("extras.eventrule", rule))))), Json::object(), "it comes back unchanged");
            same(edit("extras.eventrule", rule, {{"action_data", "[1]"}})["body"], Json{{"action_data", {"Action data must be a JSON object or null."}}}, "but not just anything");
            same(edit("extras.eventrule", rule, {{"action_data", ""}}), Json(), "and can be cleared");
        }

        // Custom fields
        const Json set = made("extras.customfieldchoiceset", {{"name", "Sizes"}, {"extra_choices", "s:Small\r\nl\\:x:Large\r\nm"}, {"choice_colors", "s:red"}});
        same(Json::parse(b.row("extras.customfieldchoiceset", set)["extra_choices"].get<std::string>()), Json::parse(R"([["s", "Small"], ["l:x", "Large"], ["m", "m"]])"), "choices, one per line");
        same(form_input(*b.store, cat.at("extras.customfieldchoiceset"), b.row("extras.customfieldchoiceset", set), posted(html(page("extras.customfieldchoiceset", b.row("extras.customfieldchoiceset", set))))), Json::object(), "come back unchanged");
        const auto custom = [&](const char* name, const char* kind, Args more = {}) {
            more.insert(more.end(), {{"name", name}, {"type", kind}, {"object_types", ""}, {"object_types", "dcim.region"}});
            return made("extras.customfield", more);
        };
        custom("t", "text", {{"default", "\"hello\""}, {"validation_regex", "^h"}}), custom("n", "integer"), custom("x", "decimal"), custom("b", "boolean", {{"default", "true"}}), custom("d", "date"), custom("at", "datetime"), custom("j", "json"),
            custom("l", "longtext"), custom("u", "url"), custom("c", "select", {{"choice_set", id(set)}}), custom("cc", "multiselect", {{"choice_set", id(set)}}), custom("o", "object", {{"related_object_type", "dcim.site"}}), custom("oo", "multiobject", {{"related_object_type", "dcim.site"}});
        const Json r_page = page("dcim.region");
        same(Json{field(r_page, "cf_t")["value"], field(r_page, "cf_b")["value"]}, Json{"hello", "true"}, "custom fields start with their defaults");
        const Json r2 = made("dcim.region", {{"name", "Asia"}, {"slug", "asia"}, {"cf_n", "5"}, {"cf_x", "1.5"}, {"cf_b", "false"}, {"cf_d", "2024-02-29"}, {"cf_at", "2024-02-29T10:30"}, {"cf_j", "{\"a\": [1]}"}, {"cf_l", "a\r\nb"}, {"cf_u", "https://x.test"},
                                              {"cf_c", "s"}, {"cf_cc", ""}, {"cf_cc", "s"}, {"cf_cc", "m"}, {"cf_o", id(site)}, {"cf_oo", ""}, {"cf_oo", id(site)}});
        const Json data = Json::parse(b.row("dcim.region", r2)["custom_field_data"].get<std::string>());
        const Json want{{"t", "hello"}, {"n", 5}, {"x", 1.5}, {"b", false}, {"d", "2024-02-29"}, {"at", "2024-02-29T10:30"}, {"j", {{"a", {1}}}}, {"l", "a\nb"}, {"u", "https://x.test"}, {"c", "s"}, {"cc", {"s", "m"}}, {"o", site}, {"oo", {site}}};
        for (const auto& [k, v] : want.items()) same(data.value(k, Json()), v, "custom field " + k);
        same(form_input(*b.store, cat.at("dcim.region"), b.row("dcim.region", r2), posted(html(page("dcim.region", b.row("dcim.region", r2))))), Json::object(), "custom fields come back unchanged");
        same(edit("dcim.region", r2, {{"cf_n", ""}}), Json(), "empty one");
        same(Json::parse(b.row("dcim.region", r2)["custom_field_data"].get<std::string>())["n"], Json(), "it is empty, the others stay");
        const Json bad = edit("dcim.region", r2, {{"cf_t", "bye"}});
        same(field(page("dcim.region", b.row("dcim.region", r2), {{"cf_t", "bye"}}, bad["body"]), "cf_t")["error"], "Value must match regex '^h'", "a custom field's mistake is beside it");
        same(edit("dcim.region", r2, {{"cf_j", "{"}})["body"], Json{{"cf_j", {"Enter valid JSON."}}}, "broken JSON");
        // every kind of message lands on its own field and nowhere else
        const auto placed = [&](const Json& errors, const char* name, const std::string& message) {
            const Json p = page("dcim.region", b.row("dcim.region", r2), {}, errors);
            Json got = Json::object();
            for (const char* f : {"cf_t", "cf_n", "cf_j", "cf_o", "cf_cc"})
                if (field(p, f)["error"] != "") got[f] = field(p, f)["error"];
            same(Json{got, p["errors"]}, Json{{{name, message}}, Json::array()}, "placed: " + errors.dump());
        };
        for (const auto& [name, value] : {std::pair{"cf_j", "{"}, std::pair{"cf_o", "999"}})
            placed(edit("dcim.region", r2, {{name, value}})["body"], name, name == std::string("cf_j") ? "Enter valid JSON." : "Select a valid choice.");
        placed({{all_fields, {"Invalid value for custom field 'cc': Invalid choice(s) (['t', 'n']) for choice set Sizes."}}}, "cf_cc", "Invalid choice(s) (['t', 'n']) for choice set Sizes.");
        placed({{all_fields, {"Missing required custom field 't'."}}}, "cf_t", "Missing required custom field 't'.");
        placed({{all_fields, {"Custom field 'n' must have a unique value."}}}, "cf_n", "Custom field 'n' must have a unique value.");

        // Users and permissions
        const Json bob = made("users.user", {{"username", "bob"}, {"password", "Correct-Horse-2"}});
        const Json u_page = page("users.user", b.row("users.user", bob));
        yes(!html(u_page).contains("pbkdf2") && field(u_page, "password")["value"] == "", "a password never comes back");
        same(form_input(*b.store, cat.at("users.user"), b.row("users.user", bob), posted(html(u_page))), Json::object(), "and is kept when left empty");
        made("users.objectpermission", {{"name", "HQ"}, {"object_types", ""}, {"object_types", "dcim.site"}, {"object_types", "dcim.device"}, {"object_types", "dcim.interface"}, {"actions", ""}, {"actions", "view"}, {"constraints", ""}, {"users", ""}, {"users", id(bob)}});
        made("dcim.site", {{"name", "Lab"}, {"slug", "lab"}});
        same(picks(*b.store, "dcim.site", {{"q", "la"}})["items"], Json{{{"value", "2"}, {"text", "Lab"}, {"chip", "Lab"}, {"note", ""}}}, "find an object");
        same(picks(*b.store, "dcim.interface", {{"q", "sw2 eth"}})["items"].size(), 1u, "a port, by its device");
        same(picks(*b.store, "dcim.interface", {{"q", "sw2 eth"}})["items"][0]["note"], "sw2", "which is named beside it");
        same(picks(*b.store, "dcim.interface", {{"device_id", id(d1)}, {"no_such_filter", "1"}})["items"].size(), 1u, "limited by the other fields; unknown filters do not matter");
        yes(render("_picks.html", {{"picks", picks(*b.store, "dcim.site", {})}}).contains("role=\"option\" data-value=\"1\""), "as a list to choose from");
        const User as_bob = User::load(db, cat, bob);
        db.query("UPDATE users_objectpermission SET constraints = ?1 WHERE name = 'HQ'", {"{\"name__startswith\": \"HQ\"}"});
        const User limited = User::load(db, cat, bob);
        b.act_as(limited);
        same(picks(*b.store, "dcim.site", {})["items"].size(), 1u, "only objects the user may see are offered");
        same(picks(*b.store, "dcim.region", {})["items"].size(), 0u, "and only types");
        same(field(page("ipam.prefix", nullptr, {{"scope_type", "dcim.site"}, {"scope_id", "2"}}), "scope")["picker"]["chosen"][0]["text"], "#2", "nor does the form name others");
        b.act_as(b.admin);

        // Deleting
        const Json n = b.changes(), gone = delete_page(*b.store, cat.at("dcim.device"), b.row("dcim.device", d1));
        same(gone["refusal"], "", "a device may go");
        yes(gone["total"].get<int>() >= 3 && render("delete.html", {{"deletion", gone}}).contains("eth1"), "its parts go with it: " + gone.dump());
        same(Json{b.changes(), b.row("dcim.device", d1)["name"], db.scalar("SELECT count(*) FROM dcim_interface WHERE device_id = ?1", {d1})}, Json{n, "sw1", 1}, "but nothing was deleted");
        const Json kept = delete_page(*b.store, cat.at("dcim.site"), b.row("dcim.site", site));
        yes(kept["refusal"].get<std::string>().starts_with("Unable to delete object.") && render("delete.html", {{"deletion", kept}}).contains("cannot be deleted"), "a site with devices stays");
        same(b.changes(), n, "and the history is as it was");

        round_trip(cat, db, 50);
        // The same over the demo data, in a copy
        const std::filesystem::path demo = root + "/reference/demo.sqlite", copy = std::filesystem::temp_directory_path() / ("nbx-forms-" + random_text(8) + ".sqlite");
        if (std::filesystem::exists(demo)) {
            std::filesystem::copy_file(demo, copy);
            {
                Db real(copy.string());
                const Catalog c(root + "/spec/connections.json", real);
                round_trip(c, real, 6);
            }
            for (const char* x : {"", "-wal", "-shm"}) std::filesystem::remove(copy.string() + x);
        }
    } catch (const std::exception& e) {
        std::println(stderr, "STOPPED: {}", e.what());
        ++failures;
    }
    return report();
}
