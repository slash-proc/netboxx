// Rack elevations: the drawing, the REST endpoint, the wall of racks, and racks on other pages.
#include "dcim/elevation.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <set>

#include "core/serialize.hpp"
#include "dcim/power.hpp"
#include "dcim/trace.hpp"
#include "web/parts.hpp"

namespace nbx {
namespace {

int half(const Json& v) { return int(std::lround(v.get<double>() * 2)); }  // units are counted in halves
std::string number(double n) { return std::format("{}", std::round(n * 100) / 100); }

std::string escaped(const std::string& s) {
    std::string out;
    for (char c : s) out += c == '<' ? "&lt;" : c == '>' ? "&gt;" : c == '&' ? "&amp;" : c == '"' ? "&quot;" : std::string(1, c);
    return out;
}
std::string shortened(const std::string& s, double width, double size) {  // the clip does the rest
    const auto most = size_t(std::max(1., width / (size * .56)));
    size_t letters = 0, i = 0;
    for (; i < s.size(); ++i)
        if ((s[i] & 0xC0) != 0x80 && ++letters > most) return s.substr(0, i) + "…";
    return s;
}

// The rack card is a template of its own, so its drawings are filled in here; the page fills its own slots only once.
std::string filled(const std::string& html, const std::map<std::string, std::string>& slots) {
    std::string out;
    size_t at = 0;
    for (auto start = html.find("<!--slot "); start != std::string::npos; start = html.find("<!--slot ", at)) {
        const auto end = html.find("-->", start);
        if (end == std::string::npos) break;
        out.append(html, at, start - at);
        if (const auto slot = slots.find(html.substr(start + 9, end - start - 9)); slot != slots.end()) out += slot->second;
        at = end + 3;
    }
    return out + html.substr(at);
}

std::string id_list(const std::vector<Json>& rows) {
    std::string out;
    for (const Json& r : rows) out += (out.empty() ? "" : ",") + r["id"].dump();
    return "(" + out + ")";
}

}  // namespace

std::string contrast(const std::string& hex) {
    const auto part = [&](size_t i) { return std::stoi(hex.substr(i, 2), nullptr, 16); };
    return hex.size() == 6 && part(0) * .299 + part(2) * .587 + part(4) * .114 > 150 ? "#16141d" : "#ffffff";
}

Racks::Racks(Store& s, const std::vector<Json>& racks) : s_(s) {
    if (racks.empty()) return;
    const std::string these = id_list(racks);
    const Entry& devices = s.cat.at("dcim.device");
    std::set<Json> seen;
    Query q = s.visible(devices);
    q.where("o.rack_id IN " + these);
    for (const Json& d : q.select(s.db, "o.id")) seen.insert(d["id"]);
    for (const Json& d : s.db.query("SELECT d.*, (SELECT count(*) FROM dcim_devicebay b WHERE b.device_id = d.id) AS _bays, (SELECT count(*) FROM dcim_devicebay b WHERE b.device_id = d.id AND b.installed_device_id IS NOT NULL) AS _filled, "
                                    "EXISTS (SELECT 1 FROM dcim_devicebay b WHERE b.installed_device_id = d.id) AS _inside FROM dcim_device d WHERE d.rack_id IN " + these + " ORDER BY d.name COLLATE natural_sort, d.id")) {
        const std::int64_t rack = d["rack_id"];
        const bool visible = seen.contains(d["id"]);
        if (!d["position"].is_null() && d["position"].get<double>() > 0) mounted_[rack].push_back({d, s.get(s.cat.at("dcim.devicetype"), d["device_type_id"]), visible});
        else if (d["_inside"] == 0 && visible) loose_[rack].push_back(d);
    }
    Query held = s.visible(s.cat.at("dcim.rackreservation"));
    held.where("o.rack_id IN " + these);
    for (const Json& r : held.rows(s.db)) reservations_[r["rack_id"]].push_back(r);
}

std::vector<Json> Racks::loose(const Json& rack) const {
    const auto at = loose_.find(rack["id"]);
    return at == loose_.end() ? std::vector<Json>{} : at->second;
}

Json Racks::units(const Json& rack, const std::string& face, std::int64_t except, bool expand) const {
    const int first = half(rack["starting_unit"]), count = half(rack["u_height"]);
    std::vector<Json> all(size_t(count), nullptr);
    std::vector<bool> occupied(size_t(count), false);
    if (const auto here = mounted_.find(rack["id"]); here != mounted_.end())
        for (const Mounted& m : here->second) {
            if (m.device["id"] == except || half(m.type["u_height"]) == 0 || (m.device["face"] != face && m.type["is_full_depth"] != 1)) continue;
            const int from = half(m.device["position"]) - first;
            for (int u = from; u < from + (expand ? half(m.type["u_height"]) : 1); ++u) {
                if (u < 0 || u >= count) continue;
                occupied[size_t(u)] = true;
                if (m.visible) all[size_t(u)] = m.device;
            }
        }
    Json out = Json::array();
    for (int i = 0; i < count; ++i) {
        const auto u = size_t(rack["desc_units"] == 1 ? i : count - 1 - i);
        out.push_back({{"id", (first + int(u)) / 2.}, {"device", all[u]}, {"occupied", bool(occupied[u])}});
    }
    return out;
}

double Racks::used(const Json& rack) const {
    const int first = half(rack["starting_unit"]), count = half(rack["u_height"]);
    std::set<int> taken;
    const auto take = [&](int from, int n) {
        for (int u = from; u < from + n; ++u)
            if (u >= first && u < first + count) taken.insert(u);
    };
    if (const auto here = mounted_.find(rack["id"]); here != mounted_.end())
        for (const Mounted& m : here->second)
            if (m.device["position"].get<double>() >= 1 && m.type["exclude_from_utilization"] != 1) take(half(m.device["position"]), half(m.type["u_height"]));
    for (const Json& r : s_.db.query("SELECT units FROM dcim_rackreservation WHERE rack_id = ?1", {rack["id"]}))
        for (const Json& u : Json::parse(r["units"].get<std::string>())) take(u.get<int>() * 2, 2);
    return count ? double(taken.size()) * 100 / count : 0;
}

std::string Racks::draw(const Json& rack, const RackDrawing& how) {
    const int unit = std::clamp(how.unit_height ? how.unit_height : int(s_.config.number("RACK_ELEVATION_DEFAULT_UNIT_HEIGHT")), 4, 200);
    const int width = std::clamp(how.unit_width ? how.unit_width : int(s_.config.number("RACK_ELEVATION_DEFAULT_UNIT_WIDTH")), 20, 2000), legend = std::clamp(how.legend_width, 0, 500), margin = std::clamp(how.margin_width, 0, 500);
    const int count = rack["u_height"], first = rack["starting_unit"], left = legend + 2, height = count * unit;
    const bool down = rack["desc_units"] == 1;
    const double font = std::min(12.5, unit * .58);
    const auto y_of = [&](double position, double tall) { return 2 + (down ? position - first : count - (position - first) - tall) * unit; };
    std::string out = std::format("<svg xmlns=\"http://www.w3.org/2000/svg\" class=\"rack\" viewBox=\"0 0 {0} {1}\" width=\"{0}\" height=\"{1}\" role=\"group\" aria-label=\"{2}, {3}\">", left + width + margin + 2, height + 4, escaped(s_.display(s_.cat.at("dcim.rack"), rack)), how.face);
    if (how.standalone) out += "<!--style-->";
    const std::string holes = std::format("holes-{}x{}", width, unit);
    std::string dots;
    for (const double x : {5., width - 5.})
        for (const double y : {1., 3., 5.}) dots += std::format("<rect x=\"{}\" y=\"{}\" width=\"3\" height=\"3\" rx=\".8\"/>", number(x - 1.5), number(unit * y / 6 - 1.5));
    out += std::format("<defs><pattern id=\"{0}\" x=\"{1}\" y=\"2\" width=\"{2}\" height=\"{3}\" patternUnits=\"userSpaceOnUse\"><g class=\"hole\">{4}</g><path class=\"rung\" d=\"M0 {3}H{2}\"/></pattern>"
                       "<pattern id=\"stripes\" width=\"7\" height=\"7\" patternUnits=\"userSpaceOnUse\" patternTransform=\"rotate(45)\"><rect class=\"stripe\" width=\"3\" height=\"7\"/></pattern></defs>", holes, left, width, unit, unit >= 12 ? dots : "");
    out += std::format("<rect class=\"case\" x=\"{}\" y=\"1\" width=\"{}\" height=\"{}\" rx=\"5\"/><rect x=\"{}\" y=\"2\" width=\"{}\" height=\"{}\" fill=\"url(#{})\"/>", left - 1, width + 2, height + 2, left, width, height, holes);

    const bool may_add = s_.viewer.can("add", s_.cat.at("dcim.device"));
    const std::vector<Mounted>& mounted = mounted_[rack["id"]];
    std::vector<std::pair<double, double>> spans;  // [from, to) of each device on this face, or full depth on the other
    for (const Mounted& m : mounted) {
        const double tall = m.type["u_height"].get<double>(), at = m.device["position"].get<double>();
        if (tall > 0 && (m.device["face"] == how.face || m.type["is_full_depth"] == 1)) spans.push_back({at, at + tall});
    }
    const std::string add = std::format("{}/dcim/devices/add/?site={}&amp;location={}&amp;rack={}&amp;face={}&amp;position=", escaped(how.base), rack["site_id"].dump(), rack["location_id"].is_null() ? "" : rack["location_id"].dump(), rack["id"].dump(), how.face);
    for (int i = 0; i < count; ++i) {
        const int u = first + (down ? i : count - 1 - i), y = 2 + i * unit;
        if (legend) out += std::format("<text class=\"unit\" x=\"{}\" y=\"{}\" font-size=\"{}\">{}</text>", number(legend / 2.), number(y + unit / 2.), number(std::min(10.5, unit * .5)), u);
        const bool is_free = std::ranges::none_of(spans, [&](const auto& s) { return s.first < u + 1 && s.second > u; });
        if (may_add && is_free) out += std::format("<a class=\"free\" href=\"{0}{1}\" target=\"_parent\"><title>U{1}: add a device</title><rect x=\"{2}\" y=\"{3}\" width=\"{4}\" height=\"{5}\" rx=\"3\"/><text x=\"{6}\" y=\"{7}\" font-size=\"{8}\">+</text></a>",
                                        add, u, left + 1, y + 1, width - 2, unit - 2, number(left + width / 2.), number(y + unit / 2.), number(font * 1.2));
    }
    for (const Json& r : reservations_[rack["id"]]) {
        std::vector<int> all = Json::parse(r["units"].get<std::string>()).get<std::vector<int>>();
        std::ranges::sort(all);
        for (size_t i = 0; i < all.size();) {
            size_t n = 1;
            while (i + n < all.size() && all[i + n] == all[i] + int(n)) ++n;
            const double y = y_of(all[i], double(n)), tall = double(n) * unit;
            out += std::format("<rect class=\"held\" x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\"/>", left, number(y), width, number(tall));
            if (margin > 4) out += std::format("<a class=\"reserved\" href=\"{}/dcim/rack-reservations/{}/\" target=\"_parent\"><title>{}</title><rect x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\" rx=\"3\"/></a>", escaped(how.base), r["id"].dump(),
                                              escaped("Reserved: " + r["description"].get<std::string>()), left + width + 4, number(y + 1), margin - 5, number(tall - 2));
            i += n;
        }
    }

    const Entry &devices = s_.cat.at("dcim.device"), &types = s_.cat.at("dcim.devicetype");
    for (const Mounted& m : mounted) {
        const Json &d = m.device, &t = m.type;
        const double tall = t["u_height"].get<double>(), h = tall * unit;
        if (tall == 0 || (d["face"] != how.face && t["is_full_depth"] != 1)) continue;
        const double y = y_of(d["position"].get<double>(), tall);
        if (!m.visible) {
            out += std::format("<rect class=\"blocked\" x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\" rx=\"3\"/>", left + 1, number(y + 1), width - 2, number(h - 2));
            continue;
        }
        const Json role = s_.get(s_.cat.at("dcim.devicerole"), d["role_id"]), maker = s_.get(s_.cat.at("dcim.manufacturer"), t["manufacturer_id"]);
        const std::string type = maker["name"].get<std::string>() + " " + t["model"].get<std::string>(), status = d["status"];
        std::string name = d["name"].is_string() && d["name"] != "" ? d["name"].get<std::string>() : d["virtual_chassis_id"].is_null() ? s_.display(types, t) : s_.display(devices, d);
        if (d["_bays"] != 0) name += std::format(" ({}/{})", d["_filled"].dump(), d["_bays"].dump());
        std::string about = std::format("{}\n{} · {}\n{} · {}U", name, role["name"].get<std::string>(), Store::label(devices, "status", d["status"]), type, number(tall));
        for (const auto& [label, column] : {std::pair{"Asset tag", "asset_tag"}, {"Serial", "serial"}, {"", "description"}})
            if (d[column].is_string() && d[column] != "") about += std::string("\n") + label + (*label ? ": " : "") + d[column].get<std::string>();
        const bool back = d["face"] != how.face, faded = !how.highlight.empty() && !std::ranges::contains(how.highlight, d["id"].get<std::int64_t>());
        const std::string hex = role["color"], picture = t[back ? "rear_image" : "front_image"].is_string() ? t[back ? "rear_image" : "front_image"].get<std::string>() : "";
        const bool two = h >= 30 && font >= 9;
        out += std::format("<a class=\"device{}{}{}\" href=\"{}/dcim/devices/{}/\" target=\"_parent\" style=\"--c:#{};--t:{}\"><title>{}</title><svg x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\"><rect class=\"box\" x=\".5\" y=\".5\" width=\"{}\" height=\"{}\" rx=\"3\"/>",
                           back ? " back" : "", faded ? " faded" : "", how.images && !picture.empty() ? " pictured" : "", escaped(how.base), d["id"].dump(), hex, contrast(hex), escaped(about), left + 1, number(y + .5), width - 2, number(h - 1), width - 3, number(h - 2));
        if (back) out += std::format("<rect class=\"edge\" x=\"1\" y=\"1\" width=\"4\" height=\"{}\" rx=\"2\"/>", number(h - 3));
        if (how.images && !picture.empty()) out += std::format("<image href=\"{}/media/{}\" width=\"{}\" height=\"{}\" preserveAspectRatio=\"xMidYMid slice\"/>", escaped(how.base), escaped(picture), width - 2, number(h - 1));
        out += std::format("<text class=\"name\" x=\"11\" y=\"{}\" font-size=\"{}\">{}</text>", number(h / 2 - (two ? font * .55 : .5)), number(font), escaped(shortened(name, width - 26, font)));
        if (two) out += std::format("<text class=\"more\" x=\"11\" y=\"{}\" font-size=\"{}\">{}</text>", number(h / 2 + font * .7), number(font * .82), escaped(shortened(type, width - 18, font * .82)));
        if (status != "active") out += std::format("<circle class=\"{}\" cx=\"{}\" cy=\"{}\" r=\"3.2\"/>", status == "failed" ? "bad" : status == "offline" || status == "decommissioning" ? "off" : "soon", width - 11, number(h / 2 - .5));
        out += "</svg></a>";
    }
    return out + "</svg>";
}

double rack_weight(Store& s, const Json& rack) {
    const Json grams = s.db.scalar("SELECT coalesce((SELECT sum(t._abs_weight) FROM dcim_device d JOIN dcim_devicetype t ON t.id = d.device_type_id WHERE d.rack_id = ?1), 0) + "
                                   "coalesce((SELECT sum(t._abs_weight) FROM dcim_module m JOIN dcim_moduletype t ON t.id = m.module_type_id JOIN dcim_device d ON d.id = m.device_id WHERE d.rack_id = ?1), 0) + coalesce(?2, 0)", {rack["id"], rack["_abs_weight"]});
    return std::round(grams.get<double>() / 10) / 100;
}

double rack_power(Store& s, const Json& rack) {
    double available = 0, drawn = 0;
    const Entry& feeds = s.cat.at("dcim.powerfeed");
    for (const Json& f : s.db.query("SELECT * FROM dcim_powerfeed WHERE rack_id = ?1", {rack["id"]})) {
        available += f["available_power"].get<double>();
        for (const Node& peer : link_peers(s, {&feeds, f["id"]}))
            if (peer.entry->key == "dcim.powerport") drawn += double(power_draw(s, s.get(*peer.entry, peer.id)).allocated);
    }
    return available ? std::round(drawn / available * 1000) / 10 : 0;
}

namespace {

// --- REST ---

std::optional<Reply> elevation_api(ApiCall& c) {
    const std::string start = "/api/dcim/racks/", end = "/elevation/", &path = c.req.path;
    if (!path.starts_with(start) || !path.ends_with(end) || path.size() <= start.size() + end.size() - 1) return {};
    const std::string id = path.substr(start.size(), path.size() - start.size() - end.size());
    if (!all_digits(id)) return {};
    const Entry &racks = c.store.cat.at("dcim.rack"), &devices = c.store.cat.at("dcim.device");
    if (!c.reading() || c.req.method == "OPTIONS") return Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
    if (!c.store.viewer.can("view", racks)) return Reply{403, {{"detail", "You do not have permission to perform this action."}}};
    const Json rack = c.store.allowed(racks, std::stoll(id));
    if (rack.is_null()) return Reply{404, {{"detail", "No Rack matches the given query."}}};

    Json errors = Json::object();
    const auto given = [&](const char* name) {
        std::string v;
        for (const auto& [k, x] : c.req.args)
            if (k == name) v = x;
        return v;
    };
    const auto choice = [&](const char* name, const char* a, const char* b) {
        const std::string v = given(name);
        if (!v.empty() && v != a && v != b) errors[name] = {"\"" + v + "\" is not a valid choice."};
        return v.empty() ? std::string(a) : v;
    };
    const auto integer = [&](const char* name, int otherwise) {
        const std::string v = given(name);
        if (v.empty()) return otherwise;
        try {
            size_t used = 0;
            const int n = std::stoi(v, &used);
            if (used == v.size()) return n;
        } catch (const std::exception&) {}
        errors[name] = {"A valid integer is required."};
        return otherwise;
    };
    const auto flag = [&](const char* name) {
        static const std::set<std::string> yes{"t", "T", "y", "Y", "yes", "Yes", "YES", "true", "True", "TRUE", "on", "On", "ON", "1"}, no{"f", "F", "n", "N", "no", "No", "NO", "false", "False", "FALSE", "off", "Off", "OFF", "0"};
        const std::string v = given(name);
        if (!v.empty() && !yes.contains(v) && !no.contains(v)) errors[name] = {"Must be a valid boolean."};
        return !no.contains(v);
    };
    RackDrawing how;
    std::string q = given("q");
    how.face = choice("face", "front", "rear");
    const std::string render = choice("render", "json", "svg");
    how.unit_width = integer("unit_width", 0), how.unit_height = integer("unit_height", 0), how.legend_width = integer("legend_width", 30);
    integer("margin_width", 15);  // checked, then ignored, as in the original
    const int except = integer("exclude", 0);
    const bool expand = flag("expand_devices");
    how.images = flag("include_images");
    if (!errors.empty()) return Reply{400, errors};

    Racks all(c.store, {rack});
    if (render == "svg") {
        how.standalone = true, how.base = c.req.base;
        for (const auto& [k, v] : c.req.args)
            if (k == "highlight" && (v.starts_with("id:") || v.starts_with("name:"))) {
                const std::string what = v.substr(v.find(':') + 1);
                for (const Json& d : c.store.db.query("SELECT id FROM dcim_device WHERE rack_id = ?1 AND " + std::string(v.starts_with("id:") ? "id = CAST(?2 AS INTEGER)" : "name = ?2"), {rack["id"], what})) how.highlight.push_back(d["id"]);
            }
        std::string svg = all.draw(rack, how), style;
        std::ifstream css(c.req.root + "/web/static/drawings.css");
        style.assign(std::istreambuf_iterator<char>(css), {});
        svg.replace(svg.find("<!--style-->"), 12, "<style>" + style + "</style>");
        return Reply{.status = 200, .body = nullptr, .type = "image/svg+xml", .text = svg};
    }
    std::ranges::transform(q, q.begin(), [](unsigned char x) { return char(std::tolower(x)); });
    Json units = Json::array();
    Serializer out(c.store, c.req.base);
    for (const Json& u : all.units(rack, how.face, except, expand)) {
        const std::string text = std::format("{:.1f}", u["id"].get<double>()), name = "U" + (text.ends_with(".0") ? text.substr(0, text.size() - 2) : text);
        std::string low = name;
        low[0] = 'u';
        if (q.empty() || text.contains(q) || low.contains(q)) units.push_back({{"id", u["id"]}, {"name", name}, {"device", u["device"]}, {"occupied", u["occupied"]}});
    }
    const Paging page = paging(c.store, c.req);
    Json results = Json::array();
    for (size_t i = size_t(page.offset); i < units.size() && i < size_t(page.offset + page.limit_for(std::int64_t(units.size()))); ++i) {
        const Json &u = units[i], &d = u["device"];
        results.push_back({{"id", u["id"]}, {"name", u["name"]}, {"face", {{"value", how.face}, {"label", how.face == "front" ? "Front" : "Rear"}}}, {"device", d.is_null() ? Json() : out.nested(devices, d)},
                           {"occupied", u["occupied"]}, {"display", u["name"]}, {"description", d.is_null() ? Json() : Json(c.store.display(devices, d))}});
    }
    return Reply{200, page.reply(c.req, std::int64_t(units.size()), results)};
}

// --- pages ---

// Drawings of both sides; "side" picks one.
Json faces(Racks& racks, const Json& rack, const std::string& side, RackDrawing how, std::map<std::string, std::string>& slots) {
    Json out = Json::array();
    for (const char* face : {"front", "rear"}) {
        if (side != "both" && side != face) continue;
        how.face = face;
        const std::string slot = "rack-" + rack["id"].dump() + "-" + face;
        slots[slot] = racks.draw(rack, how);
        out.push_back({{"slot", slot}, {"name", *face == 'f' ? "Front" : "Rear"}});
    }
    return out;
}

Json card(Store& s, Racks& racks, const Json& rack, const std::string& side, const RackDrawing& how, std::map<std::string, std::string>& slots) {
    const Entry& e = s.cat.at("dcim.rack");
    const Json role = s.get(s.cat.at("dcim.rackrole"), rack["role_id"]);
    const double used = racks.used(rack);
    std::string place = s.display(e, rack, "site");
    if (const std::string at = s.display(e, rack, "location"); !at.empty()) place += " › " + at;
    Json loose = Json::array();
    for (const Json& d : racks.loose(rack)) loose.push_back({{"name", s.display(s.cat.at("dcim.device"), d)}, {"href", "/dcim/devices/" + d["id"].dump() + "/"}, {"hex", s.get(s.cat.at("dcim.devicerole"), d["role_id"])["color"]}});
    return {{"name", s.display(e, rack)}, {"href", href(e, rack["id"])}, {"place", place}, {"role", role.is_null() ? "" : role["name"]}, {"hex", role.is_null() ? "" : role["color"]}, {"used", std::format("{:.0f}", used)},
            {"height", rack["u_height"]}, {"faces", faces(racks, rack, side, how, slots)}, {"loose", loose}};
}

bool has_pictures(Store& s, const std::vector<Json>& racks) {
    return !racks.empty() && !s.db.scalar("SELECT 1 FROM dcim_device d JOIN dcim_devicetype t ON t.id = d.device_type_id WHERE d.rack_id IN " + id_list(racks) + " AND d.position IS NOT NULL AND (t.front_image <> '' OR t.rear_image <> '') LIMIT 1").is_null();
}

std::string address(const std::string& path, const Query::Args& args, const std::vector<std::string>& without, const Query::Args& with) {
    std::string out;
    for (const auto* list : {&args, &with})
        for (const auto& [k, v] : *list)
            if (list == &with || (!v.empty() && !std::ranges::contains(without, k))) out += (out.empty() ? "?" : "&") + url_encode(k) + "=" + url_encode(v);
    return path + out;
}

bool elevations_page(Visit& v) {
    const std::string here = "/dcim/rack-elevations/";
    if (v.req.path != here || v.posted) return false;
    Store& s = v.store;
    const Entry& e = s.cat.at("dcim.rack");
    if (!s.viewer.can("view", e)) return v.not_allowed(), true;
    Query::Args args = v.args(), filters;
    std::string side = v.arg("face"), sort = v.arg("sort");
    if (side != "rear" && side != "both") side = "front";
    if (sort != "-name" && sort != "facility_id" && sort != "-facility_id") sort = "name";
    for (const auto& a : args)
        if (a.first != "face" && a.first != "sort" && a.first != "page") filters.push_back(a);
    Query q = s.visible(e);
    v.data["error"] = "";
    try {
        q.filter(filters);
    } catch (const BadRequest& why) { v.data["error"] = why.what(); }
    q.order(sort);
    const auto asked = [&](const char* name, std::int64_t otherwise) -> std::int64_t { const std::string x = v.arg(name); return all_digits(x) && x.size() < 6 && x != "0" ? std::stoll(x) : otherwise; };
    const std::int64_t size = std::min<std::int64_t>(asked("per_page", side == "both" ? 12 : 24), 200), total = v.data["error"] == "" ? q.count(s.db) : 0, pages = std::max<std::int64_t>(1, (total + size - 1) / size), page = std::min(asked("page", 1), pages);
    const auto rows = total ? q.rows(s.db, size, (page - 1) * size) : std::vector<Json>{};
    Racks racks(s, rows);
    Json cards = Json::array();
    for (const Json& r : rows) cards.push_back(card(s, racks, r, side, {}, v.slots));

    v.data["filters"] = v.view.filters(e, filters);
    for (Json& c : v.data["filters"]["chips"]) c["href"] = here + c["href"].get<std::string>().substr(e.list_path.size()) + "&face=" + side + "&sort=" + url_encode(sort);
    Json places = Json::array();  // racks are looked for by place first
    for (const auto& [name, label, key, column] : {std::tuple{"site_id", "Site", "dcim.site", "site_id"}, {"location_id", "Location", "dcim.location", "location_id"}, {"role_id", "Role", "dcim.rackrole", "role_id"}}) {
        if (v.arg(name) == "null") continue;
        const Entry& t = s.cat.at(key);
        Json options = Json::array();
        Query some = s.visible(e);
        if (std::string_view(name) == "location_id" && !v.arg("site_id").empty()) try { some.filter({{"site_id", v.arg("site_id")}}); } catch (const BadRequest&) {}
        for (const Json& r : some.select(s.db, std::format("o.{} AS id, count(*) AS n", column), "", "GROUP BY 1"))
            if (!r["id"].is_null()) options.push_back({{"value", r["id"].dump()}, {"label", s.display(t, s.get(t, r["id"]))}, {"count", r["n"]}, {"on", v.arg(name) == r["id"].dump()}});
        std::ranges::sort(options.get_ref<Json::array_t&>(), [](const Json& a, const Json& b) { return natural_compare(a["label"].get<std::string>(), b["label"].get<std::string>()) < 0; });
        if (options.size() > 1 || !v.arg(name).empty()) places.push_back({{"name", name}, {"label", label}, {"options", options}});
        auto& chips = v.data["filters"]["chips"].get_ref<Json::array_t&>();
        auto& hidden = v.data["filters"]["hidden"].get_ref<Json::array_t&>();
        if (std::ranges::count(filters, name, &Query::Args::value_type::first) == 1) {
            std::erase_if(hidden, [&](const Json& h) { return h["name"] == name; });
            std::erase_if(chips, [&](const Json& c) { return c["label"] == label; });
        }
    }
    for (const Json& x : v.data["filters"]["selects"]) places.push_back(x);
    v.data["filters"]["selects"] = places;
    v.data["filters"]["hidden"].push_back({{"name", "face"}, {"value", side}});
    v.data["filters"]["hidden"].push_back({{"name", "sort"}, {"value", sort}});

    Json sides = Json::array(), sorts = Json::array();
    for (const auto& [value, label] : {std::pair{"front", "Front"}, {"rear", "Rear"}, {"both", "Both"}}) sides.push_back({{"label", label}, {"on", side == value}, {"href", address(here, args, {"face", "page"}, {{"face", value}})}});
    for (const auto& [value, label] : {std::pair{"name", "Name"}, {"facility_id", "Facility ID"}}) {
        const bool on = sort == value;
        sorts.push_back({{"label", label}, {"dir", on ? "up" : sort == std::string("-") + value ? "down" : ""}, {"href", address(here, args, {"sort", "page"}, {{"sort", (on ? "-" : "") + std::string(value)}})}});
    }
    const auto at = [&](std::int64_t p) { return p < 1 || p > pages ? "" : address(here, args, {"page"}, {{"page", std::to_string(p)}}); };
    v.data["wall"] = {{"cards", cards}, {"sides", sides}, {"sorts", sorts}, {"total", total}, {"first", total ? (page - 1) * size + 1 : 0}, {"last", std::min(total, page * size)}, {"previous", at(page - 1)}, {"next", at(page + 1)}, {"both", side == "both"}, {"pictures", has_pictures(s, rows)}};
    v.data["list"] = here;
    const int status = v.data["error"] == "" ? 200 : 400;
    v.partial ? (v.data["title"] = "Rack elevations", v.render(status, "_elevations.html")) : v.show(status, "elevations.html", "Rack elevations");
    return true;
}

void put_first(Visit& v, size_t column, const std::string& slot, const std::string& html) {  // into the columns of an object's page
    Json& columns = v.data["object"]["columns"];
    while (columns.size() <= column) columns.push_back(Json::array());
    columns[column].insert(columns[column].begin(), Json{{"kind", "slot"}, {"name", slot}});
    v.slots[slot] = html;
}

void on_object(Visit& v, const Entry& e, const Json& row, Extras& extra) {
    Store& s = v.store;
    const Entry& racks = s.cat.at("dcim.rack");
    if (v.req.path != href(e, Store::id(e, row)) || !s.viewer.can("view", racks)) return;
    if (e.key == "dcim.rack" || e.key == "dcim.device" || e.key == "dcim.rackreservation") {
        const bool device = e.key == "dcim.device";
        if (device && row["position"].is_null()) return;
        const Json rack = e.key == "dcim.rack" ? row : s.allowed(racks, row["rack_id"].is_null() ? Json(0) : row["rack_id"]);
        if (rack.is_null()) return;
        Racks all(s, {rack});
        RackDrawing how;
        if (device) how.highlight = {row["id"].get<std::int64_t>()};
        for (const auto& [k, x] : v.req.params)
            if (e.key == "dcim.rack" && k == "device" && all_digits(x)) how.highlight.push_back(std::stoll(x));
        Json data = card(s, all, rack, "both", how, v.slots);
        data["pictures"] = has_pictures(s, {rack});
        data["own"] = e.key == "dcim.rack";
        data["previous"] = data["next"] = nullptr;
        if (e.key == "dcim.rack")
            for (const auto& [name, test, order] : {std::tuple{"previous", "<", "DESC"}, {"next", ">", "ASC"}}) {
                Query q = s.visible(racks);
                q.where(std::format("o.site_id = {} AND o.location_id IS {} AND o.name {} {} COLLATE natural_sort", q.param(rack["site_id"]), q.param(rack["location_id"]), test, q.param(rack["name"])));
                if (const auto found = q.select(s.db, "o.*", "", std::string("ORDER BY o.name COLLATE natural_sort ") + order + " LIMIT 1"); !found.empty()) data[name] = {{"name", s.display(racks, found[0])}, {"href", href(racks, found[0]["id"])}};
            }
        put_first(v, 1, "elevation", filled(v.text("_rack.html", {{"rack", data}}), v.slots));
        return;
    }
    if (e.key != "dcim.site" && e.key != "dcim.location" && e.key != "dcim.rackgroup" && e.key != "dcim.rackrole" && e.key != "dcim.racktype") return;
    const std::string filter = std::string(e.model->name == "racktype" ? "rack_type" : e.model->name == "rackgroup" ? "group" : e.model->name == "rackrole" ? "role" : e.model->name) + "_id";
    Query q = s.visible(racks);
    try { q.filter({{filter, row["id"].dump()}}); } catch (const BadRequest&) { return; }
    q.order("name");
    const auto rows = q.rows(s.db, 13);
    if (rows.empty()) return;
    const std::vector<Json> some(rows.begin(), rows.begin() + std::min<std::ptrdiff_t>(12, std::ssize(rows)));
    Racks all(s, some);
    RackDrawing how{.unit_width = 128, .unit_height = 10, .legend_width = 0, .margin_width = 0, .images = false};
    Json cards = Json::array();
    for (const Json& r : some) cards.push_back(card(s, all, r, "front", how, v.slots));
    extra.top.push_back(filled(v.text("_racks.html", {{"cards", cards}, {"count", q.count(s.db)}, {"href", "/dcim/rack-elevations/?" + filter + "=" + row["id"].dump()}}), v.slots));
}

void on_list(Visit&, const Entry& e, Extras& extra) {
    if (e.key == "dcim.rack") extra.actions.push_back({{"label", "Elevations"}, {"href", "/dcim/rack-elevations/"}});
}

}  // namespace

extern const Part elevation_part;
const Part elevation_part{.page = elevations_page, .api = elevation_api, .object = on_object, .list = on_list};

}  // namespace nbx
