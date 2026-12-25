// Creating and updating many objects from text: the columns of NetBox's bulk import forms (spec/import.json), each row
// turned into the values an edit form would post, then into the input a REST client would send. All rows or none.
#include <format>
#include <fstream>
#include <map>
#include <optional>

#include "core/db.hpp"
#include "core/yaml.hpp"
#include "core/write.hpp"
#include "plugins/describe.hpp"
#include "web/forms.hpp"
#include "web/import.hpp"
#include "web/parts.hpp"

namespace nbx {

extern const Part import_part;

// The columns of each model's bulk import form (spec/import.json), read once.
const Json& import_spec(const std::string& root) {
    static const Json all = [&] {
        std::ifstream in(root + "/spec/import.json");
        if (!in) throw std::runtime_error("cannot read spec/import.json");
        Json spec = Json::parse(in);
        add_plugin_import(spec);
        return spec;
    }();
    return all;
}

namespace {

constexpr size_t max_bytes = 16u << 20, max_rows = 10000;

bool is_digits(const std::string& s) { return !s.empty() && s.size() < 19 && std::ranges::all_of(s, [](unsigned char c) { return std::isdigit(c); }); }

std::vector<std::string> split_on(const std::string& s, char at) {
    std::vector<std::string> out{""};
    for (const char c : s)
        if (c == at) out.emplace_back();
        else out.back() += c;
    return out;
}

using Row = std::vector<std::string>;
using Given = std::map<std::string, std::string>;  // the text of each column of a row, by column name

// RFC 4180: quotes around a value, "" for a quote, line breaks inside quotes; a byte order mark is skipped.
std::vector<Row> csv_rows(std::string_view text, char delimiter) {
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    std::vector<Row> rows;
    Row row;
    std::string cell;
    bool quoted = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (c != '"') cell += c;
            else if (i + 1 < text.size() && text[i + 1] == '"') cell += '"', ++i;
            else quoted = false;
        } else if (c == '"' && cell.empty()) {
            quoted = true;
        } else if (c == delimiter) {
            row.push_back(std::move(cell)), cell.clear();
        } else if (c == '\n' || c == '\r') {
            if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
            row.push_back(std::move(cell)), cell.clear();
            rows.push_back(std::move(row)), row.clear();
        } else {
            cell += c;
        }
    }
    if (quoted) throw BadRequest("A quoted value is not closed.");
    if (!cell.empty() || !row.empty()) row.push_back(std::move(cell)), rows.push_back(std::move(row));
    std::erase_if(rows, [](const Row& r) { return r.size() == 1 && r[0].empty(); });  // blank lines
    return rows;
}

// The delimiter the header line uses: whichever of , ; and tab it has most of.
char delimiter_of(std::string_view text) {
    const std::string_view line = text.substr(0, text.find_first_of("\r\n"));
    char best = ',';
    size_t most = 0;
    for (const char d : {',', ';', '\t'})
        if (const size_t n = std::ranges::count(line, d); n > most) best = d, most = n;
    return best;
}

// One column of the text: a field of the model, or the attribute of the object a reference names ("site.slug").
struct Column {
    std::string name, attr;         // attr: looked up by this attribute of the referenced object; empty: its primary key
    const Entry* target = nullptr;  // the object type a reference names
};

// The object type a field refers to, or null when it holds a plain value.
const Entry* referenced(const Store& s, const Entry& e, const std::string& name) {
    for (const ManyToMany& m : e.model->many_to_many)
        if (m.name == name) return s.cat.find(m.target);
    const Field* f = find_field(*e.model, name);
    if (f && (f->type == Type::ForeignKey || f->type == Type::OneToOne)) return s.cat.find(f->target);
    return nullptr;
}

// Whether a custom field of the type takes values in forms: the column cf_NAME holds one.
bool custom_field(Store& s, const Entry& e, const std::string& name) {
    return !s.db.query("SELECT 1 FROM extras_customfield WHERE name = ?1 AND status = 'active' AND ui_editable = 'yes' AND id IN (SELECT customfield_id FROM extras_customfield_object_types WHERE contenttype_id = ?2)", {name, e.content_type}).empty();
}

// Columns the import takes by hand, never as a value of their own: they narrow the choices of another column
// (see narrowing), or add_links sets what they name in the input of the object (an assigned object, a parent,
// a rear port, an action object). Their objects are checked when they are given.
bool by_hand(const Entry& e, const std::string& name) {
    const std::string& k = e.key;
    if (k == "ipam.ipaddress") return name == "device" || name == "virtual_machine" || name == "interface" || name == "fhrp_group" || name == "is_primary" || name == "is_oob";
    if (k == "ipam.prefix") return name == "vlan_site" || name == "vlan_group";
    if (k == "dcim.device") return name == "manufacturer" || name == "parent" || name == "device_bay";
    if (k == "dcim.coolingfeed" || k == "dcim.powerfeed" || k == "dcim.rackreservation") return name == "site" || name == "location";
    if (k == "dcim.coolingintake") return name == "cooling_outflow_device";
    if (k == "dcim.frontport") return name == "rear_port" || name == "rear_port_position";
    if (k == "dcim.macaddress") return name == "device" || name == "virtual_machine" || name == "interface" || name == "is_primary";
    if (k == "dcim.module") return name == "replicate_components" || name == "adopt_components";
    if (k == "dcim.interface" || k == "virtualization.vminterface") return name == "vlan_group";
    if (k == "extras.eventrule") return name == "action_object";
    if (k == "virtualization.cluster") return name == "site";
    if (k == "vpn.l2vpntermination") return name == "device" || name == "virtual_machine" || name == "interface" || name == "vlan";
    if (k == "vpn.tunneltermination") return name == "device" || name == "virtual_machine" || name == "termination";
    if (k == "wireless.wirelesslink") return name == "site_a" || name == "device_a" || name == "site_b" || name == "device_b";
    return false;
}

