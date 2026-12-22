#include "web/server.hpp"

#include <csignal>
#include <mutex>
#include <print>

#include <httplib.h>
#include <inja/inja.hpp>

#include "core/setup.hpp"
#include "core/write.hpp"
#include "extras/events.hpp"
#include "web/api.hpp"
#include "web/forms.hpp"
#include "web/history.hpp"
#include "web/parts.hpp"
#include "web/visit.hpp"

namespace nbx {

std::pair<std::string, std::string> split_id(const std::string& path) {
    if (path.size() < 2) return {path, ""};
    const auto cut = path.find_last_of('/', path.size() - 2);
    return {path.substr(0, cut + 1), path.substr(cut + 1, path.size() - cut - 2)};
}

bool all_digits(const std::string& s) { return !s.empty() && s.size() < 19 && s.find_first_not_of("0123456789") == std::string::npos; }

std::string capital(string_view s) {
    std::string out(s);
    if (!out.empty()) out[0] = char(std::toupper(static_cast<unsigned char>(out[0])));
    return out;
}

// Not Json: inja holds references across inserts, which an order-preserving object does not allow.
static std::string rendered(const std::string& root, const std::string& name, const Json& data) {
    inja::Environment env(root + "/web/templates/");  // read from disk each time, so edits show at once
    env.set_html_autoescape(true);
    env.set_trim_blocks(true);
    env.set_lstrip_blocks(true);
    return env.render_file(name, nlohmann::json(data));
}

static void send_page(httplib::Response& res, int status, const std::string& html) {
    res.status = status;
    res.set_header("Cache-Control", "no-store");
    res.set_content(html, "text/html; charset=utf-8");
}

std::string Visit::text(const std::string& name, const Json& from) const { return rendered(root, name, from); }

void Visit::render(int status, const std::string& name) {
    const std::string html = text(name, data), open = "<!--slot ", close = "-->";
    std::string out;
    for (size_t at = 0;;) {
        const auto start = html.find(open, at);
        const auto end = start == std::string::npos ? start : html.find(close, start);
        out.append(html, at, end == std::string::npos ? end : start - at);
        if (end == std::string::npos) break;
        if (const auto slot = slots.find(html.substr(start + open.size(), end - start - open.size())); slot != slots.end()) out += slot->second;
        at = end + close.size();
    }
    send_page(res, status, out);
}

void Visit::show(int status, const std::string& name, const std::string& title) {
    data["nav"] = view.navigation(req.path);
    data["hue"] = "coral";
    for (const Json& menu : data["nav"])
        if (menu["open"] == true) data["hue"] = menu["hue"];
    data["title"] = title;
    render(status, name);
}

void Visit::message(int status, const std::string& title, const std::string& why) {
    data["message"] = why;
    show(status, "message.html", title);
}

void Visit::send(const std::string& body, const std::string& type, const std::string& save_as) {
    res.set_header("Cache-Control", "no-store");
    if (!save_as.empty()) {
        std::string safe = save_as;
        for (char& c : safe)
            if (static_cast<unsigned char>(c) < 32 || c == '"' || c == '\\' || c == '/' || static_cast<unsigned char>(c) > 126) c = '_';
        res.set_header("Content-Disposition", "attachment; filename=\"" + safe + "\"");
    }
    res.set_content(body, type);
}

Writer Visit::writer() const {
    Writer w(store, {store.viewer, new_request_id(), req.get_param_value("changelog_message"), req.path, req.method});
    w.peppers = &peppers;
    return w;
}

void object_header(Visit& v, const Entry& e, const Json& row, const std::string& tab_href) {
    const Json id = Store::id(e, row);
    const std::string here = href(e, id);
    const auto may = [&](const char* action) { return editable(e) && v.store.viewer.can(action, e) && !v.store.allowed(e, id, action).is_null(); };
    v.data["object"] = v.view.detail(e, row);
    v.data["actions"] = {{"edit", may("change") ? here + "edit/" : ""}, {"delete", rules_for(e.key).refusal.empty() || rules_for(e.key).delete_only ? (v.store.viewer.can("delete", e) && !v.store.allowed(e, id, "delete").is_null() ? here + "delete/" : "") : ""}, {"connect", ""}};
    if (row.contains("cable_id") && row["cable_id"].is_null() && row.value("mark_connected", 0) != 1 && v.store.viewer.can("add", v.store.cat.at("dcim.cable")))
        v.data["actions"]["connect"] = "/dcim/cables/add/?a_terminations=" + e.key + ":" + id.dump();
    Extras extra;
    extra.tabs.push_back({{"label", capital(e.model->label)}, {"href", here}, {"count", nullptr}});
    for (const Part& part : parts())
        if (part.object) part.object(v, e, row, extra);
    if (v.store.viewer.can("view", v.store.cat.at("core.objectchange"))) extra.tabs.push_back({{"label", "History"}, {"href", here + "changelog/"}, {"count", nullptr}});
    for (Json& tab : extra.tabs) tab["active"] = tab["href"] == tab_href;
    for (Json& action : extra.actions)
        if (!action.contains("post")) action["post"] = false;
    v.data["tabs"] = extra.tabs, v.data["extra_actions"] = extra.actions;
    for (const auto& html : extra.top) v.slots["top"] += html;
    for (const auto& html : extra.bottom) v.slots["bottom"] += html;
}

namespace {

using Request = httplib::Request;
using Response = httplib::Response;

// Only addresses on this site, so a login link cannot send people elsewhere.
std::string safe_next(const std::string& next) {
    const bool ok = next.starts_with('/') && !next.starts_with("//") && next.find_first_of("\\\r\n\t") == std::string::npos;
    return ok ? next : "/";
}

class Site {
public:
    explicit Site(ServerOptions o) : options_(std::move(o)), db_(options_.database, Db::Mode::ReadWrite), catalog_(options_.root + "/spec/connections.json", db_), peppers_(load_peppers(options_.database)), cookie_("netbox_cxx_" + std::to_string(options_.port)) {
        prepare_database(db_);
        prepare_events(db_);
    }

