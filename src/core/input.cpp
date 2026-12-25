// Turns the JSON of a REST request (or of our own forms, which send the same) into stored values, field by field.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <regex>

#include "core/decimal.hpp"
#include "core/ip.hpp"
#include "core/settings.hpp"
#include "core/write.hpp"
#include "extras/value.hpp"

namespace nbx {
namespace {

struct Bad { Json messages; };  // what is wrong with one field
[[noreturn]] void bad(const std::string& message) { throw Bad{Json::array({message})}; }

std::string python_type(const Json& v) {
    return v.is_string() ? "str" : v.is_boolean() ? "bool" : v.is_number_integer() ? "int" : v.is_number() ? "float" : v.is_array() ? "list" : v.is_object() ? "dict" : "NoneType";
}

std::int64_t length(const std::string& s) { return std::ranges::count_if(s, [](char c) { return (c & 0xC0) != 0x80; }); }

std::string trim(const std::string& s) {
    const auto a = s.find_first_not_of(" \t\r\n\f\v");
    return a == std::string::npos ? "" : s.substr(a, s.find_last_not_of(" \t\r\n\f\v") - a + 1);
}

std::optional<std::int64_t> whole(const Json& v) {
    if (v.is_number_unsigned() && v.get<std::uint64_t>() > std::uint64_t(INT64_MAX)) return {};
    if (v.is_number_integer()) return v.get<std::int64_t>();
    if (v.is_number_float() && std::trunc(v.get<double>()) == v.get<double>() && std::abs(v.get<double>()) < 9e15) return std::int64_t(v.get<double>());
    static const std::regex digits(R"([+-]?\d{1,18}(\.0*)?)");
    if (v.is_string())
        if (const std::string t = trim(v); regex_fits(t, digits)) return std::stoll(t);
    return {};
}

void within(const Json& def, const Json& v) {
    if (def.contains("max_value") && v.get<double>() > def["max_value"].get<double>()) bad("Ensure this value is less than or equal to " + def["max_value"].dump() + ".");
    if (def.contains("min_value") && v.get<double>() < def["min_value"].get<double>()) bad("Ensure this value is greater than or equal to " + def["min_value"].dump() + ".");
}

Json text(const Json& def, const Json& v) {
    if (v.is_boolean() || v.is_structured()) bad("Not a valid string.");
    const std::string s = trim(v.is_string() ? v.get<std::string>() : v.dump());
    if (s.empty()) {
        if (!def.value("blank", false)) bad("This field may not be blank.");
        return "";
    }
    if (s.contains('\0')) bad("Null characters are not allowed.");
    Json wrong = Json::array();
    if (def.contains("max_length") && length(s) > def["max_length"].get<std::int64_t>()) wrong.push_back("Ensure this field has no more than " + def["max_length"].dump() + " characters.");
    if (def.contains("min_length") && length(s) < def["min_length"].get<std::int64_t>()) wrong.push_back("Ensure this field has at least " + def["min_length"].dump() + " characters.");
    if (!wrong.empty() && s.size() > 1000) throw Bad{wrong};  // looking closer is not worth it
    const std::string cls = def["class"];
    if (cls == "URLField") {
        static const std::regex url(R"((https?|ftps?)://[^\s/?#]+\S*)", std::regex::icase);
        if (!regex_fits(s, url)) wrong.push_back("Enter a valid URL.");
    } else if (cls == "EmailField") {
        static const std::regex email(R"([^\s@"(),:;<>\[\]\\]+@[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?(\.[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?)+)");
        if (!regex_fits(s, email)) wrong.push_back("Enter a valid email address.");
    } else if (def.contains("patterns")) {
        for (const Json& p : def["patterns"]) {
            std::string pattern = p[0];
            if (pattern.ends_with("\\Z")) pattern.replace(pattern.size() - 2, 2, "$");
            if (!std::regex_search(s, compile_regex(pattern))) wrong.push_back(p[1]);
        }
    }
    if (!wrong.empty()) throw Bad{wrong};
    return s;
}

// DRF's DecimalField, with its messages in its order.
Json decimal(const Json& def, const Json& v) {
    if (v.is_string()) {
        const std::string given = trim(v);
        if (given.empty() && def.value("null", false)) return nullptr;
        if (given.size() > 1000) bad("String value too large.");
    }
    const auto parts = decimal_parts(v);
    if (!parts) bad("A valid number is required.");
    if (def.contains("max_digits") && def.contains("decimal_places")) {
        const std::int64_t digits = def["max_digits"], places = def["decimal_places"], length = parts->length, e = parts->exponent;
        const std::int64_t total = e >= 0 ? length + e : std::max(length, -e), after = e >= 0 ? 0 : -e;
        if (total > digits) bad(std::format("Ensure that there are no more than {} digits in total.", digits));
        if (after > places) bad(std::format("Ensure that there are no more than {} decimal places.", places));
        if (total - after > digits - places) bad(std::format("Ensure that there are no more than {} digits before the decimal point.", digits - places));
    }
    const double d = std::strtod(parts->text.c_str(), nullptr);
    within(def, d);
    return d == std::trunc(d) && std::abs(d) < 9e15 ? Json(std::int64_t(d)) : Json(d);
}

Json moment(const Json& v) {
    static const std::regex form(R"((\d{4})-(\d\d)-(\d\d)[T ](\d\d):(\d\d)(?::(\d\d)(?:\.(\d{1,6})\d*)?)?\s*(Z|[+-]\d\d(?::?\d\d)?)?)");
    std::smatch m;
    const std::string s = v.is_string() ? v.get<std::string>() : "";
    const auto n = [&](int i) { return m[i].matched ? std::stoi(m[i]) : 0; };
    const auto wrong = [] { bad("Datetime has wrong format. Use one of these formats instead: YYYY-MM-DDThh:mm[:ss[.uuuuuu]][+HH:MM|-HH:MM|Z]."); };
    if (!regex_fits(s, m, form)) wrong();
    const std::chrono::year_month_day day{std::chrono::year(n(1)), std::chrono::month(unsigned(n(2))), std::chrono::day(unsigned(n(3)))};
    if (!day.ok() || n(4) > 23 || n(5) > 59 || n(6) > 59) wrong();
    std::string fraction = m[7].matched ? m[7].str() : "";
    fraction.resize(6, '0');
    std::int64_t us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::sys_days(day).time_since_epoch()).count() + ((n(4) * 60LL + n(5)) * 60 + n(6)) * 1000000 + std::stoi(fraction);
    if (const std::string zone = m[8]; zone.size() > 1) {
        const int hours = std::stoi(zone.substr(1, 2)), minutes = zone.size() > 3 ? std::stoi(zone.substr(zone.size() - 2)) : 0;
        us -= (zone[0] == '-' ? -1 : 1) * (hours * 60LL + minutes) * 60 * 1000000;
    } else if (zone.empty()) us = from_local(us);
    return time_text(us);
}

Json date(const Json& v) {
    static const std::regex form(R"((\d{4})-(\d\d)-(\d\d))");
    std::smatch m;
    const std::string s = v.is_string() ? v.get<std::string>() : "";
    if (!regex_fits(s, m, form) || !std::chrono::year_month_day{std::chrono::year(std::stoi(m[1])), std::chrono::month(unsigned(std::stoi(m[2]))), std::chrono::day(unsigned(std::stoi(m[3])))}.ok())
        bad("Date has wrong format. Use one of these formats instead: YYYY-MM-DD.");
    return s;
}

Json boolean(const Json& v) {
    static const std::set<std::string> on{"t", "T", "y", "Y", "yes", "Yes", "YES", "true", "True", "TRUE", "on", "On", "ON", "1"}, off{"f", "F", "n", "N", "no", "No", "NO", "false", "False", "FALSE", "off", "Off", "OFF", "0"};
    if (v.is_boolean()) return v;
    if (v == 1 || (v.is_string() && on.contains(v.get<std::string>()))) return true;
    if (v == 0 || (v.is_string() && off.contains(v.get<std::string>()))) return false;
    bad("Must be a valid boolean.");
}

Json choice(const Json& def, Json v) {
    if (v == "") {
        if (def.value("blank", false)) return v;
        bad("This field may not be blank.");
    }
    const auto known = [&](const Json& x) { return std::ranges::any_of(def["choices"], [&](const Json& c) { return c[0] == x; }); };
    if (def["class"] == "PlainChoiceField") {
        for (const Json& c : def["choices"])
            if (python_text(c[0]) == python_text(v)) return c[0];
        bad("\"" + python_text(v) + "\" is not a valid choice.");
    }
    if (v.is_structured()) bad("Value must be passed directly (e.g. \"foo\": 123); do not use a dictionary or list.");
    if (v.is_string()) {
        std::string low = v;
        std::ranges::transform(low, low.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (low == "true" || low == "false") v = low == "true";
        else if (const auto n = whole(v); n && !low.contains('.')) v = *n;
    }
    if (known(v)) return v;
    bad(python_text(v) + " is not a valid choice.");
}

const Json& list(const Json& def, const Json& v) {
    if (!v.is_array()) bad("Expected a list of items but got type \"" + python_type(v) + "\".");
    if (def.value("not_empty", false) && v.empty()) bad("This list may not be empty.");
    return v;
}

template <class F>
Json each(const Json& items, F&& read) {
    Json out = Json::array(), errors = Json::object();
    for (size_t i = 0; i < items.size(); ++i) {
        try {
            out.push_back(items[i].is_null() ? (bad("This field may not be null."), Json()) : read(items[i]));
        } catch (const Bad& b) { errors[std::to_string(i)] = b.messages; }
    }
    if (!errors.empty()) throw Bad{errors};
    return out;
}

// An object named by id or by {"name": "x", "site": {"slug": "y"}}; the latter only finds what the user may see.
std::optional<std::int64_t> look_up(Store& s, const Entry& e, const Json& attrs, int& matches) {
    Query query = s.visible(e);
    for (const auto& [name, v] : attrs.items()) {
        const Field* f = find_field(*e.model, name == "pk" ? string_view("id") : string_view(name));
        const bool shown = f && e.serializer >= 0 && std::ranges::any_of(s.cat.serializer(e.serializer), [&](const Json& d) { return d["source"] == name && !d.value("write_only", false); });
        if (!shown) return {};
        Json want = v;
        if (!f->target.empty()) {
            if (v.is_object()) {
                const auto id = look_up(s, s.cat.at(f->target), v, matches);
                if (!id) return {};
                want = *id;
            } else if (!v.is_null() && !v.is_number_integer()) return {};
        } else {
            if (v.is_structured()) return {};
            want = to_stored(*f, v);
        }
        query.where("o.\"" + std::string(f->column) + "\" IS " + query.param(want));
    }
    const auto rows = query.rows(s.db, 2);
    matches = int(rows.size());
    return rows.size() == 1 ? std::optional(Store::id(e, rows[0]).get<std::int64_t>()) : std::nullopt;
}

Json resolve(Store& s, const Entry& e, const Json& v) {
    if (v.is_object()) {
        if (v.size() == 1 && (v.begin().key() == "id" || v.begin().key() == "pk")) {
            const auto id = v.begin()->is_boolean() ? std::nullopt : whole(*v.begin());
            if (id && !s.get(e, *id).is_null()) return *id;
            bad("Related object not found using the provided attributes: " + python_text(v));
        }
        int matches = 0;
        if (const auto id = look_up(s, e, v, matches)) return *id;
        bad((matches > 1 ? "Multiple objects match the provided attributes: " : "Related object not found using the provided attributes: ") + python_text(v));
    }
    const auto id = v.is_boolean() ? std::optional<std::int64_t>(v.get<bool>()) : v.is_number_float() ? std::optional(std::int64_t(v.get<double>())) : whole(v);
    if (!id) bad("Related objects must be referenced by numeric ID or by dictionary of attributes. Received an unrecognized value: " + python_text(v));
    if (s.get(e, *id).is_null()) bad("Related object not found using the provided numeric ID: " + std::to_string(*id));
    return *id;
}

Json by_pk(Store& s, const Entry& e, const Json& v) {
    const auto id = v.is_boolean() ? std::nullopt : whole(v);
    if (!id) bad("Incorrect type. Expected pk value, received " + python_type(v) + ".");
    if (s.get(e, *id).is_null()) bad("Invalid pk \"" + python_text(v) + "\" - object does not exist.");
    return *id;
}

Json content_type(Store& s, const Json& def, const Json& v) {
    const std::string name = v.is_string() ? v.get<std::string>() : "";
    if (std::ranges::count(name, '.') != 1) bad("Invalid value. Specify a content type as '<app_label>.<model_name>'.");
    const auto dot = name.find('.');
    const Json id = s.db.scalar("SELECT id FROM django_content_type WHERE app_label = ?1 AND model = ?2", {name.substr(0, dot), name.substr(dot + 1)});
    if (id.is_null() || (def.contains("types") && std::ranges::find(def["types"], v) == def["types"].end())) bad("Invalid content type: " + name);
    return id;
}

Ids ids_of(const Json& list) { return {list.begin(), list.end()}; }

}  // namespace

std::optional<DecimalParts> decimal_parts(const Json& v) {
    std::string s = v.is_string() ? trim(v) : v.is_number_float() ? py::float_text(v.get<double>()) : v.is_number() ? v.dump() : "";
    std::erase(s, '_');  // Python's Decimal passes over them
    size_t at = 0;
    const auto digit = [&] { return at < s.size() && s[at] >= '0' && s[at] <= '9'; };
    const auto sign = [&] { return at < s.size() && (s[at] == '+' || s[at] == '-') ? s[at++] : '+'; };
    DecimalParts out;
    std::int64_t length = 0, fraction = 0, exponent = 0;
    bool any = false, point = false;
    sign();
    for (; digit() || (!point && at < s.size() && s[at] == '.'); ++at) {
        if (s[at] == '.') {
            point = true;
            continue;
        }
        any = true, fraction += point;
        if (s[at] != '0') out.zero = false;
        length += !out.zero;
    }
    if (!any) return {};
    if (at < s.size() && (s[at] == 'e' || s[at] == 'E')) {
        ++at;
        const bool minus = sign() == '-';
        if (!digit()) return {};
        for (; digit(); ++at) {
            if (exponent > 99'999'999'999'999'999) return {};  // beyond Decimal's own limit
            exponent = exponent * 10 + (s[at] - '0');
        }
        if (minus) exponent = -exponent;
    }
    if (at != s.size()) return {};
    out.length = std::max<std::int64_t>(length, 1), out.exponent = exponent - fraction, out.text = std::move(s);
    return out;
}

std::optional<std::string> mac_text(const std::string& given, size_t bytes) {
    std::string hex, out;
    for (unsigned char c : given) {
        if (std::isxdigit(c)) hex += char(std::toupper(c));
        else if (c != ':' && c != '-' && c != '.' && c != ' ') return {};
    }
    if (hex.size() != bytes * 2) return {};
    for (size_t i = 0; i < hex.size(); i += 2) out += (i ? ":" : "") + hex.substr(i, 2);
    return out;
}

Json port_mappings(const Json& given) {
    static const std::set<std::string> protocols{"tcp", "udp", "sctp"};
    Json out = Json::array();
    for (const Json& m : given) {
        const std::string text = python_text(m);
        const auto slash = text.find('/');
        if (slash == std::string::npos || slash + 1 == text.size()) invalid("port_mappings", "Invalid port mapping '" + text + "'. Expected format protocol/port (e.g. tcp/80).");
        const std::string protocol = text.substr(0, slash), port = text.substr(slash + 1);
        std::string low = protocol;
        std::ranges::transform(low, low.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (!protocols.contains(low)) invalid("port_mappings", "Invalid protocol: " + protocol);
        const auto n = whole(Json(port));
        if (!n || port.contains('.')) invalid("port_mappings", "Invalid port number: " + port);
        if (*n < 1 || *n > 65535) invalid("port_mappings", std::format("Port {} is not within the permitted range (1-65535).", *n));
        const std::string normal = low + "/" + std::to_string(*n);
        if (std::ranges::find(out, Json(normal)) != out.end()) invalid("port_mappings", "Duplicate port mapping: " + text);
        out.push_back(normal);
    }
    return out;
}

std::pair<Json, Json> single_protocol(const Json& mappings) {
    Json protocol, ports = Json::array();
    for (const Json& m : mappings) {
        const std::string text = m;
        const auto slash = text.find('/');
        if (protocol.is_null()) protocol = text.substr(0, slash);
        else if (protocol != text.substr(0, slash)) return {nullptr, nullptr};
        ports.push_back(std::stoll(text.substr(slash + 1)));
    }
    std::sort(ports.begin(), ports.end());
    return {protocol, ports};
}

void Writer::parse(Object& o, const Json& input, bool partial) {
    const Entry& e = *o.e;
    if (!input.is_object()) invalid(all_fields, "Invalid data. Expected a dictionary, but got " + python_type(input) + ".");
    if (e.serializer < 0) refuse("This type of object cannot be changed.");
    Json errors = Json::object();

    const auto read = [&](const Json& def, const Field* f, const Json& v) -> Json {
        const std::string cls = def["class"], child = def.value("child", ""), source = def["source"];
        if (child == "NestedTagSerializer" || child == "GenericObjectSerializer" || child == "IntegerRangeSerializer" || child.ends_with("MappingSerializer"))
            if (!v.is_array()) throw Bad{{{all_fields, {"Expected a list of items but got type \"" + python_type(v) + "\"."}}}};
        if (child == "NestedTagSerializer") return each(v, [&](const Json& x) { return resolve(s, s.cat.at("extras.tag"), x); });
        if (child == "GenericObjectSerializer")
            return each(v, [&](const Json& x) -> Json {
                Json wrong = Json::object(), type, id;
                if (!x.is_object()) throw Bad{{{all_fields, {"Invalid data. Expected a dictionary, but got " + python_type(x) + "."}}}};
                try { if (!x.contains("object_type")) bad("This field is required."); type = content_type(s, Json::object(), x["object_type"]); } catch (const Bad& b) { wrong["object_type"] = b.messages; }
                if (!x.contains("object_id")) wrong["object_id"] = {"This field is required."};
                else if (const auto n = whole(x["object_id"])) id = *n;
                else wrong["object_id"] = {"A valid integer is required."};
                if (!wrong.empty()) throw Bad{wrong};
                const Entry* t = s.cat.by_content_type(type);
                if (!t || s.get(*t, id).is_null()) throw Bad{{{all_fields, {"Related object not found using the provided numeric ID: " + id.dump()}}}};
                return {type, id};
            });
        if (child == "IntegerRangeSerializer")
            return each(v, [&](const Json& x) -> Json {
                if (!x.is_array() || x.size() != 2) throw Bad{{{all_fields, {"Ranges must be specified in the form (lower, upper)."}}}};
                if (!x[0].is_number_integer() || !x[1].is_number_integer()) throw Bad{{{all_fields, {"Range boundaries must be defined as integers."}}}};
                return x;
            });
        if (child.ends_with("MappingSerializer")) {
            const Entry& t = s.cat.at(def["to"].get<std::string>());
            return each(v, [&](const Json& x) -> Json {
                if (!x.is_object()) throw Bad{{{all_fields, {"Invalid data. Expected a dictionary, but got " + python_type(x) + "."}}}};
                Json out = Json::object(), wrong = Json::object();
                for (const Json& d : s.cat.serializer(def["nested"])) {
                    const std::string name = d["name"];
                    if (d.value("read_only", false)) continue;
                    const Field* target = find_field(*t.model, d["source"].get<std::string>());
                    if (!x.contains(name)) {
                        if (d.value("required", false)) wrong[name] = {"This field is required."};
                        else if (target && !target->default_json.empty()) out[d["source"].get<std::string>()] = Json::parse(target->default_json);
                        continue;
                    }
                    try {
                        if (target && !target->target.empty()) out[d["source"].get<std::string>()] = by_pk(s, s.cat.at(target->target), x[name]);
                        else {
                            const auto n = whole(x[name]);
                            if (!n) bad("A valid integer is required.");
                            within(d, *n);
                            out[d["source"].get<std::string>()] = *n;
                        }
                    } catch (const Bad& b) { wrong[name] = b.messages; }
                }
                if (!wrong.empty()) throw Bad{wrong};
                return out;
            });
        }
        if (cls == "ManyRelatedField") {
            const Json& items = list(def, v);
            Json out = Json::array();
            const auto link = find_link(s.cat, e, source);
            for (const Json& x : items) {
                if (child == "ContentTypeField") out.push_back(content_type(s, def, x));
                else if (child == "SlugRelatedField") {
                    const Json id = db.scalar("SELECT id FROM extras_tag WHERE slug = ?1", {python_text(x)});
                    if (id.is_null()) bad("Object with slug=" + python_text(x) + " does not exist.");
                    out.push_back(id);
                } else out.push_back(by_pk(s, s.cat.at(link->target), x));
            }
            return out;
        }
        if (cls == "PortMappingsField") {
            try { return port_mappings(list(def, v)); } catch (const Rejected& r) { throw Bad{r.body["port_mappings"]}; }
        }
        if (cls == "ListField") {
            Json inner = def;
            inner["class"] = child, inner.erase("max_length");
            return each(list(def, v), [&](const Json& x) -> Json {
                if (child == "IntegerField") {
                    const auto n = whole(x);
                    if (!n) bad("A valid integer is required.");
                    within(def, *n);
                    return *n;
                }
                if (child == "ChoiceField") return choice(inner, x);
                if (child == "IPNetworkSerializer") {
                    const auto ip = x.is_string() ? ip_parse(x) : std::nullopt;
                    if (!ip) bad("Invalid IP prefix format: " + python_text(x));
                    return ip_text(*ip);
                }
                if (child == "ListField") {
                    if (!x.is_array()) bad("Expected a list of items but got type \"" + python_type(x) + "\".");
                    if (x.size() > 2) bad("Ensure this field has no more than 2 elements.");
                    if (x.size() < 2) bad("Ensure this field has at least 2 elements.");
                    return {python_text(x[0]), python_text(x[1])};
                }
                return child == "CharField" ? text(def.contains("max_length") ? Json{{"class", "CharField"}, {"max_length", def["max_length"]}} : Json{{"class", "CharField"}}, x) : x;
            });
        }
        if (cls == "DictField") {
            if (!v.is_object()) bad("Expected a dictionary of items but got type \"" + python_type(v) + "\".");
            Json wrong = Json::object(), inner = def;
            inner["class"] = "ChoiceField";
            for (const auto& [k, x] : v.items())
                try { choice(inner, x); } catch (const Bad& b) { wrong[k] = b.messages; }
            if (!wrong.empty()) throw Bad{wrong};
            return v;
        }
        if (cls == "ContentTypeField") return content_type(s, def, v);
        if (def.contains("to")) return resolve(s, s.cat.at(def["to"].get<std::string>()), v);
        if (cls == "PrimaryKeyRelatedField") return by_pk(s, s.cat.at(f->target), v);
        if (cls == "ChoiceField" || cls == "PlainChoiceField") return choice(def, v);
        if (cls == "IntegerField" || cls == "BigIntegerField") {
            const auto n = whole(v);
            if (!n) bad("A valid integer is required.");
            within(def, *n);
            return *n;
        }
        if (cls == "BooleanField") return boolean(v);
        if (cls == "DecimalField") return decimal(def, v);
        if (cls == "DateTimeField") return moment(v);
        if (cls == "DateField") return date(v);
        if (cls == "JSONField") return v;
        if (cls == "AttributesField") {
            if (!v.is_object() || v.empty() || o.adding() || !o.row[std::string(f->column)].is_string()) return v;
            Json merged = Json::parse(o.row[std::string(f->column)].get<std::string>());
            if (merged.is_object()) merged.update(v);
            return merged.is_object() ? merged : v;
        }
        if (cls == "IPAddressField" || cls == "IPNetworkField") {
            const auto ip = v.is_string() ? ip_parse(trim(v)) : std::nullopt;
            if (!ip) bad((cls == "IPAddressField" ? "Invalid IP address format: " : "Invalid IP prefix format: ") + python_text(v));
            return *ip;
        }
        if (cls == "ModelField") {
            const auto mac = v.is_string() ? mac_text(v) : std::nullopt;
            if (!mac) bad("Invalid MAC address format: " + python_text(v));
            return *mac;
        }
        if (cls == "TimeZoneSerializerField") {
            const std::string zone = python_text(v);
            if (!known_time_zone(zone)) bad("A valid timezone is required.");
            return zone;
        }
        if (cls == "UUIDField") {
            static const std::regex uuid("[0-9a-fA-F]{8}-?([0-9a-fA-F]{4}-?){3}[0-9a-fA-F]{12}");
            if (!v.is_string() || !regex_fits(v.get_ref<const std::string&>(), uuid)) bad("Must be a valid UUID.");
            return v;
        }
        if (cls == "ImageField") {
            if (!is_upload(v)) bad("The submitted data was not a file. Check the encoding type on the form.");
            const std::string file = v["name"];
            const auto& content = v["content"].get_binary();
            if (content.empty()) bad("The submitted file is empty.");
            if (content.size() > max_picture_bytes) bad("The submitted file is larger than 10 MB.");
            if (length(file) > def.value("max_length", 100)) bad(std::format("Ensure this filename has at most {} characters (it has {}).", def.value("max_length", 100), length(file)));
            const auto picture = read_picture({reinterpret_cast<const char*>(content.data()), content.size()});
            if (!picture) bad("Upload a valid image. The file you uploaded was either not an image or a corrupted image.");
            o.special["upload_" + std::string(f->column)] = v;
            if (o.has("image_width")) o["image_width"] = picture->width, o["image_height"] = picture->height, o["image_size"] = content.size();
            return file;  // the name it is kept under is chosen when saving
        }
        const Json out = text(def, v);
        if (f && f->type == Type::Wwn && out != "") {
            const auto wwn = mac_text(out, 8);
            if (!wwn) bad("Invalid WWN format: " + out.get<std::string>());
            return *wwn;
        }
        return out;
    };

    const auto custom_fields = [&](const Json& given) {
        const auto fields = db.query("SELECT * FROM extras_customfield WHERE id IN (SELECT customfield_id FROM extras_customfield_object_types WHERE contenttype_id = ?1)", {e.content_type});
        Json data = Json::object();
        if (given.is_discarded()) {  // creating without them: every field gets its default
            for (const Json& f : fields) data[f["name"].get<std::string>()] = f["default"].is_string() ? Json::parse(f["default"].get<std::string>()) : Json();
            return data;
        }
        if (!given.is_object()) bad("Invalid data format. Custom field data must be passed as a dictionary mapping field names to their values.");
        Json unknown = Json::object();
        std::set<std::string> names;
        for (const auto& [k, v] : given.items())
            if (std::ranges::none_of(fields, [&](const Json& f) { return f["name"] == k; })) names.insert(k);
        for (const auto& k : names) unknown[k] = "Custom field '" + k + "' does not exist for this object type.";
        if (!unknown.empty()) throw Bad{unknown};
        if (!o.adding()) data = Json::parse(o["custom_field_data"].get<std::string>());
        for (const Json& f : fields) {
            const std::string name = f["name"];
            if (!given.contains(name)) continue;
            Json v = given[name];
            if (!f["related_object_type_id"].is_null() && !v.is_null() && v != "" && !(v.is_array() && v.empty())) {
                const Entry& t = *s.cat.by_content_type(f["related_object_type_id"]);
                try {
                    v = f["type"] == "multiobject" ? each(v.is_array() ? v : throw Bad{}, [&](const Json& x) { return resolve(s, t, x); }) : resolve(s, t, v);
                } catch (const Bad&) { bad("Unknown related object(s): " + python_text(given[name])); }
            }
            data[name] = v;
        }
        return data;
    };

    const Json shape = with_form_fields(e, s.cat.serializer(e.serializer));
    for (const Json& def : shape) {
        const std::string name = def["name"], source = def["source"], cls = def["class"];
        if (def.value("read_only", false) || (!o.adding() && e.key == "users.token" && name == "user")) continue;  // tokens never change hands
        const Field* f = find_field(*e.model, source);
        const bool given = input.contains(name);
        try {
            if (cls == "CustomFieldsDataField") {
                if (given || o.adding()) o.row["custom_field_data"] = custom_fields(given ? input[name] : Json(Json::value_t::discarded)).dump();
                continue;
            }
            if (!given) {
                if (partial) continue;
                if (e.key == "dcim.device" && name == "face") o["face"] = "";
                if (def.value("required", false)) bad(cls == "ImageField" ? "No file was submitted." : "This field is required.");
                continue;
            }
            Json v = input[name];
            if (v.is_null() && !def.value("null", false)) {
                if (cls != "ChoiceField") bad("This field may not be null.");
                v = "";
            }
            if (!v.is_null()) v = read(def, f, v);
            if (!f) {
                if (def.value("many", false) && cls != "ListField" && def.value("child", "") != "GenericObjectSerializer" && !def.value("child", "").ends_with("MappingSerializer")) o.many[source] = ids_of(v);
                else o.special[source] = v;
                continue;
            }
            Json stored = to_stored(*f, v);
            if (stored.is_null() && !f->has(Null) && f->type != Type::Json) stored = "";
            if (stored == "" && (f->type == Type::Wwn || f->type == Type::Mac)) stored = nullptr;
            o.row[std::string(f->column)] = stored;
            if (f->has(Unique) && f->target.empty() && !stored.is_null() && o.changed(std::string(f->column).c_str())) {
                Params params{stored};
                std::string sql = std::format("SELECT 1 FROM \"{}\" WHERE \"{}\" = ?1", e.model->table, f->column);
                if (!o.adding()) params.push_back(o.id()), sql += std::format(" AND \"{}\" <> ?2", e.pk->column);
                if (!db.scalar(sql, params).is_null()) {
                    std::string message = e.spec->contains("unique") ? (*e.spec)["unique"].value(source, "") : "";
                    if (message.starts_with("['") || message.starts_with("[\"")) message = message.substr(2, message.size() - 4);
                    const auto at = message.find(" with this ");
                    if (at == std::string::npos) bad(message.empty() ? "This field must be unique." : message);
                    // Said about input, the names are not capitalised.
                    std::string label = message.substr(at + 11);
                    if (label.size() > 1 && std::islower(static_cast<unsigned char>(label[1]))) label[0] = char(std::tolower(static_cast<unsigned char>(label[0])));
                    bad(std::string(e.model->label) + " with this " + label);
                }
            }
        } catch (const Bad& b) { errors[name] = b.messages; }
    }
    const auto features = e.spec->value("features", Json::array());
    if (std::ranges::find(features, Json("tags")) != features.end())
        for (const char* name : {"add_tags", "remove_tags"}) {
            if (!input.contains(name)) continue;
            try {
                if (!input[name].is_array()) throw Bad{{{all_fields, {"Expected a list of items but got type \"" + python_type(input[name]) + "\"."}}}};
                o.many[name] = ids_of(each(input[name], [&](const Json& x) { return resolve(s, s.cat.at("extras.tag"), x); }));
            } catch (const Bad& b) { errors[name] = b.messages; }
        }
    if (input.contains("changelog_message") && !input["changelog_message"].is_null()) {
        const std::string message = python_text(input["changelog_message"]);
        if (length(message) > 200) errors["changelog_message"] = {"Ensure this field has no more than 200 characters."};
        actor.message = message;
    }
    if (e.key == "dcim.module" && input.contains("device")) o.special["device"] = true;
    if (input.contains("port_mappings")) o.special["mapped"] = true;
    if (!errors.empty()) throw Rejected(400, errors);

    const auto set = [&](const char* name) { const auto it = o.many.find(name); return it == o.many.end() || it->second.empty() ? nullptr : &it->second; };
    if (set("tags") && (set("add_tags") || set("remove_tags"))) invalid("tags", "Cannot specify \"tags\" together with \"add_tags\" or \"remove_tags\".");
    if (o.adding() && set("remove_tags")) invalid("remove_tags", "Cannot use \"remove_tags\" when creating a new object.");
    if (const Ids *a = set("add_tags"), *r = set("remove_tags"); a && r) {
        std::string both;
        for (const auto id : *a)
            if (std::ranges::contains(*r, id)) both += (both.empty() ? "" : ", ") + name("extras.tag", id);
        if (!both.empty()) invalid("remove_tags", "Tags may not be present in both \"add_tags\" and \"remove_tags\": " + both);
    }
}

}  // namespace nbx
