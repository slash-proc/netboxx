// What belongs to one person: dashboard, bookmarks, subscriptions, notifications, account pages; and journals.
#include "web/personal.hpp"

#include <algorithm>
#include <format>

#include "core/preferences.hpp"
#include "web/dashboard.hpp"

namespace nbx {
namespace {

// --- bookmarks, subscriptions and notifications ---

struct Own { std::string key, feature, base, tab, icon, off, on; };
const Own owns[]{
    {"extras.bookmark", "bookmarks", "/extras/bookmarks/", "/user/bookmarks/", "star", "Bookmark", "Bookmarked"},
    {"extras.subscription", "notifications", "/extras/subscriptions/", "/user/subscriptions/", "bell", "Subscribe", "Subscribed"},
    {"extras.notification", "notifications", "/extras/notifications/", "/user/notifications/", "", "", ""},
};
const Own& notices = owns[2];

std::string table(const Visit& v, const Own& own) { return std::format("\"{}\"", v.store.cat.at(own.key).model->table); }

Json toggle(const Visit& v, const Own& own, const Entry& e, const Json& id) {
    const Json set = v.store.db.scalar("SELECT id FROM " + table(v, own) + " WHERE object_type_id = ?1 AND object_id = ?2 AND user_id = ?3", {e.content_type, id, v.session.user});
    const std::string back = url_encode(href(e, id));
    return {{"icon", own.icon}, {"on", !set.is_null()}, {"label", set.is_null() ? own.off : own.on}, {"post", true},
            {"href", set.is_null() ? std::format("{}add/?object_type={}&object_id={}&return_url={}", own.base, e.content_type, id.dump(), back) : std::format("{}{}/delete/?return_url={}", own.base, set.dump(), back)}};
}

Json event(const Store& s, const std::string& type) {
    static const std::map<std::string, const char*> hues{{"object_created", "sky"}, {"object_updated", "amber"}, {"object_deleted", "red"}, {"job_completed", "sky"}, {"job_failed", "red"}, {"job_errored", "red"}};
    const auto hue = hues.find(type);
    return {{"text", Store::label(s.cat.at("extras.notification"), "event_type", type)}, {"hue", hue == hues.end() ? "violet" : hue->second}};
}

Json own_rows(Visit& v, const Own& own, const std::string& where, int limit, std::int64_t offset) {
    const bool news = &own == &notices;
    Json out = Json::array();
    for (const Json& r : v.store.db.query("SELECT * FROM " + table(v, own) + " WHERE user_id = ?1 " + where + " ORDER BY created DESC, id DESC LIMIT ?2 OFFSET ?3", {v.session.user, limit, offset})) {
        const Entry* e = v.store.cat.by_content_type(r["object_type_id"]);
        const Json row = e ? v.store.allowed(*e, r["object_id"]) : Json();
        const std::string one = own.base + r["id"].dump() + "/";
        Json item{{"id", r["id"]}, {"type", e ? capital(e->model->label) : ""}, {"when", moment(r["created"])}, {"remove", one + (news ? "dismiss/" : "delete/")}, {"unread", news && r["read"].is_null()},
                  {"text", !row.is_null() ? v.store.display(*e, row) : news ? r["object_repr"].get<std::string>() : ""}, {"href", row.is_null() ? "" : news ? one + "read/" : href(*e, r["object_id"])}, {"event", nullptr}};
        if (news) item["event"] = event(v.store, r["event_type"]);
        out.push_back(item);
    }
    return out;
}

void bell(Visit& v) {  // what opens under the bell
    v.data["notices"] = own_rows(v, notices, "AND read IS NULL", 10, 0);
    v.data["unread"] = unread_notices(v.store.db, v.session.user);
    v.render(200, "_notices.html");
}

void own_page(Visit& v, const Own& own) {
    const std::int64_t total = v.store.db.scalar("SELECT count(*) FROM " + table(v, own) + " WHERE user_id = ?1", {v.session.user});
    const Pager p = pager(v, total);
    v.data["mine"] = {{"rows", own_rows(v, own, "", p.size, p.offset)}, {"base", own.base}, {"news", &own == &notices}};
    v.data["paging"] = p.links;
    v.data["bulk_actions"] = Json::array({{{"label", "Delete"}, {"href", own.base + "delete/"}, {"danger", true}}});
    v.data["bulk_filter"] = "", v.data["bulk_page_only"] = true;
    account_page(v, 200, own.tab, "account_own.html");
}

void drop_own(Visit& v, const Own& own, const std::vector<std::int64_t>& ids) {
    Transaction all(v.store.db);
    for (const auto id : ids) v.store.db.query("DELETE FROM " + table(v, own) + " WHERE id = ?1 AND user_id = ?2", {id, v.session.user});
    all.commit();
    v.store.forget();
}

void show_toggle(Visit& v, const Own& own, const Entry& e, const Json& id) {
    if (!v.partial) return v.go(v.req.has_param("return_url") ? safe_next(v.arg("return_url")) : own.tab);
    v.data["a"] = toggle(v, own, e, id);
    v.render(200, "_toggle.html");
}

void add_own(Visit& v, const Own& own) {
    const std::string type = v.arg("object_type"), number = v.arg("object_id");
    const Entry* e = !all_digits(type) || !all_digits(number) ? nullptr : v.store.cat.by_content_type(std::stoll(type));
    const Json id = e ? Json(std::stoll(number)) : Json();
    if (!e || v.store.allowed(*e, id).is_null()) return v.not_found();
    if (!v.posted) return v.go(href(*e, id));
    if (toggle(v, own, *e, id)["on"] != true) {
        Transaction t(v.store.db);
        try {
            Writer w = v.writer();
            w.create(v.store.cat.at(own.key), {{"object_type", e->key}, {"object_id", id}, {"user", v.session.user}});
            w.commit(t);
        } catch (const Rejected& why) {
            v.store.forget();
            return v.message(why.status, "Not saved", first_error(why.body));
        }
    }
    show_toggle(v, own, *e, id);
}

// The bulk delete of the checked rows of a list of ours (the original posts it to /extras/<list>/delete/ too).
void delete_own(Visit& v, const Own& own) {
    std::vector<std::int64_t> ids;
    for (const auto& [k, x] : v.req.params)
        if (k == "pk" && all_digits(x)) ids.push_back(std::stoll(x));
    drop_own(v, own, ids);
    v.go(own.tab);
}

void own_action(Visit& v, const Own& own) {
    const std::string rest = v.req.path.substr(own.base.size());
    const bool news = &own == &notices;
    if (rest.empty()) return news && v.partial ? bell(v) : v.go(own.tab);
    if (rest == "add/" && !news) return add_own(v, own);
    if (rest == "delete/" && v.posted) return delete_own(v, own);
    if (rest == "dismiss-all/" && news) {
        if (v.posted) v.store.db.query("DELETE FROM extras_notification WHERE user_id = ?1 AND read IS NULL", {v.session.user});
        return v.partial ? bell(v) : v.go(own.tab);
    }
    const auto cut = std::min(rest.find('/'), rest.size() - 1);
    const std::string number = rest.substr(0, cut), action = rest.substr(cut + 1);
    if (!all_digits(number)) return v.not_found();
    const std::int64_t id = std::stoll(number);
    const auto mine = v.store.db.query("SELECT object_type_id, object_id FROM " + table(v, own) + " WHERE id = ?1 AND user_id = ?2", {id, v.session.user});
    if (mine.empty()) return v.not_found();
    const Entry* e = v.store.cat.by_content_type(mine[0]["object_type_id"]);
    if (action == "read/" && news) {
        if (!v.store.config.flag("MAINTENANCE_MODE")) v.store.db.query("UPDATE extras_notification SET read = ?1 WHERE id = ?2", {now_text(), id});
        return v.go(e && !e->list_path.empty() && !v.store.allowed(*e, mine[0]["object_id"]).is_null() ? href(*e, mine[0]["object_id"]) : own.tab);
    }
    if (action != "delete/" && !(action == "dismiss/" && news)) return v.not_found();
    if (!v.posted) return v.go(own.tab);
    drop_own(v, own, {id});
    if (news) return v.partial ? bell(v) : v.go(own.tab);
    if (!e) return v.go(own.tab);
    show_toggle(v, own, *e, mine[0]["object_id"]);
}

// --- journal ---

// The hue of a kind of entry. The spec names cyan, green and yellow, which are not our hues; green is for status, so success is sky.
Json colour(const Entry&, const std::string& kind) {
    static const std::map<std::string, std::string> hues{{"info", "blue"}, {"success", "sky"}, {"warning", "amber"}, {"danger", "red"}};
    const auto it = hues.find(kind);
    return it == hues.end() ? Json("") : Json(it->second);
}

Json kinds(const Entry& entry, const std::string& now) {
    Json out = Json::array();
    for (const Choice& c : find_field(*entry.model, "kind")->choices) out.push_back({{"value", c.value}, {"label", c.label}, {"colour", colour(entry, std::string(c.value))}, {"on", c.value == now}});
    return out;
}

std::string person(Db& db, const Json& id) {
    const auto rows = db.query("SELECT username, trim(first_name || ' ' || last_name) AS full FROM users_user WHERE id = ?1", {id});
    return rows.empty() ? "" : rows[0][rows[0]["full"] == "" ? "username" : "full"];
}

Query journal_of(Store& s, const Entry& e, const Json& id) {
    Query q = s.visible(s.cat.at("extras.journalentry"));
    q.where(std::format("o.assigned_object_type_id = {} AND o.assigned_object_id = {}", q.param(e.content_type), q.param(id)));
    return q;
}

void journal(Visit& v, const Entry& e, const Json& row) {
    Store& s = v.store;
    const Entry& entry = s.cat.at("extras.journalentry");
    if (!s.viewer.can("view", entry)) return v.not_allowed();
    const Json id = Store::id(e, row);
    const std::string here = href(e, id) + "journal/", editing = v.arg("edit");
    std::string error;
    int status = 200;
    if (v.posted) {
        Transaction t(s.db);
        try {
            Writer w = v.writer();
            Json said{{"kind", v.arg("kind")}, {"comments", v.arg("comments")}};
            std::int64_t made = 0;
            if (editing.empty()) {
                said["assigned_object_type"] = e.key, said["assigned_object_id"] = id;
                made = w.create(entry, said);
            } else {
                const Json old = all_digits(editing) ? s.allowed(entry, std::stoll(editing), "change") : Json();
                if (old.is_null() || old["assigned_object_type_id"] != e.content_type || old["assigned_object_id"] != id) return v.not_found();
                w.update(entry, made = std::stoll(editing), said, true);
            }
            w.commit(t);
            return v.go(here + "#entry-" + std::to_string(made));
        } catch (const Rejected& why) {
            s.forget();
            error = first_error(why.body), status = why.status;
        }
    }
    const Query q = journal_of(s, e, id);
    const std::int64_t total = q.count(s.db);
    const Pager p = pager(v, total);
    Json entries = Json::array();
    for (const Json& r : q.rows(s.db, p.size, p.offset)) {
        const std::string number = r["id"].dump(), one = "/extras/journal-entries/" + number + "/", kind = r["kind"];
        const bool may_change = !s.allowed(entry, r["id"], "change").is_null(), open = number == editing && may_change;
        Json tags = Json::array();
        if (const auto t = s.related(entry, r, "tags"))
            for (const Json& tag : t->rows) tags.push_back(tag["name"]);
        entries.push_back({{"id", r["id"]}, {"href", one}, {"when", moment(r["created"])}, {"by", person(s.db, r["created_by_id"])}, {"kind", Store::label(entry, "kind", kind)}, {"colour", colour(entry, kind)}, {"tags", tags}, {"open", open},
                           {"comments", open && v.posted ? Json(v.arg("comments")) : r["comments"]}, {"kinds", open ? kinds(entry, v.posted ? v.arg("kind") : kind) : Json()},
                           {"edit", may_change ? here + "?edit=" + number + "#entry-" + number : ""}, {"delete", s.allowed(entry, r["id"], "delete").is_null() ? "" : one + "delete/"}});
    }
    object_header(v, e, row, here);
    const bool fresh = v.posted && editing.empty();
    v.data["journal"] = {{"here", here}, {"entries", entries}, {"editing", editing}, {"error", error}, {"may_add", s.viewer.can("add", entry)}, {"kinds", kinds(entry, fresh ? v.arg("kind") : "info")}, {"comments", fresh ? v.arg("comments") : ""}};
    v.data["paging"] = p.links;
    v.show(status, "journal.html", s.display(e, row));
}

// --- where it all plugs in ---

bool page(Visit& v) {
    const std::string& path = v.req.path;
    if (dashboard_page(v)) return true;
    if (path == "/extras/notifications/delete/" && v.posted) return delete_own(v, notices), true;
    for (const Own& own : owns) {
        if (path == own.tab && !v.posted) return own_page(v, own), true;
        if (path.starts_with(own.base)) return own_action(v, own), true;
    }
    if (path.starts_with("/user/")) return account(v);
    if (!path.ends_with("/journal/")) return false;
    const auto [base, id] = split_id(path.substr(0, path.size() - 8));
    const Entry* e = v.store.cat.by_list_path(base);
    if (!e || !all_digits(id) || !has_feature(*e, "journaling")) return false;
    const Json row = v.store.allowed(*e, std::stoll(id));
    return row.is_null() ? v.not_found() : journal(v, *e, row), true;
}

void object(Visit& v, const Entry& e, const Json& row, Extras& extra) {
    const Json id = Store::id(e, row);
    for (const Own& own : owns)
        if (!own.icon.empty() && has_feature(e, own.feature.c_str())) extra.actions.push_back(toggle(v, own, e, id));
    if (!has_feature(e, "journaling") || !v.store.viewer.can("view", v.store.cat.at("extras.journalentry"))) return;
    const auto n = journal_of(v.store, e, id).count(v.store.db);
    extra.tabs.push_back({{"label", "Journal"}, {"href", href(e, id) + "journal/"}, {"count", n ? Json(n) : Json()}});
}

}  // namespace

std::int64_t unread_notices(Db& db, std::int64_t user) { return db.scalar("SELECT count(*) FROM extras_notification WHERE user_id = ?1 AND read IS NULL", {user}); }

std::string moment(const Json& time) {
    if (!time.is_string()) return "";
    std::string t = time.get<std::string>().substr(0, 16);
    std::ranges::replace(t, 'T', ' ');
    return t;
}

Pager pager(Visit& v, std::int64_t total) {
    const int size = page_size(v.store, v.args());
    const std::int64_t pages = std::max<std::int64_t>(1, (total + size - 1) / size);
    const std::string asked = v.arg("page");
    const std::int64_t page = all_digits(asked) ? std::clamp<std::int64_t>(std::stoll(asked), 1, pages) : 1;
    const auto at = [&](std::int64_t p) { return p < 1 || p > pages ? "" : v.req.path + "?page=" + std::to_string(p) + (v.req.has_param("per_page") ? "&per_page=" + std::to_string(size) : ""); };
    return {size, (page - 1) * size, {{"first", total ? (page - 1) * size + 1 : 0}, {"last", std::min(total, page * size)}, {"total", total}, {"pages", pages}, {"previous", at(page - 1)}, {"next", at(page + 1)}}};
}

extern const Part personal_part;
const Part personal_part{.page = page, .api = dashboard_api, .object = object, .list = nullptr};

}  // namespace nbx
