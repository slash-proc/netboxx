// Event rules: which changes they act on, what is sent, whom they notify, and what happens to webhooks when things go wrong.
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <thread>

#include <httplib.h>

#include "bench.hpp"
#include "extras/events.hpp"
#include "web/api.hpp"
#include "web/forms.hpp"
#include "web/server.hpp"

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

template <class F> bool within(F&& f, std::chrono::milliseconds limit = 10s) {
    for (const auto end = Clock::now() + limit; Clock::now() < end; std::this_thread::sleep_for(5ms))
        if (f()) return true;
    return f();
}

struct Got { std::string method, path, body; httplib::Headers headers; };

// Answers on 127.0.0.1 and remembers what came.
struct Receiver {
    std::unique_ptr<httplib::Server> http;
    std::mutex lock;
    std::vector<Got> got;
    std::atomic<bool> let_go{false};
    int port = 0;
    std::thread thread;

    explicit Receiver(std::unique_ptr<httplib::Server> server = std::make_unique<httplib::Server>()) : http(std::move(server)) {
        const auto keep = [this](const httplib::Request& q, httplib::Response& r) {
            {
                const std::lock_guard hold(lock);
                got.push_back({q.method, q.target, q.body, q.headers});
            }
            if (q.path == "/refuse") r.status = 500, r.set_content("no thanks", "text/plain");
            else if (q.path == "/moved") r.set_redirect("/new?a=1", 302);
            else if (q.path == "/kept") r.set_redirect("/new", 307);
            else if (q.path == "/round") r.set_redirect("/round", 302);
            else if (q.path == "/slow") for (int i = 0; i < 3000 && !let_go; ++i) std::this_thread::sleep_for(10ms);
            else r.set_content("ok", "text/plain");
        };
        http->Get(".*", keep), http->Post(".*", keep), http->Put(".*", keep), http->Patch(".*", keep), http->Delete(".*", keep);
        port = http->bind_to_any_port("127.0.0.1");
        thread = std::thread([this] { http->listen_after_bind(); });
        http->wait_until_ready();
    }
    ~Receiver() { let_go = true, http->stop(), thread.join(); }
    size_t count() { const std::lock_guard hold(lock); return got.size(); }
    Got last() { const std::lock_guard hold(lock); return got.empty() ? Got{} : got.back(); }
    std::string url(const std::string& path, const char* scheme = "http") const { return std::string(scheme) + "://127.0.0.1:" + std::to_string(port) + path; }
};