// Columns that name an object by its name among the type another column names; the id of the object is posted in
// the field of that type (component_id, scope_id, parent_object_id).
bool named_by_type(const Entry& e, const std::string& name) {
    return (name == "component_name" && e.model && find_field(*e.model, "component_type")) || (name == "scope_name" && e.model && find_field(*e.model, "scope_type")) ||
           (name == "parent" && e.key == "ipam.service");
}

// The type of the object a by-hand column names, for the check that the object exists (null: checked elsewhere).
const char* hand_type(const Entry& e, const std::string& name) {
    if (name == "site" || name == "site_a" || name == "site_b" || name == "vlan_site") return "dcim.site";
    if (name == "location") return "dcim.location";
    if (name == "device" || name == "device_a" || name == "device_b" || name == "cooling_outflow_device") return "dcim.device";
    if (name == "parent" && e.key == "dcim.device") return "dcim.device";
    if (name == "virtual_machine") return "virtualization.virtualmachine";
    if (name == "vlan_group") return "ipam.vlangroup";
    if (name == "manufacturer") return "dcim.manufacturer";
    if (name == "fhrp_group") return "ipam.fhrpgroup";
    return nullptr;
}

// The columns of the header line, checked the way NetBox checks them (validate_csv).
std::vector<Column> columns_of(Store& s, const Entry& e, const Json& fields, const Row& header) {
    std::vector<Column> out;
    for (const std::string& h : header) {
        Column c;
        if (h.starts_with("cf_") && custom_field(s, e, h.substr(3))) {
            out.push_back({h, "", nullptr});
            continue;
        }
        const size_t dot = h.find('.');
        c.name = h.substr(0, dot), c.attr = dot == std::string::npos ? "" : h.substr(dot + 1);
        if (!fields.contains(c.name)) throw BadRequest("Unexpected column header \"" + h + "\" found.");
        const std::string cls = fields[c.name].value("class", "");
        c.target = cls == "CSVContentTypeField" || cls == "CSVMultipleContentTypeField" ? nullptr : referenced(s, e, c.name);  // "app.model" as text
        if (dot != std::string::npos && !c.target) throw BadRequest("Column \"" + c.name + "\" is not a related object; cannot use dots");
        if (!takes_column(s, e, c.name)) throw BadRequest("Unexpected column header \"" + h + "\" found.");
        if (dot == std::string::npos && c.target && fields[c.name].value("to_field_name", Json()).is_string()) c.attr = fields[c.name]["to_field_name"];
        for (const Column& other : out)
            if (other.name == c.name && other.attr == c.attr) throw BadRequest("Duplicate or conflicting column header for \"" + h + "\"");
        out.push_back(std::move(c));
    }
    // A column "id" updates the object of each row instead of creating one, so the other required columns are not needed.
    if (!std::ranges::any_of(out, [](const Column& c) { return c.name == "id"; }))
        for (const auto& [name, f] : fields.items())
            if (f.value("required", false) && !std::ranges::any_of(out, [&](const Column& c) { return c.name == name; }))
                throw BadRequest("Required column header \"" + name + "\" not found.");
    return out;
}

// One row to import: its columns, and the text of each cell.
struct Input {
    std::vector<Column> cols;
    Row cells;
};

Given given_of(const Input& in) {
    Given out;
    for (size_t i = 0; i < in.cols.size(); ++i) {
        out[in.cols[i].name] = in.cells[i];
        if (!in.cols[i].attr.empty()) out[in.cols[i].name + "#"] = in.cols[i].attr;  // "device.id": the attribute looked up by
    }
    return out;
}

// The text of a column of the row ("" when the row has none).
std::string cell_of(const Given& g, const char* column) {
    const auto it = g.find(column);
    return it == g.end() ? std::string() : it->second;
}

// Django's BooleanField reads "false" and "0" as no, an empty value as no, and anything else as yes.
bool flag(const std::string& value) {
    std::string low = value;
    for (char& c : low) c = char(std::tolower(static_cast<unsigned char>(c)));
    return !low.empty() && low != "false" && low != "0";
}

// The id a row gives in its id column, 0 when it has none.
std::int64_t id_in(const Input& in) {
    for (size_t i = 0; i < in.cols.size(); ++i)
        if (in.cols[i].name == "id" && !in.cells[i].empty()) {
            if (!is_digits(in.cells[i])) throw Rejected(400, {{"id", {"Enter a whole number."}}});
            return std::stoll(in.cells[i]);
        }
    return 0;
}

// The id of the object a value names, among those the viewer may see. attr empty: the value is the primary key.
// narrow: filters from other columns of the row (see narrowing).
std::string resolve(Store& s, const Entry& target, const std::string& attr, const std::string& value, const Query::Args& narrow = {}) {
    if (attr.empty()) {
        if (!is_digits(value) || s.allowed(target, Json(std::stoll(value))).is_null()) throw std::invalid_argument("Object not found: " + value);
        return value;
    }
    Query q = s.visible(target);
    try {
        Query::Args filter = narrow;
        filter.push_back({attr, value});
        q.filter(filter);
    } catch (const BadRequest&) {
        throw std::invalid_argument("\"" + attr + "\" is an invalid accessor field name.");
    }
    const std::vector<Json> found = q.select(s.db, "o.id");
    if (found.empty()) throw std::invalid_argument("Object not found: " + value);
    if (found.size() > 1) throw std::invalid_argument("\"" + value + "\" is not a unique value for this field; multiple objects were found");
    return std::to_string(found[0]["id"].get<std::int64_t>());
}

// The id of the object a by-hand column names: looked up by the attribute its header gives ("device.id"), else by name.
std::string ref_id(Store& s, const Entry& target, const Given& g, const char* column, const Query::Args& narrow = {}) {
    const std::string attr = cell_of(g, (std::string(column) + "#").c_str());
    return resolve(s, target, attr.empty() ? "name" : attr, cell_of(g, column), narrow);
}

