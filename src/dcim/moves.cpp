#include "dcim/moves.hpp"

#include <algorithm>
#include <format>
#include <regex>

#include "dcim/trace.hpp"

namespace nbx {

std::vector<std::string> raw_positions(Writer& w, Json bay) {
    std::vector<std::string> raw;
    std::set<Json> seen;
    while (!bay.is_null()) {
        if (!seen.insert(bay).second) refuse("Module bay hierarchy contains a cycle.");
        const Json b = w.get("dcim.modulebay", bay);
        raw.insert(raw.begin(), b["position"].is_string() ? b["position"].get<std::string>() : "");
        bay = b["module_id"].is_null() ? Json() : w.get("dcim.module", b["module_id"])["module_bay_id"];
    }
    return raw;
}

std::vector<std::string> resolve_positions(std::vector<std::string> raw) {
    std::string inner;
    for (size_t i = raw.size(); i--;) {
        if (i + 1 < raw.size())
            for (size_t at; (at = raw[i].find("{module}")) != std::string::npos && !inner.contains("{module}");) raw[i].replace(at, 8, inner);
        inner = raw[i];
    }
    return raw;
}

std::string fill_in(std::string text, const std::vector<std::string>& positions, bool module, const Json& device) {
    if (module && text.contains("{module}")) {
        size_t count = 0;
        for (size_t at = 0; (at = text.find("{module}", at)) != std::string::npos; at += 8) ++count;
        if (count != 1 && count != positions.size()) refuse(std::format("Cannot install module with placeholder values in a module bay tree {} levels deep but {} placeholders given.", positions.size(), count));
        for (size_t i = count == 1 ? positions.size() - 1 : 0, at = 0; i < positions.size(); ++i) {
            if (positions[i].empty()) refuse("Cannot install module with placeholder values in a module bay with no position defined.");
            at = text.find("{module}", at);
            text.replace(at, 8, positions[i]);
            at += positions[i].size();
        }
    }
    static const std::regex chassis(R"(\{vc_position(:([^}]*))?\})");
    for (std::smatch m; text.size() <= 10000 && std::regex_search(text, m, chassis);) {
        const std::string value = !device["virtual_chassis_id"].is_null() && !device["vc_position"].is_null() ? device["vc_position"].dump() : m[1].matched ? m[2].str() : "0";
        text = m.prefix().str() + value + m.suffix().str();
    }
    return text;
}

namespace {

const std::vector<std::string> kinds{"consoleport", "consoleserverport", "coolingintake", "coolingoutflow", "frontport", "interface", "poweroutlet", "powerport", "rearport"};
constexpr size_t sample = 5;  // names quoted in a message

struct Part {
    Json row;
    std::string name, label;
    Json position, parent;  // of bays only
    int level = 0;
};

std::string joined(const std::vector<std::string>& list, const char* by) {
    std::string out;
    for (const std::string& x : list) out += (out.empty() ? "" : by) + x;
    return out;
}

// What a move involves, and what everything is called afterwards.
class Plan {
public:
    Plan(Writer& w, const Json& was, const Json& device, const Json& bay) : w_(w), module_(was), device_(device), bay_(bay), elsewhere_(was["device_id"] != device["id"]) {
        discover();
        rename();
    }

    void check() {
        if (bay_["device_id"] != device_["id"]) errors_.push_back("Module bay " + w_.name("dcim.modulebay", bay_["id"]) + " does not belong to device " + w_.name("dcim.device", device_["id"]) + ".");
        if (inside()) errors_.push_back("A module bay cannot belong to a module installed within it.");
        if (elsewhere_) check_ties();
        check_names();
        check_lengths();
        if (!unresolved_.empty())
            errors_.push_back("Moving this module would require template-derived values that cannot be resolved for the destination bay hierarchy: " + joined(unresolved_, "; ") +
                              ". Choose a destination at a compatible nesting depth or rename the affected components manually before moving.");
        if (!errors_.empty()) throw Rejected(400, {{all_fields, errors_}});
    }

