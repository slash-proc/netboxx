#include "web/server.hpp"

#include <filesystem>
#include <fstream>
#include <atomic>
#include <chrono>
#include <csignal>
#include <format>
#include <mutex>
#include <print>

#include <httplib.h>
#include <inja/inja.hpp>

#include "core/markdown.hpp"
#include "core/housekeeping.hpp"
#include "core/ip.hpp"
#include "core/ldap_sign_in.hpp"
#include "core/settings.hpp"
#include "core/setup.hpp"
#include "core/write.hpp"
#include "extras/events.hpp"
#include "extras/feeds.hpp"
#include "extras/script_jobs.hpp"
#include "extras/sync.hpp"
#include "web/api.hpp"
#include "web/forms.hpp"
#include "web/many.hpp"
#include "web/history.hpp"
#include "web/media.hpp"
#include "web/metrics.hpp"
#include "web/redirects.hpp"
#include "web/sso.hpp"
#include "core/preferences.hpp"
#include "web/personal.hpp"
#include "web/parts.hpp"
#include "web/visit.hpp"

namespace nbx {

std::pair<std::string, std::string> split_id(const std::string& path) {
    if (path.size() < 2) return {path, ""};
    const auto cut = path.find_last_of('/', path.size() - 2);
    return {path.substr(0, cut + 1), path.substr(cut + 1, path.size() - cut - 2)};
}

bool all_digits(const std::string& s) { return !s.empty() && s.size() < 19 && s.find_first_not_of("0123456789") == std::string::npos; }

std::string first_error(const Json& body) {
    const Json* at = &body;
    while (at->is_structured() && !at->empty()) at = &*at->begin();
    return at->is_string() ? at->get<std::string>() : at->dump();
}

std::string capital(string_view s) {
    std::string out(s);
    if (!out.empty()) out[0] = char(std::toupper(static_cast<unsigned char>(out[0])));
    return out;
}

// Not Json: inja holds references across inserts, which an order-preserving object does not allow.
// In templates, markdown(text) gives finished HTML. inja escapes everything it prints, so that is put in afterwards.
static std::string asset_version(const std::string& root, const std::string& name) {  // "" when there is no such file
    std::error_code error;
    const auto at = std::filesystem::last_write_time(root + "/web/static/" + name, error);
    return error ? "" : std::format("{:x}", std::uint64_t(at.time_since_epoch().count()));
}

static std::string rendered(const std::string& root, const std::string& name, const Json& data, const Config& config, const std::string& first = {}) {
    inja::Environment env(root + "/web/templates/");  // read from disk each time, so edits show at once
    env.set_html_autoescape(true);
    // Not trim_blocks or lstrip_blocks: they also eat the space between two blocks on one line, and run attributes together.
    std::vector<std::function<std::string()>> ready;  // what each placeholder stands for; made once the page is rendered
    const std::string mark = "@" + random_text(20) + ":";  // nobody can write this into a text beforehand
    // A file's address changes with the file, so after an update no browser mixes old scripts and styles with new pages.
    env.add_callback("asset", 1, [root](inja::Arguments& in) {
        const std::string name = in.at(0)->get<std::string>();
        const std::string version = asset_version(root, name);
        return "/static/" + name + (version.empty() ? "" : "?v=" + version);
    });
    env.add_callback("markdown", 1, [&](inja::Arguments& in) {
        std::string html = in[0]->is_string() ? markdown_html(in[0]->get<std::string>(), config.at("ALLOWED_URL_SCHEMES").get<std::vector<std::string>>()) : "";
        ready.push_back([html = std::move(html)] { return html; });
        return mark + std::to_string(ready.size() - 1) + "@";
    });
    // A table cell: _cell.html is parsed once per page and rendered with only the cell as its data, not the whole page.
    const inja::Template cell_template = env.parse_template("_cell.html");
    env.add_callback("cell_html", 1, [&](inja::Arguments& in) {
        ready.push_back([&env, &cell_template, cell = nlohmann::json{{"cell", *in[0]}}] { return env.render(cell_template, cell); });
        return mark + std::to_string(ready.size() - 1) + "@";
    });
    // A plugin's template and what it includes come from its own folder first; names are plain, so none leads elsewhere.
    int included = 0;
    const auto own = [&](const std::string& file) {
        if (file.contains("..") || file.contains('/')) throw std::runtime_error("template names have no folders: " + file);
        std::ifstream in(std::filesystem::exists(first + file) ? first + file : root + "/web/templates/" + file, std::ios::binary);
        if (!in) throw std::runtime_error("there is no template " + file);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    if (!first.empty()) {
        env.set_search_included_templates_in_files(false);
        env.set_include_callback([&](const std::filesystem::path&, const std::string& file) {
            if (++included > 50) throw std::runtime_error("templates include each other without end");
            return env.parse(own(file));
        });
    }
    const std::string page = first.empty() ? env.render_file(name, nlohmann::json(data)) : env.render(env.parse(own(name)), nlohmann::json(data));
    std::string html;
    size_t at = 0;
    for (size_t found; (found = page.find(mark, at)) != std::string::npos;) {
        const size_t end = page.find('@', found + mark.size());
        html.append(page, at, found - at);
        html += ready.at(std::stoul(page.substr(found + mark.size(), end - found - mark.size())))();
        at = end + 1;
    }
    html.append(page, at, std::string::npos);
    return html;
}

// "light" or "dark" as chosen with the button, "" for what the computer has. It is kept with the account, so nothing depends on what a
// browser stores for scripts; the cookie, which only the server writes, is for pages before signing in.
static std::string theme_of(const httplib::Request& req) {
    const std::string all = "; " + req.get_header_value("Cookie") + ";", mine = "; " + theme_cookie() + "=";
    return all.contains(mine + "light;") ? "light" : all.contains(mine + "dark;") ? "dark" : "";
}
static std::string theme_of(const httplib::Request& req, Store& store) {
    const Json chosen = store.viewer.id ? preference(store, "ui.color_mode") : Json(theme_of(req));
    return chosen == "light" || chosen == "dark" ? chosen.get<std::string>() : "";
}

static void send_page(httplib::Response& res, int status, const std::string& html) {
    res.status = status;
    res.set_header("Cache-Control", "no-store");
    res.set_content(html, "text/html; charset=utf-8");
}

std::string Visit::text(const std::string& name, const Json& from, const std::string& first) const { return rendered(root, name, from, store.config, first); }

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
    data["hue"] = "coral", data["theme"] = theme_of(req, store);
    for (const Json& menu : data["nav"])
        if (menu["open"] == true) data["hue"] = menu["hue"];
    data["title"] = title;
    data["unread"] = unread_notices(store.db, session.user);
    render(status, name);
}

void ask_to_sign_in(const httplib::Request& req, httplib::Response& res) {
    if (req.has_header("HX-Request")) return res.set_header("HX-Redirect", "/login/"), void(res.status = 401);
    std::string query;
    for (const auto& [k, v] : req.params) query += (query.empty() ? "?" : "&") + url_encode(k) + "=" + url_encode(v);
    res.set_redirect("/login/" + (req.path == "/" || req.method != "GET" ? "" : "?next=" + url_encode(req.path + query)), 303);
}

void Visit::not_allowed() {
    if (!store.viewer.id) return ask_to_sign_in(req, res);  // someone who may do more, perhaps
    message(403, "Not allowed", "Your account does not have permission to do this.");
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

// Only addresses on this site, so a login link cannot send people elsewhere.
std::string safe_next(const std::string& next) {
    const bool ok = next.starts_with('/') && !next.starts_with("//") && next.find_first_of("\\\r\n\t") == std::string::npos;
    return ok ? next : "/";
}

Writer Visit::writer() const {
    Writer w(store, {store.viewer, new_request_id(), req.get_param_value("changelog_message"), req.path, req.method});
    w.peppers = &peppers;
    return w;
}

std::string connect_href(const Entry& e, const Json& id) {
    static const std::map<std::string, std::string> usual{{"dcim.interface", "dcim.interface"}, {"dcim.consoleport", "dcim.consoleserverport"}, {"dcim.consoleserverport", "dcim.consoleport"}, {"dcim.powerport", "dcim.poweroutlet"},
                                                          {"dcim.poweroutlet", "dcim.powerport"}, {"dcim.powerfeed", "dcim.powerport"}, {"dcim.frontport", "dcim.interface"}, {"dcim.rearport", "dcim.rearport"}, {"circuits.circuittermination", "dcim.interface"}};
    const auto other = usual.find(e.key);
    return "/dcim/cables/add/?a_terminations=" + e.key + ":" + id.dump() + (other == usual.end() ? "" : "&b_terminations.type=" + other->second);
}

void object_header(Visit& v, const Entry& e, const Json& row, const std::string& tab_href) {
    const Json id = Store::id(e, row);
    const std::string here = href(e, id);
    const auto may = [&](const char* action) { return editable(e) && v.store.viewer.can(action, e) && !v.store.allowed(e, id, action).is_null(); };
    v.data["object"] = v.view.detail(e, row);
    for (const auto& [name, none] : {std::pair{"bulk_actions", Json(Json::array())}, std::pair{"bulk_filter", Json("")}, std::pair{"bulk_page_only", Json(false)}}) if (!v.data.contains(name)) v.data[name] = none;  // tabs without tick boxes
    v.data["actions"] = {{"edit", may("change") ? here + "edit/" : ""}, {"delete", rules_for(e.key).refusal.empty() || rules_for(e.key).delete_only ? (v.store.viewer.can("delete", e) && !v.store.allowed(e, id, "delete").is_null() ? here + "delete/" : "") : ""}, {"connect", ""}};
    if (row.contains("cable_id") && row["cable_id"].is_null() && row.value("mark_connected", 0) != 1 && v.store.viewer.can("add", v.store.cat.at("dcim.cable")))
        v.data["actions"]["connect"] = connect_href(e, id);
    Extras extra;
    extra.tabs.push_back({{"label", capital(e.model->label)}, {"href", here}, {"count", nullptr}});
    for (const Part& part : parts())
        if (part.object) part.object(v, e, row, extra);
    const bool logged = e.key != "core.job" && e.key != "users.group";  // not change-logged in NetBox: no History tab
    if (logged && v.store.viewer.can("view", v.store.cat.at("core.objectchange"))) extra.tabs.push_back({{"label", "History"}, {"href", here + "changelog/"}, {"count", nullptr}});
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

class Site {
public:
    explicit Site(ServerOptions o) : options_(std::move(o)), db_(options_.database, Db::Mode::ReadWrite), catalog_(options_.root + "/spec/connections.json", db_), peppers_(load_peppers(options_.database)), cookie_("netbox_cxx_" + std::to_string(settings().port)) {
        prepare_database(db_);
        prepare_scripts_table(db_);
        prepare_events(db_);
    }

    int run() {
        httplib::Server http;
        http.new_task_queue = [] { return new httplib::ThreadPool(8, 48, 256); };  // more than 8 only while slow visitors hold them up
        http.set_keep_alive_timeout(2);
        http.set_payload_max_length(size_t(settings().max_upload) * 1024 * 1024);
        http.set_error_handler([](const Request&, Response& res) {  // a request over the limit is refused by the server itself
            if (res.status != 413) return httplib::Server::HandlerResponse::Unhandled;
            res.set_content("The request is larger than " + std::to_string(settings().max_upload) + " MB.\n", "text/plain");
            return httplib::Server::HandlerResponse::Handled;
        });
        http.set_mount_point("/static", options_.root + "/web/static");
        // Kept for good only under its present version; an address from before an update is asked for again.
        http.set_file_request_handler([this](const Request& req, Response& res) {
            const bool present = req.has_param("v") && req.path.starts_with("/static/") && req.get_param_value("v") == asset_version(options_.root, req.path.substr(8));
            res.set_header("Cache-Control", present ? "public, max-age=31536000, immutable" : "no-cache");
        });
        http.set_pre_routing_handler([this](const Request& req, Response& res) {
            res.set_header("Content-Security-Policy", "default-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; frame-ancestors 'none'; base-uri 'none'; form-action 'self'");
            res.set_header("X-Content-Type-Options", "nosniff");
            res.set_header("Referrer-Policy", "same-origin");
            // Answer only to names we know, so other sites cannot reach this through DNS tricks.
            const Caller from = caller(req);
            if (known(from.host) && (!req.has_header("Origin") || req.get_header_value("Origin") == from.base())) return httplib::Server::HandlerResponse::Unhandled;
            res.status = 403;
            res.set_content("Forbidden host\n", "text/plain");
            return httplib::Server::HandlerResponse::Handled;
        });
        const auto rest = [this](const Request& req, Response& res) { counted(metrics::View::Api, req, res, [&] { api(req, res); }); };
        http.Get("/api/.*", rest), http.Post("/api/.*", rest), http.Put("/api/.*", rest), http.Patch("/api/.*", rest), http.Delete("/api/.*", rest), http.Options("/api/.*", rest);
        http.Get("/media/.*", [this](const Request& req, Response& res) { counted(metrics::View::Media, req, res, [&] { media(req, res); }); });
        // Before the catch-all pages: /metrics is not a page. Off, it is simply not there.
        http.Get("/metrics", [this](const Request&, Response& res) {
            if (!settings().metrics) {
                res.status = 404;
                res.set_content("Not found\n", "text/plain");
                return;
            }
            try {
                res.set_content(metrics::render(db(), options_.database), "text/plain; version=0.0.4; charset=utf-8");
            } catch (const std::exception& error) {
                std::println(stderr, "/metrics: {}", error.what());
                res.status = 500;
                res.set_content("Something went wrong on the server. Details are in its log.\n", "text/plain");
            }
        });
        const auto pages = [this](const Request& req, Response& res) {
            counted(metrics::View::Page, req, res, [&] {
                if (!req.is_multipart_form_data()) return page(req, res);
                Request flat = req;  // the fields of a form with files are read like those of any other
                for (const auto& [name, field] : req.form.fields) flat.params.emplace(name, field.content);
                page(flat, res);
            });
        };
        http.Get("/.*", pages), http.Post("/.*", pages);
        const Settings& given = settings();
        if (!http.bind_to_port(given.listen, given.port)) {
            std::println(stderr, "cannot listen on {} port {}", given.listen, given.port);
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
        const Housekeeper keeper(options_.database);
        const SourceSyncer syncer(options_.database, options_.root);
        const ScriptRunner scripts(options_.database, options_.root);
        const bool local = given.listen == "127.0.0.1" || given.listen == "::1" || given.listen == "localhost";
        std::println("http://{}:{}", given.listen.contains(':') ? "[" + given.listen + "]" : given.listen, given.port);
        if (!local && given.allowed_hosts.empty()) std::println("only answering to localhost: set allowed_hosts to the names people use for this server");
        std::fflush(stdout);
        const bool ran = http.listen_after_bind();
        if (!ran) std::println(stderr, "stopped listening on port {}", given.port), std::_Exit(1);
        stopper.join();
        stop_feeds();
        pthread_sigmask(SIG_SETMASK, &before, nullptr);
        return 0;
    }

private:
    // Who is asking and by which address, looking through the proxies we trust.
    struct Caller {
        std::string scheme, host, address;
        std::string base() const { return scheme + "://" + host; }
    };
    // Counts a request in the metrics once it is answered, with the time it took.
    template <class Answer>
    static void counted(metrics::View view, const Request& req, Response& res, Answer&& answer) {
        const auto start = std::chrono::steady_clock::now();
        answer();
        metrics::count(req.method, view, res.status, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    }
    static Caller caller(const Request& req) {
        Caller c{settings().https ? "https" : "http", req.get_header_value("Host"), req.remote_addr};
        const auto& proxies = settings().trusted_proxies;
        if (proxies.empty() || !in_networks(proxies, c.address)) return c;
        const auto last = [&](const char* name) {
            const size_t n = req.get_header_value_count(name);
            std::string all = n ? req.get_header_value(name, "", n - 1) : "";
            all.erase(0, all.rfind(',') + 1);
            std::erase(all, ' ');
            return all;
        };
        if (const std::string proto = last("X-Forwarded-Proto"); proto == "http" || proto == "https") c.scheme = proto;
        if (const std::string host = last("X-Forwarded-Host"); !host.empty()) c.host = host;
        std::string chain;
        for (size_t i = 0; i < req.get_header_value_count("X-Forwarded-For"); ++i) chain += (i ? "," : "") + req.get_header_value("X-Forwarded-For", "", i);
        while (!chain.empty() && in_networks(proxies, c.address)) {  // the first from the end that is not one of ours
            const auto comma = chain.rfind(',');
            std::string next = chain.substr(comma + 1);
            std::erase(next, ' ');
            chain.resize(comma == std::string::npos ? 0 : comma);
            if (!ip_parse(next)) break;
            c.address = next;
        }
        return c;
    }
    static bool known(const std::string& host) {
        const auto colon = host.ends_with(']') ? std::string::npos : host.rfind(':');
        std::string name = host.substr(0, colon);
        std::ranges::transform(name, name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if ((name == "localhost" || name == "127.0.0.1" || name == "[::1]") && colon != std::string::npos && host.substr(colon + 1) == std::to_string(settings().port)) return true;
        return !name.empty() && std::ranges::any_of(settings().allowed_hosts, [&](const std::string& x) { return x == "*" || x == name || (x.starts_with('.') && (name.ends_with(x) || name == x.substr(1))); });
    }
    static bool origin_ok(const Request& req) { return req.get_header_value("Origin") == caller(req).base(); }

    // Hashing a password is slow on purpose: one at a time, and few in line, so guesses do not keep every worker busy.
    struct Turn {
        explicit Turn(Site& s) : site(s), mine(++s.waiting_ <= 16) { if (mine) s.passwords_.lock(); }
        ~Turn() { if (mine) site.passwords_.unlock(); --site.waiting_; }
        Turn(const Turn&) = delete;
        Turn& operator=(const Turn&) = delete;
        Site& site;
        const bool mine;  // false: come back later
    };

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
    // The account a reverse proxy names for this request, 0 when that name has none, nothing when it names nobody; throws NotAuthenticated when the header is refused.
    std::optional<std::int64_t> remote_who(const Request& req) {
        if (!settings().remote_auth) return {};
        const auto values = [&](const std::string& name) {
            std::vector<std::string> out;
            for (size_t i = 0; i < req.get_header_value_count(name); ++i) out.push_back(req.get_header_value(name, "", i));
            return out;
        };
        return remote_user(db(), req.remote_addr, values(settings().remote_auth_header), values(settings().remote_auth_group_header));
    }
    // The session of a page: the cookie's, or one for the account the proxy names, which replaces the cookie's.
    std::optional<Session> session_for(const Request& req, Response& res) {
        auto s = session(req);
        const auto who = remote_who(req);
        if (!who || (s && s->user == *who)) return s;
        if (!*who) {  // someone without an account: never go on as the one before
            if (s) end_session(db(), s->key), remember(req, res, "");
            return {};
        }
        Transaction t(db());
        if (s) end_session(db(), s->key);
        const Session fresh = start_session(db(), *who);
        t.commit();
        remember(req, res, fresh.key);
        return fresh;
    }
    void remember(const Request& req, Response& res, const std::string& key) {
        res.set_header("Set-Cookie", std::format("{}={}; Path=/; HttpOnly; SameSite=Lax; Max-Age={}{}", cookie_, key, key.empty() ? 0 : settings().login_persistence ? 400 * 86400 : settings().login_timeout, caller(req).scheme == "https" ? "; Secure" : ""));
    }
    // Unsafe requests made with a cookie must also carry the session's token, which other sites cannot know.
    static bool genuine(const Request& req, const Session& s) {
        return same_secret(req.has_header("X-CSRFToken") ? req.get_header_value("X-CSRFToken") : req.get_param_value("csrf"), s.csrf);
    }

    // The signed-in user, or 0 for nobody. Throws when an unsafe request with a session lacks its token.
    std::int64_t who_asks(const Request& req, const Config& config, bool& may_write) {
        if (const std::string header = req.get_header_value("Authorization"); !header.empty()) {
            const TokenUse use = use_token(db(), peppers_, header, caller(req).address, config.flag("MAINTENANCE_MODE"));
            may_write = use.write;
            return use.user;
        }
        // Without its own session, a request the proxy vouches for may only read: changing needs the session's token.
        if (const auto named = remote_who(req)) {
            const std::int64_t who = *named;
            if (!who) return 0;
            const auto s = session(req);
            if (req.method != "GET" && req.method != "HEAD" && req.method != "OPTIONS" && (!s || s->user != who || !genuine(req, *s))) throw NotAuthenticated("CSRF Failed: CSRF token missing or incorrect.");
            return who;
        }
        const auto s = session(req);
        if (!s) return 0;
        if (req.method != "GET" && req.method != "HEAD" && req.method != "OPTIONS" && !genuine(req, *s)) throw NotAuthenticated("CSRF Failed: CSRF token missing or incorrect.");
        return s->user;
    }

    // --- REST ---

    static void send(Response& res, const Reply& reply) {
        res.status = reply.status;
        for (const auto& [k, v] : reply.headers) res.set_header(k, v);
        if (!reply.type.empty()) res.set_content(reply.text, reply.type);
        else if (reply.status != 204) res.set_content(reply.body.dump(-1, ' ', false, Json::error_handler_t::replace), "application/json");
    }

    void api(const Request& req, Response& res) {
        res.set_header("X-Request-ID", new_request_id());  // every API answer, errors included
        const auto fail = [&](int status, const std::string& why) { send(res, {status, {{"detail", why}}}); };
        try {
            const bool reading = req.method == "GET" || req.method == "HEAD" || req.method == "OPTIONS";
            if (!req.body.empty() && !reading)
                if (const std::string type = req.get_header_value("Content-Type"); !type.starts_with("application/json") && !type.starts_with("multipart/form-data")) return fail(415, "Unsupported media type \"" + type + "\" in request.");
            ApiRequest r{.method = req.method, .path = req.path, .body = req.body, .base = caller(req).base(), .args = args(req), .if_match = req.get_header_value("If-Match"), .accept = req.get_header_value("Accept"), .content_type = req.get_header_value("Content-Type"), .form = req.is_multipart_form_data() ? &req.form : nullptr, .root = options_.root, .database = options_.database};
            if (req.path == "/api/users/tokens/provision/" && req.method == "POST") {
                const Turn turn(*this);
                if (!turn.mine) return fail(503, "Too many sign-ins at once. Try again in a moment.");
                return send(res, provision_token(catalog_, db(), peppers_, r));
            }
            if (req.path == "/api/users/tokens/provision/" && req.method == "GET") return fail(405, "Method \"GET\" not allowed.");  // POST only, as NetBox
            const Config config = Config::load(db());
            const std::int64_t who = who_asks(req, config, r.may_write);
            if (!who && (settings().login_required || !reading)) return fail(403, "Authentication credentials were not provided.");
            const User user = User::load(db(), catalog_, who);
            Store store(catalog_, db(), user, config);
            res.set_header("API-Version", std::string(netbox_version.substr(0, netbox_version.rfind('.'))));  // client libraries look at this
            Reply reply = handle_api(store, peppers_, r);
            if (!who && reply.status == 403) reply.body = {{"detail", "Authentication credentials were not provided."}};
            send(res, reply);
        } catch (const NotAuthenticated& why) {
            fail(403, why.what());
        } catch (const DbBusy& busy) {
            fail(503, busy.what());
        } catch (const std::exception& error) {
            std::println(stderr, "{} {}: {}", req.method, req.path, error.what());
            fail(500, "Internal error.");
        }
    }

    // --- uploaded files, for people who may see the object they belong to ---

    void media(const Request& req, Response& res) {
        try {
            bool ignored = true;
            const Config config = Config::load(db());
            const std::int64_t who = who_asks(req, config, ignored);
            if (!who) throw NotAuthenticated("Authentication credentials were not provided.");
            const User user = User::load(db(), catalog_, who);
            Store store(catalog_, db(), user, config);
            const std::string name = req.path.substr(7);
            const std::string type = may_see_file(store, name) ? media_type(media_folder(db()) + name) : "";
            if (type.empty()) return void(res.status = 404);
            res.set_header("Content-Security-Policy", "sandbox; default-src 'none'");
            res.set_header("Cache-Control", "private, max-age=600");
            res.set_file_content(media_folder(db()) + name, type);
        } catch (const NotAuthenticated&) {
            if (req.has_header("Authorization")) return void(res.status = 403);
            res.set_redirect("/login/?next=" + url_encode(req.path), 303);
        } catch (const std::exception& error) {
            std::println(stderr, "{}: {}", req.path, error.what());
            res.status = 500;
        }
    }

    // --- pages ---

    void render(Response& res, int status, const std::string& name, const Json& data) { send_page(res, status, rendered(options_.root, name, data, Config::load(db()))); }

    void login(const Request& req, Response& res) {
        const Config config = Config::load(db());
        const std::string next = safe_next(req.get_param_value("next"));
        Json data{{"title", "Sign in"}, {"next", next}, {"name", req.get_param_value("username")}, {"error", ""}, {"banner", config.text("BANNER_LOGIN")}, {"theme", theme_of(req)}};
        const auto providers = sso_providers();
        Json buttons = Json::array();
        for (const auto& p : providers) buttons.push_back({{"title", p.title.empty() ? p.name : p.title}, {"url", "/oauth/login/" + p.name + "/?next=" + url_encode(next)}});
        data["sso"] = buttons;
        data["form"] = !settings().login_form_hidden || req.get_param_value("local") == "1";
        if (const sso::Provider* failed = sso::find_provider(providers, req.get_param_value("sso")))
            data["error"] = "Sign-in with " + (failed->title.empty() ? failed->name : failed->title) + " did not work. Try again or ask your administrator.";
        if (req.method == "GET") return session(req) ? res.set_redirect(next, 303) : render(res, 200, "login.html", data);
        // Without a session there is no token to check; browsers name the page a form came from.
        if (!origin_ok(req) && req.get_header_value("Sec-Fetch-Site") != "same-origin" && req.has_header("Sec-Fetch-Site")) return render(res, 403, "login.html", data);
        const std::string name = req.get_param_value("username"), pass = req.get_param_value("password");
        // LDAP first, before the lock: its network time must not hold up other sign-ins. Nothing from LDAP: the local password.
        const std::optional<std::int64_t> outside = ldap_sign_in(db(), name, pass);
        std::optional<Session> s;
        {
            const Turn turn(*this);
            if (!turn.mine) {
                data["error"] = "Too many people are signing in at once. Try again in a moment.";
                return render(res, 503, "login.html", data);
            }
            s = outside ? sign_in_user(db(), *outside, config.flag("MAINTENANCE_MODE")) : sign_in(db(), name, pass, config.flag("MAINTENANCE_MODE"));
        }
        if (!s) {
            data["error"] = "That name and password do not match an account.";
            return render(res, 401, "login.html", data);
        }
        if (const auto old = session(req)) end_session(db(), old->key);
        remember(req, res, s->key);
        res.set_redirect(next, 303);
    }

    std::vector<sso::Provider> sso_providers() {
        try {
            return sso::providers();
        } catch (const std::runtime_error& why) {
            std::println(stderr, "sso settings: {}", why.what());
            return {};
        }
    }
    // Sign-in with a provider: /oauth/login/NAME/ sends the browser out, /oauth/complete/NAME/ brings it back. Failures go to /login/.
    void sso_step(const Request& req, Response& res) {
        const bool leaving = req.path.starts_with("/oauth/login/");
        std::string name = req.path.substr(leaving ? 13 : 16);
        if (name.ends_with('/')) name.pop_back();
        const auto all = sso_providers();
        const sso::Provider* p = sso::find_provider(all, name);
        if (!p) {
            std::println(stderr, "sso: the address names no configured provider");
            return res.set_redirect("/login/", 303);
        }
        const std::string secure = caller(req).scheme == "https" ? "; Secure" : "";
        if (leaving) {
            try {
                const sso::Started st = sso::start(db(), *p, safe_next(req.get_param_value("next")));
                res.headers.emplace("Set-Cookie", std::format("{}_sso={}; Path=/oauth/; HttpOnly; SameSite=Lax; Max-Age=600{}", cookie_, st.cookie, secure));
                return res.set_redirect(st.url, 303);
            } catch (const std::exception& why) {
                std::println(stderr, "sso {}: sign-in did not start: {}", p->name, why.what());
            }
            return res.set_redirect("/login/?sso=" + p->name, 303);
        }
        const std::string want = cookie_ + "_sso=", header = req.get_header_value("Cookie");
        std::string cookie;
        for (size_t at = 0; at < header.size();) {
            const auto end = std::min(header.find(';', at), header.size());
            std::string part = header.substr(at, end - at);
            part.erase(0, part.find_first_not_of(' '));
            if (part.starts_with(want)) cookie = part.substr(want.size());
            at = end + 1;
        }
        // The browser's sign-in cookie is used once, whatever the answer.
        const auto clear = [&] { res.headers.emplace("Set-Cookie", std::format("{}_sso=; Path=/oauth/; HttpOnly; SameSite=Lax; Max-Age=0{}", cookie_, secure)); };
        try {
            if (req.has_param("error")) throw std::runtime_error("the provider refused the sign-in");
            const sso::Answer answer = sso::complete(db(), *p, req.get_param_value("code"), req.get_param_value("state"), cookie);
            {
                Transaction t(db());
                const std::int64_t user = sso::admit_answer(db(), *p, answer);
                if (const auto old = session(req)) end_session(db(), old->key);
                const Session fresh = start_session(db(), user);
                t.commit();
                remember(req, res, fresh.key);
            }
            clear();
            return res.set_redirect(safe_next(answer.next), 303);
        } catch (const std::exception& why) {
            std::println(stderr, "sso {}: sign-in refused: {}", p->name, why.what());
        }
        clear();
        res.set_redirect("/login/?sso=" + p->name, 303);
    }

    void page(const Request& req, Response& res) {
        try {
            if (req.path == "/login/") return login(req, res);
            if (req.path.starts_with("/oauth/login/") || req.path.starts_with("/oauth/complete/")) return sso_step(req, res);
            std::optional<Session> s;
            try {
                s = session_for(req, res);
            } catch (const NotAuthenticated& why) {  // a refused proxy header
                res.status = 403;
                return res.set_content(std::string(why.what()) + "\n", "text/plain");
            }
            if (!s && (settings().login_required || req.method == "POST" || req.path.starts_with("/user/"))) return ask_to_sign_in(req, res);
            if (!s) s.emplace();  // nobody: sees what everyone may
            const User user = User::load(db(), catalog_, s->user);
            Store store(catalog_, db(), user, Config::load(db()));
            View view(store);
            const bool partial = req.has_header("HX-Request") && !req.has_header("HX-Boosted") && !req.has_header("HX-History-Restore-Request");
            Json data{{"path", req.path}, {"title", ""}, {"version", netbox_version}, {"csrf", s->csrf}, {"user", {{"name", user.full_name.empty() ? user.name : user.full_name}, {"known", user.id != 0}}}};
            Visit v{req, res, *s, store, view, peppers_, options_.root, options_.database, std::move(data), req.method == "POST", partial};
            v.data["banner_top"] = store.config.text("BANNER_TOP"), v.data["banner_bottom"] = store.config.text("BANNER_BOTTOM");
            v.data["notice"] = store.config.flag("MAINTENANCE_MODE") ? store.config.text("BANNER_MAINTENANCE") : "";
            if (v.posted && !genuine(req, *s)) return v.message(403, "Please try again", "This page had expired, so nothing was changed. Go back, reload it and try again.");
            route(v);
        } catch (const DbBusy& busy) {
            res.status = 503;
            res.set_header("Retry-After", "5");
            res.set_content(std::string(busy.what()) + "\n", "text/plain");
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
            remember(req, v.res, "");
            return v.go("/login/");
        }
        if (plugin_file(v)) return;
        if (!path.ends_with('/') && !v.posted && !path.starts_with("//")) {
            std::string query;
            for (const auto& [k, x] : req.params) query += (query.empty() ? "?" : "&") + url_encode(k) + "=" + url_encode(x);
            return v.go(path + "/" + query);
        }
        if (path.starts_with("/core/config-revisions/")) return settings_pages(v);
        if (v.posted && v.store.config.flag("MAINTENANCE_MODE")) return v.message(503, "Maintenance", maintenance_text);
        if (moved(v)) return;
        for (const Part& part : parts())
            if (part.page && part.page(v)) return;
        if (path == "/user/password/" && v.posted) return change_password_page(v);
        if (path == "/search/") {
            if (req.get_header_value("HX-Target") == "found") {
                v.data["found"] = v.view.search_brief(req.get_param_value("q"));
                return v.render(200, "_search.html");
            }
            v.data["search"] = v.view.search(args(req));
            return v.show(v.data["search"]["error"] == "" ? 200 : 400, "search.html", "Search");
        }
        if ((path == "/render/markdown/" || path == "/extras/render/markdown/") && v.posted)  // the Preview tab: the same rendering as the pages
            return v.send(markdown_html(v.arg("text"), v.store.config.at("ALLOWED_URL_SCHEMES").get<std::vector<std::string>>()), "text/html; charset=utf-8");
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
        if (v.arg("panel") == "filters") {  // the filter panel, loaded when opened
            v.data["panel"] = v.view.filter_panel(e, v.args(), v.root);
            return v.render(200, "_filter_panel.html");
        }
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
        v.data["panel"] = v.view.filter_panel(e, v.args(), v.root);
        v.data["list"] = e.list_path;
        v.data["add"] = editable(e) && v.store.viewer.can("add", e) ? e.list_path + "add/" : "";
        Extras extra;
        for (const Part& part : parts())
            if (part.list) part.list(v, e, extra);
        for (Json& action : extra.actions)
            if (!action.contains("post")) action["post"] = false;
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
        const std::string back = v.req.has_param("return_url") ? safe_next(v.arg("return_url")) : "";
        const std::string title = adding ? "Add " + std::string(e.model->label) : "Edit " + v.store.display(e, row);
        Json errors;
        int status = 200;
        // The REST API has no field for this. Nobody can take it from themselves, so one administrator always remains.
        const bool grants = e.key == "users.user" && v.store.viewer.superuser && (adding || Store::id(e, row) != v.store.viewer.id);
        const bool quick = adding && v.req.has_param("quick");  // opened beside a picker: a dialog, answered with the new object's id and text
        if (v.posted) {
            Transaction t(v.store.db);
            try {
                Writer w = v.writer();
                Json input = form_input(v.store, e, row, v.args());
                add_uploads(v, e, input);
                const Json extras = adding ? Json() : take_extras(input);  // on add, each object takes its own
                Ids made;
                if (adding)
                    for (Json one : several(e, input)) {
                        const Json own = take_extras(one);
                        made.push_back(w.create(e, one));
                        save_extras(w, own, made.back());
                    }
                const std::int64_t id = adding ? made.back() : Store::id(e, row).get<std::int64_t>();
                if (!adding && !input.empty()) w.update(e, id, input, true);
                if (!adding) save_extras(w, extras, id);
                if (grants) v.store.db.query("UPDATE users_user SET is_superuser = ?1 WHERE id = ?2", {int(v.req.has_param("_administrator")), id});
                w.commit(t);
                if (!w.token_secrets.empty()) return token_page(v, "nbt_" + db().scalar("SELECT key FROM users_token WHERE id = ?1", {id}).get<std::string>() + "." + w.token_secrets.begin()->second);
                if (quick) return v.send(Json{{"id", id}, {"text", v.store.display(e, v.store.get(e, id))}}.dump(), "application/json");
                if (v.req.has_param("again")) {
                    std::string next;  // the next one is likely to be similar
                    std::set<std::string> keep{"device", "module", "device_type", "module_type", "virtual_machine"};
                    for (const Json& name : e.spec->value("clone_fields", Json::array())) keep.insert(name.get<std::string>());
                    for (const auto& [k, x] : v.args()) if (keep.contains(k) && !x.empty()) next += (next.empty() ? "?" : "&") + k + "=" + url_encode(x);
                    if (!back.empty()) next += (next.empty() ? "?" : "&") + ("return_url=" + url_encode(back));
                    return v.go(e.list_path + "add/" + next);
                }
                if (!back.empty()) return v.go(back);
                if (made.size() > 1) return v.go(e.list_path);
                return v.go(v.store.allowed(e, id).is_null() ? e.list_path : e.key == "extras.journalentry" ? home_of(e, v.store.get(e, id)) : href(e, id));
            } catch (const Rejected& why) {
                v.store.forget();
                errors = why.body, status = why.status;
            }
        }
        v.data["form"] = form_page(v.store, e, row, v.args(), errors);
        v.data["form"]["back"] = back;
        if (!back.empty()) v.data["form"]["cancel"] = back;
        v.data["grants"] = grants;
        v.data["administrator"] = v.posted ? v.req.has_param("_administrator") : grants && !adding && row["is_superuser"] == 1;
        if (quick) return v.render(status, "quick.html");
        v.show(status, "form.html", title);
    }

    void remove(Visit& v, const Entry& e, const Json& row) {
        const Json id = Store::id(e, row);
        if (!v.store.viewer.can("delete", e) || v.store.allowed(e, id, "delete").is_null()) return v.not_allowed();
        const std::string title = "Delete " + v.store.display(e, row), back = v.req.has_param("return_url") ? safe_next(v.arg("return_url")) : "";
        if (v.posted) {
            Transaction t(v.store.db);
            try {
                Writer w = v.writer();
                w.remove(e, id);
                w.commit(t);
                return v.go(back.empty() ? home_of(e, row) : back);
            } catch (const Rejected&) { v.store.forget(); }  // the page explains why
        }
        v.data["deletion"] = delete_page(v.store, e, row);
        v.data["deletion"]["back"] = back;
        if (!back.empty()) v.data["deletion"]["cancel"] = back;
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

    void settings_pages(Visit& v) {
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
        if (rest == "delete/") {  // never the one in use
            if (v.posted) {
                Transaction t(db());
                for (const auto& [k, x] : v.req.params)
                    if (k == "pk" && all_digits(x)) db().query("DELETE FROM core_configrevision WHERE id = ?1 AND active = 0", {std::stoll(x)});
                t.commit();
            }
            return v.go(list);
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

    // Where people go on from after changing something. A journal entry is part of a page of another object.
    std::string home_of(const Entry& e, const Json& row) const {
        const Entry* owner = e.key == "extras.journalentry" ? catalog_.by_content_type(row["assigned_object_type_id"]) : nullptr;
        return owner && !owner->list_path.empty() ? href(*owner, row["assigned_object_id"]) + "journal/" : e.list_path;
    }

    void change_password_page(Visit& v) {
        const Turn turn(*this);
        if (!turn.mine) return v.message(503, "Busy", "Nothing was changed. Try again in a moment.");
        if (v.store.db.scalar("SELECT substr(password, 1, 1) = '!' FROM users_user WHERE id = ?1", {v.store.viewer.id}) == 1) return v.not_found();
        Transaction t(db());
        const Json errors = change_password(v.store, v.args());
        if (!errors.is_null()) return password_page(v, errors);
        t.commit();
        if (const auto s = sign_in(db(), v.store.viewer.name, v.req.get_param_value("new_password1"), false)) remember(v.req, v.res, s->key);
        v.go("/user/");
    }

    ServerOptions options_;
    Db db_;
    Catalog catalog_;
    const Peppers peppers_;
    const std::string cookie_;
    std::mutex passwords_;
    std::atomic<int> waiting_ = 0;
};

}  // namespace

int serve(const ServerOptions& options) { return Site(options).run(); }

}  // namespace nbx
