// Free addresses, prefixes, VLANs and AS numbers: what is offered, and taking the next ones.
#include <chrono>

#include "bench.hpp"
#include "ipam/space.hpp"
#include "web/api.hpp"

int main(int, char** argv) {
    try {
        Bench b(argv[1]);
        const auto call = [&](const char* method, const std::string& path, const Json& body = nullptr, Query::Args args = {}, bool may_write = true) {
            b.act_as(b.store->viewer);
            return handle_api(*b.store, b.peppers, {.method = method, .path = "/api/ipam/" + path, .body = body.is_null() ? "" : body.dump(), .base = "http://x", .args = args, .if_match = "", .may_write = may_write});
        };
        const auto all = [](const Reply& r, const char* key) { Json out = Json::array(); for (const Json& x : r.body) out.push_back(x[key]); return out; };

        // Prefixes
        const auto prefix = [&](const char* p, Json more = Json::object()) { more["prefix"] = p; return b.add("ipam.prefix", more).dump(); };
        const std::string ten = prefix("10.0.0.0/24");
        prefix("10.0.0.0/26"), prefix("10.0.0.96/27");
        same(all(call("GET", "prefixes/" + ten + "/available-prefixes/"), "prefix"), Json{"10.0.0.64/27", "10.0.0.128/25"}, "free prefixes");
        const Reply two = call("POST", "prefixes/" + ten + "/available-prefixes/", {{{"prefix_length", 28}}, {{"prefix_length", 26}, {"description", "x"}}, {{"prefix_length", 28}}});
        same(Json{two.status, all(two, "prefix")}, Json{201, {"10.0.0.64/28", "10.0.0.128/26", "10.0.0.80/28"}}, "three at once, each where it first fits");
        same(call("POST", "prefixes/" + ten + "/available-prefixes/", {{{"prefix_length", 26}}, {{"prefix_length", 26}}}).status, 409, "not enough room");
        same(call("POST", "prefixes/" + ten + "/available-prefixes/", {{{"prefix_length", 28}}, Json::object()}).body, Json{Json::object(), {{"prefix_length", "this field can not be missing"}}}, "no length");
        same(call("POST", "prefixes/" + ten + "/available-prefixes/", {{"prefix_length", 33}}).body, Json{{{"prefix_length", "Invalid prefix length (33) for IPv4"}}}, "too long");
        same(call("POST", "prefixes/" + ten + "/available-prefixes/", {{"prefix_length", 28}, {"status", "x"}}).body, Json{{"status", {"x is not a valid choice."}}}, "a bad value");
        same(call("POST", "prefixes/" + ten + "/available-prefixes/", {{"prefix_length", 28}}).body["prefix"], "10.0.0.192/28", "and nothing was taken by it");

        // Addresses
        const std::string small = prefix("10.1.0.0/29");
        b.add("ipam.ipaddress", {{"address", "10.1.0.2/24"}}), b.add("ipam.ipaddress", {{"address", "10.1.0.5/29"}});
        same(all(call("GET", "prefixes/" + small + "/available-ips/"), "address"), Json{"10.1.0.1/29", "10.1.0.3/29", "10.1.0.4/29", "10.1.0.6/29"}, "free addresses, without network and broadcast");
        same(call("GET", "prefixes/" + small + "/available-ips/", nullptr, {{"limit", "2"}}).body.size(), size_t(2), "as many as asked for");
        same(all(call("GET", "prefixes/" + prefix("10.2.0.0/30", {{"is_pool", true}}) + "/available-ips/"), "address").size(), size_t(4), "a pool is free entirely");
        same(call("POST", "prefixes/" + small + "/available-ips/").body["address"], "10.1.0.1/29", "taking one");
        const Reply more = call("POST", "prefixes/" + small + "/available-ips/", {{{"prefix_length", 32}, {"dns_name", "a"}}, {{"dns_name", "b"}}});
        same(Json{more.status, all(more, "address")}, Json{201, {"10.1.0.3/32", "10.1.0.4/29"}}, "taking two");
        same(call("POST", "prefixes/" + small + "/available-ips/", Json::array({Json::object(), Json::object()})).status, 409, "one left, two wanted");
        same(call("POST", "prefixes/" + small + "/available-ips/", {{"prefix_length", 8}}).body, Json{{{"prefix_length", "Prefix length must be greater than or equal to the parent mask length (29)"}}}, "too short a mask");
        const Json range = b.add("ipam.iprange", {{"start_address", "10.1.0.100/24"}, {"end_address", "10.1.0.103/24"}});
        b.add("ipam.ipaddress", {{"address", "10.1.0.101/24"}});
        same(all(call("GET", "ip-ranges/" + range.dump() + "/available-ips/"), "address"), Json{"10.1.0.100/24", "10.1.0.102/24", "10.1.0.103/24"}, "in a range");
        const std::string holder = prefix("10.1.0.96/28");
        same(call("GET", "prefixes/" + holder + "/available-ips/").body.size(), size_t(13), "a range does not take addresses");
        b.change("ipam.iprange", range, {{"mark_populated", true}});
        same(call("GET", "prefixes/" + holder + "/available-ips/").body.size(), size_t(10), "unless marked so");
        same(call("GET", "ip-ranges/" + range.dump() + "/available-ips/").body, Json::array(), "and then has none itself");

        // IPv6
        const auto start = std::chrono::steady_clock::now();
        const std::string wide = prefix("2001:db8::/32");
        same(call("GET", "prefixes/" + wide + "/available-ips/", nullptr, {{"limit", "1"}}).body[0]["address"], "2001:db8::1/32", "the first IPv6 address");
        same(call("POST", "prefixes/" + wide + "/available-prefixes/", {{{"prefix_length", 128}}, {{"prefix_length", 34}}}).body[1]["prefix"], "2001:db8:4000::/34", "a big one after a small one");
        same(call("GET", "prefixes/" + wide + "/available-prefixes/").body.size(), size_t(95), "free IPv6 prefixes");
        yes(std::chrono::steady_clock::now() - start < std::chrono::seconds(1), "without counting addresses");

        // VLANs and AS numbers
        const Json group = b.add("ipam.vlangroup", {{"name", "g"}, {"slug", "g"}, {"vid_ranges", {{10, 12}, {20, 20}}}});
        b.add("ipam.vlan", {{"name", "v"}, {"vid", 11}, {"group", group}});
        const std::string vlans = "vlan-groups/" + group.dump() + "/available-vlans/";
        same(all(call("GET", vlans), "vid"), Json{10, 12, 20}, "free VLANs");
        same(call("POST", vlans, Json::object()).body, Json{{{"name", {"This field is required."}}}}, "a VLAN needs a name");
        same(call("POST", vlans, {{"name", "v"}}).body.is_object(), true, "a name in use");
        same(all(call("POST", vlans, {{{"name", "w"}}, {{"name", "x"}}}), "vid"), Json{10, 12}, "taking two VLANs");
        const Json rir = b.add("ipam.rir", {{"name", "R"}, {"slug", "r"}});
        const Json asns = b.add("ipam.asnrange", {{"name", "a"}, {"slug", "a"}, {"rir", rir}, {"start", 1}, {"end", 4294967295}});
        b.add("ipam.asn", {{"asn", 2}, {"rir", rir}});
        same(all(call("GET", "asn-ranges/" + asns.dump() + "/available-asns/", nullptr, {{"limit", "3"}}), "asn"), Json{1, 3, 4}, "free AS numbers");
        same(call("POST", "asn-ranges/" + asns.dump() + "/available-asns/", {{"description", "x"}}).body["asn"], 1, "taking one");

        // Who may
        same(call("POST", vlans, {{"name", "y"}}, {}, false).status, 403, "a read-only token takes nothing");
        same(call("GET", vlans, nullptr, {}, false).status, 200, "but may look");
        same(call("GET", "vlan-groups/99/available-vlans/").body, Json{{"detail", "No VLANGroup matches the given query."}}, "no such group");
        const Json bob = b.add("users.user", {{"username", "bob"}, {"password", "Correct-Horse-2"}});
        b.add("users.objectpermission", {{"name", "1"}, {"object_types", {"ipam.vlangroup"}}, {"actions", {"view"}}, {"users", {bob}}});
        b.add("users.objectpermission", {{"name", "2"}, {"object_types", {"ipam.vlan"}}, {"actions", {"view", "add"}}, {"constraints", {{"name__startswith", "ok"}}}, {"users", {bob}}});
        const User as_bob = User::load(*b.db_, *b.cat_, bob);
        b.act_as(as_bob);
        same(call("POST", vlans, {{"name", "no"}}).status, 403, "beyond their reach");
        same(call("POST", vlans, {{"name", "okay"}}).body["vid"], 20, "within it; nothing was taken before");
        same(call("GET", "prefixes/" + ten + "/available-prefixes/").status, 403, "no permission at all");
        b.act_as(b.admin);

        same(number_text(~Number(0)), "340282366920938463463374607431768211455", "large numbers");
        same(prefix_used(*b.db_, b.row("ipam.prefix", std::stoll(small))), 5 / 6.0 * 100, "how full a prefix is");
    } catch (const std::exception& e) {
        std::println(stderr, "STOPPED: {}", e.what());
        ++failures;
    }
    return report();
}