// The filters a column takes from other columns of its row, as NetBox's import forms narrow their choices: a
// device's rack among the racks of its site and location, a prefix's VLAN among those of its site or group, and so on.
Query::Args narrowing(Store& s, const Entry& e, const std::string& name, const Given& given) {
    const auto value = [&](const char* column) { return cell_of(given, column); };
    Query::Args out;
    const std::string& k = e.key;
    // The object a column names by its name narrows the filter field of this column.
    const auto by = [&](const char* column, const char* type, const char* field) {
        if (!value(column).empty()) out.push_back({field, ref_id(s, s.cat.at(type), given, column)});
    };
    if (k == "dcim.device" && name == "device_type") by("manufacturer", "dcim.manufacturer", "manufacturer_id");
    if (k == "dcim.device" && name == "location") by("site", "dcim.site", "site_id");
    if (k == "dcim.device" && name == "rack") by("site", "dcim.site", "site_id"), by("location", "dcim.location", "location_id");
    if (k == "dcim.device" && name == "parent") by("site", "dcim.site", "site_id");
    if (k == "dcim.module" && name == "module_bay") by("device", "dcim.device", "device_id");
    if (k == "dcim.inventoryitem" && name == "parent") by("device", "dcim.device", "device_id");
    if (k == "dcim.coolingfeed" && name == "cooling_source") by("site", "dcim.site", "site_id");
    if (k == "dcim.coolingfeed" && name == "location") by("site", "dcim.site", "site_id");
    if (k == "dcim.coolingfeed" && name == "rack") by("site", "dcim.site", "site_id"), by("location", "dcim.location", "location_id");
    if (k == "dcim.coolingintake" && name == "cooling_outflow") by(value("cooling_outflow_device").empty() ? "device" : "cooling_outflow_device", "dcim.device", "device_id");
    if (k == "dcim.powerfeed" && name == "power_panel") by("site", "dcim.site", "site_id");
    if (k == "dcim.powerfeed" && name == "location") by("site", "dcim.site", "site_id");
    if (k == "dcim.powerfeed" && name == "rack") by("site", "dcim.site", "site_id"), by("location", "dcim.location", "location_id");
    if (k == "dcim.rackreservation" && name == "location") by("site", "dcim.site", "site_id");
    if (k == "dcim.rackreservation" && name == "rack") by("site", "dcim.site", "site_id"), by("location", "dcim.location", "location_id");
    if ((k == "dcim.interface" || k == "virtualization.vminterface") && (name == "untagged_vlan" || name == "tagged_vlans")) by("vlan_group", "ipam.vlangroup", "group_id");
    if (k == "ipam.prefix" && name == "vlan") {
        by("vlan_site", "dcim.site", "site_id");
        by("vlan_group", "ipam.vlangroup", "group_id");
    }
    if (k == "wireless.wirelesslink" && name == "device_a") by("site_a", "dcim.site", "site_id");
    if (k == "wireless.wirelesslink" && name == "device_b") by("site_b", "dcim.site", "site_id");
    if (k == "wireless.wirelesslink" && name == "interface_a") by("device_a", "dcim.device", "device_id");
    if (k == "wireless.wirelesslink" && name == "interface_b") by("device_b", "dcim.device", "device_id");
    return out;
}

void named_id(Store& s, const std::string& name, const Given& given, Query::Args& out);

// The form values of one row: references by id (several for tags), everything else as the text it has.
Query::Args posted_of(Store& s, const Entry& e, const Input& in) {
    const std::vector<Column>& cols = in.cols;
    const Row& row = in.cells;
    const Given given = given_of(in);
    Query::Args out;
    for (size_t i = 0; i < cols.size(); ++i) {
        const Column& c = cols[i];
        if (c.name == "id" || (e.key == "dcim.cable" && c.name.starts_with("side_"))) continue;  // side columns: add_ends
        try {
            if (by_hand(e, c.name)) {
                if (const char* type = hand_type(e, c.name); type && !row[i].empty()) resolve(s, s.cat.at(type), c.attr.empty() ? "name" : c.attr, row[i], narrowing(s, e, c.name, given));
                continue;
            }
            if (named_by_type(e, c.name)) {
                named_id(s, c.name, given, out);
                continue;
            }
        } catch (const std::invalid_argument& why) {
            throw Rejected(400, {{c.name, {why.what()}}});
        }
        if (e.key == "extras.customfieldchoiceset" && (c.name == "extra_choices" || c.name == "choice_colors")) {  // NetBox's lists are comma separated; the form takes a line each
            std::string lines = row[i];
            std::ranges::replace(lines, ',', '\n');
            out.push_back({c.name, lines});
            continue;
        }
        if (!c.target || row[i].empty()) {
            out.push_back({c.name, row[i]});
            continue;
        }
        const bool many = !find_field(*e.model, c.name);  // a many-to-many, such as tags: comma separated
        for (const std::string& part : many ? split_on(row[i], ',') : Row{row[i]}) {
            try {
                out.push_back({c.name, resolve(s, *c.target, c.attr, part, narrowing(s, e, c.name, given))});
            } catch (const std::invalid_argument& why) {
                throw Rejected(400, {{c.name, {why.what()}}});
            }
        }
    }
    return out;
}

// The id of an object a row names by name, among the type that another column of the row names (the object type
// of a component, the scope of a location-scoped object, the parent of a service), posted as that type's id field.
void named_id(Store& s, const std::string& name, const Given& given, Query::Args& out) {
    const std::string value = cell_of(given, name.c_str());
    if (value.empty()) return;
    const bool component = name == "component_name", scope = name == "scope_name";
    const char* type_column = component ? "component_type" : scope ? "scope_type" : "parent_object_type";
    const std::string type = cell_of(given, type_column);
    const Entry* target = type.empty() ? nullptr : s.cat.find(type);
    if (!target) {
        if (component) throw std::invalid_argument("Component type must be specified when component name is specified");
        if (scope) throw std::invalid_argument("scope_type must be specified when using scope_name");
        throw std::invalid_argument("parent_object_type must be specified when using parent");
    }
    Query::Args narrow;
    if (component && !cell_of(given, "device").empty()) narrow.push_back({"device_id", ref_id(s, s.cat.at("dcim.device"), given, "device")});
    out.push_back({component ? "component_id" : scope ? "scope_id" : "parent_object_id", resolve(s, *target, "name", value, narrow)});
}

