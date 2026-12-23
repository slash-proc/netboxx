// Tabs of IP ranges, prefixes, aggregates, IP addresses, VLANs and VLAN groups. The free room between the rows of a
// prefix, an aggregate or a VLAN group is listed as rows of its own, as NetBox's add_available_* do. The bar and map on
// those pages show how full each one is.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <map>
#include <set>

#include "ipam/space.hpp"
#include "ipam/tabs.hpp"
#include "web/child_tabs.hpp"
#include "web/forms.hpp"
#include "web/parts.hpp"
#include "web/view.hpp"

namespace nbx {
namespace {

// The rows of a tab: SQL conditions on the child, and filters of the child's list.
struct Pick {
    Inside in;
    Query::Args args;
};

// How a child sits in space, so that the free room between the children can be listed.
enum class Place { None, Prefix, Address, Vid };

struct Tab {
    std::string_view owner, path, label, child;
    Pick (*pick)(const Json& row);
    Place place;           // None: no free rows
    std::string_view add;  // what the Add link takes from the owner: "vrf", "group" or nothing
    bool hide;             // NetBox's hide_if_empty
    int weight;
};

Pick prefixes_of(const Json& row) { return {prefixes_in(row), {}}; }
Pick aggregate_prefixes(const Json& row) { return {prefixes_in(row, false, true), {}}; }
Pick prefix_ranges(const Json& row) { return {ranges_in(row), {}}; }
Pick prefix_ips(const Json& row) { return {addresses_in(row, false), {}}; }
Pick range_ips(const Json& row) { return {addresses_in(row, true), {}}; }
Pick related_ips(const Json& row) {  // NetBox: the other addresses of the same VRF inside this address's network
    const Span s = prefix_span(row["address"]);
    const int family = ip_family(row["address"]);
    return {{"address BETWEEN ?1 AND ?2 AND vrf_id IS ?3 AND address != ?4", {ip_stored(s.first, family, 0), ip_stored(s.last, family, 255), row["vrf_id"], row["address"]}}, {}};
}
Pick vlan_group_vlans(const Json& row) { return {{"group_id = ?1", {row["id"]}}, {}}; }
Pick vlan_interfaces(const Json& row) { return {{}, Query::Args{{"vlan_id", row["id"].dump()}}}; }
Pick vlan_vm_interfaces(const Json& row) { return {{}, Query::Args{{"vlan_id", row["id"].dump()}}}; }

// Paths as NetBox has them. NetBox calls the tab of related IP addresses "related-ip-addresses".
constexpr Tab tabs_table[] = {
    {"ipam.iprange", "ip-addresses/", "IP Addresses", "ipam.ipaddress", range_ips, Place::None, "", false, 500},
    {"ipam.aggregate", "prefixes/", "Prefixes", "ipam.prefix", aggregate_prefixes, Place::Prefix, "vrf", false, 500},
    {"ipam.ipaddress", "related-ip-addresses/", "Related IPs", "ipam.ipaddress", related_ips, Place::None, "", true, 500},
    {"ipam.vlan", "interfaces/", "Device Interfaces", "dcim.interface", vlan_interfaces, Place::None, "", false, 500},
    {"ipam.vlan", "vm-interfaces/", "VM Interfaces", "virtualization.vminterface", vlan_vm_interfaces, Place::None, "", false, 510},
    {"ipam.prefix", "prefixes/", "Child Prefixes", "ipam.prefix", prefixes_of, Place::Prefix, "vrf", false, 500},
    {"ipam.prefix", "ip-ranges/", "Child Ranges", "ipam.iprange", prefix_ranges, Place::None, "vrf", false, 600},
    {"ipam.prefix", "ip-addresses/", "IP Addresses", "ipam.ipaddress", prefix_ips, Place::Address, "vrf", false, 700},
    {"ipam.vlangroup", "vlans/", "VLANs", "ipam.vlan", vlan_group_vlans, Place::Vid, "group", false, 500},
};

// Binds the placeholders of a condition to parameters of the query.
std::string bind(Query& q, const Inside& in) {
    std::string out;
    for (size_t i = 0; i < in.where.size(); ++i) {
        const bool mark = in.where[i] == '?' && i + 1 < in.where.size() && std::isdigit(static_cast<unsigned char>(in.where[i + 1]));
        if (!mark) {
            out += in.where[i];
            continue;
        }
        size_t n = 0, j = i + 1;
        for (; j < in.where.size() && std::isdigit(static_cast<unsigned char>(in.where[j])); ++j) n = n * 10 + size_t(in.where[j] - '0');
        out += q.param(in.params.at(n - 1));
        i = j - 1;
    }
    return out;
}

// The rows of a child picked for one owner: only those this viewer may see, or all of them.
Query rows_of(Store& s, const Entry& child, const Pick& pick, bool visible_only) {
    Query q = visible_only ? s.visible(child) : Query(s.cat, child);
    q.filter(pick.args);
    if (!pick.in.where.empty()) q.where(bind(q, pick.in));
    return q;
}

// The column that places a row in space.
std::string column_of(Place p) { return p == Place::Prefix ? "prefix" : p == Place::Address ? "address" : "vid"; }

Span span_of(Place p, const Json& row) {
    if (p == Place::None) return {0, 0};
    if (p == Place::Prefix) return prefix_span(row["prefix"]);
    const Number n = p == Place::Address ? ip_number(row["address"]) : Number(row["vid"].get<std::int64_t>());
    return {n, n};
}

// Spans of all rows of a child, as they are whether or not this viewer may see them. Only the column is read.
std::vector<Span> spans_of(Store& s, const Entry& child, const Pick& pick, Place p) {
    std::vector<Span> out;
    for (const Json& row : rows_of(s, child, pick, false).select(s.db, "o." + column_of(p))) out.push_back(span_of(p, row));
    join(out);
    return out;
}

std::string vrf_part(const Json& row) { return row.contains("vrf_id") && !row["vrf_id"].is_null() ? "&vrf=" + row["vrf_id"].dump() : ""; }

// One row of a list: a child (with its id), or free room. Labels of free room are made for the rows shown only.
struct Item {
    Span s;
    std::int64_t id = 0;
    bool free = false;
};

// The free room of the owner between all of its children, the ones this viewer may not see too: no free row claims or
// names space that is taken. Prefixes are listed as the blocks that cover them.
std::vector<Span> free_room(Store& s, const Tab& t, const Json& row, std::vector<Span> taken) {
    std::vector<Span> out;
    if (t.place == Place::Prefix) {
        const int family = ip_family(row["prefix"]);
        for (const Span& g : gaps(prefix_span(row["prefix"]), taken))
            for (const Block& b : blocks(g, family)) out.push_back(prefix_span(ip_stored(b.first, family, b.length)));
    } else if (t.place == Place::Address) {
        for (const Span& m : marked_ranges(s.db, row, "mark_populated")) taken.push_back(m);
        join(taken);
        out = gaps(usable_span(row), taken);
    } else {
        for (const Json& r : parse_json(row["vid_ranges"].get<std::string>()))
            for (const Span& g : gaps({Number(r[0].get<int>()), Number(r[1].get<int>())}, taken))
                for (Number n = g.first;; ++n) {  // each free VLAN ID is a row of its own
                    out.push_back({n, n});
                    if (n == g.last) break;
                }
    }
    return out;
}

// Text and link of one free row. Only for those the page shows.
std::pair<std::string, std::string> free_label(const Store& s, const Tab& t, const Json& row, const Span& g, bool may_add) {
    const Entry& child = s.cat.at(std::string(t.child));
    const auto link = [&](const std::string& query) { return may_add ? child.list_path + "add/?" + query : std::string(); };
    if (t.place == Place::Prefix) {
        const int family = ip_family(row["prefix"]);
        const Number size = g.last - g.first + 1;
        int host = 0;
        while (host < ip_bits(family) && (Number(1) << host) < size) ++host;
        const std::string cidr = ip_text(g.first, family) + "/" + std::to_string(ip_bits(family) - host);
        return {cidr + " free", link("prefix=" + url_encode(cidr) + vrf_part(row))};
    }
    if (t.place == Place::Address) {
        const int family = ip_family(row["prefix"]);
        const Number size = g.last - g.first + 1;
        const std::string first = ip_text(g.first, family) + "/" + std::to_string(ip_length(row["prefix"]));
        return {(size == 1 ? std::string("1 address") : number_text(size) + " addresses") + " free", link("address=" + url_encode(first) + vrf_part(row))};
    }
    return {number_text(g.first) + " free", link("group=" + row["id"].dump() + "&vid=" + number_text(g.first))};
}

// Parameters from the query string that a list reads as numbers, with the fallback where they are not numbers.
std::int64_t number_arg(const std::string& text, std::int64_t fallback, std::int64_t lo, std::int64_t hi) {
    return !text.empty() && all_digits(text) && text.size() < 10 ? std::clamp<std::int64_t>(std::stoll(text), lo, hi) : fallback;
}

// Cells of the given rows of a child, as the child's own list shows them.
std::map<std::string, Json> cells_of(Visit& v, const Entry& child, const std::vector<Json>& ids) {
    std::map<std::string, Json> out;
    if (ids.empty()) return out;
    Query::Args args;
    for (const Json& id : ids) args.emplace_back("id", id.dump());
    args.emplace_back("per_page", std::to_string(ids.size()));
    Json table = v.view.table(child, args, false);
    for (const Json& row : table["rows"]) out[row["id"].dump()] = row["cells"];
    return out;
}

// The table of one tab, in pages. Without a sort, a prefix, aggregate or VLAN group lists its free room between the rows.
Json listing(Visit& v, const Tab& t, const Json& row, const Entry& child, const std::string& tab) {
    Store& s = v.store;
    const std::string sort = v.arg("sort");
    const bool pages = editable(child), may_add = editable(child) && s.viewer.can("add", child);
    const std::int64_t normal = std::int64_t(s.config.number("PAGINATE_COUNT"));
    const std::int64_t size = number_arg(v.arg("per_page"), normal ? normal : 50, 1, 1000);

    // Columns: as the child's own list has them, with the same links to sort them, pointed at this tab.
    Json head_table = v.view.table(child, {{"sort", sort}}, false);
    stay_on(head_table, child.list_path, tab);
    Json head = head_table["head"];
    if (pages) head.push_back({{"label", ""}, {"sortable", false}, {"dir", ""}, {"href", ""}});
    const size_t cols = head.size() - (pages ? 1 : 0);

    const bool merged = t.place != Place::None && sort.empty();
    std::vector<Item> all;
    std::int64_t total = 0;
    Query q = rows_of(s, child, t.pick(row), true);
    if (merged) {
        // Every child is read once, in order: the free room comes from all of them, the rows from those this viewer sees.
        const std::string col = column_of(t.place);
        const Query everything = rows_of(s, child, t.pick(row), false);
        std::set<std::int64_t> seen;
        const bool all_visible = q.count(s.db) == everything.count(s.db);
        if (!all_visible)
            for (const Json& c : q.select(s.db, "o.id")) seen.insert(c["id"].get<std::int64_t>());
        std::vector<Span> taken;
        for (const Json& c : everything.select(s.db, "o.id, o." + col, "", "ORDER BY o." + col)) {
            const Span sp = span_of(t.place, c);
            const std::int64_t id = c["id"].get<std::int64_t>();
            taken.push_back(sp);
            if (all_visible || seen.contains(id)) all.push_back({sp, id, false});
        }
        for (const Span& f : free_room(s, t, row, taken)) all.push_back({f, 0, true});
        std::ranges::stable_sort(all, [](const Item& a, const Item& b) { return a.s.first != b.s.first ? a.s.first < b.s.first : a.s.last > b.s.last; });
        total = std::int64_t(all.size());
    } else {
        if (!sort.empty()) q.order(sort);  // a column sort, as the list does it
        total = q.count(s.db);
    }
    const std::int64_t pages_n = std::max<std::int64_t>(1, (total + size - 1) / size);
    const std::int64_t page = number_arg(v.arg("page"), 1, 1, pages_n);
    const std::int64_t from = (page - 1) * size;

    std::vector<Item> shown;
    if (merged) {
        for (std::int64_t i = from; i < std::min(total, from + size); ++i) shown.push_back(all[size_t(i)]);
    } else {
        for (const Json& c : q.rows(s.db, size, from)) shown.push_back({span_of(t.place, c), Store::id(child, c).get<std::int64_t>(), false});
    }

    std::vector<Json> ids;
    for (const Item& it : shown)
        if (!it.free) ids.push_back(it.id);
    const std::map<std::string, Json> cells = cells_of(v, child, ids);

    Json rows = Json::array();
    for (const Item& it : shown) {
        Json line = Json::array();
        if (it.free) {
            const auto [text, href] = free_label(s, t, row, it.s, may_add);
            line.push_back(href.empty() ? Json{{"kind", "text"}, {"text", text}} : Json{{"kind", "link"}, {"text", text}, {"href", href}});
            for (size_t i = 1; i < cols; ++i) line.push_back({{"kind", "text"}, {"text", ""}});
            if (pages) line.push_back({{"kind", "text"}, {"text", ""}});
            rows.push_back({{"id", nullptr}, {"cells", line}, {"depth", 0}, {"free", true}});
            continue;
        }
        const auto found = cells.find(std::to_string(it.id));
        if (found == cells.end()) continue;  // gone since it was listed
        line = found->second;
        if (pages) line.push_back(row_actions(v, child, it.id));
        rows.push_back({{"id", it.id}, {"cells", line}, {"depth", 0}, {"free", false}});
    }

    const auto at = [&](std::int64_t p) { return tab + "?" + (sort.empty() ? "" : "sort=" + url_encode(sort) + "&") + "page=" + std::to_string(p); };
    Json out{{"head", head}, {"rows", rows}, {"total", total}, {"page", page}, {"pages", pages_n}, {"embedded", false}, {"selectable", false},
            {"first", total ? from + 1 : 0}, {"last", std::min(total, from + size)}, {"previous", page > 1 ? at(page - 1) : std::string()},
            {"next", page < pages_n ? at(page + 1) : std::string()}, {"all", ""}, {"label", std::string(child.model->label_plural)}};
    out.update(table_look(v.store));
    return out;
}

// The part of the space in use, as NetBox counts it for utilization, and the parts used and free, in order.
struct Space {
    double percent;
    std::vector<Span> whole, used;
    bool many = false;  // too many parts to read and draw: the map shows used and free by the percentage
};

// Rows of a child for one owner: more than the map can draw as parts.
bool too_many(Store& s, const Entry& child, const Pick& pick) { return rows_of(s, child, pick, false).count(s.db) > 2000; }

Space space_of(Store& s, const Entry& e, const Json& row) {
    Space out{0, {}, {}};
    if (e.key == "ipam.vlangroup") {
        const Entry& vlan = s.cat.at("ipam.vlan");
        const Pick pick{{"group_id = ?1", {row["id"]}}, {}};
        std::int64_t total = 0;
        for (const Json& r : Json::parse(row["vid_ranges"].get<std::string>())) {
            out.whole.push_back({Number(r[0].get<int>()), Number(r[1].get<int>())});
            total += r[1].get<std::int64_t>() - r[0].get<std::int64_t>() + 1;
        }
        out.used = spans_of(s, vlan, pick, Place::Vid);
        const std::int64_t count = rows_of(s, vlan, pick, false).count(s.db);
        out.percent = total ? std::round(double(count) * 10000.0 / double(total)) / 100 : 0;
        return out;
    }
    if (e.key == "ipam.iprange") {
        out.whole.push_back(range_span(row));
        out.percent = range_used(s.db, row);
        if (row["mark_utilized"] == 1) out.used = out.whole;
        else if ((out.many = too_many(s, s.cat.at("ipam.ipaddress"), range_ips(row)))) return out;
        else out.used = spans_of(s, s.cat.at("ipam.ipaddress"), range_ips(row), Place::Address);
        return out;
    }
    out.whole.push_back(prefix_span(row["prefix"]));
    if (e.key == "ipam.aggregate") {
        out.percent = aggregate_used(s.db, row);
        if ((out.many = too_many(s, s.cat.at("ipam.prefix"), aggregate_prefixes(row)))) return out;
        out.used = spans_of(s, s.cat.at("ipam.prefix"), aggregate_prefixes(row), Place::Prefix);
        return out;
    }
    out.percent = prefix_used(s.db, row);
    if (row["mark_utilized"] == 1) out.used = out.whole;
    else if (row["status"] == "container") {
        const Pick pick{prefixes_in(row, true), {}};
        out.many = too_many(s, s.cat.at("ipam.prefix"), pick);
        if (!out.many) out.used = spans_of(s, s.cat.at("ipam.prefix"), pick, Place::Prefix);
    }
    else {
        out.many = too_many(s, s.cat.at("ipam.ipaddress"), prefix_ips(row));
        if (out.many) return out;
        out.used = spans_of(s, s.cat.at("ipam.ipaddress"), prefix_ips(row), Place::Address);
        for (const Span& m : marked_ranges(s.db, row, "mark_utilized")) out.used.push_back(m);
        join(out.used);
    }
    return out;
}

// The page's bar and map: used and free parts in proportion, one part per run; far too many runs show as two parts.
Json space_data(Store& s, const Entry& e, const Json& row) {
    const Space sp = space_of(s, e, row);
    if (sp.many) return {{"percent", std::format("{:.2f}", sp.percent)}, {"fill", sp.percent}, {"parts", Json::array({{{"kind", "used"}, {"width", sp.percent}}, {{"kind", "free"}, {"width", 100 - sp.percent}}})}};
    double all = 0;
    for (const Span& w : sp.whole) all += double(w.last - w.first + 1);
    std::vector<std::pair<bool, double>> parts;  // used, share in percent
    std::vector<Span> used = sp.used;
    join(used);
    for (const Span& w : sp.whole) {
        Number cur = w.first;
        bool done = false;
        const auto add = [&](bool taken, Span x) { parts.emplace_back(taken, double(x.last - x.first + 1) / all * 100); };
        for (const Span& f : gaps(w, used)) {
            if (f.first > cur) add(true, {cur, f.first - 1});
            add(false, f);
            if ((done = f.last >= w.last)) break;
            cur = f.last + 1;
        }
        if (!done && cur <= w.last) add(true, {cur, w.last});
    }
    Json map = Json::array();
    if (parts.size() > 300) {
        double taken = 0, free = 0;
        for (const auto& [is_used, share] : parts) (is_used ? taken : free) += share;
        parts = {{true, taken}, {false, free}};
    }
    for (const auto& [is_used, share] : parts) map.push_back({{"kind", is_used ? "used" : "free"}, {"width", share}});
    const std::string percent = std::format("{:.2f}", sp.percent);
    return {{"percent", percent}, {"fill", sp.percent}, {"parts", map}};
}

}  // namespace

void tabs_object(Visit& v, const Entry& e, const Json& row, Extras& extra) {
    Store& s = v.store;
    const Json id = Store::id(e, row);
    std::vector<std::pair<int, Json>> mine;
    for (const Tab& t : tabs_table) {
        if (t.owner != e.key) continue;
        const Entry& child = s.cat.at(std::string(t.child));
        if (!s.viewer.can("view", child)) continue;
        const std::int64_t n = rows_of(s, child, t.pick(row), true).count(s.db);
        if (t.hide && n == 0) continue;
        mine.emplace_back(t.weight, Json{{"label", std::string(t.label)}, {"href", href(e, id) + std::string(t.path)}, {"count", n}});
    }
    std::ranges::stable_sort(mine, {}, &std::pair<int, Json>::first);
    for (const auto& entry : mine) extra.tabs.push_back(entry.second);
    if (e.key == "ipam.prefix" || e.key == "ipam.iprange" || e.key == "ipam.aggregate" || e.key == "ipam.vlangroup")
        extra.top.push_back(v.text("_space.html", space_data(s, e, row)));
    if (e.key == "dcim.interface" || e.key == "virtualization.vminterface") interface_extras(v, e, row, extra);
}

bool tabs_page(Visit& v) {
    const std::string& p = v.req.path;
    if (v.posted) return false;
    for (const Tab& t : tabs_table) {
        const std::string path(t.path);
        if (!p.ends_with("/" + path)) continue;
        const auto [list, text] = split_id(p.substr(0, p.size() - path.size()));
        const Entry* owner = v.store.cat.by_list_path(list);
        if (!owner || !all_digits(text) || owner->key != t.owner) continue;
        const Entry& child = v.store.cat.at(std::string(t.child));
        if (!v.store.viewer.can("view", child)) return v.not_allowed(), true;
        const Json id = std::stoll(text);
        const Json row = v.store.allowed(*owner, id);
        if (row.is_null()) return v.not_found(), true;
        v.data["error"] = "";
        v.data["selectable"] = false;
        v.data["table"] = listing(v, t, row, child, p);
        v.data["table"]["selectable"] = true;  // free rows have no tick box (_table.html)
        // "Select all" sends the list's own filter only where that filter gives exactly these rows; elsewhere it stays hidden.
        const std::string filter = t.owner == "ipam.vlangroup" ? "group_id=" + text : t.owner == "ipam.vlan" ? "vlan_id=" + text : "";
        v.data["bulk_actions"] = bulk_actions(v, child);
        v.data["bulk_filter"] = filter;
        v.data["bulk_page_only"] = filter.empty();
        if (v.partial) return v.render(200, "_table.html"), true;
        object_header(v, *owner, row, p);
        const bool addable = editable(child) && v.store.viewer.can("add", child);
        const std::string vrf = vrf_part(row);
        const std::string params = t.add == "group" ? "group=" + text : t.add == "vrf" && !vrf.empty() ? vrf.substr(1) : "";
        v.data["add"] = addable ? child.list_path + "add/?" + params + (params.empty() ? "" : "&") + "return_url=" + url_encode(p) : "";
        v.data["add_label"] = "Add " + std::string(child.model->label);
        v.show(200, "component_tab.html", std::string(t.label));
        return true;
    }
    return false;
}

bool ipam_page(Visit& v) { return assign_page(v) || tabs_page(v); }

}  // namespace nbx
