// What plugins add to the site: their pages, API, tabs, panels, files and hooks on saving and deleting, and the lists of
// the plugins themselves. docs/plugins.md is the contract; src/plugins/luau.hpp runs the code.
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <print>

#include "plugins/luau.hpp"
#include "web/parts.hpp"

namespace nbx {
namespace {

namespace fs = std::filesystem;

std::mutex mistakes_guard;
std::map<std::string, std::string> mistakes;  // plugin -> its last mistake, for /plugins/

void note(const Plugin& p, const std::string& why) {
    std::println(stderr, "plugin {}: {}", p.name, why);
    const std::scoped_lock lock(mistakes_guard);
    mistakes[p.name] = now_text() + "  " + why;
}
std::string mistake_for(const Plugin& p, const User& user, const std::string& why) {  // paths and code only for administrators
    note(p, why);
    return "Plugin " + p.name + (user.superuser ? ": " + why : " has a mistake in its code.");
}

bool plain(const std::string& name) {  // a file name of its own, no path
    return !name.empty() && !name.starts_with('.') && std::ranges::all_of(name, [](unsigned char c) { return std::isalnum(c) || c == '.' || c == '_' || c == '-'; });
}

// "dcim.view_device": may the person view dcim.device at all.
bool meets_needs(Store& s, const Json& options) {
    for (const Json& need : options.value("needs", Json::array())) {
        const std::string text = need.is_string() ? need.get<std::string>() : "";
        const auto dot = text.find('.');
        const auto line = dot == std::string::npos ? dot : text.find('_', dot);
        if (line == std::string::npos) return false;
        const Entry* e = s.cat.find(text.substr(0, dot + 1) + text.substr(line + 1));
        if (!e || !s.viewer.can(text.substr(dot + 1, line - dot - 1), *e)) return false;
    }
    return true;
}

// --- hooks ---

struct HookState {
    std::map<std::string, std::shared_ptr<const Loaded>> code;  // once for all objects of a request
    int depth = 0;
};
struct Deeper {
    int& depth;
    explicit Deeper(int& d) : depth(d) { ++depth; }
    ~Deeper() { --depth; }
};

bool same_value(const Json& a, const Json& b) { return a == b || (a.is_structured() && b.is_structured() && a.empty() && b.empty()); }

// What a function changed of the custom fields: null for those it took away.
Json changed_custom_fields(const Json& was, const Json& now) {
    Json only = Json::object();
    for (const auto& [name, v] : was.items())
        if (!now.contains(name)) only[name] = nullptr;
    for (const auto& [name, v] : now.items()) {
        const Json before = was.value(name, Json()), given = before.is_array() && v.is_object() && v.empty() ? Json::array() : v;
        if (!same_value(before, given)) only[name] = given;
    }
    return only;
}

Json run_hooks(Writer& w, Hook hook, Object& o) {
    if (plugins().empty()) return nullptr;
    const Entry& e = *o.e;
    Json changed = Json::object();
    for (const Plugin& p : plugins()) {
        if (!p.may("view", e.key)) continue;  // a hook sees the object, so the manifest has to ask for its type
        if (!w.hook_state) w.hook_state = std::make_shared<HookState>();
        HookState& state = *static_cast<HookState*>(w.hook_state.get());
        const auto stop = [&](const std::string& field, const std::string& text, int status = 400) {
            if (hook == Hook::BeforeDelete || status != 400) throw Rejected(status, {{"detail", text}});
            invalid(field.empty() ? all_fields : field, text);
        };
        try {
            auto& code = state.code[p.name];
            if (!code) code = load_code(p);
            const auto kind = hook == Hook::BeforeSave ? Handler::BeforeSave : hook == Hook::AfterSave ? Handler::AfterSave : Handler::BeforeDelete;
            for (const Handler& h : code->handlers) {
                if (h.kind != kind || h.target != e.key) continue;
                if (state.depth >= 5) stop("", "Plugin " + p.name + ": its changes set off each other without end.");
                Json now = object_of(w.s, e, o.row, &o.many);
                for (const auto& [k, v] : changed.items()) {  // what functions before this one changed
                    if (k != "custom_fields" || !v.is_object()) now[k] = v;
                    else
                        for (const auto& [name, x] : v.items())
                            if (x.is_null()) now[k].erase(name);
                            else now[k][name] = x;
                }
                const Json old = o.adding() ? Json() : object_of(w.s, e, o.stored);
                std::vector<Json> args{now, old};
                if (hook == Hook::BeforeDelete) args = {now};
                const Deeper deeper(state.depth);
                const Json after = run_handler({p, w.s, &w, 1}, *code, h, args);
                if (hook != Hook::BeforeSave || !after.is_object()) continue;
                Json differs = Json::object();
                for (const auto& [k, v] : now.items()) {
                    const Json given = after.contains(k) ? after.at(k) : Json();
                    if (k == "custom_fields" && (given.is_null() || given.is_object() || given.empty())) {  // one by one, as nbx.update takes them
                        if (Json only = changed_custom_fields(v, given.is_object() ? given : Json::object()); !only.empty()) differs[k] = std::move(only);
                    } else if (!same_value(v, given)) {
                        if (k == "id" || k == "display") throw PluginError("before_save cannot change " + k);
                        differs[k] = given;
                    }
                }
                for (const auto& [k, v] : after.items())
                    if (!now.contains(k) || secret_field(k)) throw PluginError("before_save returns \"" + k + "\", which is not a field it was given");
                if (differs.empty()) continue;
                if (!p.may("change", e.key)) throw PluginError("before_save changes " + e.key + ", which plugin.yaml does not list under may change");
                for (const auto& [k, v] : differs.items())
                    if (k == "custom_fields" && v.is_object()) changed[k].update(v);
                    else changed[k] = v;
            }
        } catch (const PluginRefusal& why) {
            stop(why.field, why.what(), why.status);
        } catch (const PluginError& why) {
            stop("", mistake_for(p, w.actor.user, why.what()) + " Nothing was changed.");
        } catch (const BadRequest& why) {
            stop("", mistake_for(p, w.actor.user, why.what()) + " Nothing was changed.");
        }
    }
    // For a new object the input replaces the custom fields, so it gets all of them.
    if (o.adding() && changed.contains("custom_fields") && changed["custom_fields"].is_object()) {
        Json all = parse_json(o["custom_field_data"].get<std::string>());
        all.update(changed["custom_fields"]);
        changed["custom_fields"] = std::move(all);
    }
    return changed.empty() ? Json() : changed;
}

// --- what a function returned ---

int status_of(const Json& result) {
    const Json status = result.value("status", Json(200));
    return status.is_number() && status.get<double>() >= 200 && status.get<double>() < 600 ? int(status.get<double>()) : 200;
}

std::string text_of(const Json& result, const char* key) {
    if (!result.contains(key)) return "";
    if (!result.at(key).is_string()) throw PluginError(std::string(key) + " of the result has to be a text");
    return result.at(key).get<std::string>();
}

std::string redirect_of(const Json& result) {
    const std::string to = text_of(result, "redirect");
    if (safe_next(to) != to) throw PluginError("a redirect leads to a path of this site");
    return to;
}

// {file=, type=, name=}: always a download, under a name that is safe in a header.
std::pair<std::string, std::string> download_of(const Json& result) {  // type, name
    std::string type = text_of(result, "type"), name = text_of(result, "name");
    if (type.empty() || type.find_first_of("\r\n") != std::string::npos) type = "application/octet-stream";
    for (char& c : name)
        if (static_cast<unsigned char>(c) < 32 || static_cast<unsigned char>(c) > 126 || c == '"' || c == '\\' || c == '/') c = '_';
    return {type, name.empty() ? "download" : name};
}

std::string static_address(const Plugin& p, const std::string& file) {
    std::error_code error;
    const auto at = fs::last_write_time(p.folder + "/static/" + file, error);
    return "/plugins/" + p.name + "/static/" + file + (error ? "" : std::format("?v={:x}", std::uint64_t(at.time_since_epoch().count())));
}

// The HTML of {template=, data=}, with the styles and scripts the registration names.
std::string content(Visit& v, const Plugin& p, const Json& options, const Json& result) {
    const std::string name = text_of(result, "template");
    if (!plain(name)) throw PluginError("a template is named by a plain file name");
    const Json from{{"data", result.value("data", Json::object())}, {"csrf", v.session.csrf}, {"path", v.req.path},
                    {"plugin", {{"name", p.name}, {"title", p.manifest.value("title", p.name)}, {"href", "/plugins/" + p.name + "/"},
                                {"api", "/api/plugins/" + p.name + "/"}, {"static", "/plugins/" + p.name + "/static/"}}}};
    std::string html;
    for (const Json& file : options.value("styles", Json::array()))
        if (file.is_string() && plain(file.get<std::string>())) html += "<link rel=\"stylesheet\" href=\"" + static_address(p, file.get<std::string>()) + "\">\n";
    for (const Json& file : options.value("scripts", Json::array()))
        if (file.is_string() && plain(file.get<std::string>())) html += "<script src=\"" + static_address(p, file.get<std::string>()) + "\" defer></script>\n";
    try {
        return html + v.text(name, from, p.folder + "/templates/");
    } catch (const std::exception& why) {
        throw PluginError("templates/" + name + ": " + why.what());
    }
}

Json request_of(const std::string& method, const std::string& path, const Query::Args& query, const User& user) {
    Json q = Json::object();
    for (const auto& [k, x] : query) q[k].push_back(x);
    return {{"method", method}, {"path", path}, {"query", q}, {"form", Json::object()},
            {"user", {{"id", user.id}, {"name", user.name}, {"superuser", user.superuser}}}};
}

Json page_request(Visit& v) {
    httplib::Params query, form;
    if (const auto at = v.req.target.find('?'); at != std::string::npos) httplib::detail::parse_query_text(v.req.target.substr(at + 1), query);
    if (v.req.is_multipart_form_data())
        for (const auto& [k, field] : v.req.form.fields) form.emplace(k, field.content);
    else if (v.posted)
        httplib::detail::parse_query_text(v.req.body, form);
    Json out = request_of(v.req.method, v.req.path, {query.begin(), query.end()}, v.store.viewer);
    for (const auto& [k, x] : form)
        if (k != "csrf") out["form"][k].push_back(x);
    return out;
}

// Runs one page or tab function; on a POST in one transaction with a writer.
Json run_page(Visit& v, const Plugin& p, const Loaded& code, const Handler& h, const std::vector<Json>& args) {
    if (!v.posted) return run_handler({p, v.store, nullptr, 5}, code, h, args);
    Transaction t(v.store.db);
    Writer w = v.writer();
    Json result = run_handler({p, v.store, &w, 5}, code, h, args);
    w.commit(t);
    return result;
}

// Answers for a failed call. The transaction is already rolled back when this runs.
template <class F>
void guarded(Visit& v, const Plugin& p, F&& f) {
    try {
        f();
    } catch (const PluginRefusal& why) {
        v.store.forget();
        v.message(why.status, "Not possible", why.what());
    } catch (const Rejected& why) {
        v.store.forget();
        if (why.status == 403) return v.not_allowed();
        v.message(why.status, "Not possible", first_error(why.body));
    } catch (const BadRequest& why) {
        v.store.forget();
        v.message(400, "Not possible", why.what());
    } catch (const PluginError& why) {
        v.store.forget();
        v.message(500, "Plugin mistake", mistake_for(p, v.store.viewer, why.what()));
    }
}

// Sends what is not a template: true when done.
bool sent(Visit& v, const Json& result) {
    if (!result.is_object()) throw PluginError("the function returned nothing to show");
    if (result.contains("redirect")) {
        v.go(redirect_of(result));
    } else if (result.contains("json")) {
        v.res.status = status_of(result);
        v.send(result.at("json").dump(-1, ' ', false, Json::error_handler_t::replace), "application/json");
    } else if (result.contains("file")) {
        const auto [type, name] = download_of(result);
        v.res.status = status_of(result);
        v.send(text_of(result, "file"), type, name);
    } else {
        return false;
    }
    return true;
}

// Addresses the program answers itself for a type, which a plugin cannot take over.
bool normal(const Catalog& cat, const std::string& path) {
    if (cat.by_list_path(path)) return true;
    auto [base, last] = split_id(path);
    if (last == "add" && cat.by_list_path(base)) return true;
    if (last == "edit" || last == "delete" || last == "changelog") std::tie(base, last) = split_id(base);
    return all_digits(last) && cat.by_list_path(base);
}

void admin_page(Visit& v) {
    if (!v.store.viewer.superuser) return v.not_allowed();
    Json list = Json::array();
    for (const Plugin& p : plugins()) {
        try { load_code(p); } catch (const PluginError& why) { note(p, why.what()); }
        std::string may, types;
        for (const auto& [action, of] : p.manifest.value("may", Json::object()).items()) {
            std::string names;
            for (const Json& type : of) names += (names.empty() ? "" : ", ") + type.get<std::string>();
            may += (may.empty() ? "" : "; ") + action + ": " + names;
        }
        for (const auto& [model, spec] : p.manifest.value("models", Json::object()).items()) types += (types.empty() ? "" : ", ") + p.type(model);
        const std::scoped_lock lock(mistakes_guard);
        list.push_back({{"title", p.manifest.value("title", p.name)}, {"name", p.name}, {"version", p.manifest.value("version", Json(""))},
                        {"may", may}, {"types", types}, {"mistake", mistakes.contains(p.name) ? mistakes[p.name] : ""}});
    }
    v.data["plugins"] = list;
    v.show(200, "plugin_list.html", "Plugins");
}

// The code of a plugin, or nothing when it has a mistake that is now noted.
std::shared_ptr<const Loaded> code_of(const Plugin& p) {
    try {
        return load_code(p);
    } catch (const PluginError& why) {
        note(p, why.what());
        return nullptr;
    }
}

// A tab of an object: /dcim/devices/5/shop/
bool tab_page(Visit& v) {
    const auto [above, last] = split_id(v.req.path);
    const auto [base, id] = split_id(above);
    if (id.empty() || id.size() > 18 || !all_digits(id)) return false;
    const Entry* e = v.store.cat.by_list_path(base);
    if (!e) return false;
    for (const Plugin& p : plugins()) {
        if (!p.may("view", e->key)) continue;
        const auto code = code_of(p);
        if (!code) continue;
        for (const Handler& h : code->handlers) {
            if (h.kind != Handler::Tab || h.target != e->key || h.options.value("path", "") != last) continue;
            const Json row = v.store.allowed(*e, std::stoll(id));
            if (row.is_null()) return v.not_found(), true;
            if (!meets_needs(v.store, h.options)) return v.not_allowed(), true;
            guarded(v, p, [&] {
                const Json result = run_page(v, p, *code, h, {page_request(v), object_of(v.store, *e, row)});
                if (sent(v, result)) return;
                const std::string html = content(v, p, h.options, result);
                const Json after = v.store.allowed(*e, std::stoll(id));
                if (after.is_null()) return v.not_found();
                object_header(v, *e, after, v.req.path);
                v.slots["plugin"] = html;
                v.show(status_of(result), "plugin_tab.html", v.data["object"]["title"]);
            });
            return true;
        }
    }
    return false;
}

bool page(Visit& v) {
    const std::string& path = v.req.path;
    if (path == "/plugins/") return admin_page(v), true;  // also when none is on: it says so
    if (plugins().empty()) return false;
    if (!path.starts_with("/plugins/")) return tab_page(v);
    const auto slash = path.find('/', 9);
    const Plugin* p = find_plugin(path.substr(9, slash - 9));
    if (!p || slash == std::string::npos || normal(v.store.cat, path)) return false;
    const std::string rest = path.substr(slash + 1);
    std::shared_ptr<const Loaded> code;
    try {
        code = load_code(*p);
    } catch (const PluginError& why) {
        v.message(500, "Plugin mistake", mistake_for(*p, v.store.viewer, why.what()));
        return true;
    }
    for (const Handler& h : code->handlers) {
        if (h.kind != Handler::Page || h.target != rest) continue;
        if (!meets_needs(v.store, h.options)) return v.not_allowed(), true;
        guarded(v, *p, [&] {
            const Json result = run_page(v, *p, *code, h, {page_request(v)});
            if (sent(v, result)) return;
            v.slots["plugin"] = content(v, *p, h.options, result);
            std::string title = text_of(result, "title");
            if (title.empty()) title = h.options.value("title", p->manifest.value("title", p->name));
            v.show(status_of(result), "plugin_page.html", title);
        });
        return true;
    }
    return false;
}

// The APIs a plugin has, by name: those of its types and those main.luau registers. Nothing when it has neither.
std::optional<Json> apis_of(const Catalog& cat, const Plugin& p, const std::string& base) {
    const std::string prefix = "/api/plugins/" + p.name + "/";
    Json out = Json::object();
    bool any = false;
    const auto add = [&](std::string_view rest) {
        any = true;
        const std::string to = base + prefix + std::string(rest);  // the address as registered, with or without its slash
        if (rest.ends_with('/')) rest.remove_suffix(1);
        if (!rest.empty()) out[std::string(rest)] = to;
    };
    for (const auto& [key, e] : cat.entries())
        if (e.serializer >= 0 && e.api_path.starts_with(prefix)) add(std::string_view(e.api_path).substr(prefix.size()));
    if (const auto code = code_of(p))
        for (const Handler& h : code->handlers)
            if (h.kind == Handler::Api) add(h.target);
    return any ? std::optional<Json>(std::move(out)) : std::nullopt;
}

// /api/plugins/ and the list of the plugins that are on, as NetBox gives them.
std::optional<Reply> overview(ApiCall& c) {
    const bool root = c.req.path == "/api/plugins/";
    if (!root && !c.store.viewer.superuser) return Reply{403, {{"detail", "You do not have permission to perform this action."}}};
    if (!c.reading()) return Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
    if (root) {
        Json all{{"installed-plugins", c.req.base + "/api/plugins/installed-plugins/"}};
        for (const Plugin& p : plugins())
            if (apis_of(c.store.cat, p, c.req.base)) all[p.name] = c.req.base + "/api/plugins/" + p.name + "/";
        return Reply{200, all};
    }
    Json list = Json::array();
    for (const Plugin& p : plugins())
        list.push_back({{"name", p.about("title")}, {"package", p.name}, {"author", p.about("author")}, {"author_email", p.about("author_email")},
                        {"description", p.about("description")}, {"version", p.about("version")}, {"release_track", ""}});
    return Reply{200, list};
}

std::optional<Reply> api(ApiCall& c) {
    const std::string& path = c.req.path;
    if (path == "/api/plugins/" || path == "/api/plugins/installed-plugins/") return overview(c);
    if (plugins().empty() || !path.starts_with("/api/plugins/")) return {};
    const auto slash = path.find('/', 13);
    const Plugin* p = find_plugin(path.substr(13, slash - 13));
    if (!p || slash == std::string::npos) return {};
    // The types of the plugin are answered by the normal code.
    if (c.store.cat.by_api_path(path)) return {};
    if (path.ends_with('/')) {
        const auto cut = path.find_last_of('/', path.size() - 2);
        if (all_digits(path.substr(cut + 1, path.size() - cut - 2)) && c.store.cat.by_api_path(path.substr(0, cut + 1))) return {};
    }
    const std::string rest = path.substr(slash + 1), method = c.req.method == "HEAD" ? "GET" : c.req.method;
    try {
        const auto code = load_code(*p);
        const Handler* found = nullptr;
        bool other = false;
        for (const Handler& h : code->handlers) {
            if (h.kind != Handler::Api || h.target != rest) continue;
            if (h.method == method) found = &h;
            other = true;
        }
        if (!found && rest.empty())  // the root of the plugin's API, as NetBox's routers give it
            if (const auto all = apis_of(c.store.cat, *p, c.req.base))
                return method == "GET" ? Reply{200, *all} : Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
        if (!found) {
            if (!other) return {};
            return Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
        }
        const bool writes = method != "GET";
        if ((writes && !c.req.may_write) || !meets_needs(c.store, found->options)) return Reply{403, {{"detail", "You do not have permission to perform this action."}}};
        if (writes && c.store.config.flag("MAINTENANCE_MODE")) return Reply{503, {{"detail", maintenance_text}}};
        Json req = request_of(c.req.method, path, c.req.args, c.store.viewer);
        if (!c.req.body.empty() && c.req.content_type.starts_with("application/json")) {
            try {
                req["body"] = parse_json(c.req.body);
            } catch (const std::exception&) {
                return Reply{400, {{"detail", "JSON parse error"}}};
            }
        }
        Json result;
        if (writes) {
            Transaction t(c.store.db);
            Writer w(c.store, {c.store.viewer, new_request_id(), "", path, method});
            w.peppers = &c.peppers;
            result = run_handler({*p, c.store, &w, 5}, *code, *found, {req});
            w.commit(t);
        } else {
            result = run_handler({*p, c.store, nullptr, 5}, *code, *found, {req});
        }
        if (!result.is_object()) throw PluginError("the function returned nothing");
        if (result.contains("redirect")) return Reply{302, nullptr, {{"Location", redirect_of(result)}}};
        if (result.contains("file")) {
            const auto [type, name] = download_of(result);
            return Reply{status_of(result), nullptr, {{"Content-Disposition", "attachment; filename=\"" + name + "\""}}, type, text_of(result, "file")};
        }
        if (!result.contains("json")) throw PluginError("an API function returns json, a file or a redirect");
        return Reply{status_of(result), result.at("json")};
    } catch (const PluginRefusal& why) {
        c.store.forget();
        if (why.field.empty()) return Reply{why.status, {{"detail", why.what()}}};
        return Reply{why.status, {{why.field, {why.what()}}}};
    } catch (const PluginError& why) {
        c.store.forget();
        return Reply{500, {{"detail", mistake_for(*p, c.store.viewer, why.what())}}};
    }
}

// Tabs, and on the page of the object itself the panels.
void object(Visit& v, const Entry& e, const Json& row, Extras& extra) {
    const std::string here = href(e, Store::id(e, row));
    for (const Plugin& p : plugins()) {
        if (!p.may("view", e.key)) continue;
        const auto code = code_of(p);
        if (!code) continue;
        for (const Handler& h : code->handlers) {
            if ((h.kind != Handler::Tab && h.kind != Handler::Panel) || h.target != e.key || !meets_needs(v.store, h.options)) continue;
            if (h.kind == Handler::Tab) {
                const std::string to = h.options.value("path", "");
                if (plain(to)) extra.tabs.push_back({{"label", h.options.value("label", p.name)}, {"href", here + to + "/"}, {"count", nullptr}});
            } else if (v.req.path == here && !v.posted) {
                auto& where = h.options.value("place", "bottom") == "top" ? extra.top : extra.bottom;
                try {
                    const Json result = run_handler({p, v.store, nullptr, 5}, *code, h, {page_request(v), object_of(v.store, e, row)});
                    if (!result.is_null()) where.push_back(content(v, p, h.options, result));
                } catch (const std::exception& why) {  // the page of the object still shows
                    where.push_back(v.text("plugin_failed.html", {{"message", mistake_for(p, v.store.viewer, why.what())}}));
                }
            }
        }
    }
}

}  // namespace

void use_plugin_hooks() {
    if (!plugins().empty()) plugin_hooks = run_hooks;
}

// /plugins/NAME/static/FILE. Asked before the rule that adds a slash to addresses.
bool plugin_file(Visit& v) {
    const std::string& path = v.req.path;
    if (plugins().empty() || !path.starts_with("/plugins/")) return false;
    const auto slash = path.find('/', 9);
    if (slash == std::string::npos || path.compare(slash, 8, "/static/") != 0) return false;
    static const std::map<std::string, std::string> types{{".js", "text/javascript; charset=utf-8"}, {".css", "text/css; charset=utf-8"}, {".svg", "image/svg+xml"}, {".png", "image/png"},
                                                          {".jpg", "image/jpeg"}, {".webp", "image/webp"}, {".woff2", "font/woff2"}, {".json", "application/json"}};
    const Plugin* p = find_plugin(path.substr(9, slash - 9));
    const std::string name = path.substr(slash + 8);
    std::error_code error;
    if (p && !name.empty() && !name.contains('\0')) {
        const fs::path below = fs::weakly_canonical(p->folder + "/static", error), file = fs::weakly_canonical(below / name, error);
        const auto type = types.find(file.extension().string());
        if (!error && type != types.end() && file.string().starts_with(below.string() + "/") && fs::is_regular_file(file, error)) {
            std::ifstream in(file, std::ios::binary);
            const std::string body{std::istreambuf_iterator<char>(in), {}};
            v.res.set_header("Cache-Control", v.req.has_param("v") ? "public, max-age=31536000, immutable" : "no-cache");
            // An SVG opened by itself must not run anything.
            v.res.set_header("Content-Security-Policy", "sandbox; default-src 'none'; style-src 'unsafe-inline'");
            v.res.set_content(body, type->second);
            return true;
        }
    }
    v.res.status = 404;
    v.res.set_content("Not found.\n", "text/plain");
    return true;
}

extern const Part plugins_part;
const Part plugins_part{.page = page, .api = api, .object = object};

}  // namespace nbx