// The interface a row names with its device or VM (the column named): an interface of the device, or a VM interface
// of the VM. Returns the object type and id, or nothing when the row names no interface.
std::optional<std::pair<std::string, std::string>> interface_of(Store& s, const Given& g, const char* column) {
    try {
        if (cell_of(g, column).empty()) return std::nullopt;
        if (!cell_of(g, "device").empty()) {
            const std::string device = ref_id(s, s.cat.at("dcim.device"), g, "device");
            return std::pair{std::string("dcim.interface"), resolve(s, s.cat.at("dcim.interface"), "name", cell_of(g, column), {{"device_id", device}})};
        }
        if (!cell_of(g, "virtual_machine").empty()) {
            const std::string vm = ref_id(s, s.cat.at("virtualization.virtualmachine"), g, "virtual_machine");
            return std::pair{std::string("virtualization.vminterface"), resolve(s, s.cat.at("virtualization.vminterface"), "name", cell_of(g, column), {{"virtual_machine_id", vm}})};
        }
        throw std::invalid_argument("Must specify the parent device or VM when assigning an interface");
    } catch (const std::invalid_argument& why) {
        throw Rejected(400, {{column, {why.what()}}});
    }
}

// The cable's terminations a cable's side columns name (NetBox's CableImportForm): components of the devices or power
// panels of a side, given by name. Adds a_terminations and b_terminations to the input of the row.
void add_ends(Store& s, const Input& in, Json& input) {
    Given given = given_of(in);
    for (const char* side : {"a", "b"}) {
        const std::string prefix = std::string("side_") + side + "_";
        if (!given.contains(prefix + "type")) continue;
        const Entry* type = s.cat.find(given[prefix + "type"]);
        if (!type) throw Rejected(400, {{prefix + "type", {"Invalid object type."}}});
        const bool device = find_field(*type->model, "device"), panel = find_field(*type->model, "power_panel");
        if (!device && !panel) throw Rejected(400, {{prefix + "type", {"Components of devices or power panels only."}}});
        const std::string parent_type = device ? "dcim.device" : "dcim.powerpanel", parent_field = device ? "device_id" : "power_panel_id";
        // Parents by name, restricted to the site named in the row when given.
        std::optional<std::string> site;
        if (!given[prefix + "site"].empty()) {
            const Entry& sites = s.cat.at("dcim.site");
            Query q = s.visible(sites);
            q.filter({{"name", given[prefix + "site"]}});
            const std::vector<Json> found = q.select(s.db, "o.id");
            if (found.size() != 1) throw Rejected(400, {{prefix + "site", {"Object not found: " + given[prefix + "site"]}}});
            site = std::to_string(found[0]["id"].get<std::int64_t>());
        }
        const Entry& parents = s.cat.at(parent_type);
        Json ends = Json::array();
        for (const std::string& name : split_on(given[prefix + (device ? "device" : "power_panel")], ',')) {
            Query q = s.visible(parents);
            q.filter({{"name", name}});
            if (site) q.filter({{"site_id", *site}});
            const std::vector<Json> found = q.select(s.db, "o.id");
            if (found.size() != 1) throw Rejected(400, {{prefix + (device ? "device" : "power_panel"), {"Object not found: " + name}}});
            const std::string parent = std::to_string(found[0]["id"].get<std::int64_t>());
            for (const std::string& component : split_on(given[prefix + "name"], ',')) {
                Query c = s.visible(*type);
                c.filter({{parent_field, parent}, {"name", component}});
                const std::vector<Json> got = c.select(s.db, "o.id");
                if (got.size() != 1) throw Rejected(400, {{prefix + "name", {"Object not found: " + component}}});
                ends.push_back({{"object_type", type->key}, {"object_id", got[0]["id"]}});
            }
        }
        input[std::string(side) + "_terminations"] = ends;
    }
}

