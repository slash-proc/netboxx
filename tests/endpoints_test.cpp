// The small endpoints: the API root, status, who is signed in, the user's config, the connected-device locator and paths.
#include "bench.hpp"
#include "web/api.hpp"

int main(int, char** argv) {
    try {
        Bench b(argv[1]);
        Db& db = *b.db_;
        const auto add = [&](const char* key, const Json& in) {
            const Json id = b.add(key, in);
            yes(id.is_number(), std::string("create ") + key + " " + in.dump() + ": " + id.dump());
            return id;
        };
        const auto call = [&](const char* method, const std::string& path, const Json& body = nullptr, Query::Args args = {}, bool may_write = true) {
            b.act_as(b.store->viewer);
            return handle_api(*b.store, b.peppers, {.method = method, .path = path, .body = body.is_null() ? "" : body.dump(), .base = "http://x", .args = args, .if_match = "", .may_write = may_write});
        };

        // Root, apps and status
        const Json root = call("GET", "/api/").body;
        same(Json{root["dcim"], root["status"], root["plugins"]}, Json{"http://x/api/dcim/", "http://x/api/status/", "http://x/api/plugins/"}, "the API root lists the apps");
        const Reply dcim = call("GET", "/api/dcim/");
        same(Json{dcim.status, dcim.body["sites"], dcim.body["connected-device"]}, Json{200, "http://x/api/dcim/sites/", "http://x/api/dcim/connected-device/"}, "an app root lists its models");
        same(call("POST", "/api/dcim/").status, 405, "an app root takes no writes");
        same(call("GET", "/api/dcim/sites/x/").status, 404, "not an app");
        same(call("GET", "/api/status/").body["netbox-version"].is_string(), true, "status has the version");

        // Who is signed in, and their settings
        same(call("GET", "/api/authentication-check/").body["username"], "admin", "the signed-in user");
        same(call("PATCH", "/api/users/config/", {{"tables", {{"a", 1}}}}).body, Json{{"tables", {{"a", 1}}}}, "settings are merged");
        same(call("PATCH", "/api/users/config/", {{"tables", {{"b", 2}}}, {"keep", nullptr}}).body, Json{{"tables", {{"a", 1}, {"b", 2}}}, {"keep", nullptr}}, "deeply, and nulls stay");
        same(call("GET", "/api/users/config/").body, Json{{"tables", {{"a", 1}, {"b", 2}}}, {"keep", nullptr}}, "and they are kept");
        same(call("PUT", "/api/users/config/", {{"x", 1}}).status, 405, "only PATCH changes them");
        same(call("PATCH", "/api/users/config/", {{"x", 1}}, {}, false).status, 403, "a read-only token changes nothing");

        // A small site: two switches, cabled eth2 to eth2 and a front port to eth10
        const Json site = add("dcim.site", {{"name", "HQ"}, {"slug", "hq"}});
        const Json role = add("dcim.devicerole", {{"name", "Switch"}, {"slug", "switch"}});
        const Json type = add("dcim.devicetype", {{"model", "S1"}, {"slug", "s1"}, {"manufacturer", add("dcim.manufacturer", {{"name", "Acme"}, {"slug", "acme"}})}, {"u_height", 1}});
        for (const char* n : {"eth10", "eth2"}) add("dcim.interfacetemplate", {{"device_type", type}, {"name", n}, {"type", "1000base-t"}});
        const Json back = add("dcim.rearporttemplate", {{"device_type", type}, {"name", "R1"}, {"type", "lc"}, {"positions", 2}});
        add("dcim.frontporttemplate", {{"device_type", type}, {"name", "F1"}, {"type", "lc"}, {"rear_ports", {{{"position", 1}, {"rear_port", back}, {"rear_port_position", 2}}}}});
        const Json sw1 = add("dcim.device", {{"name", "sw1"}, {"site", site}, {"role", role}, {"device_type", type}});
        const Json sw2 = add("dcim.device", {{"name", "sw2"}, {"site", site}, {"role", role}, {"device_type", type}});
        const auto part = [&](const char* table, const Json& d, const char* name) { return db.scalar(std::string("SELECT id FROM dcim_") + table + " WHERE device_id = ?1 AND name = ?2", {d, name}); };
        const auto end = [&](const char* key, const Json& id) { return Json::array({Json{{"object_type", key}, {"object_id", id}}}); };
        const Json a = part("interface", sw1, "eth2"), z = part("interface", sw2, "eth2"), front = part("frontport", sw2, "F1"), e10 = part("interface", sw1, "eth10");
        add("dcim.cable", {{"a_terminations", end("dcim.interface", a)}, {"b_terminations", end("dcim.interface", z)}});
        add("dcim.cable", {{"a_terminations", end("dcim.frontport", front)}, {"b_terminations", end("dcim.interface", e10)}});

        // Connected device
        const Reply near = call("GET", "/api/dcim/connected-device/", nullptr, {{"peer_device", "sw1"}, {"peer_interface", "eth2"}});
        same(Json{near.status, near.body["name"]}, Json{200, "sw2"}, "the device on the other end");
        same(call("GET", "/api/dcim/connected-device/", nullptr, {{"peer_device", "sw1"}}).body, Json{{"detail", "Request must include \"peer_device\" and \"peer_interface\" filters."}}, "both names are needed");
        same(call("GET", "/api/dcim/connected-device/", nullptr, {{"peer_device", "nope"}, {"peer_interface", "eth2"}}).body, Json{{"detail", "Not found."}}, "no such device");
        same(call("GET", "/api/dcim/connected-device/", nullptr, {{"peer_device", "sw1"}, {"peer_interface", "eth10"}}).status, 404, "a port that leads to a front port, not a device");
        same(call("POST", "/api/dcim/connected-device/").status, 405, "only reading");

        // Paths through a front port
        const Reply paths = call("GET", "/api/dcim/front-ports/" + front.dump() + "/paths/");
        same(Json{paths.status, paths.body.size()}, Json{200, 1}, "the cable paths that pass a front port");
        same(call("GET", "/api/dcim/interfaces/" + a.dump() + "/paths/").status, 404, "only pass-through ports have paths");
        same(call("GET", "/api/dcim/front-ports/999/paths/").body, Json{{"detail", "Not found."}}, "no such port");

        // Paging by ID
        const Json s2 = add("dcim.site", {{"name", "B"}, {"slug", "b"}});
        const Reply by_id = call("GET", "/api/dcim/sites/", nullptr, {{"start", "0"}, {"limit", "2"}});
        same(Json{by_id.status, by_id.body["count"].is_null(), by_id.body["results"].size(), by_id.body["next"]}, Json{200, true, 2, "http://x/api/dcim/sites/?limit=2&start=" + std::to_string(s2.get<std::int64_t>() + 1)}, "from an ID, with a link to the next");
        same(call("GET", "/api/dcim/sites/", nullptr, {{"start", "x"}}).body, Json::array({"Invalid 'start' parameter: must be a non-negative integer."}), "a bad ID");
        same(call("GET", "/api/dcim/sites/", nullptr, {{"start", "0"}, {"offset", "1"}}).body, Json::array({"'start' and 'offset' are mutually exclusive."}), "not with an offset");

        // Fields and omissions
        const Json shown = call("GET", "/api/dcim/sites/" + site.dump() + "/", nullptr, {{"fields", "name,slug"}}).body;
        same(Json{shown.size(), shown["slug"]}, Json{2, "hq"}, "only the fields asked for");
        same(call("GET", "/api/dcim/sites/" + site.dump() + "/", nullptr, {{"omit", "description,tags"}}).body.contains("tags"), false, "all but those omitted");
        same(call("GET", "/api/dcim/devices/" + sw1.dump() + "/", nullptr, {{"exclude", "config_context"}}).body.contains("config_context"), false, "no config context");
    } catch (const std::exception& e) {
        std::println(stderr, "STOPPED: {}", e.what());
        ++failures;
    }
    return report();
}
