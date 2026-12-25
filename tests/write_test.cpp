// Creating, changing and deleting objects on a new, empty database.
#include "bench.hpp"

int main(int, char** argv) {
    try {
        Bench b(argv[1]);
        Db& db = *b.db_;
        Store& s = *b.store;
        const Catalog& cat = *b.cat_;
        int& request = b.request;
        const auto add = [&](const char* key, const Json& in) { return b.add(key, in); };
        const auto change = [&](const char* key, const Json& id, const Json& in) { return b.change(key, id, in); };
        const auto drop = [&](const char* key, const Json& id) { return b.drop(key, id); };
        const auto changes = [&] { return b.changes(); };
        const auto last = [&](const char* columns) { return db.query(std::string("SELECT ") + columns + " FROM core_objectchange ORDER BY id DESC LIMIT 1").at(0); };

        // Regions are a tree
        const Json europe = add("dcim.region", {{"name", "Europe"}, {"slug", "europe"}});
        yes(europe.is_number(), "create a region: " + europe.dump());
        const Json france = add("dcim.region", {{"name", "France"}, {"slug", "france"}, {"parent", europe}}), paris = add("dcim.region", {{"name", "Paris"}, {"slug", "paris"}, {"parent", {{"slug", "france"}}}});
        same(s.get(cat.at("dcim.region"), paris)["sort_path"], "Europe\tFrance\tParis", "sorted below its parents");
        same(change("dcim.region", europe, {{"parent", paris}})["body"], Json{{"parent", {"Cannot assign self or a descendant as parent."}}}, "no loops");
        same(change("dcim.region", france, {{"parent", nullptr}, {"name", "La France"}}), Json(), "move a branch");
        same(s.get(cat.at("dcim.region"), paris)["sort_path"], "La France\tParis", "the branch follows");
        same(add("dcim.region", {{"name", "La France"}, {"slug", "x"}})["body"], Json{{all_fields, {"A region with this name already exists."}}}, "a name taken at the top level");

        // Input
        same(add("dcim.site", Json::object())["body"], Json{{"name", {"This field is required."}}, {"slug", {"This field is required."}}}, "required fields");
        same(add("dcim.site", {{"name", "A"}, {"slug", "not a slug"}, {"status", "gone"}, {"region", 999}, {"latitude", "x"}})["body"],
             Json{{"slug", {"Enter a valid \"slug\" consisting of letters, numbers, underscores or hyphens."}}, {"status", {"gone is not a valid choice."}}, {"region", {"Related object not found using the provided numeric ID: 999"}}, {"latitude", {"A valid number is required."}}},
             "every wrong field is named");

        // Decimals count by digits and exponent, as NetBox's Decimal does, never by the length of a formatted number
        {
            const Json there = add("dcim.site", {{"name", "Pin"}, {"slug", "pin"}});
            const auto latitude = [&](const Json& v) -> Json {
                const Json out = change("dcim.site", there, {{"latitude", v}});
                return out.is_null() ? Json(s.get(cat.at("dcim.site"), there)["latitude"]) : out["body"]["latitude"][0];
            };
            const auto all = [&](const Json& given, const Json& want) {
                for (const Json& v : given) same(latitude(v), want, "latitude " + v.dump().substr(0, 40));
            };
            all({0.000001, "1e-6"}, 0.000001);
            all({1.0000000, "1", " 1.00 "}, 1);
            all({"1.5e1", "1_5"}, 15);
            all({"+.5e+1", "5."}, 5);
            all({-90, "-9000e-2"}, -90);
            all({"0E-6", -0.0}, 0);
            all({"1.0000000", "1.0000000e0", "10000000e-7", "1e-7", 1e-7, "0E-7", "0.0000000"}, "Ensure that there are no more than 6 decimal places.");
            all({123456789, 99999999.0, 1e15, 1e16, 1e29, "1e1000000000", "1e-1000000000", "1e999999999999999999"}, "Ensure that there are no more than 8 digits in total.");
            all({100, 100.0, 99999999, "0E+5"}, "Ensure that there are no more than 2 digits before the decimal point.");
            all({"NaN", "-Infinity", "sNaN", "1e99999999999999999999", "0e99999999999999999999", true, ".", "1e", "0x1"}, "A valid number is required.");
            all({std::string(1001, '0')}, "String value too large.");
            all({"90.000001"}, "Ensure this value is less than or equal to 90.0.");
            all({"-90.000001"}, "Ensure this value is greater than or equal to -90.0.");
            all({""}, nullptr);
        }

        // Tags, custom fields and the change log
        const Json red = add("extras.tag", {{"name", "Red"}, {"slug", "red"}}), blue = add("extras.tag", {{"name", "Blue"}, {"slug", "blue"}});
        yes(add("extras.customfield", {{"name", "floor"}, {"type", "integer"}, {"object_types", {"dcim.site"}}, {"default", 3}, {"validation_maximum", 9}}).is_number(), "create a custom field");
        const Json before = changes();
        const Json site = add("dcim.site", {{"name", "HQ"}, {"slug", "hq"}, {"region", paris}, {"latitude", 48.85}, {"tags", {{{"name", "Red"}}, blue}}});
        yes(site.is_number(), "create a site: " + site.dump());
        same(changes().get<int>() - before.get<int>(), 1, "one change record, tags included");
        const Json record = last("action, object_repr, user_name, request_id, prechange_data, postchange_data");
        const Json after = Json::parse(record["postchange_data"].get<std::string>());
        same(Json{record["action"], record["object_repr"], record["user_name"], record["prechange_data"]}, Json{"create", "HQ", "admin", nullptr}, "who did what");
        same(Json{after["tags"], after["custom_fields"], after["latitude"], after["region"]}, Json{{"Blue", "Red"}, {{"floor", 3}}, "48.850000", paris}, "the object as it became");
        same(change("dcim.site", site, {{"custom_fields", {{"floor", 12}}}})["body"], Json{{all_fields, {"Invalid value for custom field 'floor': Value must not exceed 9"}}}, "custom field limits");
        same(change("dcim.site", site, {{"custom_fields", {{"attic", 1}}}})["status"], 400, "unknown custom fields");
        const Json quiet = changes();
        same(change("dcim.site", site, {{"name", "HQ"}}), Json(), "saving without a change");
        same(changes(), quiet, "leaves no record");
        same(change("dcim.site", site, {{"remove_tags", {red}}, {"description", "Main"}}), Json(), "change a site");
        same(changes().get<int>() - quiet.get<int>(), 1, "one record for fields and tags");
        const Json diff = last("prechange_data, postchange_data");
        same(Json{Json::parse(diff["prechange_data"].get<std::string>())["tags"], Json::parse(diff["postchange_data"].get<std::string>())["tags"]}, Json{{"Blue", "Red"}, Json::array({"Blue"})}, "tags before and after");

        // Uniqueness and circuits
        same(add("dcim.site", {{"name", "HQ"}, {"slug", "hq2"}})["status"], 400, "a site name twice");
        const Json p1 = add("circuits.provider", {{"name", "One"}, {"slug", "one"}}), p2 = add("circuits.provider", {{"name", "Two"}, {"slug", "two"}});
        const Json account = add("circuits.provideraccount", {{"provider", p2}, {"account", "77"}}), type = add("circuits.circuittype", {{"name", "Fibre"}, {"slug", "fibre"}});
        same(add("circuits.circuit", {{"cid", "C1"}, {"provider", p1}, {"type", type}, {"provider_account", account}})["body"], Json{{"provider_account", {"The assigned account must belong to the assigned provider."}}}, "someone else's account");
        const Json circuit = add("circuits.circuit", {{"cid", "C1"}, {"provider", p1}, {"type", type}});
        const Json end = add("circuits.circuittermination", {{"circuit", circuit}, {"term_side", "A"}, {"termination_type", "dcim.site"}, {"termination_id", site}});
        yes(end.is_number(), "terminate a circuit: " + end.dump());
        same(s.get(cat.at("circuits.circuit"), circuit)["termination_a_id"], end, "the circuit knows its end");

        // Addresses
        const auto prefix = [&](const char* p, Json more = Json::object()) { more["prefix"] = p; return add("ipam.prefix", more); };
        const Json p8 = prefix("10.0.0.0/8"), p24 = prefix("10.1.2.0/24"), p16 = prefix("10.1.0.0/16", {{"scope_type", "dcim.site"}, {"scope_id", site}});
        const auto place = [&](const Json& id) { const Json& r = s.get(cat.at("ipam.prefix"), id); return Json{r["_depth"], r["_children"]}; };
        same(Json{place(p8), place(p16), place(p24)}, Json{{0, 2}, {1, 1}, {2, 0}}, "prefixes know their place");
        same(s.get(cat.at("ipam.prefix"), p16)["_region_id"], paris, "a prefix knows its site's region");
        same(prefix("10.1.2.3/24")["body"], Json{{"prefix", {"10.1.2.3/24 is not a valid prefix. Did you mean 10.1.2.0/24?"}}}, "host bits in a prefix");
        same(prefix("10.1.2.0/24")["body"], Json{{"prefix", {"Duplicate prefix found in global table: 10.1.2.0/24"}}}, "a prefix twice");
        same(change("ipam.prefix", p16, {{"prefix", "192.168.0.0/16"}}), Json(), "move a prefix");
        same(Json{place(p8), place(p16), place(p24)}, Json{{0, 1}, {0, 0}, {1, 0}}, "everyone's place is updated");
        const Json ip = add("ipam.ipaddress", {{"address", "10.1.2.10/24"}, {"dns_name", "Web.Example.COM"}});
        same(s.get(cat.at("ipam.ipaddress"), ip)["dns_name"], "web.example.com", "names in lower case");
        same(add("ipam.ipaddress", {{"address", "10.1.2.10/32"}})["body"], Json{{"address", {"Duplicate IP address found in global table: 10.1.2.10/24"}}}, "the same host with another mask");
        yes(add("ipam.iprange", {{"start_address", "10.1.2.100/24"}, {"end_address", "10.1.2.199/24"}, {"mark_populated", true}}).is_number(), "a range");
        same(db.scalar("SELECT size FROM ipam_iprange"), 100, "size of a range");
        same(add("ipam.iprange", {{"start_address", "10.1.2.150/24"}, {"end_address", "10.1.2.250/24"}})["status"], 400, "overlapping ranges");
        same(add("ipam.ipaddress", {{"address", "10.1.2.120/24"}})["status"], 400, "an address in a full range");
        yes(add("ipam.aggregate", {{"prefix", "10.0.0.0/8"}, {"rir", add("ipam.rir", {{"name", "Own"}, {"slug", "own"}})}}).is_number(), "an aggregate");
        same(add("ipam.aggregate", {{"prefix", "10.128.0.0/9"}, {"rir", 1}})["body"], Json{{"prefix", {"Aggregates cannot overlap. 10.128.0.0/9 is already covered by an existing aggregate (10.0.0.0/8)."}}}, "overlapping aggregates");
        const Json group = add("ipam.vlangroup", {{"name", "Office"}, {"slug", "office"}, {"vid_ranges", {{10, 20}, {30, 30}}}});
        same(s.get(cat.at("ipam.vlangroup"), group)["total_vlan_ids"], 12, "size of a VLAN group");
        same(add("ipam.vlan", {{"name", "Guests"}, {"vid", 25}, {"group", group}})["body"], Json{{"vid", {"VID must be in ranges 10-20,30 for VLANs in group Office"}}}, "a VLAN outside its group");

        const Json any = add("ipam.vlangroup", {{"name", "Any"}, {"slug", "any"}});
        same(s.get(cat.at("ipam.vlangroup"), any)["vid_ranges"], "[[1,4094]]", "a VLAN group covers all numbers unless told otherwise");

        // Deleting
        same(drop("circuits.provider", p1), Json{{"status", 409}, {"body", {{"detail", "Unable to delete object. 1 dependent objects were found: C1 (" + circuit.dump() + ")"}}}}, "in use");
        same(drop("circuits.circuit", circuit), Json(), "a circuit takes its ends with it");
        same(db.scalar("SELECT count(*) FROM circuits_circuittermination"), 0, "no ends left");
        same(drop("dcim.region", france), Json(), "delete a branch");
        same(s.get(cat.at("dcim.site"), site)["region_id"], Json(), "the site is let go");
        same(db.scalar("SELECT count(*) FROM core_objectchange WHERE request_id = ?1", {"request-" + std::to_string(request)}), 3, "two regions deleted, one site updated");
        same(drop("extras.tag", blue), Json(), "delete a tag");
        same(db.scalar("SELECT count(*) FROM extras_taggeditem"), 0, "tags come off");
        same(db.query("PRAGMA foreign_key_check").size(), 0u, "no broken references");
    } catch (const std::exception& e) {
        std::println(stderr, "STOPPED: {}", e.what());
        ++failures;
    }
    return report();
}
