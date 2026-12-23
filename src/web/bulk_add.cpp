// Bulk create: many prefixes, addresses or VLANs from one pattern (10.0.0.[1-20]/24, VLAN IDs 100,200-210).
// All of them are made in one transaction; the first value that fails undoes all, and its messages name the value.
#include <format>

#include "web/forms.hpp"
#include "web/many.hpp"
#include "web/parts.hpp"

namespace nbx {
namespace {

constexpr std::int64_t vid_min = 1, vid_max = 4094;  // as the VLAN form takes them

// The field a pattern gives values to; empty for the types without bulk create.
std::string field_of(const Entry& e) {
    if (e.key == "ipam.prefix") return "prefix";
    if (e.key == "ipam.ipaddress") return "address";
    if (e.key == "ipam.vlan") return "vid";
    return "";
}

// The values a pattern names. A refusal of the pattern itself is keyed "pattern".
std::vector<std::string> values_of(const Entry& e, const std::string& pattern) {
    if (pattern.empty()) throw Rejected(400, {{"pattern", {"This field is required."}}});
    try {
        if (e.key != "ipam.vlan") return expand(pattern, pattern.contains(':') ? 16 : 10);
        std::vector<std::string> out = listed_values(pattern, 0);
        for (const std::string& x : out) {
            if (x.empty() || x.size() > 9 || !std::ranges::all_of(x, [](unsigned char c) { return std::isdigit(c); }))
                throw Rejected(400, {{"pattern", {"Enter a whole number."}}});
            if (const auto n = std::stoll(x); n < vid_min || n > vid_max)
                throw Rejected(400, {{"pattern", {std::format("Ensure this value is {} {}.", n < vid_min ? "greater than or equal to" : "less than or equal to", n < vid_min ? vid_min : vid_max)}}});
        }
        return out;
    } catch (const std::invalid_argument& why) {
        throw Rejected(400, {{"pattern", {why.what()}}});
    }
}

// The name of a field as the page shows it, for the messages of a value.
std::string label_of(const Json& page, const std::string& name) {
    for (const Json& section : page["sections"])
        for (const Json& item : section["items"])
            if (item["name"] == name) return item["label"].get<std::string>();
    return name;
}

// The page with the pattern in place of the field it fills, and the messages of the values that failed.
Json page_of(Visit& v, const Entry& e, const Query::Args& given, const std::string& field, const std::string& pattern, const Json& errors, const std::string& pattern_error) {
    Json page = form_page(v.store, e, nullptr, given, errors);
    for (Json& section : page["sections"])
        for (Json& item : section["items"])
            if (item["name"] == field) {
                // the pattern takes the place of the field, with its label and its help
                item["name"] = "pattern";
                item["kind"] = "text";
                item["options"] = Json::array();
                item["value"] = pattern;
                item["required"] = true;
                item["label"] = e.key == "ipam.vlan" ? "VLAN IDs" : "Pattern";
                item["help"] = e.key == "ipam.vlan" ? "Enter VLAN IDs and ranges separated by commas. Example: 100,200-210,3100-3299" : e.key == "ipam.ipaddress" ? "Use brackets for ranges, e.g. 192.0.2.[1-10]/24" : "Use brackets for ranges, e.g. 10.0.[1-20].0/24";
                item["error"] = pattern_error;
            }
    page["adding"] = false;  // the one button is Create
    page["action"] = e.list_path + "bulk-add/";
    page["cancel"] = e.list_path;
    page["title"] = "Bulk create " + std::string(e.model->label_plural);
    return page;
}

void add(Visit& v, const Entry& e) {
    const std::string field = field_of(e);
    std::string pattern;
    Query::Args given;  // the other fields of the form, as posted or preset in the address
    for (const auto& [name, value] : v.args()) {
        if (name == "pattern") pattern = value;
        else if (name != field) given.push_back({name, value});
    }
    Json errors;  // the messages of values that failed, by the page's own names
    std::string pattern_error;
    int status = 200;
    if (v.posted) {
        Transaction t(v.store.db);
        std::string value;
        try {
            const std::vector<std::string> values = values_of(e, pattern);
            Writer w = v.writer();
            const Json input = form_input(v.store, e, nullptr, given);
            for (const std::string& x : values) {
                value = x;
                Json one = input;
                one[field] = e.key == "ipam.vlan" ? Json(std::stoll(x)) : Json(x);
                if (e.key == "ipam.vlan" && one.contains("name") && one["name"].is_string()) {  // {vid} in the name is this value
                    std::string name = one["name"];
                    for (size_t at; (at = name.find("{vid}")) != std::string::npos;) name.replace(at, 5, x);
                    one["name"] = name;
                }
                const Json ends = take_extras(one);
                save_extras(w, ends, w.create(e, one));
            }
            w.commit(t);
            return v.go(e.list_path);
        } catch (const Rejected& why) {
            v.store.forget();
            status = why.status;
            // the pattern's own messages sit on the pattern; the others are named with their value
            const Json labels = form_page(v.store, e, nullptr, given, Json());
            Json named = Json::array();
            if (why.body.is_object())
                for (const auto& [name, messages] : why.body.items())
                    for (const Json& m : messages.is_array() ? messages : Json::array({messages})) {
                        if (name == "pattern" || name == field) pattern_error = m.get<std::string>();
                        else {
                            const std::string where = name == "non_field_errors" || name == "__all__" || name == "detail" ? "General" : label_of(labels, name);
                            named.push_back((value.empty() ? "" : value + ": ") + where + ": " + m.get<std::string>());
                        }
                    }
            errors = {{"non_field_errors", named}};
        }
    }
    Json page = page_of(v, e, given, field, pattern, errors, pattern_error);
    v.data["form"] = page;
    v.show(status, "form.html", page["title"].get<std::string>());
}

bool page(Visit& v) {
    const auto [base, last] = split_id(v.req.path);
    if (last != "bulk-add") return false;
    const Entry* e = v.store.cat.by_list_path(base);
    if (!e || field_of(*e).empty()) return false;
    if (!v.store.viewer.can("add", *e)) return v.not_allowed(), true;
    return add(v, *e), true;
}

void list(Visit& v, const Entry& e, Extras& x) {
    if (!field_of(e).empty() && v.store.viewer.can("add", e)) x.actions.push_back({{"label", "Bulk create"}, {"href", e.list_path + "bulk-add/"}});
}

}  // namespace

extern const Part bulk_add_part;
const Part bulk_add_part{.page = page, .list = list};

}  // namespace nbx