// The input that the by-hand columns of a row add to the object, as the NetBox form's save() sets it: a cable's ends,
// an address's or MAC's interface, a device's parent (its site and rack), a port's rear port, a module's components,
// an event rule's action object. adding: the row creates the object (a termination needs an interface or a VLAN then).
void add_links(Store& s, const Entry& e, const Input& in, Json& input, bool adding) {
    const Given g = given_of(in);
    if (e.key == "dcim.cable") return add_ends(s, in, input);
    if (e.key == "dcim.module") {
        if (g.contains("replicate_components")) input["replicate_components"] = flag(g.at("replicate_components"));
        if (g.contains("adopt_components")) input["adopt_components"] = flag(g.at("adopt_components"));
        return;
    }
    if (e.key == "ipam.ipaddress") {
        if (!cell_of(g, "fhrp_group").empty()) {
            input["assigned_object_type"] = "ipam.fhrpgroup";
            input["assigned_object_id"] = std::stoll(resolve(s, s.cat.at("ipam.fhrpgroup"), "name", cell_of(g, "fhrp_group")));
        } else if (const auto target = interface_of(s, g, "interface")) {
            input["assigned_object_type"] = target->first;
            input["assigned_object_id"] = std::stoll(target->second);
        }
        const bool primary = g.contains("is_primary") && flag(g.at("is_primary")), oob = g.contains("is_oob") && flag(g.at("is_oob"));
        const bool device = !cell_of(g, "device").empty(), vm = !cell_of(g, "virtual_machine").empty(), interface = !cell_of(g, "interface").empty();
        if (primary && !device && !vm) throw Rejected(400, {{"is_primary", {"No device or virtual machine specified; cannot set as primary IP"}}});
        if (oob && !device) throw Rejected(400, {{"is_oob", {"No device specified; cannot set as out-of-band IP"}}});
        if (oob && vm) throw Rejected(400, {{"is_oob", {"Cannot set out-of-band IP for virtual machines"}}});
        if (primary && !interface) throw Rejected(400, {{"is_primary", {"No interface specified; cannot set as primary IP"}}});
        if (oob && !interface) throw Rejected(400, {{"is_oob", {"No interface specified; cannot set as out-of-band IP"}}});
        return;
    }
    if (e.key == "dcim.macaddress") {
        if (const auto target = interface_of(s, g, "interface")) {
            input["assigned_object_type"] = target->first;
            input["assigned_object_id"] = std::stoll(target->second);
        }
        return;
    }
    if (e.key == "vpn.l2vpntermination") {
        const bool device = !cell_of(g, "device").empty(), vm = !cell_of(g, "virtual_machine").empty(), interface = !cell_of(g, "interface").empty(), vlan = !cell_of(g, "vlan").empty();
        if (device && vm) throw Rejected(400, {{"non_field_errors", {"Cannot import device and VM interface terminations simultaneously."}}});
        if (adding && !interface && !vlan) throw Rejected(400, {{"non_field_errors", {"Each termination must specify either an interface or a VLAN."}}});
        if (interface && vlan) throw Rejected(400, {{"non_field_errors", {"Cannot assign both an interface and a VLAN."}}});
        if (vlan) {
            input["assigned_object_type"] = "ipam.vlan";
            input["assigned_object_id"] = std::stoll(resolve(s, s.cat.at("ipam.vlan"), "name", cell_of(g, "vlan")));
        } else if (const auto target = interface_of(s, g, "interface")) {
            input["assigned_object_type"] = target->first;
            input["assigned_object_id"] = std::stoll(target->second);
        }
        return;
    }
    if (e.key == "vpn.tunneltermination") {
        if (const auto target = interface_of(s, g, "termination")) {
            input["termination_type"] = target->first;
            input["termination_id"] = std::stoll(target->second);
        }
        return;
    }
    if (e.key == "dcim.frontport") {  // the rear port is mapped to the front port's first position (NetBox's form)
        if (cell_of(g, "rear_port").empty()) return;
        std::int64_t rear;
        std::int64_t position = 1;
        try {
            const std::string device = ref_id(s, s.cat.at("dcim.device"), g, "device");
            rear = std::stoll(resolve(s, s.cat.at("dcim.rearport"), "name", cell_of(g, "rear_port"), {{"device_id", device}}));
        } catch (const std::invalid_argument& why) {
            throw Rejected(400, {{"rear_port", {why.what()}}});
        }
        if (!cell_of(g, "rear_port_position").empty()) {
            if (!is_digits(cell_of(g, "rear_port_position")) || std::stoll(cell_of(g, "rear_port_position")) < 1) throw Rejected(400, {{"rear_port_position", {"Enter a whole number, 1 or more."}}});
            position = std::stoll(cell_of(g, "rear_port_position"));
        }
        Json list = Json::array();
        list.push_back({{"position", 1}, {"rear_port", rear}, {"rear_port_position", position}});
        input["rear_ports"] = list;
        return;
    }
    if (e.key == "dcim.device" && !cell_of(g, "parent").empty()) {  // a child device takes the site and rack of its parent
        try {
            Query::Args narrow;
            if (!cell_of(g, "site").empty()) narrow.push_back({"site_id", ref_id(s, s.cat.at("dcim.site"), g, "site")});
            const std::string parent = ref_id(s, s.cat.at("dcim.device"), g, "parent", narrow);
            const std::vector<Json> row = s.db.query("SELECT site_id, rack_id FROM dcim_device WHERE id = ?1", {std::stoll(parent)});
            input["site"] = row[0]["site_id"], input["rack"] = row[0]["rack_id"];
        } catch (const std::invalid_argument& why) {
            throw Rejected(400, {{"parent", {why.what()}}});
        }
        return;
    }
    if (e.key == "extras.eventrule" && g.contains("action_object")) {
        const std::string action = cell_of(g, "action_type"), object = cell_of(g, "action_object");
        const char* type = action == "webhook" ? "extras.webhook" : action == "script" ? "extras.script" : action == "notification" ? "extras.notificationgroup" : nullptr;
        if (!type) return;
        if (object.empty()) throw Rejected(400, {{"action_object", {"This action type requires a target object."}}});
        try {
            input["action_object_id"] = std::stoll(resolve(s, s.cat.at(type), "name", object));
        } catch (const std::invalid_argument&) {
            throw Rejected(400, {{"action_object", {object + " not found"}}});
        }
        input["action_object_type"] = type;
    }
}

// What a row does once its object is saved, with the id it has: a child device goes into its bay, a MAC address
// becomes its interface's primary MAC address, an address becomes the primary or out-of-band IP of its device or VM
// (and is cleared again when the row says no, as NetBox does).
void after_save(Store& s, Writer& w, const Entry& e, const Input& in, std::int64_t id) {
    const Given g = given_of(in);
    if (e.key == "dcim.device" && !cell_of(g, "device_bay").empty()) {
        try {
            Query::Args narrow;
            if (!cell_of(g, "parent").empty()) narrow.push_back({"device_id", ref_id(s, s.cat.at("dcim.device"), g, "parent")});
            const std::string bay = resolve(s, s.cat.at("dcim.devicebay"), "name", cell_of(g, "device_bay"), narrow);
            w.update(s.cat.at("dcim.devicebay"), Json(std::stoll(bay)), {{"installed_device", id}}, true);
        } catch (const std::invalid_argument& why) {
            throw Rejected(400, {{"device_bay", {why.what()}}});
        }
        return;
    }
    if (e.key == "dcim.macaddress" && g.contains("is_primary") && flag(g.at("is_primary"))) {
        if (const auto target = interface_of(s, g, "interface")) w.update(s.cat.at(target->first), Json(std::stoll(target->second)), {{"primary_mac_address", id}}, true);
        return;
    }
    if (e.key != "ipam.ipaddress") return;
    const bool device = !cell_of(g, "device").empty(), vm = !cell_of(g, "virtual_machine").empty();
    const std::string parent_type = device ? "dcim.device" : "virtualization.virtualmachine";
    if (!device && !vm) return;
    const std::string address = cell_of(g, "address");
    const bool v6 = address.contains(':');
    const std::string parent = ref_id(s, s.cat.at(parent_type), g, device ? "device" : "virtual_machine");
    const Entry& owner = s.cat.at(parent_type);
    const std::string primary = v6 ? "primary_ip6" : "primary_ip4";
    if (g.contains("is_primary")) {
        const Json current = s.db.scalar("SELECT " + std::string(find_field(*owner.model, primary)->column) + " FROM " + std::string(owner.model->table) + " WHERE id = ?1", {std::stoll(parent)});
        if (flag(g.at("is_primary"))) w.update(owner, Json(std::stoll(parent)), {{primary, id}}, true);
        else if (current == id) w.update(owner, Json(std::stoll(parent)), {{primary, Json()}}, true);
    }
    if (device && g.contains("is_oob")) {
        const Json current = s.db.scalar("SELECT oob_ip_id FROM dcim_device WHERE id = ?1", {std::stoll(parent)});
        if (flag(g.at("is_oob"))) w.update(owner, Json(std::stoll(parent)), {{"oob_ip", id}}, true);
        else if (current == id) w.update(owner, Json(std::stoll(parent)), {{"oob_ip", Json()}}, true);
    }
}