    void apply() {
        if (elsewhere_)
            for (size_t i = 1; i < modules_.size(); ++i) {
                Object m = moved("dcim.module", modules_[i]["id"]);
                m["device_id"] = device_["id"];
                w_.save(m);
            }
        std::ranges::stable_sort(bays_, {}, &Part::level);  // outer ones first, as paths follow their parents
        for (const Part& p : bays_) {
            Object b = moved("dcim.modulebay", p.row["id"]);
            b["name"] = p.name, b["label"] = p.label, b["position"] = p.position, b["parent_id"] = p.parent;
            if (elsewhere_) b["device_id"] = device_["id"];
            if (elsewhere_ || b.row != b.stored) w_.save(b);
        }
        for (const std::string& kind : kinds)
            for (const Part& p : parts_[kind]) {
                Object c = moved("dcim." + kind, p.row["id"]);
                c["name"] = p.name, c["label"] = p.label;
                if (elsewhere_) c["device_id"] = device_["id"];
                if (elsewhere_ || c.row != c.stored) w_.save(c);
            }
        if (elsewhere_)
            for (const Json& r : w_.db.query("SELECT id FROM dcim_portmapping WHERE front_port_id IN (" + ids("frontport") + ") AND rear_port_id IN (" + ids("rearport") + ") ORDER BY id")) {
                Object m = moved("dcim.portmapping", r["id"]);
                m["device_id"] = device_["id"];
                w_.save(m);
            }
    }

private:
    Object moved(const std::string& key, const Json& id) {
        Object o = w_.load(w_.s.cat.at(key), id);
        o.special["moving"] = true;
        return o;
    }
    std::vector<Json> rows(const std::string& table, const std::string& where) { return w_.db.query("SELECT * FROM dcim_" + table + " WHERE " + where + " ORDER BY id"); }
    bool inside() const { return std::ranges::any_of(bays_, [&](const Part& p) { return p.row["id"] == bay_["id"]; }); }
    std::string ids(const std::string& kind) {
        std::string out;
        for (const Part& p : parts_[kind]) out += (out.empty() ? "" : ",") + p.row["id"].dump();
        return out;
    }
    static Part part(const Json& row, int level) {
        return {row, row["name"], row["label"].is_string() ? row["label"].get<std::string>() : "", row.value("position", Json()), row.value("parent_id", Json()), level};
    }

    void discover() {
        modules_ = {module_}, levels_ = {0};
        std::set<Json> seen{module_["id"]};
        for (size_t i = 0; i < modules_.size(); ++i) {
            const std::string own = "module_id = " + modules_[i]["id"].dump();
            for (const Json& b : rows("modulebay", own)) {
                bays_.push_back(part(b, levels_[i]));
                for (const Json& m : rows("module", "module_bay_id = " + b["id"].dump())) {
                    if (!seen.insert(m["id"]).second) invalid("module_bay", "Module bay hierarchy contains a cycle.");
                    modules_.push_back(m), levels_.push_back(levels_[i] + 1);
                }
            }
            for (const std::string& kind : kinds)
                for (const Json& c : rows(kind, own)) parts_[kind].push_back(part(c, levels_[i]));
        }
    }

