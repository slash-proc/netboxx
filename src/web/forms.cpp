#include "web/forms.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <regex>
#include <set>

#include "core/serialize.hpp"

namespace nbx {
namespace {

using Values = std::vector<std::string>;  // a field as the browser posts it

struct Item {
    std::string name, label{}, help{};
    std::string kind{};    // what it looks like, see _field.html
    std::string read{};    // how its text becomes JSON
    std::string to{};      // the type to pick from
    std::string type_name{}, id_name{};  // of a generic pair
    Json def = Json::object(), custom{};  // the serializer field, or the custom field's row
    const Field* field = nullptr;
    bool required = false, wide = false, many = false;
    Json options = Json::array();  // [[value, label], ...]
    Json filters = Json::object();
    std::string suggest{};
};

Json choices(std::initializer_list<std::pair<const char*, const char*>> list) {  // a braced Json list of pairs would become an object
    Json out = Json::array();
    for (const auto& [value, label] : list) out.push_back(Json::array({value, label}));
    return out;
}

struct Section { std::string title; std::vector<Item> items; };

// --- text ---

std::string text_of(const Json& v) {
    if (v.is_null()) return "";
    if (v.is_string()) return v;
    if (v.is_number_float()) {
        std::string s = v.dump();
        return s.ends_with(".0") ? s.substr(0, s.size() - 2) : s;
    }
    return v.is_object() && v.contains("value") ? text_of(v["value"]) : v.dump();
}

std::string trim(const std::string& s) {
    const auto a = s.find_first_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

Values split(const std::string& s, const char* at) {
    Values out;
    for (size_t from = 0; from <= s.size();) {
        const size_t to = std::min(s.find_first_of(at, from), s.size());
        if (std::string part = trim(s.substr(from, to - from)); !part.empty()) out.push_back(part);
        from = to + 1;
    }
    return out;
}

std::string title_case(std::string s) {
    static const std::set<std::string> upper{"id", "ip", "vlan", "vrf", "asn", "rd", "mac", "url", "vm", "cid", "mtu", "oob", "lag", "rir", "poe", "ssid", "vpn", "vdc", "vid", "json", "wwn", "a", "b"};
    std::string out;
    for (const std::string& word : split(s, "_ ")) {
        std::string w = word;
        if (upper.contains(w)) std::ranges::transform(w, w.begin(), [](unsigned char c) { return char(std::toupper(c)); });
        else if (out.empty()) w[0] = char(std::toupper(static_cast<unsigned char>(w[0])));
        out += (out.empty() ? "" : " ") + w;
    }
    return out;
}

std::string without_tags(const std::string& html) {
    std::string out;
    bool inside = false;
    for (char c : html) {
        if (c == '<') inside = true;
        else if (c == '>') inside = false;
        else if (!inside) out += c;
    }
    for (const auto& [from, to] : {std::pair{"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&#x27;", "'"}, {"&nbsp;", " "}, {"&amp;", "&"}})
        for (size_t at; (at = out.find(from)) != std::string::npos;) out.replace(at, std::strlen(from), to);
    return trim(out);
}

bool digits(const std::string& s) { return !s.empty() && s.size() < 19 && std::ranges::all_of(s, [](unsigned char c) { return std::isdigit(c); }); }

// [[1, 10], [20, 20]] <-> "1-10, 20"
std::string ranges_text(const Json& ranges) {
    std::string out;
    for (const Json& r : ranges) out += (out.empty() ? "" : ", ") + r[0].dump() + (r[0] == r[1] ? "" : "-" + r[1].dump());
    return out;
}
Json ranges_of(const std::string& text) {
    static const std::regex form(R"((\d{1,9})(?:\s*-\s*(\d{1,9}))?)");
    Json out = Json::array();
    for (const std::string& part : split(text, ",\n")) {
        std::smatch m;
        if (!std::regex_match(part, m, form)) throw std::invalid_argument("Enter numbers and ranges, such as 1-10, 20.");
        const std::int64_t a = std::stoll(m[1]), b = m[2].matched ? std::stoll(m[2]) : a;
        out.push_back({a, b});
    }
    return out;
}
std::string numbers_text(const Json& numbers) {  // consecutive numbers become a range
    Json ranges = Json::array();
    for (const Json& n : numbers) {
        if (!ranges.empty() && ranges.back()[1].get<std::int64_t>() + 1 == n.get<std::int64_t>()) ranges.back()[1] = n;
        else ranges.push_back({n, n});
    }
    return ranges_text(ranges);
}

std::string escaped(std::string s) {
    for (size_t at = 0; (at = s.find(':', at)) != std::string::npos; at += 2) s.insert(at, "\\");
    return s;
}
std::pair<std::string, std::string> pair_of(const std::string& line) {  // "value:label"; "\:" is a plain colon
    std::string left;
    for (size_t i = 0; i < line.size(); ++i) {
        if (line[i] == '\\' && i + 1 < line.size() && line[i + 1] == ':') left += ':', ++i;
        else if (line[i] == ':') return {trim(left), trim(line.substr(i + 1))};
        else left += line[i];
    }
    return {trim(left), ""};
}

// --- the fields of a form ---

const Json& form_spec(const Entry& e) {
    static const Json none = {{"fields", Json::object()}, {"fieldsets", Json::array()}};
    return e.spec->contains("form") && (*e.spec)["form"].is_object() ? (*e.spec)["form"] : none;
}

bool skipped(const Entry& e, const std::string& name, bool adding) {
    static const std::set<std::string> always{"users.token.pepper_id", "users.token.last_used", "users.user.date_joined", "users.user.last_login", "extras.journalentry.created_by",
                                              "ipam.service.protocol", "ipam.service.ports", "ipam.servicetemplate.protocol", "ipam.servicetemplate.ports",  // "port mappings" cover these
                                              "dcim.interface.primary_mac_address", "virtualization.vminterface.primary_mac_address",                       // and "MAC address" this
                                              "extras.savedfilter.user", "extras.tableconfig.user"};
    static const std::set<std::string> later{"primary_ip4", "primary_ip6", "oob_ip", "master"};  // nothing to choose from until it exists
    return always.contains(e.key + "." + name) || (adding && later.contains(name) && e.key != "dcim.virtualchassis") || (!adding && e.key == "users.token" && (name == "user" || name == "version")) ||
           (!adding && e.key == "dcim.module" && (name == "replicate_components" || name == "adopt_components"));
}

std::string type_label(const Catalog& cat, const std::string& key) {
    const Entry* t = cat.find(key);
    return t ? title_case(std::string(t->model->label)) : key;
}

Json type_options(const Catalog& cat, const Entry& e, const Json& def) {
    static const std::map<std::string, Json> known{{"ipam.fhrpgroupassignment", {"dcim.interface", "virtualization.vminterface"}},
                                                   {"vpn.l2vpntermination", {"ipam.vlan", "dcim.interface", "virtualization.vminterface"}},
                                                   {"vpn.tunneltermination", {"dcim.interface", "virtualization.vminterface"}}};
    Json keys = Json::array(), out = Json::array();
    if (const auto it = known.find(e.key); it != known.end()) keys = it->second;
    else if (def.contains("types")) keys = def["types"];
    else
        for (const auto& [key, t] : cat.entries())
            if (!t.list_path.empty() && (e.key != "tenancy.contactassignment" || std::ranges::contains(t.model->features, "ContactsMixin") || std::ranges::contains(t.spec->value("features", Json::array()), Json("contacts")))) keys.push_back(key);
    for (const Json& k : keys)
        if (cat.find(k.get<std::string>())) out.push_back({k, type_label(cat, k)});
    std::sort(out.begin(), out.end(), [](const Json& a, const Json& b) { return a[1] < b[1]; });
    return out;
}

Json cable_types(const Catalog& cat) {
    Json out = Json::array();
    for (const auto& [name, fits] : cat.root()["cable_compatibility"].items())
        for (const char* app : {"dcim.", "circuits."})
            if (const Entry* t = cat.find(app + name)) out.push_back({t->key, type_label(cat, t->key)});
    return out;
}

void set_kind(const Catalog& cat, const Entry& e, Item& i) {
    const std::string cls = i.def["class"], child = i.def.value("child", ""), &name = i.name;
    const Field* f = i.field;
    if (i.def.contains("to")) i.to = i.def["to"];
    else if (f && !f->target.empty()) i.to = f->target;
    if (i.def.contains("choices")) i.options = i.def["choices"];
    const auto is = [&](const char* kind, const char* read, bool wide = false) { i.kind = kind, i.read = read, i.wide = wide; };
    if (child == "GenericObjectSerializer") is("ends", "ends", true), i.many = true, i.options = cable_types(cat);
    else if (child.ends_with("MappingSerializer")) is("mappings", "mappings", true);
    else if (child == "IntegerRangeSerializer") is("text", "ranges");
    else if (child == "ContentTypeField") is("checks", "strings", true), i.options = type_options(cat, e, i.def);
    else if (child == "ChoiceField" && cls == "ListField") is("checks", "strings", true);
    else if (cls == "DictField") is("area", "dict", true), i.options = Json::array();
    else if (e.key == "users.objectpermission" && name == "actions") is("checks", "strings"), i.options = choices({{"view", "View"}, {"add", "Add"}, {"change", "Change"}, {"delete", "Delete"}});
    else if (child == "ListField") is("area", "pairs", true);
    else if (cls == "ListField" && child == "IntegerField") is("text", "numbers");
    else if (cls == "ListField" || cls == "PortMappingsField") is("text", "list");
    else if (child == "SlugRelatedField") is("pick", "slugs", true), i.many = true, i.to = "extras.tag";
    else if (i.def.value("many", false)) is("pick", "ids", true), i.many = true;
    else if (!i.to.empty()) is("pick", "id");
    else if (cls == "ContentTypeField") is("select", "text"), i.options = type_options(cat, e, i.def);
    else if (cls == "ChoiceField" || cls == "PlainChoiceField") is("select", "text");
    else if (cls == "BooleanField") is("check", "bool");
    else if (cls == "JSONField" || cls == "AttributesField") is("code", "json", true);
    else if (cls == "DateTimeField") is("moment", "moment");
    else if (cls == "DateField") is("date", "text");
    else if (cls == "IntegerField" || cls == "BigIntegerField" || cls == "DecimalField") is("number", "text");
    else if (cls == "TimeZoneSerializerField") is("text", "text"), i.suggest = "zones";
    else if (name == "password" && e.key == "users.user") is("password", "text");
    else if (name == "color" && i.def.value("max_length", 0) == 6) is("colour", "colour");
    else if (f && f->django_type == "TextField") is(name == "template_code" || name == "body_template" || name == "additional_headers" || name == "link_text" || name == "link_url" ? "code" : "area", "text", true);
    else is("text", "text");
}

// "$site" in the spec's query_params means the value of that field; the page fills it in.
Json filters_of(const Json& params) {
    Json out = Json::object();
    if (params.is_object())
        for (const auto& [k, v] : params.items()) out[k] = v.is_array() ? v : Json::array({v});
    return out;
}

std::vector<Item> custom_items(Store& s, const Entry& e) {
    std::vector<Item> out;
    for (const Json& f : s.db.query("SELECT * FROM extras_customfield WHERE status = 'active' AND ui_editable = 'yes' AND id IN (SELECT customfield_id FROM extras_customfield_object_types WHERE contenttype_id = ?1) ORDER BY group_name, weight, name", {e.content_type})) {
        const std::string type = f["type"], plain = f["name"];
        Item i{.name = "cf_" + plain, .label = f["label"] != "" && f["label"].is_string() ? f["label"].get<std::string>() : title_case(plain), .help = text_of(f["description"]), .custom = f, .required = f["required"] == 1};
        const auto is = [&](const char* kind, const char* read, bool wide = false) { i.kind = kind, i.read = read, i.wide = wide; };
        if (type == "longtext") is("area", "text", true);
        else if (type == "integer" || type == "decimal") is("number", "number");
        else if (type == "boolean") is("select", "json"), i.options = choices({{"true", "Yes"}, {"false", "No"}});
        else if (type == "date") is("date", "text");
        else if (type == "datetime") is("moment", "moment");
        else if (type == "json") is("code", "json", true);
        else if (type == "select" || type == "multiselect") {
            const Json set = s.get(s.cat.at("extras.customfieldchoiceset"), f["choice_set_id"]);
            if (set.is_object() && set["extra_choices"].is_string()) i.options = Json::parse(set["extra_choices"].get<std::string>());
            const bool listed = set.is_object() && !(set["base_choices"].is_string() && set["base_choices"] != "");  // we do not carry the built-in lists
            if (!listed) i.options = Json::array();
            if (type == "select") is(listed ? "select" : "text", "text");
            else is(listed ? "checks" : "text", listed ? "strings" : "list", listed);
        } else if (type == "object" || type == "multiobject") {
            i.many = type == "multiobject";
            is("pick", i.many ? "ids" : "id", i.many);
            const Entry* t = s.cat.by_content_type(f["related_object_type_id"]);
            if (!t) continue;
            i.to = t->key;
            if (f["related_object_filter"].is_string()) i.filters = filters_of(Json::parse(f["related_object_filter"].get<std::string>()));
        } else is("text", "text");
        out.push_back(std::move(i));
    }
    return out;
}

std::vector<Section> sections_of(Store& s, const Entry& e, const Json& row) {
    const Json &spec = form_spec(e), &fields = spec["fields"];
    std::vector<Item> all;
    const Json shape = with_form_fields(e, s.cat.serializer(e.serializer));
    const auto named = [&](const std::string& n) { return std::ranges::any_of(shape, [&](const Json& d) { return d["name"] == n && !d.value("read_only", false); }); };
    bool custom = false;
    for (const Json& def : shape) {
        const std::string name = def["name"], cls = def["class"];
        if (cls == "CustomFieldsDataField") custom = true;
        if (def.value("read_only", false) || cls == "CustomFieldsDataField" || cls == "ImageField" || skipped(e, name, row.is_null())) continue;
        if (name.ends_with("_id") && named(name.substr(0, name.size() - 3) + "_type")) continue;  // shown with its type
        Item i{.name = name, .def = def, .field = find_field(*e.model, def["source"].get<std::string>()), .required = def.value("required", false)};
        if (const std::string base = name.ends_with("_type") ? name.substr(0, name.size() - 5) : ""; !base.empty() && cls == "ContentTypeField" && named(base + "_id")) {
            i.name = base, i.type_name = name, i.id_name = base + "_id", i.kind = i.read = "typed", i.wide = true, i.options = type_options(s.cat, e, def);
            std::string what = base;
            for (const char* cut : {"assigned_", "_object"})
                if (const auto at = what.find(cut); at != std::string::npos && what.size() > std::strlen(cut)) what.erase(at, std::strlen(cut));
            i.label = title_case(what);
        } else {
            set_kind(s.cat, e, i);
            const Json known = fields.value(name, Json::object());
            i.label = known.contains("label") && known["label"].is_string() && known["label"] != "" ? known["label"].get<std::string>() : name.ends_with("_terminations") ? title_case(name.substr(0, 1) + " side") : title_case(name);
            if (known.contains("help") && known["help"].is_string() && name != "comments") i.help = without_tags(known["help"]);
            if (known.contains("query_params")) i.filters = filters_of(known["query_params"]);
            if (name == "comments") i.wide = true, i.kind = "area";
            if (i.read == "ends") i.required = true;
            if (e.key == "users.objectpermission" && name == "actions") i.label = "Allowed to", i.help = "";
            if (i.read == "pairs") i.help = "One per line, as value:label";
            if (i.read == "dict") i.help = "One per line, as value:colour";
            if (i.read == "ranges" || i.read == "numbers") i.help = "Such as 1-10, 20";
            if (cls == "PortMappingsField") i.help = "Such as tcp/80, udp/53";
            if (i.kind == "password" && !row.is_null()) i.help = "Leave empty to keep the current one";
            if (!row.is_null() && (name.starts_with("primary_ip") || name == "oob_ip"))
                i.filters = {{e.key == "virtualization.virtualmachine" ? "virtual_machine_id" : "device_id", {(e.key == "dcim.virtualdevicecontext" ? row["device_id"] : Store::id(e, row)).dump()}}};
            if (!row.is_null() && name == "master") i.filters = {{"virtual_chassis_id", {Store::id(e, row).dump()}}};
            if (i.kind == "mappings") {
                const bool sample = e.key.ends_with("template"), front = e.key.contains("front");
                i.to = std::string("dcim.") + (front ? "rearport" : "frontport") + (sample ? "template" : "");
                i.filters = sample ? Json{{"device_type_id", {"$device_type"}}, {"module_type_id", {"$module_type"}}} : Json{{"device_id", {"$device"}}};
            }
        }
        all.push_back(std::move(i));
    }

    std::vector<Section> out;
    const auto take = [&](Section& into, const std::string& name) {
        const auto at = std::ranges::find(all, name, &Item::name);
        if (at == all.end() || name == "comments") return false;
        into.items.push_back(std::move(*at));
        all.erase(at);
        return true;
    };
    const auto take_pair = [&](Section& into) {
        const auto at = std::ranges::find(all, "typed", &Item::kind);
        if (at != all.end()) take(into, std::string(at->name));
    };
    const auto place = [&](auto&& self, Section& into, const Json& item) -> void {
        if (item.is_string()) {
            const std::string name = item;
            if (!take(into, name) && fields.contains(name) && fields[name].value("class", "") == "GenericObjectChoiceField") take_pair(into);
            return;
        }
        const std::string group = item.value("group", "");
        if (group == "ObjectAttribute") return take_pair(into);
        if (group == "M2MAddRemoveFields") return void(take(into, item["name"]));
        const size_t before = into.items.size();
        for (const Json& x : item["items"]) self(self, into, x);
        if (group == "TabbedGroups" && into.items.size() == before) take_pair(into);
    };
    for (const Json& set : spec["fieldsets"]) {
        Section x{set["name"].is_string() ? set["name"].get<std::string>() : "", {}};
        for (const Json& item : set["items"]) place(place, x, item);
        if (!x.items.empty()) out.push_back(std::move(x));
    }
    if (custom)
        for (Item& i : custom_items(s, e)) {
            const std::string title = i.custom["group_name"].is_string() && i.custom["group_name"] != "" ? i.custom["group_name"].get<std::string>() : "Custom fields";
            if (out.empty() || out.back().title != title) out.push_back({title, {}});
            out.back().items.push_back(std::move(i));
        }
    Section rest{out.empty() ? "" : "More", {}}, comments;
    for (Item& i : all) (i.name == "comments" ? comments : rest).items.push_back(std::move(i));
    if (!rest.items.empty()) out.push_back(std::move(rest));
    if (!comments.items.empty()) out.push_back(std::move(comments));
    if (!out.empty() && (out[0].title == title_case(std::string(e.model->label)) || std::ranges::equal(out[0].title, e.model->label, [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); }))) out[0].title = "";
    return out;
}

// --- values ---

std::string mapping_part(const Item& i, int n) {  // names of its three columns
    const std::string far = i.name.substr(0, i.name.size() - 1);  // rear_ports -> rear_port
    return n == 0 ? "position" : n == 1 ? far : far + "_position";
}

Values as_posted(Store& s, const Item& i, const Json& v) {  // a REST value as the form shows it
    if (i.kind == "check") return {v == true || v == 1 ? "on" : ""};
    if (v.is_null()) return i.many || i.kind == "checks" || i.kind == "mappings" ? Values{} : Values{""};
    const auto id = [](const Json& x) { return text_of(x.is_object() ? x["id"] : x); };
    Values out;
    if (i.read == "id") return {id(v)};
    if (i.read == "ids") {
        for (const Json& x : v) out.push_back(id(x));
        return out;
    }
    if (i.read == "slugs") {
        for (const Json& x : v) out.push_back(text_of(s.db.scalar("SELECT id FROM extras_tag WHERE slug = ?1", {x})));
        return out;
    }
    if (i.read == "ends") {
        for (const Json& x : v) out.push_back(x["object_type"].get<std::string>() + ":" + x["object_id"].dump());
        return out;
    }
    if (i.read == "mappings") {
        for (const Json& x : v)
            for (int n : {0, 1, 2}) out.push_back(id(x[mapping_part(i, n)]));
        return out;
    }
    if (i.read == "strings") {
        for (const Json& x : v) out.push_back(text_of(x));
        return out;
    }
    if (i.read == "ranges") return {ranges_text(v)};
    if (i.read == "numbers") return {numbers_text(v)};
    if (i.read == "json") return {v.is_structured() && v.empty() && i.custom.is_null() && !i.def.value("required", false) ? "" : v.dump(v.is_structured() ? 2 : -1, ' ', false, Json::error_handler_t::replace)};
    if (i.read == "moment") return {text_of(v).substr(0, 16)};
    std::string text;
    if (i.read == "list")
        for (const Json& x : v) text += (text.empty() ? "" : ", ") + text_of(x);
    else if (i.read == "pairs")
        for (const Json& x : v) text += (text.empty() ? "" : "\n") + escaped(text_of(x[0])) + ":" + text_of(x[1]);
    else if (i.read == "dict")
        for (const auto& [k, x] : v.items()) text += (text.empty() ? "" : "\n") + escaped(k) + ":" + text_of(x);
    else text = text_of(v);
    return {text};
}

Values current(Store& s, const Entry& e, const Item& i, const Json& row, const Json& shown) {
    if (i.kind == "password") return {""};
    if (row.is_null()) {  // what an empty object starts with
        if (!i.custom.is_null()) return as_posted(s, i, i.custom["default"].is_string() ? Json::parse(i.custom["default"].get<std::string>()) : Json());
        if (i.kind == "typed") return {"", ""};
        Json v;
        if (!i.field && i.def.contains("default") && i.def["default"].is_primitive()) v = i.def["default"];  // such as creating a module's parts
        else if (e.key == "dcim.powerfeed" && (i.name == "voltage" || i.name == "amperage" || i.name == "max_utilization")) v = s.config.at(i.name == "voltage" ? "POWERFEED_DEFAULT_VOLTAGE" : i.name == "amperage" ? "POWERFEED_DEFAULT_AMPERAGE" : "POWERFEED_DEFAULT_MAX_UTILIZATION");
        else if (i.field && i.field->target.empty() && !i.field->default_json.empty() && i.read != "ids") {
            const std::string column(i.field->column);
            v = Store::value(*i.field, Writer(s, {s.viewer, "", ""}).blank(e).row[column]);
        }
        return as_posted(s, i, v);
    }
    if (!i.custom.is_null()) {
        const Json data = Json::parse(row["custom_field_data"].get<std::string>());
        return as_posted(s, i, data.value(i.custom["name"].get<std::string>(), Json()));
    }
    if (i.kind == "typed") return {text_of(shown.value(i.type_name, Json())), text_of(shown.value(i.id_name, Json()))};
    return as_posted(s, i, shown.value(i.name, Json()));
}

std::optional<Values> posted_values(const Item& i, const Query::Args& args) {
    const auto all = [&](const std::string& name) {
        std::optional<Values> out;
        for (const auto& [k, v] : args)
            if (k == name) {
                if (!out) out.emplace();
                std::string text = v;
                std::erase(text, '\r');
                out->push_back(text);
            }
        return out;
    };
    const auto one = [](const std::optional<Values>& v) { return v ? v->back() : std::string(); };
    if (i.kind == "typed") {
        const auto type = all(i.type_name), id = all(i.id_name);
        return type || id ? std::optional(Values{one(type), one(id)}) : std::nullopt;
    }
    if (i.kind == "mappings") {
        std::optional<Values> parts[3];
        for (int n : {0, 1, 2}) parts[n] = all(i.name + "." + mapping_part(i, n));
        if (!parts[0]) return {};
        Values out;
        for (size_t r = 0; r < parts[0]->size(); ++r) {
            const auto at = [&](int n) { return parts[n] && r < parts[n]->size() ? trim((*parts[n])[r]) : std::string(); };
            if (at(1).empty()) continue;  // a row is what it leads to
            for (int n : {0, 1, 2}) out.push_back(at(n).empty() ? "1" : at(n));
        }
        return out;
    }
    auto v = all(i.name);
    if (!v) return v;
    if (i.many || i.kind == "checks") {
        std::erase(*v, "");  // there is always an empty one, to tell "none" from "not asked"
        return v;
    }
    return Values{v->back()};
}

bool blank(const Values& v) { return std::ranges::all_of(v, [](const std::string& x) { return x.empty(); }); }
bool same_values(const Item& i, Values a, Values b) {
    for (Values* v : {&a, &b}) for (std::string& x : *v) std::erase(x, '\r');  // browsers have their own line breaks
    if (i.many || i.kind == "checks") std::ranges::sort(a), std::ranges::sort(b);
    if (i.kind == "colour") for (Values* v : {&a, &b}) for (std::string& x : *v) x = trim(x);
    return a == b;
}

// Throws std::invalid_argument with a message for the field.
Json parsed(Store& s, const Item& i, const Values& v) {
    const std::string text = v.empty() ? "" : v[0];
    const auto number = [](const std::string& t) { return digits(t) ? Json(std::stoll(t)) : Json(t); };
    if (i.read == "bool") return text == "on" || text == "true" || text == "1";
    Json out = Json::array();
    if (i.read == "ids") {
        for (const auto& x : v) out.push_back(number(x));
        return out;
    }
    if (i.read == "slugs") {
        for (const auto& x : v) out.push_back(text_of(s.get(s.cat.at("extras.tag"), digits(x) ? std::stoll(x) : 0).value("slug", Json(x))));
        return out;
    }
    if (i.read == "ends") {
        for (const auto& x : v) {
            const auto colon = x.find(':');
            if (colon == std::string::npos) throw std::invalid_argument("Choose an object.");
            out.push_back({{"object_type", x.substr(0, colon)}, {"object_id", number(x.substr(colon + 1))}});
        }
        return out;
    }
    if (i.read == "mappings") {
        for (size_t r = 0; r + 2 < v.size(); r += 3) {
            Json x = Json::object();
            for (int n : {0, 1, 2}) x[mapping_part(i, n)] = number(v[r + size_t(n)]);
            out.push_back(x);
        }
        return out;
    }
    if (i.read == "strings") {
        for (const auto& x : v) out.push_back(x);
        return out;
    }
    if (blank(v)) {
        if (i.read == "ranges" || i.read == "numbers" || i.read == "list" || i.read == "pairs") return Json::array();
        if (i.read == "dict") return Json::object();
        if (i.read == "json" && i.custom.is_null() && !i.def.value("null", false)) return i.def.value("required", false) ? Json() : Json::object();
        const std::string cls = i.def.value("class", "");
        const bool string = i.custom.is_null() && !i.def.value("null", false) && i.read != "id" && i.kind != "number" && i.kind != "date" && i.kind != "moment";
        return string ? Json("") : Json();
    }
    if (i.read == "id") return number(text);
    if (i.read == "ranges") return ranges_of(text);
    if (i.read == "numbers") {
        for (const Json& r : ranges_of(text)) {
            if (r[1].get<std::int64_t>() - r[0].get<std::int64_t>() > 65535) throw std::invalid_argument("This range is too long.");
            for (std::int64_t n = r[0]; n <= r[1].get<std::int64_t>(); ++n) out.push_back(n);
        }
        return out;
    }
    if (i.read == "list") {
        for (const auto& x : split(text, ",\n")) out.push_back(x);
        return out;
    }
    if (i.read == "pairs") {
        for (const auto& line : split(text, "\n")) {
            const auto [value, label] = pair_of(line);
            out.push_back({value, label.empty() ? value : label});
        }
        return out;
    }
    if (i.read == "dict") {
        Json map = Json::object();
        for (const auto& line : split(text, "\n")) {
            const auto [value, x] = pair_of(line);
            map[value] = x;
        }
        return map;
    }
    if (i.read == "json") {
        Json j = Json::parse(text, nullptr, false);
        if (j.is_discarded()) throw std::invalid_argument("Enter valid JSON.");
        return j;
    }
    if (i.read == "number") {
        const std::string t = trim(text);
        static const std::regex whole(R"([+-]?\d{1,18})"), decimal(R"([+-]?(\d+(\.\d*)?|\.\d+))");
        if (std::regex_match(t, whole)) return std::stoll(t);
        return i.custom["type"] == "decimal" && std::regex_match(t, decimal) ? Json(std::stod(t)) : Json(t);
    }
    if (i.read == "colour") {
        std::string hex = trim(text);
        if (hex.starts_with('#')) hex.erase(0, 1);
        std::ranges::transform(hex, hex.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return hex;
    }
    return text;
}

// --- errors ---

std::string flat(const Json& v) {
    if (v.is_string()) return v;
    std::string out;
    if (v.is_structured())
        for (const auto& [k, x] : v.items()) {
            const std::string part = flat(x);
            if (!part.empty() && !out.contains(part)) out += (out.empty() ? "" : " ") + part;
        }
    return out;
}

bool concerns(const Item& i, const std::string& key) {
    return key == i.name || key == i.type_name || key == i.id_name || (i.kind == "mappings" && (key == "mappings" || key == "rear_port_position" || key == "front_port_position" || key == "rear_port"));
}

std::string change_stamp(const Json& row) { return !row.is_null() && row.contains("last_updated") ? text_of(row["last_updated"]) : ""; }

// Parts share names, so they are shown with what they belong to: "sw1 › eth0".
std::string owner_of(Store& s, const Entry& e, const Json& row) {
    for (const char* f : {"device", "virtual_machine"})
        if (find_field(*e.model, "name") && find_field(*e.model, f) && e.key != "virtualization.virtualmachine")
            if (const std::string d = s.display(e, row, f); !d.empty()) return d;
    return "";
}
std::string full_name(Store& s, const Entry& e, const Json& row) {
    const std::string owner = owner_of(s, e, row);
    return owner.empty() ? s.display(e, row) : owner + " › " + s.display(e, row);
}

Json chosen(Store& s, const std::string& key, const std::string& id, bool typed) {
    const Entry* t = s.cat.find(key);
    const Json row = t && digits(id) ? s.allowed(*t, std::stoll(id)) : Json();
    return {{"value", typed ? key + ":" + id : id}, {"text", row.is_null() ? "#" + id : full_name(s, *t, row)}};
}

Json picker(const Item& i, const std::string& name, const std::string& id, const std::string& to, const std::string& type_from, const Json& chips) {
    return {{"name", name}, {"id", id}, {"to", to}, {"type_from", type_from}, {"many", i.many}, {"typed", i.kind == "ends"}, {"label", i.label}, {"filters", i.filters.empty() ? "" : i.filters.dump()}, {"chosen", chips},
            {"value", i.many || chips.empty() ? Json("") : chips[0]["value"]}, {"required", i.required}, {"describe", ""}};
}

Json rendered(Store& s, const Entry& e, const Item& i, const Values& v, const std::string& error) {
    const std::string id = "f-" + i.name, first = v.empty() ? "" : v[0];
    Json out{{"name", i.name}, {"id", id}, {"label", i.label}, {"help", i.help}, {"required", i.required}, {"error", error}, {"kind", i.kind}, {"value", first}, {"options", Json::array()},
             {"wide", i.wide}, {"rows", 3}, {"empty", !i.required || first.empty()}, {"list", i.suggest}, {"picker", nullptr}, {"mappings", Json::array()}, {"slug_from", ""}};
    std::string describe;
    if (!i.help.empty()) describe = id + "-help";
    if (!error.empty()) describe += (describe.empty() ? "" : " ") + id + "-error";
    out["describe"] = describe;
    const auto options = [&](const Values& on) {
        Json list = Json::array();
        std::set<std::string> known;
        for (const Json& o : i.options) {
            const std::string value = text_of(o[0]);
            known.insert(value);
            list.push_back({{"value", value}, {"label", text_of(o[1])}, {"on", std::ranges::contains(on, value)}});
        }
        for (const std::string& x : on)  // keep what we do not know
            if (!x.empty() && known.insert(x).second) list.push_back({{"value", x}, {"label", x}, {"on", true}});
        return list;
    };
    if (i.kind == "select" || i.kind == "checks") out["options"] = options(v);
    if (i.kind == "text" && first.contains('\n')) out["kind"] = "area", out["wide"] = true;
    if (out["kind"] == "area" || i.kind == "code") out["rows"] = std::clamp<long>(std::ranges::count(first, '\n') + 2, i.name == "comments" || i.kind == "code" ? 4 : 2, 20);
    if (i.def.value("class", "") == "SlugField") out["slug_from"] = find_field(*e.model, "name") ? "f-name" : "f-model";
    if (i.kind == "pick") {
        Json chips = Json::array();
        for (const std::string& x : v)
            if (!x.empty()) chips.push_back(chosen(s, i.to, x, false));
        out["picker"] = picker(i, i.name, id, i.to, "", chips);
    }
    if (i.kind == "typed") {
        out["options"] = options({first});
        Json chips = Json::array();
        if (!v[1].empty()) chips.push_back(chosen(s, first, v[1], false));
        out["picker"] = picker(i, i.id_name, id, "", id + "-type", chips);
        out["type_name"] = i.type_name;
    }
    if (i.kind == "ends") {
        Json chips = Json::array();
        std::string type;
        for (const std::string& x : v) {
            const auto colon = x.find(':');
            if (colon == std::string::npos) continue;
            type = x.substr(0, colon);
            chips.push_back(chosen(s, type, x.substr(colon + 1), true));
        }
        out["type_name"] = i.name + ".type";
        out["options"] = options({type});
        out["picker"] = picker(i, i.name, id, "", id + "-type", chips);
    }
    if (i.kind == "mappings") {
        Item one = i;
        one.many = false, one.required = false;
        const std::string far = mapping_part(i, 1);
        out["parts"] = {i.name + ".position", i.name + "." + far, i.name + "." + far + "_position"};
        out["far"] = title_case(far);
        for (size_t r = 0; r <= v.size(); r += 3) {  // one empty row to add another
            const bool more = r + 2 < v.size();
            Json chips = Json::array();
            if (more && !v[r + 1].empty()) chips.push_back(chosen(s, i.to, v[r + 1], false));
            out["mappings"].push_back({{"position", more ? v[r] : ""}, {"far_position", more ? v[r + 2] : ""}, {"picker", picker(one, i.name + "." + far, id + "-" + std::to_string(r / 3), i.to, "", chips)}});
        }
    }
    if (!out["picker"].is_null()) out["picker"]["describe"] = describe;
    return out;
}

Json zones() {
    static const Json all = [] {
        Json out = Json::array();
        try {
            for (const auto& z : std::chrono::get_tzdb().zones)
                if (z.name().contains('/') && !z.name().starts_with("Etc/")) out.push_back(z.name());
        } catch (const std::exception&) {}  // no time zone data: type it
        return out;
    }();
    return all;
}

}  // namespace

bool editable(const Entry& e) { return e.serializer >= 0 && !e.list_path.empty() && rules_for(e.key).refusal.empty(); }

Json stored_values(Store& s, const Entry& e, const Json& row) {
    Json out = Serializer(s, "").full(e, row);
    if (e.key == "extras.eventrule") out["action_data"] = row["action_data"].is_string() ? Json::parse(row["action_data"].get<std::string>()) : Json();
    return out;
}

Json form_page(Store& s, const Entry& e, const Json& row, const Query::Args& given, const Json& errors) {
    const bool adding = row.is_null();
    const std::string path = e.list_path + (adding ? "" : Store::id(e, row).dump() + "/");
    const Json shown = adding ? Json::object() : stored_values(s, e, row);
    Json sections = Json::array(), top = Json::array();
    std::set<std::string> used;
    bool has_zones = false;
    for (const Section& x : sections_of(s, e, row)) {
        Json items = Json::array();
        for (const Item& i : x.items) {
            std::string error;
            if (errors.is_object())
                for (const auto& [k, v] : errors.items()) {
                    if (i.custom.is_null() ? concerns(i, k) : (k == all_fields || k == "custom_fields") && flat(v).contains("'" + i.custom["name"].get<std::string>() + "'")) {
                        const std::string text = flat(v);
                        // "Invalid value for custom field 'x': why" is shown beside x
                        const auto why = i.custom.is_null() ? std::string::npos : text.find("': ");
                        error += (error.empty() ? "" : " ") + (why == std::string::npos ? text : text.substr(why + 3));
                        used.insert(k);
                    }
                }
            auto v = posted_values(i, given);
            Values values = v ? *v : current(s, e, i, row, shown);
            if (i.kind == "password") values = {""};
            Json field = rendered(s, e, i, values, error);
            if (i.kind == "ends")  // a preset type without an object
                for (const auto& [k, type] : given)
                    if (k == i.name + ".type")
                        for (Json& o : field["options"])
                            if (o["value"] == type && field["picker"]["chosen"].empty()) o["on"] = true;
            if (!adding) field["slug_from"] = "";
            has_zones |= !i.suggest.empty();
            items.push_back(std::move(field));
        }
        sections.push_back({{"title", x.title}, {"items", items}});
    }
    if (errors.is_object())
        for (const auto& [k, v] : errors.items())
            if (!used.contains(k)) top.push_back((k == all_fields || k == "detail" || k == "non_field_errors" ? "" : title_case(k) + ": ") + flat(v));
    std::string message;
    for (const auto& [k, v] : given)
        if (k == "changelog_message") message = v;
    const std::string label(e.model->label);
    return {{"title", adding ? "Add " + label : s.display(e, row)}, {"adding", adding}, {"action", path + (adding ? "add/" : "edit/")}, {"cancel", path}, {"list", e.list_path}, {"plural", title_case(std::string(e.model->label_plural))},
            {"sections", sections}, {"errors", top}, {"seen", change_stamp(row)}, {"message", message}, {"logged", e.spec->contains("features") && std::ranges::contains((*e.spec)["features"], Json("change_logging"))},
            {"zones", has_zones ? zones() : Json::array()}};
}

Json form_input(Store& s, const Entry& e, const Json& row, const Query::Args& posted) {
    const bool adding = row.is_null();
    const Json shown = adding ? Json::object() : stored_values(s, e, row);
    Json out = Json::object(), errors = Json::object(), custom = Json::object();
    for (const auto& [k, v] : posted) {
        if (k == "_seen" && !v.empty() && !adding && v != change_stamp(row)) refuse("Someone else changed this while you were editing. Save again to keep your version.");
        if (k == "changelog_message" && !v.empty()) out[k] = v;
    }
    const bool reason = !out.empty();
    for (const Section& x : sections_of(s, e, row))
        for (const Item& i : x.items) {
            const auto given = posted_values(i, posted);
            if (!given) continue;
            const bool untouched = same_values(i, *given, current(s, e, i, row, shown));
            if (!adding && untouched) continue;
            if (adding && untouched && blank(*given) && i.kind != "check" && i.custom.is_null()) continue;  // left empty: the default applies
            try {
                if (i.kind == "typed") {
                    out[i.type_name] = (*given)[0].empty() ? Json() : Json((*given)[0]);
                    out[i.id_name] = (*given)[1].empty() || (*given)[0].empty() ? Json() : digits((*given)[1]) ? Json(std::stoll((*given)[1])) : Json((*given)[1]);
                    if (!(*given)[0].empty() && (*given)[1].empty()) throw std::invalid_argument("Choose an object.");
                } else (i.custom.is_null() ? out[i.name] : custom[i.custom["name"].get<std::string>()]) = parsed(s, i, *given);
            } catch (const std::invalid_argument& why) {
                errors[i.name] = {why.what()};
            }
        }
    if (!errors.empty()) throw Rejected(400, errors);
    if (!custom.empty()) out["custom_fields"] = custom;
    if (adding && (e.key == "extras.savedfilter" || e.key == "extras.tableconfig") && s.viewer.id) out["user"] = s.viewer.id;
    if (!adding && reason && out.size() == 1) out.clear();  // a reason for no change
    return out;
}

Json picks(Store& s, const std::string& key, const Query::Args& args) {
    constexpr int most = 20;
    const Entry* e = s.cat.find(key);
    if (!e || !s.viewer.can("view", *e)) return {{"items", Json::array()}, {"more", false}};
    std::map<std::string, Query::Args> filters;
    std::string text;
    for (const auto& a : args)
        if (a.first == "q") text = trim(a.second);
        else filters[a.first].push_back(a);
    Query query = s.visible(*e);
    for (const auto& [name, same] : filters) {
        try {
            Query(s.cat, *e).filter(same);  // skip those we cannot apply
        } catch (const BadRequest&) { continue; }
        query.filter(same);
    }
    // Parts are found by the name of what they belong to as well: "sw1 eth0".
    const auto has = [&](const char* f) { return find_field(*e->model, f) != nullptr; };
    const char* owner = has("name") ? has("device") ? "SELECT name FROM dcim_device WHERE id = o.device_id" : has("virtual_machine") ? "SELECT name FROM virtualization_virtualmachine WHERE id = o.virtual_machine_id" : nullptr : nullptr;
    if (!text.empty()) {
        if (owner)
            for (const std::string& word : split(text, " ")) {
                std::string like;
                for (char c : word) like += (c == '%' || c == '_' || c == '\\' ? std::string("\\") : "") + c;
                query.where(std::format("coalesce(({}), '') || ' ' || o.name LIKE {} ESCAPE '\\'", owner, query.param("%" + like + "%")));
            }
        else query.filter({{"q", text}});
    }
    Json items = Json::array();
    const auto rows = query.rows(s.db, most + 1);
    for (const Json& r : rows) {
        if (items.size() == most) break;
        std::string note = owner_of(s, *e, r);
        for (const char* f : {"circuit", "device_type", "module_type", "site", "group"})
            if (note.empty() && has(f)) note = s.display(*e, r, f);
        if (note.empty() && r.contains("description")) note = text_of(r["description"]);
        items.push_back({{"value", Store::id(*e, r).dump()}, {"text", s.display(*e, r)}, {"chip", full_name(s, *e, r)}, {"note", note}});
    }
    return {{"items", items}, {"more", rows.size() > most}};
}

Json delete_page(Store& s, const Entry& e, const Json& row) {
    const std::string path = e.list_path + Store::id(e, row).dump() + "/";
    Json out{{"title", s.display(e, row)}, {"type", e.model->label}, {"action", path + "delete/"}, {"cancel", path}, {"list", e.list_path}, {"plural", title_case(std::string(e.model->label_plural))}, {"refusal", ""}, {"groups", Json::array()}, {"total", 0},
             {"logged", e.spec->contains("features") && std::ranges::contains((*e.spec)["features"], Json("change_logging"))}};
    const std::string request = "preview-" + random_text(20);
    Transaction rehearsal(s.db);  // never committed
    try {
        Writer(s, {s.viewer, request, ""}).remove(e, Store::id(e, row));
        std::int64_t total = 0;
        for (const Json& g : s.db.query("SELECT changed_object_type_id AS type, count(*) AS n FROM core_objectchange WHERE request_id = ?1 AND action = 'delete' AND NOT (changed_object_type_id = ?2 AND changed_object_id = ?3) GROUP BY 1 ORDER BY 2 DESC", {request, e.content_type, Store::id(e, row)})) {
            Json names = Json::array();
            for (const Json& n : s.db.query("SELECT object_repr FROM core_objectchange WHERE request_id = ?1 AND action = 'delete' AND changed_object_type_id = ?2 AND NOT (changed_object_type_id = ?3 AND changed_object_id = ?4) ORDER BY object_repr COLLATE natural_sort LIMIT 5", {request, g["type"], e.content_type, Store::id(e, row)}))
                names.push_back(n["object_repr"]);
            const Entry* t = s.cat.by_content_type(g["type"]);
            const std::int64_t n = g["n"];
            total += n;
            out["groups"].push_back({{"label", !t ? "Other" : n == 1 ? title_case(std::string(t->model->label)) : title_case(std::string(t->model->label_plural))}, {"count", n}, {"names", names}, {"more", n > std::int64_t(names.size())}});
        }
        out["total"] = total;
    } catch (const Rejected& why) {
        out["refusal"] = flat(why.body);
        out["groups"] = Json::array();
    }
    s.forget();
    return out;
}

}  // namespace nbx