// The message for a refusal of row n, as "Row 3 name: ..." (the field is left out when the refusal is about the row).
std::string row_error(size_t n, const Json& body) {
    std::string out;
    for (const auto& [field, text] : body.items()) {
        std::string msg = text.is_string() ? text.get<std::string>() : text.dump();
        if (text.is_array() && !text.empty()) msg = text[0].is_string() ? text[0].get<std::string>() : text[0].dump();
        out += (out.empty() ? "" : "; ") + std::format("Row {}{}: {}", n, field == "detail" || field == "non_field_errors" ? "" : " " + field, msg);
    }
    return out;
}

// Imports the rows in order, so a row may name an object an earlier row created. The text of the first refusal, or "".
std::string import_rows(Visit& v, const Entry& e, const std::vector<Input>& rows) {
    Transaction t(v.store.db);
    Writer w = v.writer();
    for (size_t n = 1; n <= rows.size(); ++n) {
        try {
            const Input& in = rows[n - 1];
            const std::int64_t id = id_in(in);
            const Query::Args posted = posted_of(v.store, e, in);
            if (id) {
                const Json current = v.store.allowed(e, Json(id), "change");
                if (current.is_null()) throw Rejected(400, {{"id", {"Object not found: " + std::to_string(id)}}});
                Json input = form_input(v.store, e, current, posted);
                add_links(v.store, e, in, input, false);
                if (!input.empty()) w.update(e, Json(id), input, true);
                after_save(v.store, w, e, in, id);
            } else {
                Json input = form_input(v.store, e, Json(), posted);
                add_links(v.store, e, in, input, true);
                const std::int64_t made = w.create(e, input);
                after_save(v.store, w, e, in, made);
            }
            v.store.forget();
        } catch (const Rejected& why) {
            v.store.forget();
            return row_error(n, why.body);
        }
    }
    w.commit(t);
    return "";
}

// The import form, with what was posted kept in it and the columns of the type listed.
void show_form(Visit& v, const Entry& e, const Json& spec, const std::string& error, const std::string& data, const std::string& format, const std::string& delimiter) {
    Json columns = Json::array();
    for (const auto& [name, f] : spec.at("fields").items())
        columns.push_back({{"name", name}, {"required", f.value("required", false)}, {"to", f.value("to_field_name", Json()).is_string() ? f["to_field_name"] : Json("")}});
    Json formats = Json::array(), delimiters = Json::array();
    for (const auto& [value, label] : std::initializer_list<std::pair<std::string, std::string>>{{"auto", "Auto"}, {"csv", "CSV"}, {"json", "JSON"}, {"yaml", "YAML"}})
        formats.push_back({{"value", value}, {"label", label}, {"on", value == format}});
    for (const auto& [value, label] : std::initializer_list<std::pair<std::string, std::string>>{{"", "Auto"}, {",", ","}, {";", ";"}, {"tab", "Tab"}})
        delimiters.push_back({{"value", value}, {"label", label}, {"on", value == delimiter}});
    v.data["columns"] = columns, v.data["formats"] = formats, v.data["delimiters"] = delimiters;
    v.data["error"] = error, v.data["data"] = data;
    v.data["plural"] = capital(e.model->label_plural), v.data["list"] = e.list_path, v.data["action"] = e.list_path + "import/";
    v.show(200, "import.html", "Import " + capital(e.model->label_plural));
}

// The rows of JSON or YAML: each object is a row, with the keys it has as its columns.
std::vector<Input> document_rows(Store& s, const Entry& e, const Json& fields, const std::vector<Json>& objects) {
    std::vector<Input> out;
    for (const Json& object : objects) {
        if (!object.is_object()) throw BadRequest("Each row needs to be an object with the columns as keys.");
        Row header, cells;
        for (const auto& [key, value] : object.items()) {
            header.push_back(key);
            if (value.is_null()) cells.push_back("");
            else if (value.is_string()) cells.push_back(value.get<std::string>());
            else if (value.is_array()) {  // a list of values: tags, or several objects
                std::string joined;
                for (const Json& x : value) joined += (joined.empty() ? "" : ",") + (x.is_string() ? x.get<std::string>() : x.dump());
                cells.push_back(joined);
            } else cells.push_back(value.dump());  // numbers and booleans as text; a JSON field is given as JSON text
        }
        out.push_back({columns_of(s, e, fields, header), std::move(cells)});
    }
    return out;
}