    // A part is renamed only if exactly one template of its module's type explains its present name.
    void rename() {
        if (inside()) return;
        const Json from = w_.get("dcim.device", module_["device_id"]);
        std::map<Json, std::vector<std::string>> before, after;  // by module; the latter unresolved
        before[module_["id"]] = bay_positions(w_, module_["module_bay_id"]);
        after[module_["id"]] = raw_positions(w_, bay_["id"]);
        for (const Json& m : modules_) {
            const auto old = before.at(m["id"]), now = resolve_positions(after.at(m["id"]));
            const auto attempt = [&](const Json& text, bool there) -> std::optional<std::string> {
                try { return fill_in(text.is_string() ? text.get<std::string>() : "", there ? now : old, true, there ? device_ : from); } catch (const Rejected&) { return {}; }
            };
            const auto plan = [&](const std::string& kind, std::vector<Part>& parts) {
                std::map<std::string, std::vector<Json>> named;
                for (const Json& t : rows(kind + "template", "module_type_id = " + m["module_type_id"].dump()))
                    if (const auto n = attempt(t["name"], false)) named[*n].push_back(t);
                for (Part& p : parts) {
                    if (p.row["module_id"] != m["id"]) continue;
                    const auto found = named.find(p.name);
                    if (found == named.end() || found->second.size() != 1) continue;
                    const Json& t = found->second[0];
                    const auto fail = [&](const char* field) { unresolved_.push_back(w_.name(("dcim." + kind).c_str(), p.row["id"]) + ": the matched template's " + field + " cannot be resolved for the destination bay hierarchy"); };
                    const auto name = attempt(t["name"], true);
                    if (!name) { fail("name"); continue; }
                    p.name = *name;
                    const std::string label = p.label;
                    if (attempt(t["label"], false) == label) {
                        if (const auto n = attempt(t["label"], true)) p.label = *n;
                        else fail("label");
                    }
                    if (kind == "modulebay" && p.position.is_string() && attempt(t["position"], false) == p.position.get<std::string>()) {
                        if (const auto n = attempt(t["position"], true)) p.position = *n;
                        else fail("position");
                    }
                }
            };
            for (const std::string& kind : kinds) plan(kind, parts_[kind]);
            plan("modulebay", bays_);
            for (Part& p : bays_) {
                if (p.row["module_id"] != m["id"]) continue;
                if (m["id"] == module_["id"]) p.parent = bay_["id"];
                for (const Json& child : modules_)
                    if (child["module_bay_id"] == p.row["id"]) {
                        before[child["id"]] = bay_positions(w_, p.row["id"]);
                        after[child["id"]] = after.at(m["id"]);
                        after[child["id"]].push_back(p.position.is_string() ? p.position.get<std::string>() : "");
                    }
            }
        }
    }