int main(int argc, char** argv) {
    const std::string root = argv[1];
    if (argc == 4) return serve({.database = argv[2], .root = root, .port = std::atoi(argv[3])});  // started by the test itself
    std::vector<std::string> litter;
    pid_t child = 0;
    try {
        // Conditions
        const Json site{{"name", "Rome"}, {"status", {{"value", "active"}, {"label", "Active"}}}, {"asn", 5}, {"up", true}, {"region", nullptr}, {"tags", {{{"slug", "a"}}, {{"slug", "b"}}}}, {"none", Json::array()},
                        {"snapshots", {{"prechange", {{"status", "planned"}, {"name", "Rome"}}}, {"postchange", {{"status", "active"}, {"name", "Rome"}}}}}};
        const auto fits = [&](const char* rules) { return conditions_match(Json::parse(rules), site); };
        for (const auto& [rules, want] : std::vector<std::pair<const char*, bool>>{
                 {R"({"attr":"name","value":"Rome"})", true}, {R"({"attr":"name","value":"Oslo"})", false}, {R"({"attr":"name","value":"Oslo","negate":true})", true},
                 {R"({"attr":"status.value","value":"active"})", true}, {R"({"attr":"asn","value":5,"op":"gte"})", true}, {R"({"attr":"asn","value":5,"op":"gt"})", false}, {R"({"attr":"asn","value":5.5,"op":"lt"})", true},
                 {R"({"attr":"asn","value":[1,5],"op":"in"})", true}, {R"({"attr":"tags.slug","value":"b","op":"contains"})", true}, {R"({"attr":"tags.slug","value":["a","b"]})", true}, {R"({"attr":"name","value":"om","op":"contains"})", true},
                 {R"({"attr":"name","value":"R.m","op":"regex"})", true}, {R"({"attr":"name","value":"ome","op":"regex"})", false}, {R"({"attr":"region","value":null})", true}, {R"({"attr":"up","value":true})", true},
                 {R"({"attr":"status","op":"changed"})", true}, {R"({"attr":"name","op":"changed"})", false}, {R"({"attr":"name","op":"unchanged"})", true}, {R"({"attr":"snapshots.prechange.status","value":"planned"})", true},
                 {R"({"and":[{"attr":"name","value":"Rome"},{"attr":"asn","value":6}]})", false}, {R"({"or":[{"attr":"name","value":"Rome"},{"attr":"asn","value":6}]})", true},
                 {R"({"or":[{"and":[{"attr":"asn","value":5},{"attr":"up","value":true}]},{"attr":"asn","value":6}]})", true}, {R"({"and":[]})", true}, {R"({"or":[]})", false}})
            same(fits(rules), want, rules);
        for (const char* rules : {R"({"attr":"nothing","value":1})", R"({"attr":"name.x","value":1})", R"({"attr":"name","value":1,"op":"gt"})", R"({"attr":"nothing","op":"changed"})"}) throws<std::runtime_error>([&] { fits(rules); }, rules);
        Json created = site;
        created["snapshots"]["prechange"] = nullptr;
        same(conditions_match(Json::parse(R"({"attr":"snapshots.prechange.status","value":null})"), created), true, "what a new object was before is null");
        same(conditions_match(Json::parse(R"({"attr":"snapshots.prechange.status","value":"a","op":"regex"})"), created), false, "and matches no text");
        throws<std::runtime_error>([&] { conditions_match(Json::parse(R"({"attr":"snapshots.prechange.typo","value":null})"), created); }, "unless the other side lacks it too");
        const auto complaint = [](const Json& rules) -> std::string { try { check_conditions(rules); } catch (const std::invalid_argument& e) { return e.what(); } return ""; };
        same(complaint(Json::array()), "Ruleset must be a dictionary, not <class 'list'>.", "a list");
        same(complaint({{"xor", Json::array()}}), "Invalid logic type: must be 'AND' or 'OR'. Please check documentation.", "unknown logic");
        same(complaint({{"attr", "a"}, {"value", 1}, {"op", "regex"}}), "Invalid type for regex operation: <class 'int'>", "value of the wrong type");
        same(complaint({{"attr", "a"}, {"op", "eq"}}), "A value is required for the 'eq' operator.", "no value");
        same(complaint({{"attr", "a"}, {"value", 1}, {"op", "changed"}}), "The 'changed' operator compares snapshots and does not accept a value.", "a value too many");
        same(complaint({{"attr", "a"}, {"value", 1}, {"what", 1}}), "Incorrect key(s) informed. Please check documentation.", "unknown key");

        // Templates give what Jinja gives, or nothing at all
        const Json about{{"name", "Rome"}, {"empty", ""}, {"no", false}, {"null", nullptr}, {"list", {1, 2}}, {"map", {{"a", "b"}}}, {"n", 3}};
        for (const auto& [source, want] : std::vector<std::pair<const char*, const char*>>{
                 {"plain ## text\n", "plain ## text"}, {"{{ name }}!", "Rome!"}, {"{{ no }} {{ null }}", "False None"}, {"{{ map }} {{ list }}", "{'a': 'b'} [1, 2]"}, {"{{ map | tojson }}", "{\"a\":\"b\"}"}, {"{{ name | upper }}", "ROME"},
                 {"{% if empty %}a{% else %}b{% endif %}", "b"}, {"{% if name and not empty %}a{% endif %}", "a"}, {"{% if no or null %}a{% elif 'Ro' in name %}b{% endif %}", "b"}, {"{% if n not in list %}a{% endif %}", "a"},
                 {"{% if name == 'Rome' %} x {% endif %}.", " x ."}, {"{% for x in list %}{{ loop.index }}:{{ x }}{% if not loop.last %}, {% endif %}{% endfor %}", "1:1, 2:2"}, {"{# note #}a", "a"}, {"{% set x = 'it\\'s' %}{{ x }}", "it's"},
                 {"a\n{% if n %}\nb\n{% endif %}\nc", "a\n\nb\n\nc"}, {"{{ '}}' }}", "}}"}, {"{{ 'a\u00e9\u20acb' | header_safe }}", "a\u00e9b"}}) {
            std::string made;
            try { made = render_text(source, about); } catch (const std::exception& e) { made = std::string("error: ") + e.what(); }
            same(made, want, source);
        }
        for (const char* source : {"{{ missing }}", "{{ name", "{% if name %}", "{{ name or 'x' }}", "{{ name | title }}", "{% if name is defined %}a{% endif %}", "{{ 'a' if name else 'b' }}", "{% include 'x' %}", "{% for a, b in map.items() %}{% endfor %}", "{{ loop.cycle(1) }}"})
        {
            std::string made;
            try { made = "gave " + render_text(source, about); } catch (const std::exception&) {}
            same(made, "", source);
        }
        same(signature("body", "key"), "b71e82b42ece244182aae00f5c418d84b5b0ac844874765e658e91b26261b32df39e9fcbf44424d0e3b53bab192e78a4936224ec940cf953164b70aacdd4c845", "HMAC-SHA512, as Python computes it");

        Bench b(root);
        Receiver r;
        const Json& hook1 = b.add("extras.webhook", {{"name", "Main"}, {"payload_url", r.url("/hook?s={{ data.slug }}")}, {"secret", "key"}, {"additional_headers", "X-Name: {{ data.name }}\nno colon\nX-Two: a:b"}});
        yes(hook1.is_number(), "a webhook");
        const auto rule = [&](const std::string& name, const Json& hook, const Json& more = Json::object()) {
            Json in{{"name", name}, {"object_types", {"dcim.site"}}, {"event_types", {"object_created", "object_updated", "object_deleted"}}, {"action_type", "webhook"}, {"action_object_type", "extras.webhook"}, {"action_object_id", hook}};
            in.update(more);
            return b.add("extras.eventrule", in);
        };
        const auto jobs = [&] { return b.db_->query("SELECT * FROM core_job ORDER BY id"); };
        const auto queued = [&] { return b.db_->scalar("SELECT count(*) FROM nbx_webhook").get<int>(); };
        const auto last = [&] { return b.db_->query("SELECT * FROM core_job ORDER BY id DESC LIMIT 1").at(0); };
        const auto idle = [&] { return within([&] { return b.db_->scalar("SELECT count(*) FROM core_job WHERE status IN ('pending', 'running')") == 0; }); };
        const auto context = [&] { return Json::parse(b.db_->scalar("SELECT context FROM nbx_webhook ORDER BY job_id DESC LIMIT 1").get<std::string>()); };
        const auto change_site = [&](const Json& id, const Json& in) { return b.change("dcim.site", id, in); };
        same(rule("bad", hook1, {{"conditions", {{"attr", "a"}, {"op", "eq"}}}})["body"], Json{{"conditions", {"A value is required for the 'eq' operator."}}}, "conditions are checked when saved");
        const Json main = rule("Rule", hook1);
        b.db_->exec(R"(UPDATE extras_eventrule SET action_data = '{"team": "net", "name": "hidden"}')");  // no API has a field for it, in NetBox either
        yes(main.is_number(), "a rule: " + main.dump());

        // What is queued, before anything is sent
        const Json rome = b.add("dcim.site", {{"name", "Rome"}, {"slug", "rome"}});
        same(queued(), 1, "a new site is queued");
        same(last()["status"], "pending", "and shown as a pending job");
        Json c = context();
        same(Json{c["event"], c["object_type"], c["data"]["name"], c["data"]["team"], c["data"]["url"], c["request"]["user"], c["snapshots"]["prechange"]}, Json{"created", "dcim.site", "Rome", "net", "/api/dcim/sites/1/", "admin", nullptr}, "its contents");
        same(c["snapshots"]["postchange"]["slug"], "rome", "with a snapshot");
        same(c["object_change_ids"], Json{b.db_->scalar("SELECT max(id) FROM core_objectchange")}, "and the change it belongs to");
        yes(!last().dump().contains("\"key\"") && !c.dump().contains("\"key\""), "the secret is in neither");
        b.attempt([&](Writer& w) -> Json {
            const auto id = w.create(b.cat_->at("dcim.site"), {{"name", "Oslo"}, {"slug", "oslo"}});
            w.update(b.cat_->at("dcim.site"), id, {{"description", "x"}}, true);
            return id;
        });
        same(queued(), 2, "created and changed at once is one event");
        c = context();
        same(Json{c["event"], c["data"]["description"], c["snapshots"]["postchange"]["description"], c["snapshots"]["prechange"]}, Json{"created", "x", "x", nullptr}, "a creation, with the final state");
        change_site(rome, {{"description", "new"}});
        c = context();
        same(Json{c["event"], c["snapshots"]["prechange"]["description"], c["snapshots"]["postchange"]["description"]}, Json{"updated", "", "new"}, "a change");
        b.attempt([&](Writer& w) -> Json {
            w.update(b.cat_->at("dcim.site"), 2, {{"description", "y"}}, true);
            w.remove(b.cat_->at("dcim.site"), 2);
            return nullptr;
        });
        same(queued(), 4, "changed and deleted at once is one event");
        c = context();
        same(Json{c["event"], c["data"]["name"], c["snapshots"]["prechange"]["name"], c["snapshots"]["postchange"]}, Json{"deleted", "Oslo", "Oslo", nullptr}, "a deletion, with what was deleted");

        // What is not
        yes(b.add("dcim.site", {{"name", "Rome"}, {"slug", "rome"}}).contains("status"), "a refused change");
        try { b.attempt([&](Writer& w) -> Json { w.create(b.cat_->at("dcim.site"), {{"name", "P"}, {"slug", "p"}}); throw std::runtime_error("stop"); }); } catch (const std::runtime_error&) {}
        b.store->forget();
        const auto api = [&](const char* method, const std::string& path, const Json& body) {
            b.act_as(b.admin);
            return handle_api(*b.store, b.peppers, {.method = method, .path = path, .body = body.dump(), .base = "http://x", .args = {}, .if_match = "", .may_write = true}).status;
        };
        same(api("POST", "/api/dcim/sites/", {{{"name", "C"}, {"slug", "c"}}, {{"name", "D"}}}), 400, "a bulk request with one bad object");
        b.add("dcim.region", {{"name", "South"}, {"slug", "south"}});
        delete_page(*b.store, b.cat_->at("dcim.site"), b.row("dcim.site", rome));
        b.store->forget();
        same(queued(), 4, "a refusal, an error, half a bulk request and another type and a look at what deleting would do send nothing");
        same(api("POST", "/api/dcim/sites/", {{{"name", "C"}, {"slug", "c"}}, {{"name", "D"}, {"slug", "d"}}}), 201, "a good bulk request");
        same(queued(), 6, "sends one for each object");
        same(Json{context()["request"]["path"], context()["request"]["method"]}, Json{"/api/dcim/sites/", "POST"}, "saying where it came from");
        b.change("extras.eventrule", main, {{"event_types", {"object_deleted"}}});
        change_site(rome, {{"description", "1"}});
        b.change("extras.eventrule", main, {{"event_types", {"object_updated"}}, {"enabled", false}});
        change_site(rome, {{"description", "2"}});
        b.change("extras.eventrule", main, {{"enabled", true}, {"conditions", {{"attr", "description"}, {"value", "4"}}}});
        change_site(rome, {{"description", "3"}});
        same(queued(), 6, "nor do other events, disabled rules and unmet conditions");
        change_site(rome, {{"description", "4"}});
        same(queued(), 7, "met conditions do");
        const size_t before = jobs().size();
        b.change("extras.eventrule", main, {{"conditions", {{"attr", "typo"}, {"value", "4"}}}});
        change_site(rome, {{"description", "5"}});
        same(Json{queued(), jobs().size() - before, last()["status"]}, Json{7, 1, "failed"}, "conditions that do not fit send nothing and are recorded");
        yes(last()["error"].get<std::string>().contains("Invalid key path: typo"), "with the reason");
        b.change("extras.eventrule", main, {{"conditions", nullptr}});

        // Sending. The seven above waited for the program to start, as after a restart; one was being sent when it stopped.
        b.db_->exec("UPDATE core_job SET status = 'running' WHERE id = (SELECT min(job_id) FROM nbx_webhook)");
        std::optional<WebhookSender> sender(b.file);
        yes(idle(), "all are dealt with");
        same(Json{r.count(), queued()}, Json{6, 0}, "six are sent");
        same(jobs()[0]["status"], "failed", "the interrupted one is not sent again");
        same(Json{last()["status"], jobs()[1]["status"], Json::parse(jobs()[1]["data"].get<std::string>())["response_status"]}, Json{"failed", "completed", 200}, "and each has its result");
        const auto send = [&](const std::string& text) { change_site(rome, {{"description", text}}); yes(idle(), text + ": done"); return last(); };
        send("a \u20ac 'quoted'");
        Got g = r.last();
        c = Json::parse(g.body);
        same(Json{g.method, g.path, c["data"]["description"]}, Json{"POST", "/hook?s=rome", "a \u20ac 'quoted'"}, "method, address and body");
        same(g.headers.find("X-Hook-Signature")->second, signature(g.body, "key"), "signature");
        same(Json{g.headers.find("Content-Type")->second, g.headers.find("X-Name")->second, g.headers.find("X-Two")->second}, Json{"application/json", "Rome", "a:b"}, "headers");
        yes(c["timestamp"].get<std::string>().ends_with("+00:00"), "timestamp");
        const auto set = [&](const Json& in) { const Json out = b.change("extras.webhook", hook1, in); yes(out.is_null(), "webhook changed " + out.dump()); };
        set({{"http_method", "PUT"}, {"payload_url", r.url("/put")}, {"http_content_type", "text/plain"}, {"body_template", "{{ event }} {{ data.name }}"}, {"secret", ""}, {"additional_headers", ""}});
        send("template"), g = r.last();
        same(Json{g.method, g.body, g.headers.find("Content-Type")->second, g.headers.count("X-Hook-Signature") > 0}, Json{"PUT", "updated Rome", "text/plain", false}, "a body template, unsigned");
        size_t seen = r.count();
        set({{"body_template", "start {{ data.nothing }}"}});
        Json job = send("bad template");
        same(Json{job["status"], r.count()}, Json{"failed", seen}, "a template that fails sends nothing");
        yes(job["error"].get<std::string>().starts_with("Nothing was sent."), "and says so: " + job["error"].dump());
        set({{"body_template", ""}, {"additional_headers", "X-A: {{ data.nothing }}"}});
        same(Json{send("bad header")["status"], r.count()}, Json{"failed", seen}, "likewise a header");
        set({{"additional_headers", ""}, {"http_method", "POST"}, {"payload_url", r.url("/refuse")}});
        job = send("refuse");
        same(Json{job["status"], job["error"]}, Json{"failed", "Status 500 returned with content 'no thanks'"}, "a receiver that refuses");
        same(r.count(), seen + 1, "is asked once");
        set({{"payload_url", r.url("/moved")}}), job = send("moved"), g = r.last();
        same(Json{job["status"], g.method, g.path, g.body}, Json{"completed", "GET", "/new?a=1", ""}, "a redirect is followed as NetBox does");
        set({{"payload_url", r.url("/kept")}}), send("kept"), g = r.last();
        same(Json{g.method, g.path, g.body.empty()}, Json{"POST", "/new", false}, "one that keeps the method");
        set({{"payload_url", r.url("/round")}});
        same(send("round")["error"], "Too many redirects.", "going round in circles");
        int closed;
        { Receiver gone; closed = gone.port; }
        set({{"payload_url", "http://127.0.0.1:" + std::to_string(closed) + "/"}});
        same(send("closed")["error"], "http://127.0.0.1:" + std::to_string(closed) + ": could not connect.", "nobody there");

        // A slow receiver delays nobody
        set({{"payload_url", r.url("/slow")}, {"timeout", 1}});
        seen = r.count();
        auto start = Clock::now();
        change_site(rome, {{"description", "slow"}});
        yes(Clock::now() - start < 500ms, "saving does not wait");
        yes(within([&] { return r.count() == seen + 1; }), "while it is sent");
        yes(idle(), "until the timeout");
        same(last()["status"], "failed", "which is a failure");
        set({{"timeout", 60}});
        change_site(rome, {{"description", "stop"}});
        yes(within([&] { return r.count() == seen + 2; }), "another");
        change_site(rome, {{"description", "waiting"}});
        start = Clock::now();
        sender.reset();
        yes(Clock::now() - start < 8s, "stopping does not wait for it either");
        same(Json{jobs().at(jobs().size() - 2)["status"], last()["status"], queued()}, Json{"failed", "pending", 1}, "it is cut off, and the next one waits");
        set({{"payload_url", r.url("/later")}, {"timeout", nullptr}});
        sender.emplace(b.file);
        yes(idle(), "after a restart");
        same(Json{last()["status"], r.last().path}, Json{"completed", "/later"}, "it is sent");
        start = Clock::now();
        sender.reset();
        yes(Clock::now() - start < 1s, "an idle sender stops at once");
        sender.emplace(b.file);

        // HTTPS, with a certificate made here
        const std::string pem = b.file + ".pem", key = b.file + ".key";
        litter = {pem, key};
        same(std::system(("openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj /CN=127.0.0.1 -addext subjectAltName=IP:127.0.0.1 -keyout " + key + " -out " + pem + " 2>/dev/null").c_str()), 0, "a certificate");
        {
            Receiver safe(std::make_unique<httplib::SSLServer>(pem.c_str(), key.c_str()));
            set({{"payload_url", safe.url("/tls", "https")}});
            job = send("unknown certificate");
            same(Json{job["status"], safe.count()}, Json{"failed", 0}, "an unknown certificate is refused");
            yes(job["error"].get<std::string>().ends_with("certificate could not be verified."), job["error"].dump());
            set({{"ca_file_path", pem}});
            job = send("known");
            same(Json{job["status"], safe.count()}, Json{"completed", 1}, "known through the CA file " + job["error"].dump());
            set({{"ca_file_path", nullptr}, {"ssl_verification", false}});
            same(Json{send("unchecked")["status"], safe.count()}, Json{"completed", 2}, "or unchecked");
        }

        // Notification groups and scripts
        const Json ann = b.add("users.user", {{"username", "ann"}, {"password", "Correct-Horse-2"}}), bob = b.add("users.user", {{"username", "bob"}, {"password", "Correct-Horse-2"}});
        const Json team = b.add("users.group", {{"name", "Team"}});
        same(b.change("users.user", bob, {{"groups", {team}}}), nullptr, "bob is in the team");
        const Json group = b.add("extras.notificationgroup", {{"name", "Ops"}, {"users", {ann, bob}}, {"groups", {team}}});
        yes(group.is_number(), "a notification group " + group.dump());
        b.change("extras.eventrule", main, {{"enabled", false}});
        yes(rule("Tell", group, {{"action_type", "notification"}, {"action_object_type", "extras.notificationgroup"}}).is_number(), "a rule that notifies");
        change_site(rome, {{"description", "tell"}});
        change_site(rome, {{"name", "Roma"}});
        same(Json(b.db_->query("SELECT user_id, object_repr, event_type FROM extras_notification ORDER BY user_id")),
             Json{{{"user_id", ann}, {"object_repr", "Roma"}, {"event_type", "object_updated"}}, {{"user_id", bob}, {"object_repr", "Roma"}, {"event_type", "object_updated"}}}, "each member has one notification, brought up to date");
        b.db_->exec("UPDATE extras_eventrule SET action_type = 'script' WHERE name = 'Tell'");
        change_site(rome, {{"description", "script"}});
        same(Json{last()["status"], last()["error"]}, Json{"failed", "Skipped: running scripts is not supported."}, "a script is skipped, and that is recorded");
        b.db_->exec("UPDATE extras_eventrule SET enabled = 0 WHERE name = 'Tell'");

        // A user who may not see everything still sends everything
        const Json tenant = b.add("tenancy.tenant", {{"name", "Acme"}, {"slug", "acme"}});
        set({{"payload_url", r.url("/bob")}, {"http_method", "POST"}});
        b.change("extras.eventrule", main, {{"enabled", true}});
        send("as admin");
        change_site(rome, {{"tenant", tenant}});
        yes(idle(), "tenant set");
        b.add("users.objectpermission", {{"name", "S"}, {"object_types", {"dcim.site"}}, {"actions", {"view", "change"}}, {"users", {bob}}});
        const User as_bob = User::load(*b.db_, *b.cat_, bob.get<std::int64_t>());
        b.act_as(as_bob);
        send("by bob"), c = Json::parse(r.last().body);
        same(Json{c["request"]["user"], c["data"]["tenant"]["name"]}, Json{"bob", "Acme"}, "sent for bob");
        b.act_as(b.admin);

        // Long finished jobs go
        b.db_->exec("UPDATE core_job SET created = '2020-01-01T00:00:00.000000Z' WHERE id = 1");
        sender.reset(), sender.emplace(b.file);
        yes(within([&] { return b.db_->scalar("SELECT count(*) FROM core_job WHERE id = 1") == 0; }), "after JOB_RETENTION");
        sender.reset();

        // The whole program: change something over HTTP, then ask it to stop while a webhook is under way
        r.let_go = false;
        b.db_->exec("DROP TABLE nbx_webhook");  // as in a database from before
        set({{"payload_url", r.url("/whole")}});
        int port;
        { Receiver free; port = free.port; }
        child = fork();
        if (!child) {
            execl(argv[0], argv[0], root.c_str(), b.file.c_str(), std::to_string(port).c_str(), nullptr);
            _exit(127);
        }
        httplib::Client web("127.0.0.1", port);
        yes(within([&] { return bool(web.Get("/login/")); }), "the server runs");
        const auto token = web.Post("/api/users/tokens/provision/", R"({"username":"admin","password":"Correct-Horse-1"})", "application/json");
        const Json t = token ? Json::parse(token->body, nullptr, false) : Json();
        yes(token && token->status == 201, "a token");
        const httplib::Headers auth{{"Authorization", "Bearer nbt_" + t.value("key", "") + "." + t.value("token", "")}};
        const auto patch = [&](const char* text) { const auto res = web.Patch("/api/dcim/sites/1/", auth, Json{{"description", text}}.dump(), "application/json"); return res ? res->status : 0; };
        same(patch("whole"), 200, "a change through the REST API");
        yes(within([&] { return r.last().path == "/whole"; }), "is sent");
        same(Json::parse(r.last().body)["request"]["path"], "/api/dcim/sites/1/", "with its path");
        set({{"payload_url", r.url("/slow")}});
        seen = r.count();
        same(patch("slow"), 200, "another");
        yes(within([&] { return r.count() == seen + 1; }), "under way");
        kill(child, SIGTERM);
        int status = -1;
        yes(within([&] { return waitpid(child, &status, WNOHANG) == child; }, 12s), "the program ends");
        child = 0;
        yes(WIFEXITED(status) && WEXITSTATUS(status) == 0, "cleanly");
        same(last()["status"], "failed", "having recorded what it cut off");
    } catch (const std::exception& e) {
        ++failures;
        std::println(stderr, "FAILED with {}", e.what());
    }
    if (child > 0) kill(child, SIGKILL), waitpid(child, nullptr, 0);
    for (const std::string& file : litter) std::filesystem::remove(file);
    return report();
}