// The component lists of a device, module or rack type document, in the order NetBox creates them (its
// DeviceTypeImportView): a front port's mapping to a rear port comes after both.
const std::vector<std::pair<std::string, std::string>> component_lists{
    {"console-ports", "dcim.consoleporttemplate"}, {"console-server-ports", "dcim.consoleserverporttemplate"},
    {"power-ports", "dcim.powerporttemplate"}, {"power-outlets", "dcim.poweroutlettemplate"},
    {"cooling-intakes", "dcim.coolingintaketemplate"}, {"cooling-outflows", "dcim.coolingoutflowtemplate"},
    {"interfaces", "dcim.interfacetemplate"}, {"rear-ports", "dcim.rearporttemplate"},
    {"front-ports", "dcim.frontporttemplate"}, {"port-mappings", "dcim.porttemplatemapping"},
    {"module-bays", "dcim.modulebaytemplate"}, {"device-bays", "dcim.devicebaytemplate"},
    {"inventory-items", "dcim.inventoryitemtemplate"},
};

// The id of the template of a parent (device or module type) that has the name given.
std::string template_named(Store& s, const Entry& part, const std::string& parent_field, std::int64_t parent, const std::string& name) {
    const std::vector<Json> found = s.db.query("SELECT id FROM " + std::string(part.model->table) + " WHERE name = ?1 AND " + parent_field + "_id = ?2", {name, parent});
    if (found.size() != 1) throw std::invalid_argument("Object not found: " + name);
    return std::to_string(found[0]["id"].get<std::int64_t>());
}

// A front port template mapped to a rear port template of the same type. NetBox saves these itself, without an API
// endpoint, so this writes the row directly; the rows of the same type are looked up by name.
void map_ports(Store& s, const std::string& parent_field, std::int64_t parent, const Json& item) {
    const auto name_of = [&](const char* key) {
        if (!item.contains(key) || !item[key].is_string()) throw Rejected(400, {{"port-mappings", {std::string(key) + " is required."}}});
        return item[key].get<std::string>();
    };
    const auto position_of = [&](const char* key) {
        const Json value = item.value(key, Json(1));
        if (!value.is_number_integer() || value.get<std::int64_t>() < 1) throw Rejected(400, {{key, {"Enter a whole number, 1 or more."}}});
        return value.get<std::int64_t>();
    };
    std::int64_t front, rear;
    try {
        front = std::stoll(template_named(s, s.cat.at("dcim.frontporttemplate"), parent_field, parent, name_of("front_port")));
        rear = std::stoll(template_named(s, s.cat.at("dcim.rearporttemplate"), parent_field, parent, name_of("rear_port")));
    } catch (const std::invalid_argument& why) {
        throw Rejected(400, {{"port-mappings", {why.what()}}});
    }
    const std::int64_t front_position = position_of("front_port_position"), rear_position = position_of("rear_port_position");
    if (s.db.scalar("SELECT 1 FROM dcim_porttemplatemapping WHERE front_port_id = ?1 AND front_port_position = ?2", {front, front_position}).is_number() ||
        s.db.scalar("SELECT 1 FROM dcim_porttemplatemapping WHERE rear_port_id = ?1 AND rear_port_position = ?2", {rear, rear_position}).is_number())
        throw Rejected(400, {{"port-mappings", {"This port position is already mapped."}}});
    const std::string now = now_text();
    s.db.insert("dcim_porttemplatemapping", {{"created", now}, {"last_updated", now}, {"device_type_id", parent_field == "device_type" ? Json(parent) : Json()},
        {"module_type_id", parent_field == "module_type" ? Json(parent) : Json()}, {"front_port_id", front}, {"front_port_position", front_position},
        {"rear_port_id", rear}, {"rear_port_position", rear_position}});
}

// The component templates of one list of a document, created for the type with the id given.
void add_components(Store& s, Writer& w, const Json& doc, const std::string& parent_field, std::int64_t parent) {
    for (const auto& [key, type] : component_lists) {
        if (!doc.contains(key)) continue;
        if (!doc.at(key).is_array()) throw Rejected(400, {{key, {"Must be a list."}}});
        const Entry& part = s.cat.at(type);
        for (const Json& item : doc.at(key)) {
            if (!item.is_object()) throw Rejected(400, {{key, {"Must be a dictionary."}}});
            if (key == "port-mappings") {
                map_ports(s, parent_field, parent, item);
                continue;
            }
            Json input = Json::object();
            try {
                for (const auto& [k, value] : item.items()) {
                    if (value.is_null()) continue;  // null is left out
                    const bool named = (k == "parent" && key == "inventory-items") || k == "role" || k == "manufacturer" || k == "module_bay_types";
                    if (named && !(k == "module_bay_types" ? value.is_array() : value.is_string()))
                        throw Rejected(400, {{key, {"Key " + k + " must be a name."}}});
                    if (k == "parent" && key == "inventory-items") {
                        input[k] = std::stoll(template_named(s, part, parent_field, parent, value.get<std::string>()));
                    } else if (k == "role" || k == "manufacturer") {
                        input[k] = std::stoll(resolve(s, s.cat.at(k == "role" ? "dcim.inventoryitemrole" : "dcim.manufacturer"), "name", value.get<std::string>()));
                    } else if (k == "module_bay_types") {  // by name, among the module bay types the person may see
                        Json ids = Json::array();
                        for (const Json& name : value) {
                            if (!name.is_string()) throw Rejected(400, {{key, {"Key " + k + " must be a list of names."}}});
                            ids.push_back(std::stoll(resolve(s, s.cat.at("dcim.modulebaytype"), "name", name.get<std::string>())));
                        }
                        input[k] = ids;
                    } else if (const Field* f = find_field(*part.model, k); f && !f->target.empty() && value.is_string()) {
                        // a template of the same type, by its name (power port, parent, bridge, cooling intake)
                        input[k] = std::stoll(template_named(s, s.cat.at(std::string(f->target)), parent_field, parent, value.get<std::string>()));
                    } else if (find_field(*part.model, k)) {
                        input[k] = value;
                    }  // other keys are left out, as NetBox's forms leave them out
                }
            } catch (const std::invalid_argument& why) {
                throw Rejected(400, {{key, {why.what()}}});
            }
            input[parent_field] = parent;
            w.create(part, input);
        }
    }
}