    // Connections and settings that would end up spanning two devices.
    void check_ties() {
        std::vector<std::string> ties;
        const auto label = [&](const std::string& kind) { return std::string(w_.s.cat.at("dcim." + kind).model->label_plural); };
        const auto tie = [&](const std::string& what, const std::vector<std::pair<std::string, std::string>>& where) {
            std::int64_t count = 0;
            std::vector<std::string> names;
            for (const auto& [table, condition] : where) {
                const std::string from = " FROM dcim_" + table + " WHERE " + condition;
                count += w_.db.scalar("SELECT count(*)" + from).get<std::int64_t>();
                if (names.size() < sample)
                    for (const Json& r : w_.db.query("SELECT name" + from + " ORDER BY name COLLATE natural_sort LIMIT 5"))
                        if (names.size() < sample && !std::ranges::contains(names, r["name"].get<std::string>())) names.push_back(r["name"]);
            }
            if (count) ties.push_back(std::to_string(count) + " " + what + " (e.g. " + joined(names, ", ") + ")");
        };
        for (const std::string& kind : kinds)
            if (is_cabled(w_.s.cat.at("dcim." + kind))) tie("cabled or connection-marked " + label(kind), {{kind, "id IN (" + ids(kind) + ") AND (cable_id IS NOT NULL OR mark_connected = 1)"}});
        const std::string nics = ids("interface"), type = std::to_string(w_.s.cat.at("dcim.interface").content_type);
        const auto ends = [&](const char* table, const char* kind, const char* id) { return std::format("EXISTS (SELECT 1 FROM {} x WHERE x.{} = {} AND x.{} = dcim_interface.id)", table, kind, type, id); };
        const auto links = [](const char* table, const char* id = "interface_id") { return std::format("EXISTS (SELECT 1 FROM {} x WHERE x.{} = dcim_interface.id)", table, id); };
        for (const auto& [what, condition] : std::vector<std::pair<const char*, std::string>>{
                 {"IP addresses assigned", ends("ipam_ipaddress", "assigned_object_type_id", "assigned_object_id")},
                 {"FHRP group assignments", ends("ipam_fhrpgroupassignment", "interface_type_id", "interface_id")},
                 {"tunnel terminations", ends("vpn_tunneltermination", "termination_type_id", "termination_id")},
                 {"L2VPN terminations", ends("vpn_l2vpntermination", "assigned_object_type_id", "assigned_object_id")},
                 {"virtual circuit terminations", links("circuits_virtualcircuittermination")},
                 {"wireless links", "wireless_link_id IS NOT NULL"},
                 {"wireless LAN assignments", links("dcim_interface_wireless_lans")},
                 {"an untagged VLAN", "untagged_vlan_id IS NOT NULL"},
                 {"tagged VLANs", links("dcim_interface_tagged_vlans")},
                 {"a Q-in-Q service VLAN", "qinq_svlan_id IS NOT NULL"},
                 {"a VLAN translation policy", "vlan_translation_policy_id IS NOT NULL"},
                 {"VDC assignments", links("dcim_interface_vdcs")},
                 {"a VRF assignment", "vrf_id IS NOT NULL"}})
            tie(std::string("interfaces with ") + what, {{"interface", "id IN (" + nics + ") AND " + condition}});
        std::string out, in;
        for (const char* c : {"parent_id", "bridge_id", "lag_id"})
            out += std::format("{}({} IS NOT NULL AND {} NOT IN ({}))", out.empty() ? "" : " OR ", c, c, nics), in += std::format("{}{} IN ({})", in.empty() ? "" : " OR ", c, nics);
        tie("parent, bridge, or LAG interface relations crossing the moved module's boundary", {{"interface", "id IN (" + nics + ") AND (" + out + ")"}, {"interface", "id NOT IN (" + nics + ") AND (" + in + ")"}});
        const auto crossing = [&](const char* child, const char* parent, const std::string& column, const char* what) {
            const std::string own = ids(child), up = ids(parent);
            tie(std::string(what) + " relations crossing the moved module's boundary", {{child, std::format("id IN ({}) AND {} IS NOT NULL AND {} NOT IN ({})", own, column, column, up)}, {child, std::format("id NOT IN ({}) AND {} IN ({})", own, column, up)}});
        };
        crossing("poweroutlet", "powerport", "power_port_id", "power outlet");
        crossing("coolingoutflow", "coolingintake", "cooling_intake_id", "cooling outflow");
        const std::string fronts = ids("frontport"), rears = ids("rearport");
        const std::string split_front = std::format("front_port_id IN ({}) AND rear_port_id NOT IN ({})", fronts, rears), split_rear = std::format("rear_port_id IN ({}) AND front_port_id NOT IN ({})", rears, fronts);
        if (const auto count = w_.db.scalar("SELECT count(*) FROM dcim_portmapping WHERE (" + split_front + ") OR (" + split_rear + ")").get<std::int64_t>()) {
            std::vector<std::string> names;
            for (const std::string& q : {"dcim_frontport WHERE id IN (SELECT front_port_id FROM dcim_portmapping WHERE " + split_front + ")", "dcim_rearport WHERE id IN (SELECT rear_port_id FROM dcim_portmapping WHERE " + split_rear + ")"})
                for (const Json& r : w_.db.query("SELECT name FROM " + q + " ORDER BY name COLLATE natural_sort LIMIT 5"))
                    if (names.size() < sample && !std::ranges::contains(names, r["name"].get<std::string>())) names.push_back(r["name"]);
            ties.push_back(std::to_string(count) + " front/rear port mappings crossing the moved module's boundary (e.g. " + joined(names, ", ") + ")");
        }
        std::vector<std::pair<std::string, std::string>> holders;
        const auto holds = [&](const std::string& kind, const std::string& list) {
            holders.push_back({kind, std::format("id IN ({}) AND EXISTS (SELECT 1 FROM dcim_inventoryitem x WHERE x.component_type_id = {} AND x.component_id = dcim_{}.id)", list, w_.s.cat.at("dcim." + kind).content_type, kind)});
        };
        for (const std::string& kind : kinds) holds(kind, ids(kind));
        std::string bays;
        for (const Part& p : bays_) bays += (bays.empty() ? "" : ",") + p.row["id"].dump();
        holds("modulebay", bays);
        tie("components with attached inventory items", holders);
        if (!ties.empty()) errors_.push_back("This module cannot be moved to a different device because the moved components have active related objects: " + joined(ties, "; ") + ".");
    }

