#include "web/many.hpp"

#include "core/preferences.hpp"
#include "web/forms.hpp"
#include "web/parts.hpp"

namespace nbx {
namespace {

constexpr size_t most = 1000;
bool every(const std::string& s, int (*is)(int)) { return !s.empty() && std::ranges::all_of(s, [&](unsigned char c) { return c < 128 && is(c); }); }

// The first [..] that is a range or list: words of letters and digits with , - : or ? between them.
bool find_range(const std::string& s, size_t from, size_t& open, size_t& close) {
    for (open = from; (open = s.find('[', open)) != std::string::npos; ++open) {
        bool word = false, several = false;
        for (close = open + 1; close < s.size(); ++close) {
            const unsigned char c = s[close];
            if (c < 128 && std::isalnum(c)) word = true;
            else if (word && (c == ',' || c == '-' || c == ':' || c == '?')) word = false, several = true;
            else break;
        }
        if (close < s.size() && s[close] == ']' && word && several) return true;
    }
    return false;
}

std::vector<std::string> values_of(const std::string& list, int base) {
    std::vector<std::string> out;
    const auto wrong = [](const std::string& part) { throw std::invalid_argument("Range \"" + part + "\" is invalid."); };
    for (size_t at = 0; at <= list.size();) {
        const size_t end = std::min(list.find(',', at), list.size());
        const std::string part = list.substr(at, end - at);
        at = end + 1;
        const auto dash = part.find('-');
        const std::string a = part.substr(0, dash), b = dash == std::string::npos ? a : part.substr(dash + 1);
        const bool numbers = base == 16 ? every(a, std::isxdigit) && every(b, std::isxdigit) : every(a, std::isdigit) && every(b, std::isdigit);
        if (numbers && (base || dash != std::string::npos)) {
            if (a.size() > 9 || b.size() > 9) wrong(part);
            const long first = std::stol(a, nullptr, base ? base : 10), last = std::stol(b, nullptr, base ? base : 10);
            if (dash != std::string::npos && first >= last) throw std::invalid_argument("Invalid range: Ending value (" + b + ") must be greater than beginning value (" + a + ").");
            if (size_t(last - first) >= most) throw std::invalid_argument("At most 1000 at a time.");
            for (long n = first; n <= last; ++n) out.push_back(base == 16 ? std::format("{:x}", n) : std::to_string(n));
        } else if (base) wrong(part);
        else if (dash == std::string::npos) out.push_back(part);
        else {
            if (a.size() != 1 || b.size() != 1 || a >= b || !((every(a, std::isupper) && every(b, std::isupper)) || (every(a, std::islower) && every(b, std::islower)))) wrong(part);
            for (char c = a[0]; c <= b[0]; ++c) out.push_back(std::string(1, c));
        }
    }
    return out;
}

const std::set<std::string> device_parts{"dcim.consoleport", "dcim.consoleserverport", "dcim.powerport", "dcim.poweroutlet", "dcim.coolingintake", "dcim.coolingoutflow", "dcim.interface", "dcim.rearport", "dcim.devicebay", "dcim.modulebay", "dcim.inventoryitem"};
const std::set<std::string> machine_parts{"virtualization.vminterface", "virtualization.virtualdisk"};

}  // namespace

std::vector<std::string> expand(const std::string& pattern, int base) {
    size_t open, close;
    if (!find_range(pattern, 0, open, close)) return {pattern};
    const auto rest = expand(pattern.substr(close + 1), base);
    std::vector<std::string> out;
    for (const std::string& x : values_of(pattern.substr(open + 1, close - open - 1), base))
        for (const std::string& r : rest) {
            if (out.size() == most) throw std::invalid_argument("At most 1000 at a time.");
            out.push_back(pattern.substr(0, open) + x + r);
        }
    return out;
}

std::vector<std::string> listed_values(const std::string& list, int base) { return values_of(list, base); }

bool comes_in_numbers(const Entry& e) {
    const std::string part = e.key.ends_with("template") ? e.key.substr(0, e.key.size() - 8) : e.key;
    return device_parts.contains(part) || part == "dcim.frontport" || machine_parts.contains(e.key) || e.key == "ipam.ipaddress";
}

std::vector<Json> several(const Entry& e, const Json& input) {
    if (!comes_in_numbers(e)) return {input};
    const std::string main = e.key == "ipam.ipaddress" ? "address" : "name";
    if (!input.contains(main) || !input[main].is_string()) return {input};
    std::vector<Json> out;
    const std::string given = input[main];
    if (given.size() > 200) return {input};  // too long anyway
    for (const std::string& name : {main, std::string("label"), std::string("position"), std::string("channel_id")}) {
        if (!input.contains(name) || !input[name].is_string()) continue;
        std::vector<std::string> values;
        try { values = expand(input[name], main == "address" ? given.contains(':') ? 16 : 10 : 0); } catch (const std::invalid_argument& why) { throw Rejected(400, {{name, {why.what()}}}); }
        if (name == main) out.assign(values.size(), input);
        if (values.size() != 1 && values.size() != out.size()) throw Rejected(400, {{name, {std::format("The provided pattern specifies {} values, but {} are expected.", values.size(), out.size())}}});
        for (size_t i = 0; i < out.size(); ++i) out[i][name] = values[values.size() == 1 ? 0 : i];
    }
    // Front ports share out the rear positions given; a single one stands for where to begin.
    if (const std::string key = input.contains("rear_ports") ? "rear_ports" : ""; out.size() > 1 && !key.empty() && input[key].is_array() && !input[key].empty()) {
        const Json& all = input[key];
        const size_t n = out.size(), each = all.size() / n;
        if (all.size() != 1 && all.size() % n) throw Rejected(400, {{key, {std::format("{} positions cannot be shared by {} ports.", all.size(), n)}}});
        for (size_t i = 0; i < n; ++i) {
            Json mine = Json::array();
            if (all.size() == 1) mine.push_back(all[0]), mine[0]["rear_port_position"] = (all[0].value("rear_port_position", Json()).is_number_integer() ? all[0]["rear_port_position"].get<std::int64_t>() : 1) + std::int64_t(i);
            else for (size_t k = 0; k < each; ++k) mine.push_back(all[i * each + k]), mine[k]["position"] = k + 1;
            out[i][key] = mine;
        }
    }
    return out;
}

// --- Parts for many devices at once, and which columns a list shows ---

namespace {

void add_parts(Visit& v, const Entry& owners) {
    const bool machines = owners.key != "dcim.device";
    std::vector<const Entry*> kinds;
    for (const std::string& key : machines ? machine_parts : device_parts)
        if (const Entry& k = v.store.cat.at(key); editable(k) && v.store.viewer.can("add", k)) kinds.push_back(&k);
    if (kinds.empty()) return v.not_allowed();
    if (!v.posted) return v.go(owners.list_path);
    const Ids ids = chosen_ids(v, owners, "view");
    if (ids.empty()) return v.go(owners.list_path);
    const std::string wanted = v.arg("kind");
    const Entry* kind = nullptr;
    for (const Entry* k : kinds)
        if (k->key == wanted || (!kind && k->key.ends_with("interface"))) kind = k;
    if (!kind) kind = kinds[0];
    const std::string owner = machines ? "virtual_machine" : "device";
    const std::set<std::string> left_out{owner, "module", "parent", "bridge", "lag", "power_port", "primary_mac_address", "component", "installed_device"};
    Query::Args given;
    for (const auto& a : v.args())
        if (!left_out.contains(a.first)) given.push_back(a);
    if (!v.req.has_param("kind")) given.clear();  // those are the filters of the list
    Json errors;
    int status = 200;
    if (v.req.has_param("apply")) {
        Transaction t(v.store.db);
        std::string at;
        try {
            Writer w = v.writer();
            Json input = form_input(v.store, *kind, nullptr, given);
            for (const std::int64_t id : ids) {
                at = v.store.display(owners, v.store.get(owners, id));
                input[owner] = id;
                for (Json one : several(*kind, input)) {
                    const Json ends = take_extras(one);
                    save_extras(w, ends, w.create(*kind, one));
                }
            }
            w.commit(t);
            return v.go(kind->list_path + "?" + (machines ? "virtual_machine_id=" : "device_id=") + [&] { std::string all; for (const auto id : ids) all += (all.empty() ? "" : std::string("&") + (machines ? "virtual_machine_id=" : "device_id=")) + std::to_string(id); return all; }());
        } catch (const Rejected& why) {
            v.store.forget();
            errors = why.body, status = why.status;
            v.data["at"] = at;
        }
    }
    Json page = form_page(v.store, *kind, nullptr, given, errors), sections = Json::array();
    for (Json section : page["sections"]) {
        Json items = Json::array();
        for (const Json& item : section["items"]) if (!left_out.contains(item["name"].get<std::string>()) && item["kind"] != "mappings") items.push_back(item);
        if (!items.empty()) section["items"] = items, sections.push_back(section);
    }
    if (errors.is_null() || !v.data.contains("at")) v.data["at"] = "";
    Json options = Json::array(), hidden = Json::array();
    for (const Entry* k : kinds) options.push_back({{"value", k->key}, {"label", capital(k->model->label_plural)}, {"on", k == kind}});
    for (const std::int64_t id : ids) hidden.push_back({{"name", "pk"}, {"value", std::to_string(id)}});
    v.data["sections"] = sections, v.data["errors"] = page["errors"], v.data["kinds"] = options, v.data["kind"] = kind->key, v.data["hidden"] = hidden, v.data["message"] = page["message"];
    v.data["count"] = ids.size(), v.data["plural"] = std::string(owners.model->label_plural), v.data["list"] = owners.list_path, v.data["action"] = owners.list_path + "add-components/";
    v.show(status, "bulk_components.html", "Add components");
}

void columns(Visit& v, const Entry& e) {
    if (!v.store.viewer.can("view", e)) return v.not_allowed();
    Json all = v.view.columns(e);
    if (v.posted) {
        if (!v.store.viewer.id) return v.not_allowed();
        Json chosen = Json::array();
        for (const auto& [k, x] : v.args())
            if (k == "column" && std::ranges::any_of(all, [&](const Json& c) { return c["name"] == x; }) && std::ranges::find(chosen, Json(x)) == chosen.end()) chosen.push_back(x);
        Transaction t(v.store.db);
        set_preference(v.store, "tables." + table_name(e) + ".columns", v.req.has_param("reset") || chosen.empty() ? Json() : chosen);
        t.commit();
        return v.go(e.list_path);
    }
    v.data["columns"] = all, v.data["list"] = e.list_path, v.data["plural"] = capital(e.model->label_plural);
    v.show(200, "columns.html", "Columns");
}

bool page(Visit& v) {
    const auto [base, last] = split_id(v.req.path);
    if (last != "columns" && last != "add-components") return false;
    const Entry* e = v.store.cat.by_list_path(base);
    if (!e) return false;
    if (last == "columns") return columns(v, *e), true;
    if (e->key != "dcim.device" && e->key != "virtualization.virtualmachine") return false;
    try { add_parts(v, *e); } catch (const BadRequest& why) { v.message(400, "Bad request", why.what()); }
    return true;
}
// The menu that adds parts to a device, a machine or a type of them.
void object(Visit& v, const Entry& e, const Json& row, Extras& x) {
    const std::string owner = e.key == "dcim.device" ? "device" : e.key == "dcim.devicetype" ? "device_type" : e.key == "dcim.moduletype" ? "module_type" : e.key == "virtualization.virtualmachine" ? "virtual_machine" : "";
    if (owner.empty()) return;
    const std::string id = Store::id(e, row).dump(), here = e.list_path + id + "/";
    const bool templates = owner.ends_with("_type");
    Json items = Json::array();
    for (const char* part : {"interface", "consoleport", "consoleserverport", "powerport", "poweroutlet", "rearport", "frontport", "modulebay", "devicebay", "inventoryitem", "coolingintake", "coolingoutflow", "vminterface", "virtualdisk"}) {
        const Entry* k = v.store.cat.find((owner == "virtual_machine" ? "virtualization." : "dcim.") + std::string(part) + (templates ? "template" : ""));
        if (!k || !editable(*k) || !v.store.viewer.can("add", *k) || !find_field(*k->model, owner)) continue;
        std::string tab = k->list_path.substr(k->list_path.rfind('/', k->list_path.size() - 2) + 1);  // the page that lists them
        if (templates) tab.replace(tab.rfind("-templates/"), 11, "s/");
        if (tab == "virtual-disks/") tab = "disks/";
        if (tab == "inventory-items/" && !templates) tab = "inventory/";
        std::string label(k->model->label);
        if (templates) label.resize(label.rfind(' '));
        items.push_back({{"label", capital(label)}, {"href", k->list_path + "add/?" + owner + "=" + id + "&return_url=" + url_encode(here + tab)}, {"blank", false}});
    }
    if (!items.empty()) x.actions.push_back({{"label", "Add"}, {"items", items}});
}
void list(Visit& v, const Entry& e, Extras& x) {
    if (v.store.viewer.id) x.actions.push_back({{"label", "Columns"}, {"href", e.list_path + "columns/"}});
}

}  // namespace

extern const Part many_part;
const Part many_part{.page = page, .object = object, .list = list};

}  // namespace nbx
