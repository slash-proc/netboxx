#include "web/history.hpp"

#include <algorithm>
#include <format>
#include <set>

#include "web/view.hpp"

namespace nbx {
namespace {

std::string arg(const Query::Args& args, string_view name) {
    for (const auto& [k, v] : args)
        if (k == name) return v;
    return "";
}

std::string title_case(std::string s) {
    static const std::set<std::string> upper{"id", "ip", "ip4", "ip6", "vlan", "vrf", "asn", "rd", "mac", "url", "vm", "cid", "mtu", "oob", "lag", "rir", "poe", "ssid", "vpn", "vid", "gps"};
    std::ranges::replace(s, '_', ' ');
    std::string out;
    for (size_t from = 0, to; from <= s.size(); from = to + 1) {
        to = std::min(s.find(' ', from), s.size());
        std::string word = s.substr(from, to - from);
        const size_t stem = word.size() - (word.ends_with('s') && upper.contains(word.substr(0, word.size() - 1)));  // ASNs
        if (stem < word.size() || upper.contains(word)) std::transform(word.begin(), word.begin() + long(stem), word.begin(), [](unsigned char c) { return char(std::toupper(c)); });
        out += (from ? " " : "") + word;
    }
    if (!out.empty()) out[0] = char(std::toupper(static_cast<unsigned char>(out[0])));
    return out;
}

std::string when(const Json& time) {  // 2026-12-22 14:05
    if (!time.is_string()) return "";
    std::string t = time.get<std::string>().substr(0, 16);
    std::ranges::replace(t, 'T', ' ');
    return t;
}

Json verb(const Json& action) {
    return action == "create" ? Json{{"text", "Created"}, {"hue", "sky"}} : action == "delete" ? Json{{"text", "Deleted"}, {"hue", "red"}} : Json{{"text", "Changed"}, {"hue", "amber"}};
}

const Entry& log_entry(const Store& s) { return s.cat.at("core.objectchange"); }
std::string type_name(Store& s, const Json& content_type) {
    if (const Entry* e = s.cat.by_content_type(content_type)) return title_case(std::string(e->model->label));
    const Json name = s.db.scalar("SELECT model FROM django_content_type WHERE id = ?1", {content_type});
    return name.is_string() ? title_case(name) : "";
}
std::string change_href(const Json& id) { return "/core/changelog/" + id.dump() + "/"; }

const std::string columns = "o.id, o.time, o.user_name, o.request_id, o.action, o.changed_object_type_id AS type, o.changed_object_id AS object, o.object_repr AS name, o.message";

Json item(Store& s, const Json& row) {
    const Entry* e = s.cat.by_content_type(row["type"]);
    const bool there = e && !s.get(*e, row["object"]).is_null();
    return {{"href", change_href(row["id"])}, {"verb", verb(row["action"])}, {"type", type_name(s, row["type"])}, {"text", row["name"]}, {"object", there ? href(*e, row["object"]) : ""}};
}

// Consecutive changes made by one request form a group.
Json groups(Store& s, const std::vector<Json>& rows) {
    Json out = Json::array();
    for (const Json& r : rows) {
        if (out.empty() || out.back()["request"] != r["request_id"])
            out.push_back({{"request", r["request_id"]}, {"when", when(r["time"])}, {"user", r["user_name"]}, {"messages", Json::array()}, {"items", Json::array()}});
        Json& g = out.back();
        if (r["message"] != "" && std::ranges::find(g["messages"], r["message"]) == g["messages"].end()) g["messages"].push_back(r["message"]);
        g["items"].push_back(item(s, r));
    }
    return out;
}

// --- values ---

bool empty(const Json& v) { return v.is_null() || v == "" || (v.is_structured() && v.empty()); }

Json text_of(const Json& v) {
    if (empty(v)) return {{"kind", "none"}, {"text", ""}};
    if (v.is_boolean()) return {{"kind", "text"}, {"text", v == true ? "Yes" : "No"}};
    if (v.is_structured()) return {{"kind", "code"}, {"text", v.dump(2, ' ', false, Json::error_handler_t::replace)}};
    const std::string t = v.is_string() ? v.get<std::string>() : v.dump();
    return {{"kind", t.contains('\n') ? "code" : "text"}, {"text", t}};
}
Json linked(Store& s, const Entry* e, const Json& id) {
    if (id.is_null() || !e) return text_of(id);
    const Json& row = s.get(*e, id);
    if (row.is_null()) return {{"kind", "text"}, {"text", "#" + id.dump()}};
    const std::string to = href(*e, id);
    return {{"kind", to.empty() ? "text" : "link"}, {"text", s.display(*e, row)}, {"href", to}};
}

// A field as recorded in the change log -> what a person would call it.
Json readable(Store& s, const Entry* e, const std::string& name, const Json& v, const Json& record) {
    if (!e || empty(v)) return text_of(v);
    if (const Field* f = find_field(*e->model, name)) {
        if (f->target == "contenttypes.contenttype") return text_of(type_name(s, v));
        if (!f->target.empty()) return linked(s, s.cat.find(f->target), v);
        if (!f->choices.empty() && !v.is_structured()) return text_of(Store::label(*e, name, v));
        if (name.ends_with("_id") && v.is_number_integer())  // half of a reference to any type of object
            if (const auto type = record.find(name.substr(0, name.size() - 3) + "_type"); type != record.end() && type->is_number_integer()) return linked(s, s.cat.by_content_type(*type), v);
        if (v.is_string() && (f->type == Type::Json || f->type == Type::Array))
            if (const Json inner = Json::parse(v.get<std::string>(), nullptr, false); inner.is_structured()) {
                if (inner.is_array() && std::ranges::none_of(inner, [](const Json& x) { return x.is_structured(); })) {
                    std::string all;
                    for (const Json& x : inner) all += (all.empty() ? "" : ", ") + (x.is_string() ? x.get<std::string>() : x.dump());
                    return text_of(all);
                }
                return text_of(inner);
            }
        if (f->type == Type::DateTime) return text_of(when(v));
    } else if (v.is_array()) {
        const auto link = name == "tags" ? std::nullopt : find_link(s.cat, *e, name);
        Json items = Json::array();
        for (const Json& x : v) items.push_back(link ? linked(s, s.cat.find(link->target), x) : text_of(x));
        return {{"kind", "list"}, {"items", items}};
    }
    return text_of(v);
}

Json differences(Store& s, const Entry* e, const Json& before, const Json& after) {
    Json rows = Json::array();
    const auto add = [&](const std::string& label, Json a, Json b) {
        if (a["kind"] == "list" || b["kind"] == "list") {  // mark what only one side has
            const auto only = [](Json& x, const Json& other) {
                if (x["kind"] == "list")
                    for (Json& i : x["items"]) i["only"] = other["kind"] != "list" || std::ranges::none_of(other["items"], [&](const Json& o) { return o["text"] == i["text"]; });
            };
            const Json was = a;
            only(a, b), only(b, was);
        }
        rows.push_back({{"label", label}, {"before", a}, {"after", b}});
    };
    static const Json none;
    const auto part = [](const Json& of, const std::string& key) -> const Json& { return of.is_object() && of.contains(key) ? of[key] : none; };
    std::vector<std::string> keys;
    for (const Json* side : {&before, &after})
        if (side->is_object())
            for (const auto& [k, v] : side->items())
                if (std::ranges::find(keys, k) == keys.end()) keys.push_back(k);
    for (const std::string& k : keys) {
        const Json &a = part(before, k), &b = part(after, k);
        if (a == b || (empty(a) && empty(b)) || k == "created" || k == "last_updated" || k.starts_with('_')) continue;
        if (k == "custom_fields") {
            std::set<std::string> names;
            for (const Json* side : {&a, &b})
                if (side->is_object())
                    for (const auto& [n, v] : side->items()) names.insert(n);
            for (const std::string& n : names)
                if (const Json &x = part(a, n), &y = part(b, n); x != y && !(empty(x) && empty(y))) add(title_case(n), text_of(x), text_of(y));
            continue;
        }
        const Field* f = e ? find_field(*e->model, k) : nullptr;
        add(title_case(f && k.ends_with("_id") && k != "facility_id" && k != "channel_id" && k != "group_id" ? k.substr(0, k.size() - 3) : k), readable(s, e, k, a, before), readable(s, e, k, b, after));
    }
    return rows;
}

// --- settings ---

const Param* param(const std::string& name) {
    for (const Param& p : params())
        if (p.name == name) return &p;
    return nullptr;
}
Json parsed(const Json& column) {
    const Json d = column.is_string() ? Json::parse(column.get<std::string>(), nullptr, false) : Json();
    return d.is_object() ? d : Json::object();
}
Json active_revision(Db& db) {  // the one Config::load uses; null when there is none
    const auto rows = db.query("SELECT * FROM core_configrevision ORDER BY active DESC, created DESC LIMIT 1");
    return rows.empty() ? Json() : rows[0];
}
std::string setting_text(const Json& v) {
    if (v.is_boolean()) return v == true ? "Yes" : "No";
    if (v.is_array() && std::ranges::all_of(v, [](const Json& x) { return x.is_string(); })) {
        std::string all;
        for (const Json& x : v) all += (all.empty() ? "" : ", ") + x.get<std::string>();
        return all;
    }
    return v.is_string() ? v.get<std::string>() : v.is_null() ? "" : v.is_structured() && !v.empty() ? v.dump(2) : v.dump();
}
Json value_or_default(const Json& data, const std::string& name) {
    if (data.contains(name)) return data[name];
    const Param* p = param(name);
    return p ? Json::parse(p->default_json) : Json();
}
std::vector<std::string> unknown_settings(const Json& data) {
    std::vector<std::string> out;
    for (const auto& [name, v] : data.items())
        if (!param(name)) out.push_back(name);
    return out;
}
std::string plain(std::string s) {  // browsers send line ends as CR LF
    std::erase(s, '\r');
    return s;
}

}  // namespace

// --- change log ---

Json change_list(Store& s, const Query::Args& args, const Entry* of, const Json& id) {
    constexpr int per_page = 100;
    const Entry& e = log_entry(s);
    const std::string base = of ? of->list_path + id.dump() + "/changelog/" : "/core/changelog/";
    Json out{{"base", base}, {"object", nullptr}, {"error", ""}, {"groups", Json::array()}, {"total", 0}, {"first", 0}, {"last", 0}, {"previous", ""}, {"next", ""}, {"clear", ""}, {"single", of != nullptr}};
    const auto scope = [&](Query& q) {
        if (of) q.where(std::format("o.changed_object_type_id = {} AND o.changed_object_id = {}", q.param(of->content_type), q.param(id)));
    };
    if (of) out["object"] = {{"text", s.display(*of, s.get(*of, id))}, {"href", href(*of, id)}, {"plural", title_case(std::string(of->model->label_plural))}, {"list", of->list_path}};

    std::map<std::string, std::string> now;
    for (const char* k : {"user", "action", "type", "after", "before", "q", "request"}) now[k] = arg(args, k);
    Query q = s.visible(e);
    scope(q);
    const auto day = [&](const std::string& text) {
        const Json ok = text.size() == 10 ? s.db.scalar("SELECT date(?1)", {text}) : Json();
        if (ok != text) out["error"] = "Dates look like 2026-12-31.";
        return ok == text;
    };
    if (!now["user"].empty()) q.where("o.user_name = " + q.param(now["user"]));
    if (!now["action"].empty()) q.where("o.action = " + q.param(now["action"]));
    if (!now["request"].empty()) q.where("o.request_id = " + q.param(now["request"]));
    if (!now["type"].empty()) {
        const Entry* t = s.cat.find(now["type"]);
        q.where("o.changed_object_type_id = " + q.param(t ? t->content_type : -1));
    }
    if (!now["after"].empty() && day(now["after"])) q.where("o.time >= " + q.param(now["after"]));
    if (!now["before"].empty() && day(now["before"])) q.where("o.time < date(" + q.param(now["before"]) + ", '+1 day')");  // that day included
    if (!now["q"].empty()) {
        std::string like = "%";
        for (char c : now["q"]) like += (c == '%' || c == '_' || c == '\\' ? "\\" : "") + std::string(1, c);
        const std::string p = q.param(like + "%");
        q.where(std::format("(o.object_repr LIKE {0} ESCAPE '\\' OR o.user_name LIKE {0} ESCAPE '\\' OR o.message LIKE {0} ESCAPE '\\')", p));
    }

    const auto options = [&](const std::string& column, const char* name, auto&& show) {
        Query all = s.visible(e);
        scope(all);
        Json list = Json::array();
        for (const Json& r : all.select(s.db, column + " AS v", "", "GROUP BY 1 ORDER BY 1")) {
            const auto [value, label] = show(r["v"]);
            if (!value.empty()) list.push_back({{"value", value}, {"label", label}, {"on", value == now[name]}});
        }
        std::sort(list.begin(), list.end(), [](const Json& a, const Json& b) { return natural_compare(a["label"].get<std::string>(), b["label"].get<std::string>()) < 0; });
        return list;
    };
    using Pair = std::pair<std::string, std::string>;
    Json types = Json::array();
    if (!of) types = options("o.changed_object_type_id", "type", [&](const Json& v) { const Entry* t = s.cat.by_content_type(v); return t ? Pair(t->key, type_name(s, v)) : Pair(); });
    out["filters"] = {{"q", now["q"]}, {"after", now["after"]}, {"before", now["before"]}, {"request", now["request"]}, {"types", types},
                      {"users", options("o.user_name", "user", [](const Json& v) { return Pair(v, v); })},
                      {"actions", options("o.action", "action", [](const Json& v) { return Pair(v, verb(v)["text"]); })}};
    std::string query;
    for (const auto& [k, v] : now)
        if (!v.empty()) query += "&" + k + "=" + url_encode(v);
    if (!query.empty()) out["clear"] = base;
    if (out["error"] != "") return out;

    const std::int64_t total = q.count(s.db), pages = std::max<std::int64_t>(1, (total + per_page - 1) / per_page);
    const std::string asked = arg(args, "page");
    const std::int64_t page = asked.empty() || asked.size() > 9 || asked.find_first_not_of("0123456789") != std::string::npos ? 1 : std::clamp<std::int64_t>(std::stoll(asked), 1, pages), from = (page - 1) * per_page;
    const auto rows = q.select(s.db, columns, "", std::format("ORDER BY o.time DESC, o.id DESC LIMIT {} OFFSET {}", per_page, from));
    out["groups"] = groups(s, rows);
    out["total"] = total, out["first"] = from + 1, out["last"] = from + std::int64_t(rows.size());
    const auto at = [&](std::int64_t p) { return base + "?page=" + std::to_string(p) + query; };
    if (page > 1) out["previous"] = at(page - 1);
    if (page < pages) out["next"] = at(page + 1);
    return out;
}

Json change_page(Store& s, std::int64_t id) {
    const Entry& e = log_entry(s);
    const Json row = s.allowed(e, id);
    if (row.is_null()) return nullptr;
    const Entry* t = s.cat.by_content_type(row["changed_object_type_id"]);
    const Json object = row["changed_object_id"];
    const auto data = [&](const char* c) { return row[c].is_string() ? Json::parse(row[c].get_ref<const std::string&>(), nullptr, false) : Json(); };
    const auto beside = [&](bool later) -> Json {
        Query q = s.visible(e);
        q.where(std::format("o.changed_object_type_id = {} AND o.changed_object_id = {} AND o.id {} {}", q.param(row["changed_object_type_id"]), q.param(object), later ? ">" : "<", q.param(id)));
        const auto found = q.select(s.db, "o.id", "", std::string("ORDER BY o.id ") + (later ? "" : "DESC") + " LIMIT 1");
        return found.empty() ? "" : change_href(found[0]["id"]);
    };
    Query same = s.visible(e);
    same.where("o.request_id = " + same.param(row["request_id"]) + " AND o.id <> " + same.param(id));
    const std::int64_t others = same.count(s.db);
    Json along = Json::array();
    for (const Json& r : same.select(s.db, columns, "", "ORDER BY o.id LIMIT 20")) along.push_back(item(s, r));
    const bool there = t && !s.get(*t, object).is_null();
    return {{"title", row["object_repr"]}, {"verb", verb(row["action"])}, {"action", row["action"]}, {"type", type_name(s, row["changed_object_type_id"])}, {"user", row["user_name"]}, {"when", when(row["time"])},
            {"message", row["message"]}, {"object", there ? href(*t, object) : ""}, {"history", there && !t->list_path.empty() ? href(*t, object) + "changelog/" : ""},
            {"rows", differences(s, t, data("prechange_data"), data("postchange_data"))}, {"previous", beside(false)}, {"next", beside(true)},
            {"along", along}, {"others", others}, {"request", "/core/changelog/?request=" + url_encode(row["request_id"])}};
}

// --- settings ---

bool may_configure(const User& u, const Catalog& cat) {
    // Settings reach further than any one object, validation and protection rules included. Like NetBox, only administrators switch them;
    // unlike NetBox, "add" on revisions is not enough to save new ones either, since saving also switches.
    (void)cat;
    return u.superuser;
}

Json revision_list(Store& s) {
    const Json now = active_revision(s.db);
    Json list = Json::array();
    for (const Json& r : s.db.query("SELECT * FROM core_configrevision ORDER BY created DESC, id DESC")) {
        const Json data = parsed(r["data"]);
        size_t n = 0;
        for (const auto& [name, v] : data.items()) n += !param(name) || v != value_or_default(Json::object(), name);
        list.push_back({{"id", r["id"]}, {"href", "/core/config-revisions/" + r["id"].dump() + "/"}, {"active", r["id"] == now["id"]}, {"when", when(r["created"])}, {"comment", r["comment"]}, {"custom", n}});
    }
    return {{"list", list}, {"add", "/core/config-revisions/add/"}};
}

Json revision_page(Store& s, std::int64_t id) {
    const auto rows = s.db.query("SELECT * FROM core_configrevision WHERE id = ?1", {id});
    if (rows.empty()) return nullptr;
    const Json now = active_revision(s.db), data = parsed(rows[0]["data"]), current = parsed(now["data"]);
    Json changes = Json::array(), sections = Json::array();
    const auto compare = [&](const std::string& name, const std::string& label) {
        const Json a = value_or_default(current, name), b = value_or_default(data, name);
        if (a != b) changes.push_back({{"label", label}, {"before", text_of(setting_text(a))}, {"after", text_of(setting_text(b))}});
    };
    const auto into = [&](const std::string& section, const std::string& label, const Json& v, bool custom) {
        if (sections.empty() || sections.back()["title"] != section) sections.push_back({{"title", section}, {"items", Json::array()}});
        sections.back()["items"].push_back({{"label", label}, {"value", text_of(setting_text(v))}, {"custom", custom}});
    };
    for (const Param& p : params()) {
        const std::string name(p.name), label(p.label);
        const Json v = value_or_default(data, name);
        compare(name, label);
        into(std::string(p.section), label, v, v != Json::parse(p.default_json));
    }
    std::vector<std::string> others = unknown_settings(data);
    for (const std::string& name : others) into("Not used here", name, data[name], true);
    for (const std::string& name : unknown_settings(current))
        if (std::ranges::find(others, name) == others.end()) others.push_back(name);
    for (const std::string& name : others) compare(name, name);
    const std::string path = "/core/config-revisions/" + std::to_string(id) + "/";
    return {{"id", id}, {"active", now["id"] == id}, {"when", when(rows[0]["created"])}, {"comment", rows[0]["comment"]}, {"restore", path + "restore/"}, {"changes", changes}, {"sections", sections}};
}

Json settings_page(Store& s, const Query::Args* posted, const Json& errors) {
    const Json data = parsed(active_revision(s.db)["data"]);
    Json sections = Json::array(), kept = Json::object(), other_errors = Json::array();
    for (const Param& p : params()) {
        const std::string name(p.name);
        const Json v = value_or_default(data, name), usual = Json::parse(p.default_json);
        const char* kind = p.kind == Param::Number ? "number" : p.kind == Param::Flag ? "flag" : p.kind == Param::Object ? "code" : p.section == "Banners" ? "area" : "line";
        if (sections.empty() || sections.back()["title"] != p.section) sections.push_back({{"title", p.section}, {"items", Json::array()}});
        sections.back()["items"].push_back({{"name", name}, {"label", p.label}, {"help", p.help}, {"kind", kind}, {"value", posted ? plain(arg(*posted, name)) : p.kind == Param::Flag ? "" : setting_text(v)},
                                            {"on", posted ? !arg(*posted, name).empty() : v == true}, {"usual", setting_text(usual)}, {"custom", v != usual},
                                            {"error", errors.is_object() && errors.contains(name) ? errors[name] : Json("")}});
    }
    for (const std::string& name : unknown_settings(data)) kept[name] = data[name];
    if (errors.is_object())
        for (const auto& [name, why] : errors.items())
            if (!param(name)) other_errors.push_back(name + ": " + setting_text(why));
    return {{"sections", sections}, {"comment", posted ? arg(*posted, "comment") : ""}, {"kept", posted ? arg(*posted, "kept") : kept.empty() ? "" : kept.dump()}, {"errors", other_errors}, {"failed", errors.is_object() && !errors.empty()}};
}

Json settings_input(const Query::Args& posted, Json& errors) {
    Json known = Json::object();
    for (const Param& p : params()) {
        const std::string name(p.name), text = plain(arg(posted, name));
        const auto first = text.find_first_not_of(" \n\t");
        const std::string bare = first == std::string::npos ? "" : text.substr(first, text.find_last_not_of(" \n\t") - first + 1);
        Json v = text;
        if (p.kind == Param::Flag) v = !text.empty();
        else if (p.kind == Param::Number) {
            const bool whole = !bare.empty() && bare.size() < 16 && bare.find_first_not_of("0123456789", bare[0] == '-') == std::string::npos && bare != "-";
            if (whole) v = std::stoll(bare);
        } else if (p.kind == Param::Object) {
            if (const Json o = bare.empty() ? Json::object() : Json::parse(bare, nullptr, false); o.is_object()) v = o;
        } else if (p.kind == Param::Words) {
            v = Json::array();
            std::string word;
            for (char c : bare + ",") {
                if (c != ',' && !std::isspace(static_cast<unsigned char>(c))) word += c;
                else if (!word.empty()) v.push_back(std::exchange(word, ""));
            }
        }
        if (v != Json::parse(p.default_json)) known[name] = v;
    }
    errors = config_errors(known);
    Json data = Json::object();  // settings of NetBox's own that we do not know come along unchanged
    if (const Json kept = Json::parse(arg(posted, "kept"), nullptr, false); kept.is_object())
        for (const auto& [name, v] : kept.items())
            if (!param(name)) data[name] = v;
    data.update(known);
    return data;
}

// --- account ---

Json profile_page(Store& s, const Query::Args& posted, const Json& errors, const std::string& notice) {
    const auto rows = s.db.query("SELECT * FROM users_user WHERE id = ?1", {s.viewer.id});
    if (rows.empty()) return nullptr;
    const Json& u = rows[0];
    Json groups_of = Json::array(), tokens = Json::array();
    for (const Json& g : s.db.query("SELECT g.name FROM users_group g JOIN users_user_groups m ON m.group_id = g.id WHERE m.user_id = ?1 ORDER BY g.name", {s.viewer.id})) groups_of.push_back(g["name"]);
    const std::string now = now_text();
    const Entry& token = s.cat.at("users.token");
    for (const Json& t : s.db.query("SELECT * FROM users_token WHERE user_id = ?1 ORDER BY created DESC, id DESC", {s.viewer.id}))
        tokens.push_back({{"name", s.display(token, t)}, {"description", t["description"]}, {"created", when(t["created"])}, {"expires", when(t["expires"])}, {"used", when(t["last_used"])}, {"write", t["write_enabled"] == 1},
                          {"state", t["enabled"] != 1 ? "Off" : t["expires"].is_string() && t["expires"].get<std::string>() <= now ? "Expired" : ""}, {"remove", "/user/api-tokens/" + t["id"].dump() + "/delete/"}});
    Query q = s.visible(log_entry(s));
    q.where("o.user_id = " + q.param(s.viewer.id));
    Json wrong = Json::object();
    for (const char* f : {"old_password", "new_password1", "new_password2", "description", "expires"}) {
        const Json why = errors.is_object() && errors.contains(f) ? errors[f] : Json("");
        wrong[f] = why.is_array() && !why.empty() ? why[0] : why;
    }
    return {{"name", s.viewer.full_name}, {"username", u["username"]}, {"email", u["email"]}, {"superuser", u["is_superuser"] == 1}, {"groups", groups_of}, {"since", when(u["date_joined"]).substr(0, 10)},
            {"errors", wrong}, {"notice", notice}, {"description", arg(posted, "description")}, {"expires", arg(posted, "expires")}, {"tokens", tokens},
            {"changes", groups(s, q.select(s.db, columns, "", "ORDER BY o.time DESC, o.id DESC LIMIT 30"))}, {"all", "/core/changelog/?user=" + url_encode(u["username"])}};
}

Json change_password(Store& s, const Query::Args& posted) {
    const std::string fresh = arg(posted, "new_password1");
    const Json stored = s.db.scalar("SELECT password FROM users_user WHERE id = ?1 AND is_active = 1", {s.viewer.id});
    if (!stored.is_string() || !check_password(arg(posted, "old_password"), stored)) return {{"old_password", "This is not your current password."}};
    if (const std::string why = weak_password(fresh); !why.empty()) return {{"new_password1", why}};
    if (fresh != arg(posted, "new_password2")) return {{"new_password2", "The two passwords differ."}};
    s.db.query("UPDATE users_user SET password = ?1 WHERE id = ?2", {hash_password(fresh), s.viewer.id});
    s.forget();
    return nullptr;
}

}  // namespace nbx