    void check_names() {
        for (const std::string& kind : kinds) {
            const Model& model = *w_.s.cat.at("dcim." + kind).model;
            std::set<std::string> names, present;
            for (const Part& p : parts_[kind]) {
                present.insert(p.row["name"]);
                if (!names.insert(p.name).second) errors_.push_back(std::format("Moving this module would create more than one {} named {}.", model.label, p.name));
            }
            if (names.empty()) continue;
            const Params there{device_["id"], Json(names).dump()};
            const std::string taken = std::format(" FROM dcim_{} WHERE device_id = ?1 AND name IN (SELECT value FROM json_each(?2)) AND id NOT IN ({})", kind, ids(kind));
            if (const auto count = w_.db.scalar("SELECT count(*)" + taken, there).get<std::int64_t>()) {
                std::vector<std::string> some;
                for (const Json& r : w_.db.query("SELECT name" + taken + " ORDER BY name COLLATE natural_sort LIMIT 5", there)) some.push_back(r["name"]);
                errors_.push_back(std::format("Moving this module would conflict with {} existing {} on device {} (e.g. {}).", count, model.label_plural, w_.name("dcim.device", device_["id"]), joined(some, ", ")));
            }
            if (elsewhere_) continue;
            for (const Part& p : parts_[kind])
                if (p.row["name"] != p.name && present.contains(p.name))
                    errors_.push_back(std::format("Moving this module would rename {} to {}, which is the current name of another moved {}. Rename the affected components manually before moving.", p.row["name"].get<std::string>(), p.name, model.label));
        }
        using Key = std::pair<Json, std::string>;  // spelled out: a braced pair would be read as two values
        const auto key = [](const Part& p, const std::string& name) { return Key(std::piecewise_construct, std::forward_as_tuple(p.row["module_id"]), std::forward_as_tuple(name)); };
        std::set<Key> names, present;
        for (const Part& p : bays_) {
            present.insert(key(p, p.row["name"].get<std::string>()));
            if (!names.insert(key(p, p.name)).second) errors_.push_back("Moving this module would create more than one module bay named " + p.name + " within the same module.");
        }
        if (!elsewhere_)
            for (const Part& p : bays_)
                if (p.row["name"] != p.name && present.contains(key(p, p.name)))
                    errors_.push_back("Moving this module would rename module bay " + p.row["name"].get<std::string>() + " to " + p.name + ", which is the current name of another moved module bay in the same module.");
    }

    void check_lengths() {
        std::vector<std::string> over;
        const auto check = [&](const std::string& kind, const Part& p) {
            const Entry& e = w_.s.cat.at("dcim." + kind);
            for (const auto& [field, value] : {std::pair<const char*, std::string>{"name", p.name}, {"label", p.label}, {"position", p.position.is_string() ? p.position.get<std::string>() : ""}}) {
                const Field* f = find_field(*e.model, field);
                const auto size = w_.db.scalar("SELECT length(?1)", {value}).get<std::int64_t>();
                if (!f || !f->max_length || size <= std::int64_t(f->max_length)) continue;
                over.push_back(std::format("{}: new {} {} ({} characters) exceeds the {}-character limit", w_.name(e.key.c_str(), p.row["id"]), field, size <= 40 ? value : w_.db.scalar("SELECT substr(?1, 1, 40) || '...'", {value}).get<std::string>(), size, f->max_length));
            }
        };
        for (const std::string& kind : kinds)
            for (const Part& p : parts_[kind]) check(kind, p);
        for (const Part& p : bays_) check("modulebay", p);
        if (!over.empty()) errors_.push_back("Moving this module would exceed the maximum field length for the following: " + joined(over, "; ") + ".");
    }

    Writer& w_;
    const Json module_, device_, bay_;  // the module as it was; where it goes
    const bool elsewhere_;
    std::vector<Json> modules_;
    std::vector<int> levels_;
    std::vector<Part> bays_;
    std::map<std::string, std::vector<Part>> parts_;
    std::vector<std::string> unresolved_, errors_;
};

bool moves(const Object& o) { return !o.adding() && !o.special.contains("moving") && (o.changed("device_id") || o.changed("module_bay_id")); }

}  // namespace

void check_move(Writer& w, const Object& o) {
    if (!moves(o)) return;
    if (o.changed("module_type_id")) invalid("module_type", "Changing a module's type while moving it is not supported. Change the module type and move the module as separate operations.");
    Plan(w, o.stored, w.get("dcim.device", o["device_id"]), w.get("dcim.modulebay", o["module_bay_id"])).check();
}

void carry_out_move(Writer& w, const Object& o) {
    if (moves(o)) Plan(w, o.stored, w.get("dcim.device", o["device_id"]), w.get("dcim.modulebay", o["module_bay_id"])).apply();
}

}  // namespace nbx
