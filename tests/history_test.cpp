// The change log, settings with their revisions, and the account page.
#include <algorithm>
#include <fstream>

#include <inja/inja.hpp>

#include "bench.hpp"
#include "web/history.hpp"
#include "web/view.hpp"

Json parsed_json(const Json& column) { return column.is_string() ? Json::parse(column.get<std::string>()) : Json::object(); }

int main(int argc, char** argv) {
    try {
        const std::string root = argv[1];
        Bench b(root);
        Db& db = *b.db_;
        const auto render = [&](const char* file, const char* name, const Json& value) {
            inja::Environment env(root + "/web/templates/");
            env.add_callback("asset", 1, [](inja::Arguments& in) { return "/static/" + in.at(0)->get<std::string>(); });
            env.set_html_autoescape(true), env.set_trim_blocks(true), env.set_lstrip_blocks(true);
            Json data{{"path", "/"}, {"title", name}, {"version", "x"}, {"hue", "coral"}, {"csrf", "secret-token"}, {"user", {{"name", "admin"}, {"known", true}}}, {"account", {{"name", "admin"}, {"tabs", Json::array()}}}, {"unread", 0}, {name, value}};
            data["nav"] = View(*b.store).navigation("/");
            for (const char* text : {"banner_top", "banner_bottom", "notice"}) data[text] = "";
            const std::string html = env.render_file(file, nlohmann::json(data));
            if (argc > 2)  // to look at; the first of each
                if (const std::string out = std::string(argv[2]) + "/" + file; !std::filesystem::exists(out)) std::ofstream(out) << html;
            return html;
        };
        const auto shows = [](const std::string& html, const std::string& text) { yes(html.contains(text), "page shows " + text); };

        // Some history
        const Json europe = b.add("dcim.region", {{"name", "Europe"}, {"slug", "europe"}}), asn = b.add("ipam.asn", {{"asn", 65001}, {"rir", b.add("ipam.rir", {{"name", "RIPE"}, {"slug", "ripe"}})}}), other = b.add("ipam.asn", {{"asn", 65002}, {"rir", 1}});
        const Json red = b.add("extras.tag", {{"name", "Red"}, {"slug", "red"}});
        const Json field = b.add("extras.customfield", {{"name", "floor_space"}, {"type", "integer"}, {"object_types", {"dcim.site"}}});
        yes(field.is_number(), "a custom field: " + field.dump());
        const Json site = b.add("dcim.site", {{"name", "Paris"}, {"slug", "paris"}, {"asns", {asn}}});
        const Json before_edit = b.changes();
        same(b.change("dcim.site", site, {{"region", europe}, {"status", "planned"}, {"asns", {other}}, {"tags", {{{"slug", "red"}}}}, {"custom_fields", {{"floor_space", 5}}}, {"changelog_message", ""}, {"description", "<b>big</b>"}}), Json(), "edit a site");
        b.attempt([&](Writer& w) -> Json {
            w.actor.message = "Two at once";
            for (const char* n : {"rome", "oslo"}) w.create(b.cat_->at("dcim.site"), {{"name", n}, {"slug", n}});
            return nullptr;
        });
        const Json rome = db.scalar("SELECT id FROM dcim_site WHERE name = 'rome'");
        b.drop("dcim.site", rome);
        const auto list = [&](const Query::Args& args, const Entry* e = nullptr, const Json& id = nullptr) { return change_list(*b.store, args, e, id); };

        const Json all = list({});
        same(all["total"], b.changes(), "every change");
        same(all["groups"][0]["items"][0]["verb"]["text"], "Deleted", "newest first");
        same(all["groups"][0]["items"][0]["object"], "", "no link to what is gone");
        same(all["groups"][1]["items"].size(), 2u, "one request, one group");
        same(all["groups"][1]["messages"], Json{"Two at once"}, "with its reason");
        same(all["groups"][1]["user"], "admin", "and who did it");
        same(list({{"action", "delete"}})["total"], 1, "by action");
        same(list({{"type", "dcim.region"}})["total"], 1, "by type");
        same(list({{"type", "no.such"}})["total"], 0, "an unknown type");
        same(list({{"user", "nobody"}})["total"], 0, "by user");
        same(list({{"q", "two at"}})["total"], 2, "by reason");
        same(list({{"q", "100%"}})["total"], 0, "wildcards are ordinary characters");
        same(list({{"request", "request-1"}})["total"], 1, "by request");
        const std::string today = now_text().substr(0, 10);
        same(list({{"after", today}, {"before", today}})["total"], b.changes(), "today, both ends included");
        same(list({{"before", "2001-01-01"}})["total"], 0, "long ago");
        same(list({{"after", "yesterday"}})["error"], "Dates look like 2026-12-31.", "not a date");
        same(list({{"after", "2026-02-30"}})["error"] == "", false, "not a day");
        const Entry& sites = b.cat_->at("dcim.site");
        const Json own = list({}, &sites, site);
        same(Json{own["total"], own["object"]["text"], own["base"]}, Json{2, "Paris", "/dcim/sites/" + site.dump() + "/changelog/"}, "one object's changes");
        db.exec("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 230) INSERT INTO core_objectchange (time, user_name, request_id, action, changed_object_type_id, changed_object_id, object_repr, message) "
                "SELECT '2020-01-01T00:00:00.000000Z', 'old & gone', 'old', 'update', (SELECT id FROM django_content_type WHERE model = 'site'), 9999, 'Site ' || i, '' FROM n");
        const Json old = list({{"user", "old & gone"}, {"page", "2"}});
        same(Json{old["total"], old["first"], old["last"], old["previous"], old["next"]}, Json{230, 101, 200, "/core/changelog/?page=1&user=old%20%26%20gone", "/core/changelog/?page=3&user=old%20%26%20gone"}, "pages keep the filter");
        same(list({{"page", "x"}})["first"], 1, "a strange page number");
        const std::string page = render("changes.html", "changes", all);
        shows(page, "Two at once"), shows(page, "oslo");
        render("changes.html", "changes", own);
        shows(render("changes.html", "changes", old), "94 more");
        shows(render("changes.html", "changes", list({{"after", "x"}})), "Dates look like");

        // One change
        const Json edit = db.scalar("SELECT id FROM core_objectchange WHERE changed_object_id = ?1 AND object_repr = 'Paris' AND action = 'update'", {site});
        const Json change = change_page(*b.store, edit);
        const auto field_of = [](const Json& c, const char* label) -> Json {
            for (const Json& r : c["rows"])
                if (r["label"] == label) return r;
            return nullptr;
        };
        same(change["rows"].size(), 6u, "only what differs: " + change["rows"].dump());
        same(field_of(change, "Region"), Json{{"label", "Region"}, {"before", {{"kind", "none"}, {"text", ""}}}, {"after", {{"kind", "link"}, {"text", "Europe"}, {"href", "/dcim/regions/" + europe.dump() + "/"}}}}, "related objects by name");
        same(Json{field_of(change, "Status")["before"]["text"], field_of(change, "Status")["after"]["text"]}, Json{"Active", "Planned"}, "choices by label");
        same(Json{field_of(change, "ASNs")["before"]["items"][0]["text"], field_of(change, "ASNs")["after"]["items"][0]["text"], field_of(change, "ASNs")["after"]["items"][0]["only"]}, Json{"AS65001", "AS65002", true}, "lists of objects");
        same(field_of(change, "Tags")["after"]["items"][0]["text"], "Red", "tags");
        same(field_of(change, "Floor space")["after"]["text"], "5", "custom fields one by one");
        yes(change["previous"] != "" && change["next"] == "", "its neighbours");
        const std::string shown = render("change.html", "change", change);
        shows(shown, "&lt;b&gt;big&lt;/b&gt;");
        const Json gone = change_page(*b.store, db.scalar("SELECT id FROM core_objectchange WHERE action = 'delete'"));
        same(Json{gone["object"], gone["history"], field_of(gone, "Name")["before"]["text"], field_of(gone, "Name")["after"]["kind"]}, Json{"", "", "rome", "none"}, "a deletion");
        render("change.html", "change", gone);
        const Json made = change_page(*b.store, db.scalar("SELECT id FROM core_objectchange WHERE object_repr = 'oslo'"));
        same(Json{made["others"], made["along"][0]["text"], field_of(made, "Name")["after"]["text"], made["message"]}, Json{1, "rome", "oslo", "Two at once"}, "a creation, and what else its request did");
        render("change.html", "change", made);
        const Json prefix = b.add("ipam.prefix", {{"prefix", "10.0.0.0/8"}, {"scope_type", "dcim.site"}, {"scope_id", site}});
        const Json scoped = change_page(*b.store, db.scalar("SELECT max(id) FROM core_objectchange WHERE changed_object_id = ?1 AND object_repr = '10.0.0.0/8'", {prefix}));
        same(Json{field_of(scoped, "Scope type")["after"]["text"], field_of(scoped, "Scope")["after"]["text"]}, Json{"Site", "Paris"}, "references to any type");
        same(change_page(*b.store, 999999), Json(), "no such change");

        // Someone who may only see changes to tags
        const Json bob = b.add("users.user", {{"username", "bob"}, {"password", "Correct-Horse-2"}});
        yes(b.add("users.objectpermission", {{"name", "p"}, {"object_types", {"core.objectchange"}}, {"actions", {"view"}}, {"constraints", {{"action", "delete"}}}, {"users", {bob}}}).is_number(), "a permission");
        const User as_bob = User::load(db, *b.cat_, bob);
        b.act_as(as_bob);
        same(list({})["total"], 1, "a limited view");
        same(list({})["filters"]["actions"].size(), 1u, "also of the filters");
        same(change_page(*b.store, edit), Json(), "nor by address");
        same(may_configure(as_bob, *b.cat_), false, "no say in settings");

        // His account
        const auto password = [&](const char* was, const char* now, const char* again) { return change_password(*b.store, {{"old_password", was}, {"new_password1", now}, {"new_password2", again}}); };
        same(password("wrong", "Correct-Horse-3", "Correct-Horse-3"), Json{{"old_password", "This is not your current password."}}, "the wrong password");
        same(password("Correct-Horse-2", "short", "short").contains("new_password1"), true, "a weak password");
        same(password("Correct-Horse-2", "Correct-Horse-3", "Correct-Horse-4"), Json{{"new_password2", "The two passwords differ."}}, "a typing error");
        yes(sign_in(db, "bob", "Correct-Horse-2", false).has_value(), "the old one still works");
        same(password("Correct-Horse-2", "Correct-Horse-3", "Correct-Horse-3"), Json(), "a good password");
        yes(!sign_in(db, "bob", "Correct-Horse-2", false) && sign_in(db, "bob", "Correct-Horse-3", false), "only the new one works now");
        Json secret;
        b.attempt([&](Writer& w) -> Json { const auto id = w.create(b.cat_->at("users.token"), {{"user", bob}, {"description", "Backup"}}); secret = w.token_secrets.at(id); return id; });
        const Json profile = profile_page(*b.store, {{"new_password1", "Too weak"}}, "");
        same(Json{profile["username"], profile["tokens"].size(), profile["tokens"][0]["description"], profile["changes"].size()}, Json{"bob", 1, "Backup", 0}, "his account");
        const std::string account = render("account_password.html", "profile", profile), tokens = render("account_tokens.html", "profile", profile);
        shows(account, "Too weak"), shows(account, "setting wrong"), shows(tokens, "Backup");
        yes(!account.contains(secret.get<std::string>()) && !tokens.contains(secret.get<std::string>()), "no secrets");
        const Json refused = b.attempt([&](Writer& w) -> Json { return w.create(b.cat_->at("users.token"), {{"user", bob}, {"expires", "Not a date."}}); });
        same(refused["status"], 400, "a date that is not one is refused");
        yes(refused["body"].contains("expires"), "the refusal names expires");
        b.act_as(b.admin);
        yes(profile_page(*b.store, nullptr, "")["changes"].size() > 5, "the administrator's last changes");
        shows(render("account_tokens.html", "profile", profile_page(*b.store, nullptr, "nbt_abc.def")), "nbt_abc.def");

        // Settings
        yes(may_configure(b.admin, *b.cat_), "the administrator may");
        const auto submit = [&](Json changes, Json& errors) {  // what a browser sends back
            const Json form = settings_page(*b.store, nullptr, nullptr);
            Query::Args posted{{"csrf", "x"}, {"kept", form["kept"]}};
            for (const Json& s : form["sections"])
                for (const Json& f : s["items"]) {
                    const std::string name = f["name"];
                    if (changes.contains(name)) { if (!changes[name].is_null()) posted.push_back({name, changes[name]}); }
                    else if (f["kind"] != "flag") posted.push_back({name, f["value"]});
                    else if (f["on"] == true) posted.push_back({name, "1"});
                }
            return std::pair(settings_input(posted, errors), posted);
        };
        Json errors;
        render("revisions.html", "revisions", revision_list(*b.store));
        same(submit({}, errors).first, parsed_json(db.scalar("SELECT data FROM core_configrevision ORDER BY active DESC, created DESC LIMIT 1")), "an untouched form changes nothing");
        const Json one = submit({{"PAGINATE_COUNT", "25"}, {"ENFORCE_GLOBAL_UNIQUE", nullptr}, {"BANNER_TOP", "Hello\r\nyou"}, {"ALLOWED_URL_SCHEMES", "https, ssh"}, {"PROTECTION_RULES", "{\"dcim.site\": []}"}}, errors).first;
        same(one, Json{{"ENFORCE_GLOBAL_UNIQUE", false}, {"ALLOWED_URL_SCHEMES", {"https", "ssh"}}, {"BANNER_TOP", "Hello\nyou"}, {"PAGINATE_COUNT", 25}, {"PROTECTION_RULES", {{"dcim.site", Json::array()}}}}, "only what differs is kept");
        same(errors, Json::object(), "nothing wrong with it");
        const auto first = create_revision(db, one, "Smaller pages");
        same(Config::load(db).number("PAGINATE_COUNT"), 25, "in use at once");
        db.query("UPDATE core_configrevision SET created = '2026-01-01T00:00:00.000000Z', data = json_set(data, '$.PLUGIN_THING', json('{\"a\":1}')) WHERE id = ?1", {first});  // as NetBox itself might leave it
        const auto [two, unused] = submit({{"PAGINATE_COUNT", "75"}}, errors);
        same(Json{two["PLUGIN_THING"], two["PAGINATE_COUNT"], two["BANNER_TOP"], errors}, Json{{{"a", 1}}, 75, "Hello\nyou", Json::object()}, "settings we do not know survive");
        const auto second = create_revision(db, two, "");
        const Json back = revision_page(*b.store, first);
        same(back["changes"], Json::array({Json{{"label", "Rows per page"}, {"before", {{"kind", "text"}, {"text", "75"}}}, {"after", {{"kind", "text"}, {"text", "25"}}}}}), "what going back changes");
        shows(render("revision.html", "revision", back), "Switch to this");
        activate_revision(db, first);
        same(Config::load(db).number("PAGINATE_COUNT"), 25, "back");
        same(Json{revision_page(*b.store, first)["active"], revision_page(*b.store, second)["active"]}, Json{true, false}, "which one is in use");
        yes(!render("revision.html", "revision", revision_page(*b.store, first)).contains("Switch to this"), "no switching to the same");
        activate_revision(db, second);
        same(Config::load(db).number("PAGINATE_COUNT"), 75, "and forth");
        const Json revisions = revision_list(*b.store);
        same(Json{revisions["list"][0]["id"], revisions["list"][0]["active"], revisions["list"][1]["comment"]}, Json{second, true, "Smaller pages"}, "the list");
        shows(render("revisions.html", "revisions", revisions), "Smaller pages");
        [[maybe_unused]] const auto [bad, posted] = submit({{"PAGINATE_COUNT", "many"}, {"MAX_PAGE_SIZE", ""}, {"CUSTOM_VALIDATORS", "{oops"}, {"JOB_RETENTION", "-1"}}, errors);
        same(errors.size(), 4u, "wrong settings are named: " + errors.dump());
        const Json again = settings_page(*b.store, &posted, errors);
        const std::string form = render("settings.html", "settings", again);
        shows(form, "class=\"setting wrong&#32;number\""), shows(form, "{oops"), shows(form, "Not saved"), shows(form, "Enter a whole number."), shows(form, "PLUGIN_THING"), shows(form, "secret-token");
        render("settings.html", "settings", settings_page(*b.store, nullptr, nullptr));
        same(revision_page(*b.store, 999), Json(), "no such revision");
        db.query("UPDATE core_configrevision SET data = NULL WHERE id = ?1", {second});
        same(revision_page(*b.store, second)["sections"].size() > 5, true, "a revision without data");
    } catch (const std::exception& e) {
        std::println(stderr, "STOPPED: {}", e.what());
        ++failures;
    }
    return report();
}
