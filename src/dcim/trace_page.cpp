// The trace tab of path endpoints: the cable path as a picture, on the page and through the API with ?render=svg.
#include <algorithm>
#include <cctype>
#include <format>

#include "dcim/trace.hpp"
#include "core/markdown.hpp"
#include "web/parts.hpp"
#include "web/view.hpp"

namespace nbx {
namespace {

constexpr int box_w = 190, box_h = 46, row_gap = 22, wire_w = 170, col_gap = 44, pad = 16;

// Height of a column of n boxes with gaps between them.
double column_height(size_t n) { return double(n) * box_h + double(n - 1) * row_gap; }

std::string text_of(const Json& v) { return v.is_object() ? v.value("text", "") : v.is_string() ? v.get<std::string>() : ""; }

// A colour from a cable, if it has a sane one; the page colour otherwise.
std::string stroke_of(const Json& node) {
    const std::string hex = node.value("hex", "");
    return hex.size() == 6 && std::ranges::all_of(hex, [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); }) ? "#" + hex : "currentColor";
}

std::string box(double x, double y, const std::string& stroke, bool dashed, const std::string& title, const std::string& small, const std::string& href) {
    std::string out = std::format("<a href=\"{}\"><rect x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\" rx=\"8\" fill=\"none\" stroke=\"{}\" stroke-width=\"2\"{}/>",
                                  escape_html(href), x, y, box_w, box_h, stroke, dashed ? " stroke-dasharray=\"6 4\"" : "");
    out += std::format("<text x=\"{}\" y=\"{}\" font-size=\"14\" font-weight=\"600\" fill=\"currentColor\">{}</text>", x + 12, y + 19, escape_html(title));
    out += std::format("<text x=\"{}\" y=\"{}\" font-size=\"12\" fill=\"currentColor\" fill-opacity=\".7\">{}</text></a>", x + 12, y + 36, escape_html(small));
    return out;
}

}  // namespace

std::string trace_drawing(const Json& path) {
    if (!path.is_object() || path.value("hops", Json::array()).empty()) return "";
    const Json& hops = path.at("hops");
    struct Col { double x, width; std::vector<Json> nodes; bool wire; };
    std::vector<Col> cols;
    double x = pad;
    for (const Json& hop : hops) {
        const bool wire = hop.value("wire", false);
        Col c{x, wire ? double(wire_w) : double(box_w), {}, wire};
        for (const Json& node : hop.at("nodes")) c.nodes.push_back(node);
        cols.push_back(c), x += c.width + col_gap;
    }
    double tallest = box_h;
    for (const Col& c : cols) tallest = std::max(tallest, column_height(c.nodes.size()));
    const double height = tallest + 2 * pad, mid = height / 2, width = x - col_gap + pad;
    std::string out = std::format("<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 {} {}\" width=\"{}\" role=\"img\" aria-label=\"Cable trace\">", width, height, width);
    for (size_t i = 0; i + 1 < cols.size(); i++) out += std::format("<line x1=\"{}\" y1=\"{}\" x2=\"{}\" y2=\"{}\" stroke=\"currentColor\" stroke-opacity=\".5\"/>", cols[i].x + cols[i].width, mid, cols[i + 1].x, mid);
    for (const Col& c : cols) {
        const double top = mid - column_height(c.nodes.size()) / 2;
        for (size_t i = 0; i < c.nodes.size(); i++) {
            const Json& node = c.nodes[i];
            const double y = top + double(i) * (box_h + row_gap);
            if (c.wire) {
                const std::string status = text_of(node.value("status", Json()));
                out += box(c.x, y, stroke_of(node), status != "Connected", text_of(node) == "" ? "Cable" : text_of(node), status, node.value("href", ""));
            } else {
                const std::string parent = text_of(node.value("parent", Json()));
                out += box(c.x, y, "currentColor", false, text_of(node), parent == "" ? node.value("type", "") : parent, node.value("href", ""));
            }
        }
    }
    return out + "</svg>";
}

namespace {

// Front and rear ports and circuit terminations are traced as well, though they keep no path of their own.
bool traced(const Entry& e) { return is_path_endpoint(e) || e.key == "dcim.frontport" || e.key == "dcim.rearport" || e.key == "circuits.circuittermination"; }

void on_object(Visit& v, const Entry& e, const Json& row, Extras& extra) {
    if (!traced(e) || row.value("cable_id", Json()).is_null() || !v.store.viewer.can("view", v.store.cat.at("dcim.cable"))) return;
    extra.tabs.push_back({{"label", "Trace"}, {"href", href(e, Store::id(e, row)) + "trace/"}, {"count", nullptr}});
}

// The trace of one endpoint: /<list>/<id>/trace/.
bool page(Visit& v) {
    const std::string& p = v.req.path;
    if (v.posted || !p.ends_with("/trace/")) return false;
    const auto [list, text] = split_id(p.substr(0, p.size() - 6));
    const Entry* e = v.store.cat.by_list_path(list);
    if (!e || !all_digits(text) || !traced(*e)) return false;
    if (!v.store.viewer.can("view", *e) || !v.store.viewer.can("view", v.store.cat.at("dcim.cable"))) return v.not_allowed(), true;
    const Json id = std::stoll(text);
    const Json row = v.store.allowed(*e, id);
    if (row.is_null()) return v.not_found(), true;
    object_header(v, *e, row, p);
    const Json path = v.view.connection(*e, row);
    v.data["summary"] = path.is_null() ? "No cable is attached to this port." : path["summary"];
    v.slots["drawing"] = trace_drawing(path);
    v.show(200, "trace.html", "Trace");
    return true;
}

}  // namespace

extern const Part trace_part;
const Part trace_part{.page = page, .object = on_object};

}  // namespace nbx
