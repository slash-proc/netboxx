// The filter panel of a list: the fields of NetBox's filter form of the type (spec/filter_forms.json) and its custom
// fields, with the values from the address. A value that is not valid says so beside its field.
#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <set>
#include <stdexcept>

#include "plugins/describe.hpp"
#include "web/view.hpp"

namespace nbx {
namespace {

// The filter forms of every list (spec/filter_forms.json), read once.
const Json& filter_forms(const std::string& root) {
    static const Json all = [&] {
        std::ifstream in(root + "/spec/filter_forms.json");
        if (!in) throw std::runtime_error("cannot read spec/filter_forms.json");
        Json forms = Json::parse(in)["models"];
        add_plugin_filter_forms(forms);
        return forms;
    }();
    return all;
}

// Parameters that steer the list rather than filter it.
bool control(const std::string& name) { return name == "q" || name == "page" || name == "sort" || name == "per_page" || name == "embed" || name == "exclude" || name == "panel"; }

std::string text_of(const Json& j) { return j.is_string() ? j.get<std::string>() : j.dump(); }

bool digits(const std::string& s) { return !s.empty() && std::ranges::all_of(s, [](unsigned char c) { return std::isdigit(c); }); }

bool number(const std::string& s) {
    double d;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), d);
    return r.ec == std::errc() && r.ptr == s.data() + s.size();
}

// YYYY-MM-DD; with time also a T or a space and HH:MM.
bool date(const std::string& s, bool with_time) {
    if (s.size() < 10) return false;
    for (size_t i = 0; i < 10; ++i)
        if ((i == 4 || i == 7) ? s[i] != '-' : !std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    if (!with_time) return s.size() == 10;
    return s.size() == 16 && (s[10] == 'T' || s[10] == ' ') && s[13] == ':' && std::isdigit(static_cast<unsigned char>(s[11])) && std::isdigit(static_cast<unsigned char>(s[15]));
}

Json option(const std::string& value, const std::string& label, bool on) { return {{"value", value}, {"label", label}, {"on", on}}; }

// Options of a yes/no field: Any, Yes, No, as NetBox sends them.
Json yes_no(const std::vector<std::string>& vals) {
    const std::string first = vals.empty() ? "" : vals[0];
    return Json::array({option("", "Any", first.empty()), option("True", "Yes", first == "True"), option("False", "No", first == "False")});
}

// One field of the panel, shaped for _filter_panel.html. kind: pick, checks, select, number, text, date or moment.
Json control_of(const std::string& name, const std::string& kind, const std::string& label, const std::string& help, const std::vector<std::string>& vals) {
    return {{"name", name}, {"id", "fp-" + name}, {"kind", kind}, {"label", label}, {"help", help}, {"error", ""},
            {"value", vals.empty() ? "" : vals[0]}, {"options", Json::array()}, {"picker", nullptr}};
}

// The message for the first value that the field does not take, or "".
std::string wrong_value(const std::string& kind, const std::vector<std::string>& vals, const Json& options) {
    for (const std::string& v : vals) {
        if (kind == "number" && !number(v)) return "Enter a number.";
        if (kind == "date" && !date(v, false)) return "Enter a date.";
        if (kind == "datetime" && !date(v, true)) return "Enter a date and time.";
        if ((kind == "choice" || kind == "yesno") && !std::ranges::any_of(options, [&](const Json& o) { return o["value"] == v; })) return "Select a valid choice.";
    }
    return "";
}

}  // namespace

