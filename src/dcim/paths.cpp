// Attaching cables and wireless links, and keeping the stored cable paths in step with them.
#include <algorithm>
#include <format>

#include "core/rules.hpp"
#include "dcim/trace.hpp"

namespace nbx {
namespace {

using End = std::pair<std::int64_t, std::int64_t>;  // content type, id
using Ends = std::vector<End>;

std::string node_text(const Node& n) { return std::to_string(n.entry->content_type) + ":" + std::to_string(n.id); }
Node node_of(Writer& w, const End& e) { return {w.s.cat.by_content_type(e.first), e.second}; }

std::vector<Json> rows_of(Writer& w, const Json& cable, const char* side) {
    return w.db.query("SELECT * FROM dcim_cabletermination WHERE cable_id = ?1 AND cable_end = ?2 ORDER BY connector, id", {cable, side});
}
End end_of(const Json& row) { return {row["termination_type_id"], row["termination_id"]}; }

const char* key_of(const char* side) { return *side == 'A' ? "a_terminations" : "b_terminations"; }
Ends ends(Writer& w, const Object& o, const char* side) {
    Ends out;
    if (const auto given = o.special.find(key_of(side)); given != o.special.end())
        for (const Json& x : *given) out.push_back({x[0], x[1]});
    else if (!o.adding())
        for (const Json& r : rows_of(w, o.id(), side)) out.push_back(end_of(r));
    return out;
}

const Json* profile_of(Writer& w, const Object& o) { return o.truthy("profile") ? &w.s.cat.root()["cable_profiles"].at(o["profile"].get<std::string>()) : nullptr; }
int positions_at(const Json& side, int connector) { return int(std::ranges::count_if(side, [&](const Json& m) { return m[0] == connector; })); }
int connectors(const Json& side) {
    int n = 0;
    for (const Json& m : side) n = std::max(n, m[0].get<int>());
    return n;
}

std::string owner_name(Writer& w, const Entry& e, const Json& row) {
    for (const auto& [column, key] : {std::pair{"device_id", "dcim.device"}, {"circuit_id", "circuits.circuit"}, {"power_panel_id", "dcim.powerpanel"}})
        if (row.contains(column)) return w.name(key, row[column]);
    return std::string(e.model->label);
}

void check_end(Writer& w, const Object& cable, const End& end) {
    const Entry& e = *w.s.cat.by_content_type(end.first);
    const Json row = w.s.get(e, end.second);
    if (row.is_null()) invalid(all_fields, "Invalid cable termination: the assigned termination object does not exist.");
    if (row["mark_connected"] == 1) invalid(all_fields, "Cannot connect a cable to " + owner_name(w, e, row) + " > " + w.s.display(e, row) + " because it is marked as connected.");
    if (const Json other = w.db.scalar("SELECT cable_id FROM dcim_cabletermination WHERE termination_type_id = ?1 AND termination_id = ?2 AND cable_id IS NOT ?3 LIMIT 1", {end.first, end.second, cable.id()}); !other.is_null())
        invalid(all_fields, std::format("Duplicate termination found for {}.{} {}: cable {}", e.model->app, e.model->name, end.second, other.dump()));
    if (e.key == "dcim.interface") {
        if (!row["channel_id"].is_null()) invalid(all_fields, "Cables cannot be terminated directly to a channel subinterface; cable the parent interface instead.");
        if (!connectable(row["type"])) invalid(all_fields, "Cables cannot be terminated to " + Store::label(e, "type", row["type"]) + " interfaces");
    }
    if (e.key == "circuits.circuittermination" && !row["_provider_network_id"].is_null()) invalid(all_fields, "Circuit terminations attached to a provider network may not be cabled.");
}

void clean_cable(Writer& w, Object& o) {
    if (!o["length"].is_null() && !o.truthy("length_unit")) invalid(all_fields, "Must specify a unit when setting a cable length");
    const Ends a = ends(w, o, "A"), b = ends(w, o, "B");
    if (o.adding() && (a.empty() || b.empty())) invalid(all_fields, "Must define A and B terminations when creating a new cable.");
    if (const Json* p = profile_of(w, o))
        for (const auto& [side, list] : {std::pair{"A", &a}, {"B", &b}})
            if (const int most = connectors((*p)[side]); int(list->size()) > most)
                invalid(key_of(side), std::format("{} side of cable has {} terminations but only {} are permitted for profile {}", side, list->size(), most, Store::label(*o.e, "profile", o["profile"])));
    if (!o.special.contains("a_terminations") && !o.special.contains("b_terminations")) return;
    for (const Ends* side : {&a, &b})
        if (std::ranges::any_of(*side, [&](const End& e) { return e.first != side->front().first; })) invalid(all_fields, "Cannot connect different termination types to same end of cable.");
    if (!a.empty() && !b.empty()) {
        const std::string from(w.s.cat.by_content_type(a[0].first)->model->name), to(w.s.cat.by_content_type(b[0].first)->model->name);
        const Json& fits = w.s.cat.root()["cable_compatibility"];
        if (!fits.contains(from) || std::ranges::find(fits[from], Json(to)) == fits[from].end()) invalid(all_fields, "Incompatible termination types: " + from + " and " + to);
        if (std::ranges::any_of(a, [&](const End& e) { return std::ranges::contains(b, e); })) invalid(all_fields, "A and B terminations cannot connect to the same object.");
    }
    for (const Ends* side : {&a, &b})
        for (const End& e : *side) check_end(w, o, e);
}

// The channels of an interface each take one position of its cable, which only profiled cables have. Not a change of theirs, so not in their history.
void mirror_cable(Writer& w, const Json& parent) {
    const Json row = w.get("dcim.interface", parent);
    if (row.is_null()) return;
    const Json profile = row["cable_id"].is_null() ? Json() : w.get("dcim.cable", row["cable_id"])["profile"];
    if (row["channels"].is_null() || row["channels"] == 0 || profile.is_null() || profile == "")
        w.touch("UPDATE dcim_interface SET cable_id = NULL, cable_end = '', cable_connector = NULL, cable_positions = NULL WHERE parent_id = ?1 AND channel_id IS NOT NULL", {parent});
    else w.touch("UPDATE dcim_interface SET cable_id = ?2, cable_end = ?3, cable_connector = ?4, cable_positions = '[' || channel_id || ']' WHERE parent_id = ?1 AND channel_id IS NOT NULL", {parent, row["cable_id"], row["cable_end"], row["cable_connector"]});
}
bool channelized(const Json& row) { return row.contains("channels") && !row["channels"].is_null() && row["channels"] != 0; }

void detach(Writer& w, const End& end) {  // the object's side of a connection, recorded in its history
    const Entry& e = *w.s.cat.by_content_type(end.first);
    if (w.deleting(e.key, end.second) || w.s.get(e, end.second).is_null()) return;
    Object t = w.load(e, end.second);
    for (const char* c : {"cable_id", "cable_end", "cable_connector", "cable_positions"}) t[c] = nullptr;
    if (t.has("_path_id")) t["_path_id"] = nullptr;
    const bool channels = channelized(t.row);
    w.save(t);
    if (channels) mirror_cable(w, end.second);
}

void connect(Writer& w, Object& o) {
    const bool force = !o.adding() && o.changed("profile");
    const Json* profile = profile_of(w, o);
    if (o.adding()) o.snapshot = w.change_data(*o.e, o.row);
    std::vector<Node> touched{{o.e, o.id()}};
    bool modified = false;
    struct Plan { const char* side; std::vector<std::pair<End, int>> add; };
    std::vector<Plan> plans;
    for (const char* side : {"A", "B"}) {
        if (!force && !o.special.contains(key_of(side))) continue;
        const Ends wanted = ends(w, o, side);
        const auto existing = o.adding() ? std::vector<Json>{} : rows_of(w, o.id(), side);
        const auto place = [&](const Json& r) { return std::ranges::find(wanted, end_of(r)) - wanted.begin(); };
        const bool redo = force || (profile && std::ranges::any_of(existing, [&](const Json& r) { return place(r) < long(wanted.size()) && r["connector"] != place(r) + 1; }));
        Ends kept;
        for (const Json& r : existing) {
            touched.push_back(node_of(w, end_of(r)));
            if (!redo && place(r) < long(wanted.size())) { kept.push_back(end_of(r)); continue; }
            detach(w, end_of(r));
            w.erase(w.s.cat.at("dcim.cabletermination"), r["id"]);
            modified = true;
        }
        Plan plan{side, {}};
        for (size_t i = 0; i < wanted.size(); ++i)
            if (!std::ranges::contains(kept, wanted[i])) plan.add.push_back({wanted[i], int(i) + 1});
        plans.push_back(plan);
    }
    for (const Plan& p : plans)
        for (const auto& [end, connector] : p.add) {
            modified = true;
            Object t = w.blank(w.s.cat.at("dcim.cabletermination"));
            t["cable_id"] = o.id(), t["cable_end"] = p.side, t["termination_type_id"] = end.first, t["termination_id"] = end.second;
            if (profile) {
                Json at = Json::array();
                for (int i = 1; i <= positions_at((*profile)[p.side], connector); ++i) at.push_back(i);
                t["connector"] = connector, t["positions"] = at.dump();
            }
            w.save(t);
            Object to = w.load(*w.s.cat.by_content_type(end.first), end.second);
            to["cable_id"] = o.id(), to["cable_end"] = p.side, to["cable_connector"] = t["connector"], to["cable_positions"] = t["positions"];
            w.save(to);
            if (channelized(to.row)) mirror_cable(w, end.second);
            touched.push_back(node_of(w, end));
        }
    if (modified) w.log_result(o), rebuild_paths(w, touched);
    else if (o.changed("status")) {
        if (o["status"] == "connected") rebuild_paths(w, {touched[0]});
        else w.touch("UPDATE dcim_cablepath SET is_active = 0 WHERE _nodes LIKE ?1", {"%\"" + node_text(touched[0]) + "\"%"});
    }
}

// The device, rack and site of whatever a cable is plugged into.
void place_end(Writer& w, Object& o) {
    const Json row = w.s.get(*w.s.cat.by_content_type(o["termination_type_id"]), o["termination_id"]);
    if (row.is_null()) return;
    if (row.contains("device_id")) {
        const Json& d = w.get("dcim.device", row["device_id"]);
        o["_device_id"] = d["id"], o["_rack_id"] = d["rack_id"], o["_location_id"] = d["location_id"], o["_site_id"] = d["site_id"];
    } else if (row.contains("rack_id") && !row["rack_id"].is_null()) {
        const Json& r = w.get("dcim.rack", row["rack_id"]);
        o["_rack_id"] = r["id"], o["_location_id"] = r["location_id"], o["_site_id"] = r["site_id"];
    } else if (row.contains("term_side")) o["_site_id"] = row["_site_id"], o["_location_id"] = row["_location_id"];
}

void attach_wireless(Writer& w, Object& o) {
    std::vector<Node> touched{{o.e, o.id()}};
    for (const char* c : {"interface_a_id", "interface_b_id"}) {
        if (w.get("dcim.interface", o[c])["wireless_link_id"] != o.id()) {
            Object i = w.load(w.s.cat.at("dcim.interface"), o[c]);
            i["wireless_link_id"] = o.id();
            w.save(i);
        }
        touched.push_back({&w.s.cat.at("dcim.interface"), o[c]});
    }
    if (o.adding()) rebuild_paths(w, touched);
}

}  // namespace

void retrace_channels(Writer& w, const Json& parent) {
    const Json row = w.get("dcim.interface", parent);
    if (row.is_null() || row["cable_id"].is_null()) return;
    if (channelized(row)) mirror_cable(w, parent);
    std::vector<Node> touched{{&w.s.cat.at("dcim.cable"), row["cable_id"]}};
    for (const char* side : {"A", "B"})
        for (const Json& r : rows_of(w, row["cable_id"], side)) touched.push_back(node_of(w, end_of(r)));
    rebuild_paths(w, touched);
}

void follow_channels(Writer& w, Object& o) {
    const Json &channel = o["channel_id"], &was = o.old("channel_id");
    std::set<Json> parents;
    if ((!channel.is_null() || !was.is_null()) && (o.changed("channel_id") || o.changed("parent_id")))
        for (const Json& p : {o["parent_id"], o.old("parent_id")})
            if (!p.is_null()) parents.insert(p);
    if (!o.adding() && o.changed("channels") && !o["cable_id"].is_null()) parents.insert(o.id());
    for (const Json& p : parents) retrace_channels(w, p);
    if (channel.is_null() && was.is_null()) return;
    if (w.get("dcim.interface", o.id())["cable_id"].is_null()) return;
    const Json parent = channel.is_null() ? Json() : w.get("dcim.interface", o["parent_id"]);
    if (!parent.is_null() && channelized(parent) && !parent["cable_id"].is_null()) return;
    w.touch("UPDATE dcim_interface SET cable_id = NULL, cable_end = '', cable_connector = NULL, cable_positions = NULL WHERE id = ?1", {o.id()});
    rebuild_paths(w, {{o.e, o.id()}});
}

// Finds every stored path through these nodes, and traces again from where those paths began.
void rebuild_paths(Writer& w, const std::vector<Node>& touched) {
    w.s.forget();
    std::set<Node> origins;
    std::map<std::int64_t, std::vector<Node>> stale;
    for (const Node& n : touched) {
        if (is_path_endpoint(*n.entry)) origins.insert(n);
        for (const Json& r : w.db.query("SELECT id, path FROM dcim_cablepath WHERE _nodes LIKE ?1", {"%\"" + node_text(n) + "\"%"})) {
            const Json path = Json::parse(r["path"].get<std::string>());
            std::vector<Node>& from = stale[r["id"]];
            if (!from.empty() || path.empty()) continue;
            for (const Json& x : path[0]) {
                const std::string t = x;
                const auto colon = t.find(':');
                const Node origin{w.s.cat.by_content_type(std::stoll(t.substr(0, colon))), std::stoll(t.substr(colon + 1))};
                if (origin.entry) from.push_back(origin), origins.insert(origin);
            }
        }
    }
    const auto set_path = [&](const Node& n, const Json& to, const Json& was) {
        if (is_path_endpoint(*n.entry)) w.db.query(std::format("UPDATE \"{}\" SET _path_id = ?1 WHERE id = ?2 AND (?3 IS NULL OR _path_id = ?3)", n.entry->model->table), {to, n.id, was});
    };
    for (const auto& [id, from] : stale) {
        for (const Node& n : from) set_path(n, nullptr, id);
        w.db.query("DELETE FROM dcim_cablepath WHERE id = ?1", {id});
    }
    w.s.forget();
    // An interface split into channels starts no path of its own; each of its channels does.
    for (const Node& n : std::set<Node>(origins)) {
        if (n.entry->key != "dcim.interface" || !channelized(w.s.get(*n.entry, n.id))) continue;
        origins.erase(n);
        for (const Json& r : w.db.query("SELECT id FROM dcim_interface WHERE parent_id = ?1 AND channel_id IS NOT NULL AND cable_id IS NOT NULL", {n.id})) origins.insert({n.entry, r["id"]});
    }
    // Endpoints sharing one connector of one cable start a single path.
    std::set<std::vector<Node>> groups;
    for (const Node& n : origins) {
        const Json row = w.s.get(*n.entry, n.id);
        if (row.is_null() || !link_of(w.s, n)) continue;
        std::vector<Node> group;
        if (!row["cable_id"].is_null() && !(row.contains("channel_id") && !row["channel_id"].is_null()))
            for (const Json& t : w.db.query("SELECT termination_type_id, termination_id FROM dcim_cabletermination WHERE cable_id = ?1 AND cable_end = ?2 AND connector IS ?3 ORDER BY id", {row["cable_id"], row["cable_end"], row["cable_connector"]}))
                if (const Node m = node_of(w, end_of(t)); m.entry && is_path_endpoint(*m.entry) && !channelized(w.s.get(*m.entry, m.id))) group.push_back(m);
        if (group.empty()) group.push_back(n);
        groups.insert(group);
    }
    for (const auto& group : groups) {
        std::optional<CablePath> p;
        try { p = trace(w.s, group); } catch (const UnsupportedPath& why) { refuse(why.what()); }
        if (!p) continue;
        Json path = Json::array(), nodes = Json::array();
        for (const auto& hop : p->hops) {
            Json step = Json::array();
            for (const Node& n : hop) step.push_back(node_text(n)), nodes.push_back(node_text(n));
            path.push_back(step);
        }
        const Json id = w.db.insert("dcim_cablepath", {{"path", path.dump()}, {"is_active", int(p->active)}, {"is_complete", int(p->complete)}, {"is_split", int(p->split)}, {"_nodes", nodes.dump()}});
        for (const Node& n : group) set_path(n, id, nullptr);
    }
    w.s.forget();
}

void cable_rules(RuleMap& m) {
    Rules& cable = m["dcim.cable"];
    cable.clean = clean_cable, cable.after_save = connect;
    cable.before_delete = [](Writer& w, Object& o) {
        for (const char* side : {"A", "B"})
            for (const Json& r : rows_of(w, o.id(), side)) detach(w, end_of(r));
    };
    cable.after_delete = [](Writer& w, Object& o) { rebuild_paths(w, {{o.e, o.id()}}); };

    Rules& end = m["dcim.cabletermination"];
    end.before_save = place_end;
    end.after_delete = [](Writer& w, Object& o) {
        if (w.deleting("dcim.cable", o["cable_id"].get<std::int64_t>())) return;
        const Entry& e = *w.s.cat.by_content_type(o["termination_type_id"]);
        w.touch(std::format("UPDATE \"{}\" SET cable_id = NULL, cable_end = NULL, cable_connector = NULL, cable_positions = NULL WHERE id = ?1 AND cable_id = ?2", e.model->table), {o["termination_id"], o["cable_id"]});
        if (e.key == "dcim.interface") mirror_cable(w, o["termination_id"]);
        rebuild_paths(w, {{&w.s.cat.at("dcim.cable"), o["cable_id"].get<std::int64_t>()}});
    };

    Rules& mapping = m["dcim.portmapping"];
    mapping.after_save = mapping.after_delete = [](Writer& w, Object& o) {
        rebuild_paths(w, {{&w.s.cat.at("dcim.frontport"), o["front_port_id"]}, {&w.s.cat.at("dcim.rearport"), o["rear_port_id"]}});
    };

    Rules& link = m["wireless.wirelesslink"];
    link.clean = [](Writer& w, Object& o) {
        const Entry& e = w.s.cat.at("dcim.interface");
        for (const char* side : {"interface_a", "interface_b"})
            if (const Json type = w.s.get(e, o[(std::string(side) + "_id").c_str()])["type"]; !wireless(type)) invalid(side, Store::label(e, "type", type) + " is not a wireless interface.");
    };
    link.before_save = [](Writer& w, Object& o) {
        o["_interface_a_device_id"] = w.get("dcim.interface", o["interface_a_id"])["device_id"];
        o["_interface_b_device_id"] = w.get("dcim.interface", o["interface_b_id"])["device_id"];
    };
    link.after_save = attach_wireless;
    link.before_delete = [](Writer& w, Object& o) { w.touch("UPDATE dcim_interface SET wireless_link_id = NULL WHERE wireless_link_id = ?1", {o.id()}); };  // not a change to the interface
    link.after_delete = [](Writer& w, Object& o) { rebuild_paths(w, {{o.e, o.id()}}); };

    // Paths may run through the other end of a circuit.
    Rules& circuit = m["circuits.circuittermination"];
    const auto retrace = [](Writer& w, Object& o) {
        const Json peer = w.db.scalar("SELECT id FROM circuits_circuittermination WHERE circuit_id = ?1 AND term_side <> ?2", {o["circuit_id"], o["term_side"]});
        if (!peer.is_null()) rebuild_paths(w, {{o.e, peer}});
    };
    circuit.after_save = [retrace, link_ends = circuit.after_save](Writer& w, Object& o) { link_ends(w, o), retrace(w, o); };
    circuit.after_delete = retrace;
}

}  // namespace nbx
