// Device configurations, config contexts, export templates and custom links.
#include <format>

#include "extras/objects.hpp"
#include "web/parts.hpp"

namespace nbx {
namespace {

bool has_config(const Entry& e) { return e.key == "dcim.device" || e.key == "virtualization.virtualmachine"; }
std::string path_of(const Entry& e, const Json& row) { return e.list_path + Store::id(e, row).dump() + "/"; }

struct Outcome { bool ok = false; std::string text; };
Outcome attempt(World& w, const Entry& e, const Json& tpl, jinja::Context context) {
    try { return {true, render_template(w, e, tpl, std::move(context))}; } catch (const py::Error& why) { return {false, error_of(why, tpl)}; } catch (const BadRequest& why) { return {false, why.what()}; }
}
void put(jinja::Context& c, const std::string& name, py::Value v) {
    std::erase_if(c, [&](const auto& p) { return p.first == name; });
    c.emplace_back(name, std::move(v));
}
Outcome configuration(World& w, const Entry& e, const Json& row, const Json& tpl, const Json& more = Json::object()) {
    jinja::Context c;
    const Json context = config_context_of(w, e, row);
    for (const auto& [k, v] : context.items()) put(c, k, py::from_json(v));
    for (const auto& [k, v] : more.items()) if (k != "config_template_id") put(c, k, py::from_json(v));
    put(c, std::string(e.model->name), object_value(w, e, row));
    return attempt(w, w.s.cat.at("extras.configtemplate"), tpl, std::move(c));
}
std::string text_of(const Json& id) { return id.is_string() ? id.get<std::string>() : id.dump(); }
std::optional<Json> template_by_id(Store& s, const std::string& id) {
    if (!all_digits(id)) return {};
    Json row = s.allowed(s.cat.at("extras.configtemplate"), std::stoll(id));
    if (row.is_null()) return {};
    return row;
}

// --- Export templates ---

std::vector<Json> exports_for(Store& s, const Entry& e) {
    const Entry& t = s.cat.at("extras.exporttemplate");
    if (!s.viewer.can("view", t)) return {};
    Query q = s.visible(t);
    q.where("o.id IN (SELECT exporttemplate_id FROM extras_exporttemplate_object_types WHERE contenttype_id = " + q.param(e.content_type) + ")");
    return q.rows(s.db);
}
struct Export { Outcome made; std::string type, file; };
std::optional<Export> exported(Store& s, const Entry& e, const std::string& name, const Query::Args& args) {
    for (const Json& tpl : exports_for(s, e)) {
        if (tpl["name"] != name) continue;
        Query q = s.visible(e);
        Query::Args filters;
        std::string order;
        for (const auto& [k, v] : args) {
            if (k == "sort" || k == "ordering") order = v;
            else if (k != "export" && k != "page" && k != "per_page" && k != "limit" && k != "offset" && k != "embed" && k != "brief" && k != "fields" && k != "omit" && k != "format" && !v.empty()) filters.emplace_back(k, v);
        }
        q.filter(filters);
        if (!order.empty()) q.order(order);
        World w(s);
        Export out;
        out.made = attempt(w, s.cat.at("extras.exporttemplate"), tpl, {{"queryset", rows_value(w, e, q.rows(s.db))}});
        out.type = tpl["mime_type"] == "" ? "text/plain; charset=utf-8" : tpl["mime_type"].get<std::string>();
        if (out.type.find_first_of("\r\n") != std::string::npos) out.type = "text/plain; charset=utf-8";
        if (out.type.starts_with("text/") && !out.type.contains("charset")) out.type += "; charset=utf-8";
        if (tpl["as_attachment"] == 1) {
            std::string plural(e.model->label_plural);
            for (char& c : plural) c = c == ' ' ? '_' : char(std::tolower(static_cast<unsigned char>(c)));
            out.file = (tpl["file_name"] == "" ? "netbox_" + plural : tpl["file_name"].get<std::string>()) + (tpl["file_extension"] == "" ? "" : "." + tpl["file_extension"].get<std::string>());
        }
        return out;
    }
    return {};
}

// --- Pages ---

Json context_page(Visit& v, World& w, const Entry& e, const Json& row) {
    const Json all = config_context_of(w, e, row);
    const std::vector<std::int64_t> applied = w.out.applied;
    Json sources = Json::array();
    const Entry& t = v.store.cat.at("extras.configcontext");
    for (const auto id : applied)
        if (const Json c = v.store.allowed(t, id); !c.is_null()) sources.push_back({{"name", c["name"]}, {"href", path_of(t, c)}, {"weight", c["weight"]}, {"data", Json::parse(c["data"].get<std::string>()).dump(2)}});
    const Json local = row["local_context_data"].is_string() ? Json::parse(row["local_context_data"].get<std::string>()) : Json();
    return {{"all", all.empty() ? "" : all.dump(2)}, {"sources", sources}, {"hidden", applied.size() - sources.size()}, {"local", local.is_object() && !local.empty() ? local.dump(2) : ""}};
}

bool object_page(Visit& v, const std::string& tab) {
    const auto [list, id] = split_id(v.req.path.substr(0, v.req.path.size() - tab.size()));
    const Entry* e = v.store.cat.by_list_path(list);
    if (!e || !has_config(*e) || !all_digits(id)) return false;
    const Json row = v.store.allowed(*e, std::stoll(id));
    const std::string here = v.req.path;
    if (row.is_null()) return v.not_found(), true;
    World w(v.store);
    if (tab == "config-context/") {
        if (!v.store.viewer.can("view", v.store.cat.at("extras.configcontext"))) return v.not_allowed(), true;
        v.data["context"] = context_page(v, w, *e, row);
        object_header(v, *e, row, here);
        return v.show(200, "config_context.html", v.store.display(*e, row)), true;
    }
    if (v.store.allowed(*e, std::stoll(id), "render_config").is_null()) return v.not_allowed(), true;
    Json tpl;
    std::string error;
    if (const std::string wanted = v.arg("config_template_id"); !wanted.empty()) {
        if (const auto t = template_by_id(v.store, wanted)) tpl = *t;
        else error = "Config template with ID " + wanted + " not found.";
    } else tpl = config_template_of(v.store, *e, row);
    Outcome made;
    if (!tpl.is_null()) made = configuration(w, *e, row, tpl);
    if (!made.ok && !tpl.is_null()) error = made.text;
    if (v.arg("export") != "") return v.send(made.ok ? made.text : error, "text/plain; charset=utf-8", (row["name"].is_string() && row["name"] != "" ? row["name"].get<std::string>() : "config") + ".txt"), true;
    const Entry& t = v.store.cat.at("extras.configtemplate");
    Json choices = Json::array();
    if (v.store.viewer.can("view", t)) for (const Json& c : v.store.visible(t).rows(v.store.db, 500)) choices.push_back({{"id", c["id"]}, {"name", c["name"]}, {"on", !tpl.is_null() && c["id"] == tpl["id"]}});
    v.data["config"] = {{"text", made.ok ? made.text : ""}, {"ok", made.ok}, {"error", error}, {"template", tpl.is_null() ? "" : tpl["name"].get<std::string>()}, {"href", tpl.is_null() || v.store.allowed(t, tpl["id"]).is_null() ? "" : path_of(t, tpl)},
                        {"choices", choices}, {"download", here + "?export=1" + (v.arg("config_template_id").empty() || tpl.is_null() ? "" : "&config_template_id=" + tpl["id"].dump())}};
    object_header(v, *e, row, here);
    return v.show(200, "render_config.html", v.store.display(*e, row)), true;
}

bool page(Visit& v) {
    if (v.posted) return false;
    for (const char* tab : {"config-context/", "render-config/"})
        if (v.req.path.ends_with(tab)) return object_page(v, tab);
    const std::string name = v.arg("export");
    const Entry* e = name.empty() ? nullptr : v.store.cat.by_list_path(v.req.path);
    if (!e || !v.store.viewer.can("view", *e)) return false;
    const auto out = exported(v.store, *e, name, v.args());
    if (!out) return false;
    if (!out->made.ok) return v.message(400, "Export failed", "The template \"" + name + "\" could not be rendered: " + out->made.text), true;
    if (out->file.empty()) v.res.set_header("Content-Security-Policy", "sandbox");  // shown in the browser: it must not act as us
    v.res.set_header("X-Content-Type-Options", "nosniff");
    return v.send(out->made.text, out->type, out->file), true;
}

// --- API ---

bool wants_text(const ApiRequest& r) {
    for (const auto& [k, v] : r.args) if (k == "format") return v == "txt";
    const auto text = r.accept.find("text/plain"), json = r.accept.find("application/json");
    return text != std::string::npos && (json == std::string::npos || text < json);
}
Reply answer(ApiCall& c, const Json& tpl, const Outcome& made) {
    const bool plain = wants_text(c.req);
    if (plain) return {.status = made.ok ? 200 : 500, .body = {}, .headers = {}, .type = "text/plain; charset=utf-8", .text = made.text};
    if (!made.ok) return {500, {{"detail", made.text}}};
    const Entry& t = c.store.cat.at("extras.configtemplate");
    return {200, {{"configtemplate", Serializer(c.store, c.req.base).nested(t, tpl)}, {"content", made.text}}};
}
Json input(const ApiRequest& r) {
    if (r.body.empty()) return Json::object();
    const Json data = parse_json(r.body);
    if (data.is_discarded()) throw BadRequest("JSON parse error");
    if (!data.is_object()) throw BadRequest("Expected a dictionary of context variables.");
    return data;
}

std::optional<Reply> api(ApiCall& c) {
    const std::string& path = c.req.path;
    const bool config = path.ends_with("/render-config/"), own = path.starts_with("/api/extras/config-templates/") && path.ends_with("/render/");
    if (c.req.method == "GET" && !config && !own) {
        std::string name;
        for (const auto& [k, v] : c.req.args) if (k == "export") name = v;
        const Entry* e = name.empty() ? nullptr : c.store.cat.by_api_path(path);
        if (!e || !c.store.viewer.can("view", *e)) return {};
        const auto out = exported(c.store, *e, name, c.req.args);
        if (!out) return Reply{404, {{"detail", "Not found."}}};
        if (!out->made.ok) return Reply{400, {{"detail", out->made.text}}};
        Reply r{.status = 200, .body = {}, .headers = {{"X-Content-Type-Options", "nosniff"}, {"Content-Security-Policy", "sandbox"}}, .type = out->type, .text = out->made.text};
        std::string safe = out->file;
        for (char& ch : safe) if (static_cast<unsigned char>(ch) < 32 || ch == '"' || ch == '\\' || ch == '/' || static_cast<unsigned char>(ch) > 126) ch = '_';
        if (!safe.empty()) r.headers["Content-Disposition"] = "attachment; filename=\"" + safe + "\"";
        return r;
    }
    if (!config && !own) return {};
    const auto [list, id] = split_id(path.substr(0, path.size() - (config ? 14 : 7)));
    const Entry* e = c.store.cat.by_api_path(list);
    if (!e || !all_digits(id) || (config && !has_config(*e))) return {};
    if (c.req.method != "POST") return Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
    if (!c.req.may_write || !c.store.viewer.can(config ? "render_config" : "render", *e)) return Reply{403, {{"detail", "You do not have permission to perform this action."}}};
    const Json row = c.store.allowed(*e, std::stoll(id));
    if (row.is_null() || c.store.allowed(*e, std::stoll(id), config ? "render_config" : "render").is_null()) return Reply{404, {{"detail", "No " + std::string(e->model->class_name) + " matches the given query."}}};
    const Json data = input(c.req);
    World w(c.store);
    if (own) {
        jinja::Context context;
        for (const auto& [k, v] : data.items()) put(context, k, py::from_json(v));
        return answer(c, row, attempt(w, *e, row, std::move(context)));
    }
    Json tpl;
    if (const Json wanted = data.value("config_template_id", Json()); !wanted.is_null() && wanted != 0 && wanted != "") {
        const auto t = template_by_id(c.store, text_of(wanted));
        if (!t) return Reply{400, {{"error", "Config template with ID " + text_of(wanted) + " not found."}}};
        tpl = *t;
    } else if (tpl = config_template_of(c.store, *e, row); tpl.is_null()) return Reply{400, {{"error", "No config template found for this " + std::string(e->model->name) + "."}}};
    return answer(c, tpl, configuration(w, *e, row, tpl, data));
}

// --- On other pages ---

std::string safe_link(const std::string& given, const Config& config) {  // or ""
    std::string out;
    for (const char ch : given) {
        const auto c = static_cast<unsigned char>(ch);
        if ((c < 128 && std::isalnum(c)) || string_view("_.-~/:?&=%+[]@#,;!").contains(ch)) out += ch;
        else out += std::format("%{:02X}", c);
    }
    const auto colon = out.find(':'), other = out.find_first_of("/?#");
    if (colon == std::string::npos || other < colon) return out;
    std::string scheme = out.substr(0, colon);
    for (char& c : scheme) c = char(std::tolower(static_cast<unsigned char>(c)));
    const Json allowed = config.at("ALLOWED_URL_SCHEMES");
    return scheme != "javascript" && scheme != "data" && scheme != "vbscript" && std::ranges::find(allowed, Json(scheme)) != allowed.end() ? out : "";
}

void object(Visit& v, const Entry& e, const Json& row, Extras& x) {
    Store& s = v.store;
    if (has_config(e)) {
        const std::string here = path_of(e, row);
        if (s.viewer.can("view", s.cat.at("extras.configcontext"))) x.tabs.push_back({{"label", "Config context"}, {"href", here + "config-context/"}, {"count", nullptr}});
        if (!s.allowed(e, Store::id(e, row), "render_config").is_null()) x.tabs.push_back({{"label", "Render config"}, {"href", here + "render-config/"}, {"count", nullptr}});
    }
    const Entry& t = s.cat.at("extras.customlink");
    if (!s.viewer.can("view", t)) return;
    Query q = s.visible(t);
    q.where("o.enabled = 1 AND o.id IN (SELECT customlink_id FROM extras_customlink_object_types WHERE contenttype_id = " + q.param(e.content_type) + ")");
    std::map<std::string, size_t> groups;
    World w(s);
    for (const Json& link : q.rows(s.db)) {
        Json action;
        try {
            const jinja::Context context{{"object", object_value(w, e, row)}, {"debug", false}, {"user", py::dict({{"username", s.viewer.name}, {"id", s.viewer.id}})}, {"request", py::dict({{"path", v.req.path}, {"method", v.req.method}})}};
            const std::string label = py::strip(jinja::render(link["link_text"], context));
            if (label.empty()) continue;
            py::Args none;
            jinja::Options o;
            action = {{"label", py::str(py::Value(jinja::render("{{ t|striptags }}", {{"t", label}}, o)))}, {"href", safe_link(py::strip(jinja::render(link["link_url"], context)), s.config)}, {"blank", link["new_window"] == 1}};
        } catch (const std::exception&) { action = {{"label", link["name"].get<std::string>() + " (error)"}, {"href", s.allowed(t, link["id"]).is_null() ? "" : path_of(t, link)}, {"blank", false}}; }
        if (const std::string group = link["group_name"]; group.empty()) x.actions.push_back(action);
        else {
            if (!groups.contains(group)) groups[group] = x.actions.size(), x.actions.push_back({{"label", group}, {"href", ""}, {"items", Json::array()}});
            x.actions[groups[group]]["items"].push_back(action);
        }
    }
}

std::string encoded(const std::string& s) {
    std::string out;
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        out += (c < 128 && std::isalnum(c)) || c == '_' || c == '-' || c == '.' ? std::string(1, ch) : std::format("%{:02X}", c);
    }
    return out;
}
void list(Visit& v, const Entry& e, Extras& x) {
    const auto all = exports_for(v.store, e);
    if (all.empty()) return;
    std::string rest;
    for (const auto& [k, val] : v.args()) if (k != "export" && k != "page" && !val.empty()) rest += "&" + encoded(k) + "=" + encoded(val);
    Json items = Json::array();
    for (const Json& t : all) items.push_back({{"label", t["name"]}, {"href", e.list_path + "?export=" + encoded(t["name"]) + rest}, {"blank", t["as_attachment"] != 1}});
    x.actions.push_back({{"label", "Export with"}, {"href", ""}, {"items", items}});
}

}  // namespace

extern const Part render_part;
const Part render_part{page, api, object, list};

}  // namespace nbx
