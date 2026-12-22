// The REST API's replies: status codes, wording, bulk requests, stale edits and permissions.
#include "bench.hpp"
#include "web/api.hpp"

int main(int, char** argv) {
    try {
        Bench b(argv[1]);
        const auto call = [&](const char* method, const std::string& path, const Json& body = nullptr, const std::string& if_match = "", bool may_write = true) {
            b.act_as(b.store->viewer);
            return handle_api(*b.store, b.peppers, {.method = method, .path = path, .body = body.is_null() ? "" : body.is_string() ? body.get<std::string>() : body.dump(), .base = "http://x", .args = {}, .if_match = if_match, .may_write = may_write});
        };
        const std::string sites = "/api/dcim/sites/";
        const auto count = [&] { return b.db_->scalar("SELECT count(*) FROM dcim_site"); };

        // One object
        const Reply made = call("POST", sites, {{"name", "Rome"}, {"slug", "rome"}, {"changelog_message", "new office"}});
        same(made.status, 201, "create");
        same(Json{made.body["name"], made.body["status"], made.body["url"]}, Json{"Rome", {{"value", "active"}, {"label", "Active"}}, "http://x/api/dcim/sites/1/"}, "the new object comes back");
        same(b.db_->scalar("SELECT message FROM core_objectchange ORDER BY id DESC LIMIT 1"), "new office", "with the reason recorded");
        same(call("GET", sites + "1/").body, made.body, "and reads the same");
        const std::string tag = made.headers.at("ETag");
        yes(tag.starts_with("W/\"20") && tag.ends_with("+00:00\""), "ETag " + tag);
        same(call("PATCH", sites + "1/", {{"description", "a"}}, tag).status, 200, "change with a current ETag");
        const Reply stale = call("PATCH", sites + "1/", {{"description", "b"}}, tag);
        same(stale.status, 412, "change with an old one");
        yes(stale.headers.at("ETag") != tag, "which names the current one");
        same(call("GET", sites + "1/").body["description"], "a", "and changes nothing");
        same(call("PUT", sites + "1/", {{"name", "Rome"}}).body, Json{{"slug", {"This field is required."}}}, "PUT needs every required field");
        same(call("PATCH", sites + "1/", {{"slug", "no spaces"}}).status, 400, "a bad value");
        same(call("POST", sites, "{oops").body["detail"].get<std::string>().substr(0, 16), "JSON parse error", "malformed JSON");
        same(call("POST", sites, "\"text\"").body, Json{{all_fields, {"Invalid data. Expected a dictionary, but got str."}}}, "not an object");
        same(call("POST", sites + "1/", Json::object()).body, Json{{"detail", "Method \"POST\" not allowed."}}, "POST to an object");
        same(call("DELETE", "/api/core/object-changes/1/").status, 405, "history cannot be deleted");
        same(call("GET", sites + "99/").status, 404, "no such object");
        same(call("GET", "/api/nothing/").status, 404, "no such address");

        // Several at once
        const Reply two = call("POST", sites, {{{"name", "A"}, {"slug", "a"}}, {{"name", "B"}, {"slug", "b"}}});
        same(Json{two.status, two.body.size()}, Json{201, 2}, "create two");
        const Reply half = call("POST", sites, {{{"name", "C"}, {"slug", "c"}}, {{"name", "D"}}, 5});
        same(half.body, Json{{"detail", "2 of 3 objects could not be created."}, {"errors", {{{"index", 1}, {"errors", {{"slug", {"This field is required."}}}}}, {{"index", 2}, {"errors", {{all_fields, {"Invalid data. Expected a dictionary, but got int."}}}}}}}}, "errors by position");
        same(count(), 3, "none of them was created");
        same(call("PATCH", sites, {{{"id", 2}, {"description", "x"}}, {{"id", 3}, {"description", "y"}}}).status, 200, "change two");
        same(call("PATCH", sites, {{{"id", 2}, {"description", "z"}}, {{"id", 3}, {"slug", "a"}}}).body["errors"][0]["id"], 3, "one clashes");
        same(call("GET", sites + "2/").body["description"], "x", "so neither changed");
        same(call("PATCH", sites, {{"id", 2}}).body, Json{{"detail", "Expected a list of objects, but got dict."}}, "bulk needs a list");
        same(call("DELETE", sites).body, Json{{"detail", "Expected a list of objects, but no data was submitted."}}, "deleting nothing in particular");
        same(call("PATCH", sites, {{{"id", 2}}, {{"id", 2}}}).body["errors"][0]["errors"]["id"][0], "Each object may be specified only once; ID 2 is listed 2 times", "the same one twice");
        same(call("DELETE", sites, {{{"id", 2}}, {{"id", 77}}}).body["errors"], Json{{{"id", 77}, {"errors", {{"id", {"Object with ID 77 does not exist"}}}}}}, "one that is missing");
        same(call("DELETE", sites, {{{"id", 2}}, {{"id", 3}}}).status, 204, "delete two");
        call("POST", "/api/dcim/manufacturers/", {{"name", "Acme"}, {"slug", "acme"}});
        call("POST", "/api/dcim/device-types/", {{"model", "S1"}, {"slug", "s1"}, {"manufacturer", 1}});
        same(call("DELETE", "/api/dcim/manufacturers/1/").status, 409, "something depends on it");
        same(call("DELETE", "/api/dcim/manufacturers/", {{{"id", 1}}}).body["errors"][0]["errors"], Json{{all_fields, {"Unable to delete: 1 dependent object(s) prevent deletion."}}}, "also in bulk");

        // Who may do what
        same(call("PATCH", sites + "1/", {{"description", "c"}}, "", false).status, 403, "a read-only token cannot write");
        same(call("GET", sites + "1/", nullptr, "", false).status, 200, "but can read");
        const Json bob = b.add("users.user", {{"username", "bob"}, {"password", "Correct-Horse-2"}});
        b.add("users.objectpermission", {{"name", "R"}, {"object_types", {"dcim.site"}}, {"actions", {"view", "add"}}, {"constraints", {{"name__startswith", "R"}}}, {"users", {bob}}});
        call("POST", sites, {{"name", "Oslo"}, {"slug", "oslo"}});
        const User as_bob = User::load(*b.db_, *b.cat_, bob);
        b.act_as(as_bob);
        same(call("GET", sites).body["count"], 1, "lists show only what one may see");
        same(call("GET", sites + "4/").status, 404, "the rest is not there");
        same(call("PATCH", sites + "1/", {{"description", "c"}}).status, 403, "seeing is not changing");
        same(call("GET", "/api/users/users/").status, 403, "nor seeing accounts");
        const Reply mixed = call("POST", sites, {{{"name", "Riga"}, {"slug", "riga"}}, {{"name", "Kiel"}, {"slug", "kiel"}}});
        same(mixed.status, 403, "one object beyond their reach");
        same(mixed.body["errors"], Json{{{"index", 1}, {"errors", {{all_fields, {"You do not have permission to perform this action on this object."}}}}}}, "is named");
        same(count(), 2, "and nothing was created");
        b.act_as(b.admin);

        // Tokens for a name and password
        const auto provision = [&](const Json& body) { return provision_token(*b.cat_, *b.db_, b.peppers, {.method = "POST", .path = "/api/users/tokens/provision/", .body = body.dump(), .base = "http://x", .args = {}, .if_match = ""}); };
        same(provision({{"username", "bob"}, {"password", "wrong"}}).status, 403, "wrong password");
        const Reply token = provision({{"username", "bob"}, {"password", "Correct-Horse-2"}});
        same(token.status, 201, "right password");
        same(use_token(*b.db_, b.peppers, "Bearer nbt_" + token.body["key"].get<std::string>() + "." + token.body["token"].get<std::string>(), "127.0.0.1", true).user, bob, "the token works");
        yes(!call("GET", "/api/users/tokens/1/").body.contains("token") || call("GET", "/api/users/tokens/1/").body["token"].is_null(), "and is not shown again");

        // Maintenance
        create_revision(*b.db_, {{"MAINTENANCE_MODE", true}}, "");
        same(Json{call("POST", sites, {{"name", "Z"}, {"slug", "z"}}).status, call("GET", sites).status}, Json{503, 200}, "maintenance mode is read-only");
    } catch (const std::exception& e) {
        std::println(stderr, "STOPPED: {}", e.what());
        ++failures;
    }
    return report();
}
