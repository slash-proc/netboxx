#include "web/dashboard.hpp"

#include <algorithm>
#include <format>
#include <set>

#include "core/db.hpp"
#include "extras/events.hpp"
#include "extras/feeds.hpp"
#include "web/history.hpp"

namespace nbx {
namespace {

struct Kind {
    const char *type, *name, *title;  // name: in the list of what can be added
    int w, h;
    bool grows;  // takes the height it needs; h is the least
    bool settings;
};
constexpr Kind kinds[]{
    {"cxx.NumbersWidget", "Big numbers", "", 12, 1, true, true},
    {"cxx.RacksWidget", "Racks", "Racks", 12, 4, true, false},
    {"cxx.NetworksWidget", "Fullest networks", "Fullest networks", 6, 3, true, false},
    {"cxx.CablingWidget", "Cabling", "Cabling", 6, 3, true, false},
    {"extras.ObjectListWidget", "List", "Object List", 12, 4, false, true},
    {"extras.ObjectCountsWidget", "Counts", "Object Counts", 4, 3, false, true},
    {"extras.BookmarksWidget", "Bookmarks", "Bookmarks", 4, 3, false, true},
    {"extras.NoteWidget", "Note", "Note", 4, 3, false, true},
    {"extras.RSSFeedWidget", "News feed", "RSS Feed", 6, 4, false, true},
};
const Kind* kind_of(const std::string& type) {
    const auto it = std::ranges::find(kinds, type, &Kind::type);
    return it == std::end(kinds) ? nullptr : it;
}

constexpr int columns = 12, tallest = 30;
constexpr size_t most_widgets = 100;
const std::vector<std::string> usual_numbers{"dcim.site", "dcim.device", "dcim.cable", "ipam.prefix", "ipam.ipaddress", "virtualization.virtualmachine", "circuits.circuit"};

std::string text(const Json& o, const char* key) { return o.is_object() && o.contains(key) && o[key].is_string() ? o[key].get<std::string>() : ""; }
int whole(const Json& o, const char* key, int fallback) {
    if (!o.is_object() || !o.contains(key) || !o[key].is_number()) return fallback;
    return int(std::clamp(o[key].get<double>(), -1., 1e6));
}
std::vector<std::string> words(const Json& o, const char* key) {
    std::vector<std::string> out;
    if (o.is_object() && o.contains(key) && o[key].is_array())
        for (const Json& x : o[key])
            if (x.is_string()) {
                std::string s = x;
                std::ranges::transform(s, s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                out.push_back(s);
            }
    return out;
}

bool overlap(const Widget& a, const Widget& b) { return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h; }

Dashboard usual() {  // these ids never change, so a page made before anything was stored still knows them
    Dashboard d;
    int y = 0;
    for (size_t i = 0; i < 4; ++i) {
        const Kind& k = kinds[i];
        d.widgets.push_back({std::format("00000000-0000-4000-8000-{:012}", i + 1), k.type, k.title, "", i ? Json::object() : Json{{"models", usual_numbers}}, i == 3 ? 6 : 0, y, k.w, k.h});
        if (i < 2) y += k.h;
    }
    return d;
}

// NetBox stores its own default for everyone who opens its first page once. Nobody chose that, so it does not replace our look.
bool untouched(const std::vector<Widget>& all) {
    static const std::vector<string_view> types{"extras.BookmarksWidget", "extras.ObjectCountsWidget", "extras.NoteWidget", "extras.ObjectCountsWidget", "extras.RSSFeedWidget", "extras.ObjectCountsWidget", "extras.ObjectCountsWidget", "extras.ObjectCountsWidget", "extras.ObjectListWidget"};
    return std::ranges::equal(all, types, {}, &Widget::type) && std::ranges::all_of(all, [](const Widget& w) { return w.x < 0 && w.y < 0; }) && all[2].title == "Welcome!";
}

const char* default_hue(const std::string& type) {  // what the overview has always had for these, before anyone chose
    return type == "cxx.NetworksWidget" ? "blue" : type == "cxx.CablingWidget" ? "pink" : "";
}
const char* hue(const std::string& colour) {  // green is for things that are well, not for decoration
    static const std::map<string_view, const char*> all{{"blue", "blue"}, {"indigo", "violet"}, {"purple", "violet"}, {"pink", "pink"}, {"red", "red"}, {"orange", "coral"}, {"yellow", "amber"}, {"green", "sky"}, {"teal", "sky"}, {"cyan", "sky"}};
    const auto it = all.find(colour);
    return it == all.end() ? "" : it->second;
}

// {"status": ["active", "planned"]} -> status=active&status=planned
Query::Args filter_args(const Json& o) {
    Query::Args out;
    if (!o.is_object()) return out;
    const auto add = [&](const std::string& k, const Json& v) {
        if (v.is_null() || v.is_structured()) return;
        out.push_back({k, v.is_string() ? v.get<std::string>() : v.dump()});
    };
    for (const auto& [k, v] : o.items()) {
        if (!v.is_array()) add(k, v);
        else for (const Json& x : v) add(k, x);
    }
    return out;
}
std::string query(const Query::Args& args) {
    std::string out;
    for (const auto& [k, v] : args) out += (out.empty() ? "?" : "&") + url_encode(k) + "=" + url_encode(v);
    return out;
}

bool listed(const Entry& e) { return !e.list_path.empty() || e.key == "core.objectchange"; }
std::string list_path(const Entry& e) { return e.key == "core.objectchange" ? "/core/changelog/" : e.list_path; }

// --- what widgets show ---

Json bookmarks(Store& s, const Json& config) {
    std::string where;
    Params params{s.viewer.id};
    for (const std::string& key : words(config, "object_types")) {
        const Entry* e = s.cat.find(key);
        params.push_back(e ? e->content_type : -1), where += (where.empty() ? " AND object_type_id IN (?" : ", ?") + std::to_string(params.size());
    }
    if (!where.empty()) where += ")";
    const std::string order = text(config, "order_by");
    Json out = Json::array();
    for (const Json& b : s.db.query("SELECT object_type_id, object_id FROM extras_bookmark WHERE user_id = ?1" + where + " ORDER BY created" + (order == "created" ? ", id" : " DESC, id DESC") + " LIMIT 500", params)) {
        const Entry* e = s.cat.by_content_type(b["object_type_id"]);
        const Json row = e ? s.allowed(*e, b["object_id"]) : Json();
        if (row.is_null()) continue;
        out.push_back({{"text", s.display(*e, row)}, {"href", href(*e, b["object_id"])}, {"type", e->model->label}});
    }
    if (order.ends_with("name")) {
        std::ranges::stable_sort(out.get_ref<Json::array_t&>(), [](const Json& a, const Json& b) { return natural_compare(a["text"].get<std::string>(), b["text"].get<std::string>()) < 0; });
        if (order.starts_with('-')) std::ranges::reverse(out);
    }
    const int most = whole(config, "max_items", 0);
    while (most > 0 && out.size() > size_t(most)) out.erase(out.size() - 1);
    return out;
}

Json counts(Store& s, const Json& config) {
    Json out = Json::array();
    const Query::Args args = filter_args(config.contains("filters") ? config["filters"] : Json());
    for (const std::string& key : words(config, "models")) {
        const Entry* e = s.cat.find(key);
        if (!e) continue;
        Json item{{"label", heading(*e)}, {"count", ""}, {"href", ""}, {"why", ""}};
        if (!s.viewer.can("view", *e)) item["why"] = "You may not see these";
        else try {
            Query q = s.visible(*e);
            q.filter(args);
            item["count"] = std::to_string(q.count(s.db));
            if (listed(*e)) item["href"] = list_path(*e) + query(args);
        } catch (const BadRequest& why) { item["why"] = why.what(); }
        out.push_back(item);
    }
    return out;
}

Json content(Visit& v, const Widget& w) {  // "empty": nothing to show, so outside of editing it is left out
    Json c{{"empty", false}, {"href", ""}, {"note", ""}, {"why", ""}};
    const auto is = [&](const char* type) { return w.type == type; };
    if (is("cxx.NumbersWidget")) {
        c["items"] = v.view.numbers(w.config.contains("models") ? words(w.config, "models") : usual_numbers);
        c["empty"] = std::ranges::all_of(c["items"], [](const Json& i) { return i["count"] == 0; });
    } else if (is("cxx.RacksWidget")) {
        c["wall"] = v.view.racks(), c["empty"] = c["wall"]["sites"].empty(), c["href"] = "/dcim/racks/";
    } else if (is("cxx.NetworksWidget")) {
        c["items"] = v.view.networks(), c["empty"] = c["items"].empty(), c["href"] = "/ipam/prefixes/";
    } else if (is("cxx.CablingWidget")) {
        const Json all = v.view.cabling();
        c["items"] = all["types"], c["empty"] = c["items"].empty(), c["href"] = "/dcim/cables/";
        c["note"] = std::format("{} of {} paths up", all["paths"]["up"].get<int>(), all["paths"]["total"].get<int>());
    } else if (is("extras.NoteWidget")) {
        c["text"] = text(w.config, "content");
    } else if (is("extras.ObjectCountsWidget")) {
        c["items"] = counts(v.store, w.config);
    } else if (is("extras.BookmarksWidget")) {
        c["items"] = bookmarks(v.store, w.config), c["href"] = "/user/bookmarks/";
    } else if (is("extras.ObjectListWidget")) {
        std::string key = text(w.config, "model");
        std::ranges::transform(key, key.begin(), [](unsigned char x) { return char(std::tolower(x)); });
        const Entry* e = v.store.cat.find(key);
        Query::Args args = filter_args(w.config.contains("url_params") ? w.config["url_params"] : Json());
        c["src"] = "", c["groups"] = Json::array();
        if (!e || !listed(*e)) { c["why"] = "There is no list of " + (key.empty() ? "these" : key); return c; }
        if (!v.store.viewer.can("view", *e)) { c["why"] = "You may not see these"; return c; }
        c["href"] = list_path(*e) + query(args);
        if (const int size = whole(w.config, "page_size", 0); size > 0) args.push_back({"per_page", std::to_string(std::min(size, 100))});
        if (e->key == "core.objectchange") {
            if (args.empty() || args.back().first != "per_page") args.push_back({"per_page", "25"});
            c["groups"] = change_list(v.store, args)["groups"];
        } else args.push_back({"embed", "1"}), c["src"] = e->list_path + query(args);
    } else if (is("extras.RSSFeedWidget")) {
        const Feed feed = read_feed(text(w.config, "feed_url"), std::clamp(whole(w.config, "request_timeout", 3), 1, 60), std::clamp(whole(w.config, "cache_timeout", 3600), 600, 86400));
        c["items"] = feed.items, c["why"] = feed.error, c["src"] = feed.state == Feed::Waiting ? "/extras/dashboard/widgets/" + w.id + "/" : "";
        const int most = whole(w.config, "max_entries", 10);
        while (c["items"].size() > size_t(std::max(most, 1))) c["items"].erase(c["items"].size() - 1);
    }
    return c;
}

Json shown(Visit& v, const Widget& w) {
    const Kind& k = *kind_of(w.type);
    Json widths = Json::array();  // the width choices while customising
    for (int n = 1; n <= columns; ++n) widths.push_back(n);
    return {{"id", w.id}, {"type", w.type}, {"title", w.title}, {"name", w.title.empty() ? k.name : w.title}, {"hue", w.colour.empty() ? default_hue(w.type) : hue(w.colour)}, {"grows", k.grows}, {"x", w.x + 1}, {"y", w.y + 1}, {"w", w.w}, {"h", w.h}, {"widths", widths}, {"c", content(v, w)}};
}

// The first four things to add, in order. Each goes as soon as its type has an object; nullptr once none is left.
Json first_steps(Store& s) {
    struct Step { const char *key, *label, *hue; };
    static const std::vector<Step> steps{{"dcim.site", "Add a site", "violet"}, {"dcim.devicetype", "Add a device type", "coral"}, {"dcim.device", "Add a device", "amber"}, {"ipam.prefix", "Add a prefix", "blue"}};
    Json out = Json::array();
    for (const Step& step : steps) {
        const Entry& e = s.cat.at(step.key);
        if (s.viewer.can("add", e) && s.viewer.can("view", e) && s.visible(e).count(s.db) == 0) out.push_back({{"label", step.label}, {"href", e.list_path + "add/"}, {"hue", step.hue}});
    }
    return out.empty() ? Json() : out;
}

void first_page(Visit& v) {
    Dashboard d = load_dashboard(v.store);
    const bool editing = v.req.has_param("edit");
    Json board = Json::array();
    if (!editing) {  // close the gaps of what has nothing to show
        std::vector<Widget> rest;
        std::vector<Json> views;
        for (const Widget& w : d.widgets)
            if (Json view = shown(v, w); view["c"]["empty"] != true) rest.push_back(w), views.push_back(std::move(view));
        if (!d.own && rest.size() == 1 + size_t(std::ranges::count(rest, 12, &Widget::w))) std::ranges::find(rest, 6, &Widget::w)->x = 0, std::ranges::find(rest, 6, &Widget::w)->w = 12;
        const auto order = rest;
        arrange(rest);
        for (const Widget& w : rest) {
            Json view = views[size_t(std::ranges::find(order, w.id, &Widget::id) - order.begin())];
            view["x"] = w.x + 1, view["y"] = w.y + 1, view["w"] = w.w;
            board.push_back(view);
        }
    } else for (const Widget& w : d.widgets) board.push_back(shown(v, w));
    v.data["editing"] = editing, v.data["board"] = board, v.data["own"] = d.own;
    v.data["steps"] = editing || d.own ? Json() : first_steps(v.store);
    v.data["changeable"] = !v.store.config.flag("MAINTENANCE_MODE");
    v.show(200, "home.html", "Overview");
}

// --- settings of a widget ---

struct Form {
    Json fields = Json::array(), errors = Json::object(), config = Json::object();
    const Query::Args* posted;
    const Json& now;

    std::string given(const char* name, const std::string& fallback) const {
        if (!posted) return fallback;
        for (const auto& [k, v] : *posted)
            if (k == name) return v;
        return "";
    }
    void add(const char* name, const char* label, const char* kind, const std::string& value, bool required = false, Json more = Json::object()) {
        Json f{{"id", std::string("w-") + name}, {"name", name}, {"label", label}, {"kind", kind}, {"value", value}, {"required", required}, {"wide", false}, {"error", errors.contains(name) ? errors[name] : Json("")},
               {"help", ""}, {"describe", std::format("w-{0}-help w-{0}-error", name)}, {"rows", 6}, {"empty", false}, {"list", ""}, {"slug_from", ""}, {"options", Json::array()}};
        f.update(more);
        fields.push_back(f);
    }
    void line(const char* name, const char* label, bool required, const char* kind = "text", size_t most = 2000) {
        const std::string v = given(name, text(now, name));
        if (posted && required && v.find_first_not_of(" \t\r\n") == std::string::npos) errors[name] = "This is needed.";
        else if (posted && v.size() > most) errors[name] = "This is too long.";
        config[name] = v;
        add(name, label, kind, v, required, {{"wide", kind != std::string("text")}, {"rows", 8}});
    }
    void number(const char* name, const char* label, int low, int high, bool required) {
        const std::string v = given(name, now.contains(name) && now[name].is_number_integer() ? now[name].dump() : "");
        if (!posted) return add(name, label, "number", v, required);
        config[name] = nullptr;
        if (v.empty() ? required : !all_digits(v) || v.size() > 9 || std::stoi(v) < low || std::stoi(v) > high) errors[name] = std::format("Between {} and {}.", low, high);
        else if (!v.empty()) config[name] = std::stoi(v);
        add(name, label, "number", v, required);
    }
    void object(const char* name, const char* label, const char* help) {
        const std::string v = given(name, now.contains(name) && now[name].is_object() && !now[name].empty() ? now[name].dump(2) : "");
        config[name] = nullptr;
        if (posted && v.find_first_not_of(" \t\r\n") != std::string::npos) {
            const Json o = parse_json(v);
            if (!o.is_object()) errors[name] = "Expected JSON such as {\"status\": \"active\"}.";
            else config[name] = o;
        }
        add(name, label, "code", v, false, {{"wide", true}, {"rows", 3}, {"help", help}});
    }
    void several(const char* name, const char* label, const std::vector<const Entry*>& offered, bool required) {
        std::vector<std::string> on = words(now, name);
        if (posted) {
            on.clear();
            for (const auto& [k, v] : *posted)
                if (k == name && std::ranges::any_of(offered, [&](const Entry* e) { return e->key == v; })) on.push_back(v);
            if (required && on.empty()) errors[name] = "Choose at least one.";
        }
        config[name] = on;
        Json options = Json::array();
        for (const Entry* e : offered) options.push_back({{"value", e->key}, {"label", heading(*e)}, {"on", std::ranges::contains(on, e->key)}});
        std::ranges::stable_sort(options.get_ref<Json::array_t&>(), [](const Json& a, const Json& b) { return std::pair(b["on"] == true, a["label"].get<std::string>()) < std::pair(a["on"] == true, b["label"].get<std::string>()); });
        add(name, label, "checks", "", required, {{"wide", true}, {"options", options}});
    }
    void choice(const char* name, const char* label, const std::vector<std::pair<std::string, std::string>>& offered, bool required, bool own = true) {
        const std::string v = given(name, own ? text(now, name) : "");
        Json options = Json::array();
        for (const auto& [value, shown] : offered) options.push_back({{"value", value}, {"label", shown}, {"on", value == v}});
        if (posted && std::ranges::none_of(offered, [&](const auto& o) { return o.first == v; }) && (required || !v.empty())) errors[name] = "Choose one.";
        config[name] = v;
        add(name, label, "select", v, required, {{"options", options}, {"empty", !required || v.empty()}});
    }
};

std::vector<const Entry*> types(const Store& s, bool (*fits)(const Entry&)) {
    std::vector<const Entry*> out;
    for (const auto& [key, e] : s.cat.entries())
        if (fits(e) && !e.model->label_plural.empty()) out.push_back(&e);
    std::ranges::sort(out, {}, [](const Entry* e) { return heading(*e); });
    return out;
}

// Reads what was posted into w (when it is right), and describes the form.
Json widget_form(Visit& v, const Kind& k, Widget& w, bool adding) {
    const Query::Args args = v.args();
    Form f{.posted = v.posted ? &args : nullptr, .now = w.config};
    const Json look{{"title", w.title}, {"color", w.colour}};
    Form outer{.posted = f.posted, .now = look};
    if (!std::string_view(k.title).empty()) outer.line("title", "Title", false, "text", 100);
    if (k.type != std::string("cxx.NumbersWidget")) {
        std::vector<std::pair<std::string, std::string>> colours{{"blue", "Blue"}, {"purple", "Violet"}, {"pink", "Pink"}, {"red", "Red"}, {"orange", "Coral"}, {"yellow", "Amber"}, {"cyan", "Sky"}};
        if (!w.colour.empty() && std::ranges::none_of(colours, [&](const auto& c) { return c.first == w.colour; })) colours.push_back({w.colour, capital(w.colour)});
        outer.choice("color", "Colour", colours, false);
    }
    const std::string type = k.type;
    if (type == "cxx.NumbersWidget") f.several("models", "Count", types(v.store, listed), true);
    else if (type == "extras.NoteWidget") f.line("content", "Text", true, "area", 100000), f.fields.back()["markdown"] = true;
    else if (type == "extras.ObjectCountsWidget") f.several("models", "Count", types(v.store, listed), true), f.object("filters", "Only those with", "JSON");
    else if (type == "extras.ObjectListWidget") {
        std::vector<std::pair<std::string, std::string>> offered;
        for (const Entry* e : types(v.store, listed)) offered.push_back({e->key, heading(*e)});
        f.choice("model", "List of", offered, true), f.number("page_size", "Rows", 1, 100, false), f.object("url_params", "Only those with", "JSON");
    } else if (type == "extras.BookmarksWidget") {
        f.choice("order_by", "Order", {{"-created", "Newest first"}, {"created", "Oldest first"}, {"name", "A to Z"}, {"-name", "Z to A"}}, true), f.number("max_items", "At most", 1, 1000, false);
        f.several("object_types", "Only", types(v.store, [](const Entry& e) { return has_feature(e, "bookmarks"); }), false);
    } else if (type == "extras.RSSFeedWidget") {
        f.line("feed_url", "Address", true);
        if (f.posted && !f.errors.contains("feed_url"))
            try { (void)web_address(f.config["feed_url"]); } catch (const std::exception&) { f.errors["feed_url"] = "Expected an address that starts with https:// or http://."; }
        f.fields.back()["error"] = f.errors.contains("feed_url") ? f.errors["feed_url"] : Json(""), f.fields.back()["wide"] = true;
        f.number("max_entries", "At most", 1, 1000, true), f.number("cache_timeout", "Seconds between visits", 600, 86400, true), f.number("request_timeout", "Seconds to wait", 1, 60, false);
        f.config["requires_internet"] = !w.config.contains("requires_internet") || w.config["requires_internet"] == true;
    }
    if (v.posted && f.errors.empty() && outer.errors.empty()) {
        for (const auto& [key, value] : f.config.items()) w.config[key] = value;  // what we do not know stays
        if (outer.config.contains("title")) w.title = outer.config["title"].get<std::string>().empty() ? k.title : outer.config["title"].get<std::string>();
        w.colour = outer.config.contains("color") ? outer.config["color"] : Json("");
    }
    Json fields = outer.fields;
    for (const Json& x : f.fields) fields.push_back(x);
    return {{"title", adding ? "Add " + std::string(k.name) : w.title.empty() ? k.name : w.title}, {"fields", fields}, {"failed", !f.errors.empty() || !outer.errors.empty()}, {"type", type},
            {"action", adding ? "/extras/dashboard/widgets/add/" : "/extras/dashboard/widgets/" + w.id + "/configure/"}, {"remove", adding ? "" : "/extras/dashboard/widgets/" + w.id + "/delete/"}};
}

Json usual_config(const std::string& type) {
    if (type == "cxx.NumbersWidget") return {{"models", usual_numbers}};
    if (type == "extras.BookmarksWidget") return {{"order_by", "-created"}};
    if (type == "extras.RSSFeedWidget") return {{"max_entries", 10}, {"cache_timeout", 3600}, {"request_timeout", 3}, {"requires_internet", true}};
    return Json::object();
}

void add_widget(Visit& v, Dashboard& d) {
    const Kind* k = kind_of(v.arg("widget_class"));
    if (!k) {
        Json offered = Json::array();
        for (const Kind& x : kinds) offered.push_back({{"type", x.type}, {"name", x.name}, {"settings", x.settings}});
        v.data["kinds"] = offered;
        return v.show(200, "widget_add.html", "Add to the overview");
    }
    if (d.widgets.size() >= most_widgets) return v.message(400, "Too many", std::format("There is room for {} blocks.", most_widgets));
    Widget w{.id = new_request_id(), .type = k->type, .title = k->title, .colour = "", .config = usual_config(k->type), .w = k->w, .h = k->h};
    if (!v.posted || k->settings) {
        v.data["form"] = widget_form(v, *k, w, true);
        if (!v.posted || v.data["form"]["failed"] == true) return v.show(v.posted ? 400 : 200, "widget_form.html", v.data["form"]["title"]);
    }
    const std::string id = w.id;
    d.widgets.push_back(std::move(w));
    arrange(d.widgets);
    save_dashboard(v.store, d);
    v.go("/?edit=1#w-" + id);
}

void move_widgets(Visit& v, Dashboard& d) {
    const Json places = parse_json(v.arg("layout"));
    if (!places.is_array()) return v.message(400, "Not saved", "This is not a layout.");
    for (const Json& p : places)
        if (const auto w = std::ranges::find(d.widgets, text(p, "id"), &Widget::id); w != d.widgets.end()) {
            w->w = std::clamp(whole(p, "w", w->w), 1, columns), w->h = std::clamp(whole(p, "h", w->h), 1, tallest);
            w->x = std::clamp(whole(p, "x", w->x), 0, columns - w->w), w->y = std::clamp(whole(p, "y", w->y), 0, 100000);
        }
    // The first in the request has first choice where two want the same place.
    const auto turn = [&](const Widget& w) { return std::ranges::find_if(places, [&](const Json& p) { return text(p, "id") == w.id; }) - places.begin(); };
    std::ranges::stable_sort(d.widgets, {}, turn);
    arrange(d.widgets);
    save_dashboard(v.store, d);
    Json now = Json::array();  // what the page shows now, so blocks that were moved out of the way follow
    for (const Widget& w : d.widgets) now.push_back({{"id", w.id}, {"x", w.x}, {"y", w.y}, {"w", w.w}, {"h", w.h}});
    v.send(now.dump(), "application/json");
}

}  // namespace

void arrange(std::vector<Widget>& all) {
    int bottom = 0;
    for (Widget& w : all) {
        w.w = std::clamp(w.w, 1, columns), w.h = std::clamp(w.h, 1, tallest);
        if (w.x < 0 || w.y < 0) w.x = w.y = -1;
        else w.x = std::min(w.x, columns - w.w), bottom = std::max(bottom, w.y + w.h);
    }
    const auto clear = [&](const Widget& w, const std::vector<Widget*>& of) { return std::ranges::none_of(of, [&](const Widget* o) { return overlap(*o, w); }); };
    std::vector<Widget*> placed;
    for (Widget& w : all)
        if (w.y >= 0) placed.push_back(&w);
    for (Widget& w : all) {
        if (w.y >= 0) continue;
        for (w.y = 0, w.x = 0; w.y < bottom && !clear(w, placed);)
            if (++w.x + w.w > columns) w.x = 0, ++w.y;
        bottom = std::max(bottom, w.y + w.h), placed.push_back(&w);
    }
    const auto by_place = [](const Widget& w) { return std::pair(w.y, w.x); };
    std::ranges::stable_sort(all, {}, by_place);
    placed.clear(), bottom = 0;
    for (Widget& w : all) {
        const auto fits = [&](int y) { Widget there = w; return there.y = y, clear(there, placed); };
        w.y = std::min(w.y, bottom);
        while (!fits(w.y)) ++w.y;
        while (w.y > 0 && fits(w.y - 1)) --w.y;
        bottom = std::max(bottom, w.y + w.h), placed.push_back(&w);
    }
    std::ranges::stable_sort(all, {}, by_place);
}

Dashboard load_dashboard(Store& s) {
    const auto rows = s.db.query("SELECT layout, config FROM extras_dashboard WHERE user_id = ?1", {s.viewer.id});
    if (rows.empty()) return usual();
    const Json layout = parse_json(rows[0]["layout"].get<std::string>()), config = parse_json(rows[0]["config"].get<std::string>());
    Dashboard d{.widgets = {}, .own = true};
    if (layout.is_array() && config.is_object())
        for (const Json& p : layout) {
            const std::string id = text(p, "id");
            if (id.empty() || !config.contains(id) || !kind_of(text(config[id], "class")) || std::ranges::contains(d.widgets, id, &Widget::id) || d.widgets.size() >= most_widgets) continue;
            const Json& c = config[id];
            const int w = std::clamp(whole(p, "w", 1), 1, columns), h = std::clamp(whole(p, "h", 1), 1, tallest);
            int x = whole(p, "x", -1), y = std::min(whole(p, "y", -1), 100000);  // missing or negative: arrange() finds a place
            if (x >= 0) x = std::min(x, columns - w);
            d.widgets.push_back({id, text(c, "class"), text(c, "title"), text(c, "color"), c.contains("config") && c["config"].is_object() ? c["config"] : Json::object(), x, y, w, h});
        }
    if (untouched(d.widgets)) return usual();
    arrange(d.widgets);
    return d;
}

void save_dashboard(Store& s, const Dashboard& d) {
    Json layout = Json::array(), config = Json::object();
    for (const Widget& w : d.widgets) {
        layout.push_back({{"id", w.id}, {"w", w.w}, {"h", w.h}, {"x", w.x}, {"y", w.y}});
        config[w.id] = {{"class", w.type}, {"title", w.title}, {"color", w.colour.empty() ? Json() : Json(w.colour)}, {"config", w.config}};
    }
    s.db.query("INSERT INTO extras_dashboard (user_id, layout, config) VALUES (?1, ?2, ?3) ON CONFLICT (user_id) DO UPDATE SET layout = excluded.layout, config = excluded.config",
               {s.viewer.id, layout.dump(), config.dump(-1, ' ', false, Json::error_handler_t::replace)});
}

bool dashboard_page(Visit& v) {
    const std::string& path = v.req.path;
    if (path == "/") return first_page(v), true;
    const std::string base = "/extras/dashboard/", widgets = base + "widgets/";
    if (!path.starts_with(base)) return false;
    if (path == base + "reset/") {
        if (!v.posted) return v.show(200, "widget_reset.html", "Reset the overview"), true;
        v.store.db.query("DELETE FROM extras_dashboard WHERE user_id = ?1", {v.store.viewer.id});
        return v.go("/"), true;
    }
    Dashboard d = load_dashboard(v.store);
    if (path == widgets + "add/") return add_widget(v, d), true;
    if (path == base + "layout/" && v.posted) return move_widgets(v, d), true;
    if (!path.starts_with(widgets)) return v.not_found(), true;
    std::string id = path.substr(widgets.size()), action;
    id.pop_back();
    if (const auto cut = id.find('/'); cut != std::string::npos) action = id.substr(cut + 1), id.resize(cut);
    const auto w = std::ranges::find(d.widgets, id, &Widget::id);
    if (w == d.widgets.end()) return v.not_found(), true;
    if (action == "delete") {
        if (!v.posted) return v.go("/?edit=1"), true;
        d.widgets.erase(w);
        arrange(d.widgets);
        save_dashboard(v.store, d);
        return v.go("/?edit=1"), true;
    }
    if (action == "configure") {
        v.data["form"] = widget_form(v, *kind_of(w->type), *w, false);
        if (!v.posted || v.data["form"]["failed"] == true) return v.show(v.posted ? 400 : 200, "widget_form.html", v.data["form"]["title"]), true;
        save_dashboard(v.store, d);
        return v.go("/?edit=1#w-" + id), true;
    }
    if (!action.empty()) return v.not_found(), true;
    v.data["w"] = shown(v, *w), v.data["editing"] = false;  // a feed that was still on its way
    return v.render(200, "_widget.html"), true;
}

std::optional<Reply> dashboard_api(ApiCall& c) {
    if (c.req.path != "/api/extras/dashboard/") return {};
    static const std::map<std::string, const char*> actions{{"GET", "view"}, {"HEAD", "view"}, {"POST", "add"}, {"PUT", "change"}, {"PATCH", "change"}, {"DELETE", "delete"}};
    const auto action = actions.find(c.req.method);
    if (action != actions.end() && ((!c.reading() && !c.req.may_write) || !c.store.viewer.can(action->second, c.store.cat.at("extras.dashboard")))) denied();
    if (action == actions.end() || c.req.method == "POST") return Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
    Db& db = c.store.db;
    const auto rows = db.query("SELECT layout, config FROM extras_dashboard WHERE user_id = ?1", {c.store.viewer.id});
    Json now{{"layout", nullptr}, {"config", nullptr}};
    if (!rows.empty())
        for (auto& [name, value] : now.items()) value = parse_json(rows[0][name].get<std::string>()), value = value.is_discarded() ? Json() : value;
    if (c.reading()) return Reply{200, now};
    if (c.store.config.flag("MAINTENANCE_MODE")) return Reply{503, {{"detail", maintenance_text}}};
    if (c.req.method == "DELETE") {
        db.query("DELETE FROM extras_dashboard WHERE user_id = ?1", {c.store.viewer.id});
        return Reply{204, nullptr};
    }
    const Json in = c.req.body.empty() ? Json::object() : parse_json(c.req.body);
    if (in.is_discarded()) refuse("JSON parse error - the request body is not valid JSON.");
    if (!in.is_object()) invalid(all_fields, "Invalid data. Expected a dictionary, but got " + type_name(in) + ".");
    Json errors = Json::object();
    if (rows.empty()) now = {{"layout", Json::array()}, {"config", Json::object()}};
    for (auto& [name, value] : now.items())
        if (in.contains(name)) {
            if (in[name].is_null()) errors[name] = {"This field may not be null."};
            else value = in[name];
        }
    if (!errors.empty()) throw Rejected(400, errors);
    db.query("INSERT INTO extras_dashboard (user_id, layout, config) VALUES (?1, ?2, ?3) ON CONFLICT (user_id) DO UPDATE SET layout = excluded.layout, config = excluded.config",
             {c.store.viewer.id, now["layout"].dump(-1, ' ', false, Json::error_handler_t::replace), now["config"].dump(-1, ' ', false, Json::error_handler_t::replace)});
    return Reply{200, now};
}

}  // namespace nbx