// The panel of the list e, for the address args. open: a value is not valid, so the panel shows its messages.
Json View::filter_panel(const Entry& e, const Query::Args& args, const std::string& root) {
    const Json& all = filter_forms(root);
    const Json form = all.contains(e.key) ? all[e.key] : Json::object();
    std::vector<std::string> names;  // the filters in the address
    for (const auto& [k, v] : args)
        if (!control(k) && !v.empty() && !std::ranges::contains(names, k)) names.push_back(k);
    const auto values = [&](const std::string& name) {
        std::vector<std::string> out;
        for (const auto& [k, v] : args)
            if (k == name && !v.empty()) out.push_back(v);
        return out;
    };
    // Only the fields the list takes: NetBox's form can offer one its filter set does not have.
    const Json& filters = e.spec->value("filters", Json::array());
    const auto known = [&](const std::string& name) { return std::ranges::any_of(filters, [&](const Json& f) { return f[0] == name; }); };
    const auto takes = [&](const std::string& name) {
        for (const char* end : {"_after", "_before"})  // the two ends of one filter
            if (name.ends_with(end) && known(name.substr(0, name.size() - std::string_view(end).size()))) return true;
        return name == "filter_id" || known(name);
    };  // filter_id: saved filters, see Query::with_saved
    int wrong = 0;
    Json groups = Json::array();
    std::set<std::string> placed;
    Json sets = form.value("fieldsets", Json::array());
    if (sets.empty() && form.contains("fields")) {  // a form without groups: all its fields
        Json all_items = Json::array();
        for (const auto& [name, def] : form["fields"].items()) all_items.push_back(name);
        sets.push_back({{"name", nullptr}, {"items", all_items}});
    }
    for (const Json& set : sets) {
        Json fields = Json::array();
        for (const Json& item : set["items"]) {
            std::string name = item.get<std::string>();
            const std::string given = name;
            // NetBox's own form names a filter here that its list does not know, so choosing one changes nothing there.
            if (name == "proposal_id") name = e.key == "vpn.ikepolicy" ? "ike_proposal_id" : "ipsec_proposal_id";
            if (name == "q" || !form["fields"].contains(given) || !takes(name) || !placed.insert(name).second) continue;
            Json def = form["fields"][given];
            if (name == "ipsec_proposal_id") def["to"] = "vpn.ipsecproposal";  // there it even offers the IKE ones
            const std::string kind = def["kind"], label = def["label"], help = def.value("help", "");
            const std::vector<std::string> vals = values(name);
            Json c;
            if (kind == "object") {  // the picker of objects, with the chosen ones
                c = control_of(name, "pick", label, help, vals);
                Json chips = Json::array(), filters = Json::object();
                for (const std::string& v : vals) {
                    if (!digits(v)) {
                        c["error"] = "Select a valid choice.";
                        continue;
                    }
                    const Entry* to = s_.cat.find(def["to"].get<std::string>());
                    const Json row = to ? s_.allowed(*to, std::stoll(v)) : Json();
                    chips.push_back({{"value", v}, {"text", row.is_null() ? "#" + v : s_.display(*to, row)}});
                }
                if (def.contains("query_params"))
                    for (const auto& [k, x] : def["query_params"].items()) filters[k] = Json::array({x});
                c["picker"] = {{"name", name}, {"id", c["id"]}, {"to", def["to"]}, {"type_from", ""}, {"many", true}, {"typed", false}, {"label", label},
                               {"filters", filters.empty() ? "" : filters.dump()}, {"chosen", chips}, {"value", ""}, {"required", false}, {"describe", ""}, {"quick", ""}, {"placeholder", "Search"}};
            } else if (kind == "tag") {  // tags are filtered by slug: a tick list of the tags the viewer may see
                c = control_of(name, "checks", label, help, vals);
                for (const Json& r : s_.visible(s_.cat.at("extras.tag")).select(s_.db, "o.\"slug\" AS v, o.\"name\" AS n", "", "ORDER BY 2 LIMIT 500")) {
                    const std::string slug = r["v"].get<std::string>();
                    c["options"].push_back(option(slug, r["n"].get<std::string>(), std::ranges::contains(vals, slug)));
                }
            } else if (kind == "choice" || kind == "yesno") {
                c = control_of(name, kind == "choice" && def.value("many", false) ? "checks" : "select", label, help, vals);
                if (kind == "yesno") c["options"] = yes_no(vals);
                else {
                    for (const Json& ch : def.value("choices", Json::array()))
                        c["options"].push_back(option(text_of(ch[0]), text_of(ch[1]), std::ranges::contains(vals, text_of(ch[0]))));
                    if (c["kind"] == "select") c["options"].insert(c["options"].begin(), option("", "Any", vals.empty()));
                }
            } else {
                const std::string shown = kind == "datetime" ? "moment" : kind == "date" ? "date" : kind == "number" ? "number" : "text";
                c = control_of(name, shown, label, help, vals);
            }
            if (c["error"] == "") c["error"] = wrong_value(kind, vals, c["options"]);
            if (c["error"] != "") ++wrong;
            fields.push_back(c);
        }
        if (!fields.empty()) groups.push_back({{"name", set["name"].is_null() ? "" : set["name"].get<std::string>()}, {"fields", fields}});
    }
    // Custom fields of the type, as the API filters them: cf_<name>. Disabled filters are left out.
    Json custom = Json::array();
    for (const Json& f : custom_fields(e)) {
        if (f["filter_logic"] == "disabled") continue;
        const std::string name = "cf_" + f["name"].get<std::string>(), type = f["type"].get<std::string>();
        const std::string label = f.value("label", "").empty() ? f["name"].get<std::string>() : f["label"].get<std::string>();
        const std::string kind = type == "boolean" ? "yesno" : type == "integer" || type == "decimal" ? "number" : type == "date" ? "date" : type == "datetime" ? "datetime" : "text";
        const std::vector<std::string> vals = values(name);
        Json c = control_of(name, kind == "yesno" ? "select" : kind == "datetime" ? "moment" : kind == "text" ? "text" : kind, label, "", vals);
        if (kind == "yesno") c["options"] = yes_no(vals);
        if (c["error"] == "") c["error"] = wrong_value(kind, vals, c["options"]);
        if (c["error"] != "") ++wrong;
        custom.push_back(c);
    }
    if (!custom.empty()) groups.push_back({{"name", "Custom fields"}, {"fields", custom}});

    // What the panel keeps of the address (search, sort, page size), the links that clear the filters or save them.
    Json hidden = Json::array();
    Query::Args rest;
    for (const auto& a : args) {
        if ((a.first == "q" || a.first == "sort" || a.first == "per_page") && !a.second.empty()) hidden.push_back({{"name", a.first}, {"value", a.second}});
        if (control(a.first) && a.first != "page" && a.first != "panel") rest.push_back(a);
    }
    Json out{{"list", e.list_path}, {"count", names.size()}, {"wrong", wrong}, {"open", wrong > 0}, {"groups", groups}, {"hidden", hidden},
             {"href", e.list_path + query_string(args, {"page", "panel"}, {{"panel", "filters"}})}, {"clear", e.list_path + query_string(rest, {})}, {"save", ""}};
    const Entry* saved = s_.cat.find("extras.savedfilter");
    if (saved && !std::ranges::contains(names, "filter_id") && s_.viewer.can("add", *saved)) {  // NetBox's save link, with the address as parameters
        const auto dot = e.key.find('.');
        const Json type = s_.db.query("SELECT o.contenttype_ptr_id AS id FROM core_objecttype o JOIN django_content_type c ON c.id = o.contenttype_ptr_id WHERE c.app_label = ?1 AND c.model = ?2", {e.key.substr(0, dot), e.key.substr(dot + 1)});
        Json parameters = Json::object();
        for (const auto& [k, v] : args)
            if (k != "page" && k != "panel") {
                if (!parameters.contains(k)) parameters[k] = Json::array();
                parameters[k].push_back(v);
            }
        if (!type.empty()) out["save"] = saved->list_path + "add/" + query_string({{"object_types", text_of(type[0]["id"])}, {"parameters", parameters.dump()}});
    }
    return out;
}

}  // namespace nbx