    int run() {
        httplib::Server http;
        http.new_task_queue = [] { return new httplib::ThreadPool(8); };
        http.set_keep_alive_timeout(2);
        http.set_payload_max_length(16 * 1024 * 1024);
        http.set_mount_point("/static", options_.root + "/web/static");
        http.set_pre_routing_handler([this](const Request& req, Response& res) {
            res.set_header("Content-Security-Policy", "default-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; frame-ancestors 'none'; base-uri 'none'; form-action 'self'");
            res.set_header("X-Content-Type-Options", "nosniff");
            res.set_header("Referrer-Policy", "same-origin");
            // Answer only to local names, so other sites cannot reach this through DNS tricks.
            if (local(req.get_header_value("Host")) && (!req.has_header("Origin") || origin_ok(req))) return httplib::Server::HandlerResponse::Unhandled;
            res.status = 403;
            res.set_content("Forbidden host\n", "text/plain");
            return httplib::Server::HandlerResponse::Handled;
        });
        const auto rest = [this](const Request& req, Response& res) { api(req, res); };
        http.Get("/api/.*", rest), http.Post("/api/.*", rest), http.Put("/api/.*", rest), http.Patch("/api/.*", rest), http.Delete("/api/.*", rest), http.Options("/api/.*", rest);
        const auto pages = [this](const Request& req, Response& res) { page(req, res); };
        http.Get("/.*", pages), http.Post("/.*", pages);
        if (!http.bind_to_port("127.0.0.1", options_.port)) {
            std::println(stderr, "cannot listen on port {}", options_.port);
            return 1;
        }
        // Being asked to stop lets running requests finish. All threads started from here on leave the signals to one of them.
        sigset_t stops, before;
        sigemptyset(&stops), sigaddset(&stops, SIGTERM), sigaddset(&stops, SIGINT);
        pthread_sigmask(SIG_BLOCK, &stops, &before);
        std::thread stopper([&http, stops] {
            int which = 0;
            sigwait(&stops, &which);
            while (!http.is_running()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            http.stop();
        });
        WebhookSender sender(options_.database);
        std::println("http://127.0.0.1:{}", options_.port);
        std::fflush(stdout);
        const bool ran = http.listen_after_bind();
        if (!ran) std::println(stderr, "stopped listening on port {}", options_.port), std::_Exit(1);
        stopper.join();
        pthread_sigmask(SIG_SETMASK, &before, nullptr);
        return 0;
    }

private:
    bool local(const std::string& host) const {
        const std::string port = ":" + std::to_string(options_.port);
        return host == "localhost" + port || host == "127.0.0.1" + port;
    }
    static bool origin_ok(const Request& req) { return req.get_header_value("Origin") == "http://" + req.get_header_value("Host"); }

    Db& db() {  // one connection per worker thread
        thread_local Db connection(options_.database, Db::Mode::ReadWrite);
        return connection;
    }

    static Query::Args args(const Request& req) { return {req.params.begin(), req.params.end()}; }

    std::optional<Session> session(const Request& req) {
        const std::string all = req.get_header_value("Cookie"), want = cookie_ + "=";
        for (size_t at = 0; at < all.size();) {
            const auto end = std::min(all.find(';', at), all.size());
            std::string part = all.substr(at, end - at);
            part.erase(0, part.find_first_not_of(' '));
            if (part.starts_with(want)) return find_session(db(), part.substr(want.size()));
            at = end + 1;
        }
        return {};
    }
    void remember(Response& res, const Session& s) { res.set_header("Set-Cookie", cookie_ + "=" + s.key + "; Path=/; HttpOnly; SameSite=Lax; Max-Age=1209600"); }
    // Unsafe requests made with a cookie must also carry the session's token, which other sites cannot know.
    static bool genuine(const Request& req, const Session& s) {
        return same_secret(req.has_header("X-CSRFToken") ? req.get_header_value("X-CSRFToken") : req.get_param_value("csrf"), s.csrf);
    }

    // --- REST ---

    static void send(Response& res, const Reply& reply) {
        res.status = reply.status;
        for (const auto& [k, v] : reply.headers) res.set_header(k, v);
        if (!reply.type.empty()) res.set_content(reply.text, reply.type);
        else if (reply.status != 204) res.set_content(reply.body.dump(-1, ' ', false, Json::error_handler_t::replace), "application/json");
    }

    void api(const Request& req, Response& res) {
        const auto fail = [&](int status, const std::string& why) { send(res, {status, {{"detail", why}}}); };
        try {
            const bool reading = req.method == "GET" || req.method == "HEAD" || req.method == "OPTIONS";
            if (!req.body.empty() && !reading)
                if (const std::string type = req.get_header_value("Content-Type"); !type.starts_with("application/json") && !type.starts_with("multipart/form-data")) return fail(415, "Unsupported media type \"" + type + "\" in request.");
            ApiRequest r{.method = req.method, .path = req.path, .body = req.body, .base = "http://" + req.get_header_value("Host"), .args = args(req), .if_match = req.get_header_value("If-Match"), .accept = req.get_header_value("Accept"), .content_type = req.get_header_value("Content-Type"), .form = req.is_multipart_form_data() ? &req.form : nullptr, .root = options_.root, .database = options_.database};
            if (req.path == "/api/users/tokens/provision/" && req.method == "POST") {
                const std::lock_guard one_at_a_time(passwords_);
                return send(res, provision_token(catalog_, db(), peppers_, r));
            }
            const Config config = Config::load(db());
            std::int64_t who = 0;
            if (const std::string header = req.get_header_value("Authorization"); !header.empty()) {
                const TokenUse use = use_token(db(), peppers_, header, req.remote_addr, config.flag("MAINTENANCE_MODE"));
                who = use.user, r.may_write = use.write;
            } else if (const auto s = session(req)) {
                if (!reading && !genuine(req, *s)) return fail(403, "CSRF Failed: CSRF token missing or incorrect.");
                who = s->user;
            } else return fail(403, "Authentication credentials were not provided.");
            const User user = User::load(db(), catalog_, who);
            Store store(catalog_, db(), user, config);
            send(res, handle_api(store, peppers_, r));
        } catch (const NotAuthenticated& why) {
            fail(403, why.what());
        } catch (const std::exception& error) {
            std::println(stderr, "{} {}: {}", req.method, req.path, error.what());
            fail(500, "Internal error.");
        }
    }

    // --- pages ---

    void render(Response& res, int status, const std::string& name, const Json& data) { send_page(res, status, rendered(options_.root, name, data)); }

    void login(const Request& req, Response& res) {
        const Config config = Config::load(db());
        const std::string next = safe_next(req.get_param_value("next"));
        Json data{{"title", "Sign in"}, {"next", next}, {"name", req.get_param_value("username")}, {"error", ""}, {"banner", config.text("BANNER_LOGIN")}};
        if (req.method == "GET") return session(req) ? res.set_redirect(next, 303) : render(res, 200, "login.html", data);
        // Without a session there is no token to check; browsers name the page a form came from.
        if (!origin_ok(req) && req.get_header_value("Sec-Fetch-Site") != "same-origin" && req.has_header("Sec-Fetch-Site")) return render(res, 403, "login.html", data);
        std::optional<Session> s;
        {
            const std::lock_guard one_at_a_time(passwords_);  // hashing is slow on purpose: do not let guesses fill every worker
            s = sign_in(db(), req.get_param_value("username"), req.get_param_value("password"), config.flag("MAINTENANCE_MODE"));
        }
        if (!s) {
            data["error"] = "That name and password do not match an account.";
            return render(res, 401, "login.html", data);
        }
        if (const auto old = session(req)) end_session(db(), old->key);
        remember(res, *s);
        res.set_redirect(next, 303);
    }

    void page(const Request& req, Response& res) {
        try {
            if (req.path == "/login/") return login(req, res);
            const auto s = session(req);
            if (!s) {
                std::string query;
                for (const auto& [k, v] : req.params) query += (query.empty() ? "?" : "&") + url_encode(k) + "=" + url_encode(v);
                const std::string to = "/login/" + (req.path == "/" || req.method != "GET" ? "" : "?next=" + url_encode(req.path + query));
                if (req.has_header("HX-Request")) return res.set_header("HX-Redirect", "/login/"), void(res.status = 401);
                return res.set_redirect(to, 303);
            }
            const User user = User::load(db(), catalog_, s->user);
            Store store(catalog_, db(), user, Config::load(db()));
            View view(store);
            const bool partial = req.has_header("HX-Request") && !req.has_header("HX-Boosted") && !req.has_header("HX-History-Restore-Request");
            Json data{{"path", req.path}, {"title", ""}, {"version", netbox_version}, {"csrf", s->csrf}, {"user", {{"name", user.full_name.empty() ? user.name : user.full_name}}}};
            Visit v{req, res, *s, store, view, peppers_, options_.root, options_.database, std::move(data), req.method == "POST", partial};
            v.data["banner_top"] = store.config.text("BANNER_TOP"), v.data["banner_bottom"] = store.config.text("BANNER_BOTTOM");
            v.data["notice"] = store.config.flag("MAINTENANCE_MODE") ? store.config.text("BANNER_MAINTENANCE") : "";
            if (v.posted && !genuine(req, *s)) return v.message(403, "Please try again", "This page had expired, so nothing was changed. Go back, reload it and try again.");
            route(v);
        } catch (const std::exception& error) {
            std::println(stderr, "{} {}: {}", req.method, req.path, error.what());
            res.status = 500;
            res.set_content("Something went wrong on the server. Details are in its log.\n", "text/plain");
        }
    }

    void route(Visit& v) {
        const Request& req = v.req;
        const std::string& path = req.path;
        if (path == "/logout/") {
            if (!v.posted) return v.go("/");
            end_session(db(), v.session.key);
            v.res.set_header("Set-Cookie", cookie_ + "=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0");
            return v.go("/login/");
        }
        if (!path.ends_with('/') && !v.posted && !path.starts_with("//")) {
            std::string query;
            for (const auto& [k, x] : req.params) query += (query.empty() ? "?" : "&") + url_encode(k) + "=" + url_encode(x);
            return v.go(path + "/" + query);
        }
        if (path.starts_with("/core/config-revisions/")) return settings(v);
        if (v.posted && v.store.config.flag("MAINTENANCE_MODE")) return v.message(503, "Maintenance", maintenance_text);
        for (const Part& part : parts())
            if (part.page && part.page(v)) return;
        if (path.starts_with("/user/")) return account(v);
        if (path == "/") {
            v.data["home"] = v.view.home();
            return v.show(200, "home.html", "Overview");
        }
        if (path == "/search/") {
            v.data["q"] = req.get_param_value("q"), v.data["groups"] = v.view.search(req.get_param_value("q"));
            return v.partial ? v.render(200, "_search.html") : v.show(200, "search.html", "Search");
        }
        if (path.starts_with("/pick/")) {
            const Entry* e = v.store.cat.find(path.substr(6, path.size() - 7));
            if (!e) return v.not_found();
            v.data["picks"] = picks(v.store, e->key, args(req));
            return v.render(200, "_picks.html");
        }
        if (path.starts_with("/core/changelog/")) return history(v, path == "/core/changelog/" ? "" : split_id(path).second);
        if (const Entry* e = catalog_.by_list_path(path)) return list(v, *e);

        auto [base, last] = split_id(path);
        if (last == "add")
            if (const Entry* e = catalog_.by_list_path(base)) return edit(v, *e, nullptr);
        std::string action;
        if (last == "edit" || last == "delete" || last == "changelog") action = last, std::tie(base, last) = split_id(base);
        const Entry* e = catalog_.by_list_path(base);
        if (!e || !all_digits(last)) return v.not_found();
        const Json row = v.store.allowed(*e, std::stoll(last));
        if (row.is_null()) return v.not_found();
        if (action == "edit") return edit(v, *e, row);
        if (action == "delete") return remove(v, *e, row);
        if (action == "changelog") {
            v.data["changes"] = change_list(v.store, args(req), e, Store::id(*e, row));
            return v.show(200, "changes.html", v.store.display(*e, row));
        }
        detail(v, *e, row);
    }

    void list(Visit& v, const Entry& e) {
        if (!v.store.viewer.can("view", e)) return v.not_allowed();
        const bool embedded = v.req.has_param("embed");
        v.data["error"] = "";
        try {
            v.data["table"] = v.view.table(e, v.args(), embedded);
        } catch (const BadRequest& error) {
            v.data["table"] = nullptr, v.data["error"] = error.what();
        }
        const int status = v.data["error"] == "" ? 200 : 400;
        if (embedded) return v.render(status, "_table.html");
        v.data["filters"] = v.view.filters(e, v.args());
        v.data["list"] = e.list_path;
        v.data["add"] = editable(e) && v.store.viewer.can("add", e) ? e.list_path + "add/" : "";
        Extras extra;
        for (const Part& part : parts())
            if (part.list) part.list(v, e, extra);
        v.data["extra_actions"] = extra.actions;
        for (const auto& html : extra.top) v.slots["top"] += html;
        for (const auto& html : extra.bottom) v.slots["bottom"] += html;
        const std::string title = capital(e.model->label_plural);
        if (!v.partial) return v.show(status, "list.html", title);
        v.data["title"] = title;
        v.render(200, "_results.html");
    }

    void detail(Visit& v, const Entry& e, const Json& row) {
        object_header(v, e, row, href(e, Store::id(e, row)));
        v.show(200, "detail.html", v.data["object"]["title"]);
    }

    void edit(Visit& v, const Entry& e, const Json& row) {
        const bool adding = row.is_null();
        if (!editable(e)) return v.message(404, "Not available", "This type of object cannot be edited here yet.");
        if (!v.store.viewer.can(adding ? "add" : "change", e) || (!adding && v.store.allowed(e, Store::id(e, row), "change").is_null())) return v.not_allowed();
        const std::string title = adding ? "Add " + std::string(e.model->label) : "Edit " + v.store.display(e, row);
        Json errors;
        int status = 200;
        // The REST API has no field for this. Nobody can take it from themselves, so one administrator always remains.
        const bool grants = e.key == "users.user" && v.store.viewer.superuser && (adding || Store::id(e, row) != v.store.viewer.id);
        if (v.posted) {
            Transaction t(v.store.db);
            try {
                Writer w = v.writer();
                const Json input = form_input(v.store, e, row, v.args());
                const std::int64_t id = adding ? w.create(e, input) : Store::id(e, row).get<std::int64_t>();
                if (!adding && !input.empty()) w.update(e, id, input, true);
                if (grants) v.store.db.query("UPDATE users_user SET is_superuser = ?1 WHERE id = ?2", {int(v.req.has_param("_administrator")), id});
                w.commit(t);
                if (!w.token_secrets.empty()) return show_token(v, id, w.token_secrets.begin()->second);
                if (v.req.has_param("again")) return v.go(e.list_path + "add/");
                return v.go(v.store.allowed(e, id).is_null() ? e.list_path : href(e, id));
            } catch (const Rejected& why) {
                v.store.forget();
                errors = why.body, status = why.status;
            }
        }
        v.data["form"] = form_page(v.store, e, row, v.args(), errors);
        v.data["grants"] = grants;
        v.data["administrator"] = v.posted ? v.req.has_param("_administrator") : grants && !adding && row["is_superuser"] == 1;
        v.show(status, "form.html", title);
    }

    void remove(Visit& v, const Entry& e, const Json& row) {
        const Json id = Store::id(e, row);
        if (!v.store.viewer.can("delete", e) || v.store.allowed(e, id, "delete").is_null()) return v.not_allowed();
        const std::string title = "Delete " + v.store.display(e, row);
        if (v.posted) {
            Transaction t(v.store.db);
            try {
                Writer w = v.writer();
                w.remove(e, id);
                w.commit(t);
                return v.go(e.list_path);
            } catch (const Rejected&) { v.store.forget(); }  // the page explains why
        }
        v.data["deletion"] = delete_page(v.store, e, row);
        v.show(v.posted ? 409 : 200, "delete.html", title);
    }

    void history(Visit& v, const std::string& id) {
        if (!v.store.viewer.can("view", v.store.cat.at("core.objectchange"))) return v.not_allowed();
        if (id.empty()) {
            v.data["changes"] = change_list(v.store, v.args());
            return v.show(200, "changes.html", "Change log");
        }
        const Json change = all_digits(id) ? change_page(v.store, std::stoll(id)) : Json();
        if (change.is_null()) return v.not_found();
        v.data["change"] = change;
        v.show(200, "change.html", "Change " + id);
    }

    void settings(Visit& v) {
        if (!may_configure(v.store.viewer, catalog_)) return v.not_allowed();
        const std::string list = "/core/config-revisions/", rest = v.req.path.substr(list.size());
        if (rest.empty()) {
            v.data["revisions"] = revision_list(v.store);
            return v.show(200, "revisions.html", "Settings");
        }
        if (rest == "add/") {
            const Query::Args posted = v.args();
            Json errors;
            if (v.posted) {
                errors = Json::object();
                const Json data = settings_input(posted, errors);
                if (errors.empty()) {
                    create_revision(db(), data, v.req.get_param_value("comment"));
                    return v.go(list);
                }
            }
            v.data["settings"] = settings_page(v.store, v.posted ? &posted : nullptr, errors);
            return v.show(v.posted ? 400 : 200, "settings.html", "Change settings");
        }
        const std::string id = rest.substr(0, rest.find('/'));
        const Json revision = all_digits(id) ? revision_page(v.store, std::stoll(id)) : Json();
        if (revision.is_null()) return v.not_found();
        if (rest == id + "/restore/" && v.posted) {
            activate_revision(db(), std::stoll(id));
            return v.go(list);
        }
        if (rest != id + "/") return v.go(list + id + "/");
        v.data["revision"] = revision;
        v.show(200, "revision.html", "Settings " + id);
    }

    void show_token(Visit& v, std::int64_t id, const std::string& secret) {
        const std::string key = db().scalar("SELECT key FROM users_token WHERE id = ?1", {id});
        v.data["profile"] = profile_page(v.store, {}, nullptr, "nbt_" + key + "." + secret);
        v.show(200, "profile.html", "Account");
    }

    void account(Visit& v) {
        const std::string rest = v.req.path.substr(6), mine = std::to_string(v.session.user);
        Json errors;
        const Entry& tokens = catalog_.at("users.token");
        if (v.posted && rest == "password/") {
            const std::lock_guard one_at_a_time(passwords_);
            Transaction t(db());
            errors = change_password(v.store, v.args());
            if (errors.is_null()) {
                t.commit();
                if (const auto s = sign_in(db(), v.store.viewer.name, v.req.get_param_value("new_password1"), false)) remember(v.res, *s);
                return v.go("/user/");
            }
        } else if (v.posted && rest.starts_with("api-tokens/")) {
            // People manage their own tokens without needing a permission for it.
            Store all(catalog_, db(), User::system(), v.store.config);
            Writer w(all, {v.store.viewer, new_request_id(), "", v.req.path, v.req.method});
            w.peppers = &peppers_;
            Transaction t(db());
            try {
                if (rest == "api-tokens/add/") {
                    Json in{{"user", v.session.user}, {"description", v.req.get_param_value("description")}, {"write_enabled", v.req.has_param("write_enabled")}};
                    if (const std::string until = v.req.get_param_value("expires"); !until.empty()) in["expires"] = until.size() == 10 ? until + "T00:00" : until;
                    const auto id = w.create(tokens, in);
                    w.commit(t);
                    return show_token(v, id, w.token_secrets.at(id));
                }
                const std::string id = rest.substr(11, rest.find('/', 11) - 11);
                if (rest != "api-tokens/" + id + "/delete/" || !all_digits(id) || all.get(tokens, std::stoll(id)).value("user_id", 0) != v.session.user) return v.not_found();
                w.remove(tokens, std::stoll(id));
                w.commit(t);
                return v.go("/user/");
            } catch (const Rejected& why) { errors = why.body; }
        } else if (v.posted || !rest.empty()) return v.posted ? v.not_found() : v.go("/user/");
        v.data["profile"] = profile_page(v.store, v.args(), errors, "");
        v.show(errors.is_null() ? 200 : 400, "profile.html", "Account");
    }

    ServerOptions options_;
    Db db_;
    Catalog catalog_;
    const Peppers peppers_;
    const std::string cookie_;
    std::mutex passwords_;
};

}  // namespace

int serve(const ServerOptions& options) { return Site(options).run(); }

}  // namespace nbx