// Device, module and rack types from documents: the type's own fields, then its component templates.
std::string import_types(Visit& v, const Entry& e, const Json& fields, const std::vector<Json>& docs) {
    Transaction t(v.store.db);
    Writer w = v.writer();
    const std::string parent_field = e.key == "dcim.moduletype" ? "module_type" : "device_type";
    for (size_t n = 1; n <= docs.size(); ++n) {
        try {
            if (!docs[n - 1].is_object()) throw Rejected(400, {{"detail", {"Each row needs to be an object with the columns as keys."}}});
            Json own = docs[n - 1];
            for (const auto& [key, type] : component_lists) own.erase(key);
            const Input in = document_rows(v.store, e, fields, {own}).front();
            const Query::Args posted = posted_of(v.store, e, in);
            // A document with an id updates that type; its component lists are added to it, as NetBox does.
            const std::int64_t given = id_in(in);
            std::int64_t id = given;
            if (given) {
                const Json current = v.store.allowed(e, Json(given), "change");
                if (current.is_null()) throw Rejected(400, {{"id", {"Object not found: " + std::to_string(given)}}});
                const Json input = form_input(v.store, e, current, posted);
                if (!input.empty()) w.update(e, Json(given), input, true);
            } else {
                id = w.create(e, form_input(v.store, e, Json(), posted));
            }
            if (e.key != "dcim.racktype") add_components(v.store, w, docs[n - 1], parent_field, id);
            v.store.forget();
        } catch (const Rejected& why) {
            v.store.forget();
            return row_error(n, why.body);
        }
    }
    w.commit(t);
    return "";
}

// Imports the rows of the text, which is CSV, JSON or YAML; all rows or none.
bool page(Visit& v) {
    const auto [base, last] = split_id(v.req.path);
    const Entry* e = v.store.cat.by_list_path(base);
    if (!e || last != "import") return false;
    const Json& spec = import_spec(v.root);
    if (!spec.contains(e->key)) return v.message(404, "Not available", "This type of object cannot be imported yet."), true;
    if (!v.store.viewer.can("add", *e)) return v.not_allowed(), true;
    const std::string upload = v.arg("file"), data = upload.empty() ? v.arg("data") : upload;
    const std::string format = v.arg("format").empty() ? "auto" : v.arg("format"), delimiter = v.arg("delimiter");
    if (!v.posted) return show_form(v, *e, spec.at(e->key), "", "", format, ""), true;
    std::string error;
    bool types = false;  // a type's document is imported by import_types
    try {
        if (data.size() > max_bytes) throw BadRequest("The data is larger than 16 MB.");
        const Json& fields = spec.at(e->key).at("fields");
        const std::string_view start = std::string_view(data).substr(std::min(data.find_first_not_of(" \t\r\n"), data.size()));
        const bool json = format == "json" || (format == "auto" && (start.starts_with('{') || start.starts_with('[')));
        const bool yaml = format == "yaml" || (format == "auto" && start.starts_with("---"));
        std::vector<Input> rows;
        if (json || yaml) {
            std::vector<Json> objects;
            if (json) {
                const Json doc = parse_json(data);
                if (doc.is_discarded()) throw BadRequest("This is not JSON.");
                if (doc.is_array()) objects.assign(doc.begin(), doc.end());
                else objects.push_back(doc);
            } else {
                try {
                    for (const Json& doc : parse_yaml_all(data)) {
                        if (doc.is_array()) objects.insert(objects.end(), doc.begin(), doc.end());
                        else if (!doc.is_null()) objects.push_back(doc);
                    }
                } catch (const YamlError& why) {
                    throw BadRequest(std::string("This is not YAML: ") + why.what());
                }
            }
            if (objects.empty()) throw BadRequest("There is no row to import.");
            if (objects.size() > max_rows) throw BadRequest("Import at most 10000 rows at a time.");
            if (e->key == "dcim.devicetype" || e->key == "dcim.moduletype" || e->key == "dcim.racktype") {
                types = true;  // with their component templates
                error = import_types(v, *e, fields, objects);
            } else {
                rows = document_rows(v.store, *e, fields, objects);
            }
        } else {
            const char sep = delimiter == ";" ? ';' : delimiter == "tab" ? '\t' : delimiter == "," ? ',' : delimiter_of(data);
            std::vector<Row> lines = csv_rows(data, sep);
            if (lines.size() < 2) throw BadRequest("There is no row to import.");
            if (lines.size() - 1 > max_rows) throw BadRequest("Import at most 10000 rows at a time.");
            const std::vector<Column> cols = columns_of(v.store, *e, fields, lines[0]);
            for (size_t n = 1; n < lines.size(); ++n) {
                if (lines[n].size() != cols.size()) throw BadRequest(std::format("Row {}: Expected {} columns but found {}", n, cols.size(), lines[n].size()));
                rows.push_back({cols, std::move(lines[n])});
            }
        }
        if (!types && error.empty()) error = import_rows(v, *e, rows);
        if (error.empty()) return v.go(e->list_path), true;
    } catch (const BadRequest& why) {
        error = why.what();
    }
    show_form(v, *e, spec.at(e->key), error, data, format, delimiter);
    return true;
}

// The import button, for those who may add objects of the type.
void list(Visit& v, const Entry& e, Extras& extra) {
    if (import_spec(v.root).contains(e.key) && v.store.viewer.can("add", e)) extra.actions.push_back({{"label", "Import"}, {"href", e.list_path + "import/"}});
}

}  // namespace

bool takes_column(Store& s, const Entry& e, const std::string& name) {
    return name == "id" || referenced(s, e, name) || find_field(*e.model, name) || (e.key == "dcim.cable" && name.starts_with("side_")) || by_hand(e, name) ||
           named_by_type(e, name);
}


const Part import_part{.page = page, .list = list};

}  // namespace nbx
