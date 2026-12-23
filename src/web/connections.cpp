// NetBox's console, power and interface connections: read-only lists of ports whose cable path reaches an endpoint.
#include "web/connections.hpp"

#include "web/parts.hpp"
#include "web/visit.hpp"

namespace nbx {
namespace {

struct Kind {
    std::string_view path, key, title, end, file;  // end: the label of the port's column
};
const std::vector<Kind>& kinds() {
    static const std::vector<Kind> all{
        {"/dcim/console-connections/", "dcim.consoleport", "Console Connections", "Console Port", "netbox_console_connections.csv"},
        {"/dcim/power-connections/", "dcim.powerport", "Power Connections", "Power Port", "netbox_power_connections.csv"},
        {"/dcim/interface-connections/", "dcim.interface", "Interface Connections", "Interface", "netbox_interface_connections.csv"},
    };
    return all;
}

// The same columns as NetBox's tables, for the same rows: ports with a complete path. q: NetBox's search, by device name or cable label.
Shape shape_of(const Kind& k, bool all, const std::string& q) {
    Shape shape{std::string(k.path), "o._path_id IN (SELECT id FROM dcim_cablepath WHERE is_complete = 1)",
                {{"Device", "device", "device"}, {std::string(k.end), "name", "name"}, {"Connection", "connection", "connection"}, {"Reachable", "reachable", "reachable"}},
                all};
    if (!q.empty())
        shape.narrow = [q](Query& query) {
            const std::string device = query.param(q), label = query.param(q);
            query.where("(EXISTS (SELECT 1 FROM dcim_device d WHERE d.id = o.device_id AND instr(lower(d.name), lower(" + device + ")) > 0)"
                        " OR EXISTS (SELECT 1 FROM dcim_cable c WHERE c.id = o.cable_id AND instr(lower(c.label), lower(" + label + ")) > 0))");
        };
    return shape;
}

// The text of a cell: its own, else those of its items, each followed by its "sep" (", " when it has none).
std::string words(const Json& cell) {
    if (cell.value("text", "") != "") return cell["text"].get<std::string>();
    std::string out, sep;
    if (cell.contains("items"))
        for (const Json& item : cell["items"]) {
            const std::string w = words(item);
            if (w.empty()) continue;
            out += (out.empty() ? "" : sep) + w;
            sep = item.value("sep", ", ");
        }
    return out;
}

std::string csv_field(const std::string& text) {
    if (text.find_first_of(",\"\r\n") == std::string::npos) return text;
    std::string out = "\"";
    for (const char c : text) out += c == '"' ? std::string("\"\"") : std::string(1, c);
    return out + "\"";
}

// The rows as the list shows them, every one of them.
void export_csv(Visit& v, const Entry& e, const Kind& k) {
    Query::Args args;
    for (const auto& [name, value] : v.args())
        if (name != "export" && name != "page" && name != "per_page" && name != "q") args.push_back({name, value});
    const Shape shape = shape_of(k, true, v.arg("q"));
    const Json table = v.view.table(e, args, false, &shape);
    std::string text;
    for (size_t i = 0; i < table["head"].size(); ++i) text += (i ? "," : "") + csv_field(table["head"][i]["label"].get<std::string>());
    for (const Json& row : table["rows"]) {
        text += "\n";
        for (size_t i = 0; i < row["cells"].size(); ++i) {
            std::string value = words(row["cells"][i]);
            if (table["head"][i]["name"] == "reachable" && !value.empty()) value = value == "Yes" ? "True" : "False";  // NetBox writes the boolean itself
            text += (i ? "," : "") + csv_field(value);
        }
    }
    v.send(text + "\n", "text/csv; charset=utf-8", std::string(k.file));
}

bool page(Visit& v) {
    const Kind* kind = nullptr;
    for (const Kind& k : kinds())
        if (v.req.path == k.path) kind = &k;
    if (!kind) return false;
    const Entry& e = v.store.cat.at(kind->key);
    if (!v.store.viewer.can("view", e)) return v.not_allowed(), true;
    if (v.req.has_param("export")) return export_csv(v, e, *kind), true;
    if (v.arg("panel") == "filters") return v.data["panel"] = v.view.filter_panel(e, v.args(), v.root), v.render(200, "_filter_panel.html"), true;
    const Shape shape = shape_of(*kind, false, v.arg("q"));
    Query::Args args;  // q is in the shape: the generic search would not match NetBox's
    for (const auto& [name, value] : v.args())
        if (name != "q") args.push_back({name, value});
    int status = 200;
    v.data["error"] = "";
    try {
        v.data["table"] = v.view.table(e, args, false, &shape);
    } catch (const BadRequest& error) {
        v.data["table"] = nullptr, v.data["error"] = error.what();
        status = 400;
    }
    if (v.req.has_param("embed")) return v.render(status, "_table.html"), true;
    v.data["filters"] = v.view.filters(e, v.args());
    v.data["panel"] = v.view.filter_panel(e, v.args(), v.root);
    v.data["list"] = shape.list_path;
    v.data["add"] = "";
    v.data["extra_actions"] = Json::array({{{"label", "Export"}, {"href", std::string(kind->path) + "?export"}, {"post", false}}});
    if (!v.partial) return v.show(status, "list.html", std::string(kind->title)), true;
    v.data["title"] = std::string(kind->title);
    v.render(200, "_results.html");
    return true;
}

}  // namespace

std::string_view connection_type(std::string_view path) {
    for (const Kind& k : kinds())
        if (k.path == path) return k.key;
    return {};
}

extern const Part connections_part;
const Part connections_part{.page = page};

}  // namespace nbx
