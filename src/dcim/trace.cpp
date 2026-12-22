#include "dcim/trace.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace nbx {
namespace {

using Nodes = std::vector<Node>;
using Positions = std::vector<int>;

const Json& row(Store& s, const Node& n) { return s.get(*n.entry, n.id); }

bool same_type(const Nodes& nodes) {
    return std::ranges::all_of(nodes, [&](const Node& n) { return n.entry == nodes[0].entry; });
}

void push_unique(Nodes& out, const Node& n) {
    if (!std::ranges::contains(out, n)) out.push_back(n);
}

Json parent(Store& s, const Node& n) {
    const Json& r = row(s, n);
    for (const char* c : {"device_id", "circuit_id", "power_panel_id"})
        if (auto it = r.find(c); it != r.end()) return *it;
    return nullptr;
}

Positions cable_positions(Store& s, const Node& n) {
    const auto& r = row(s, n);
    const auto it = r.find("cable_positions");
    if (it == r.end() || !it->is_string()) return {};
    const Json parsed = Json::parse(it->get_ref<const std::string&>());
    return parsed.is_array() ? parsed.get<Positions>() : Positions{};
}

int positions(Store& s, const Node& n) { return row(s, n).value("positions", 1); }

std::string profile_of(Store& s, const Node& cable) {
    const Json& p = row(s, cable)["profile"];
    return p.is_string() ? p.get<std::string>() : "";
}

struct Peer { std::optional<Node> node; std::optional<int> position; };

// Where a position on one end of a profiled cable comes out on the other end.
Peer profile_peer(Store& s, const Node& cable, const std::string& profile, const Node& term, std::optional<int> position) {
    const Json& t = row(s, term);
    if (!t["cable_end"].is_string() || t["cable_connector"].is_null() || !position) return {};
    const std::string end = t["cable_end"];
    const Json& all = s.cat.root()["cable_profiles"];
    if (!all.contains(profile)) throw UnsupportedPath("unknown cable profile " + profile);
    for (const Json& m : all[profile][end]) {
        if (m[0] != t["cable_connector"] || m[1] != *position || m[2].is_null()) continue;
        const auto rows = s.db.query(
            "SELECT termination_type_id, termination_id FROM dcim_cabletermination WHERE cable_id = ?1 AND cable_end = ?2 AND connector = ?3 "
            "AND EXISTS (SELECT 1 FROM json_each(positions) WHERE value = ?4)",
            {cable.id, end == "A" ? "B" : "A", m[2], m[3]});
        if (rows.empty()) return {};
        return {Node{s.cat.by_content_type(rows[0]["termination_type_id"]), rows[0]["termination_id"]}, m[3].get<int>()};
    }
    throw UnsupportedPath("cable profile has no such connector position");
}

Nodes far_end(Store& s, const Nodes& terms) {  // unprofiled cables: everything on the opposite end
    Nodes out;
    std::set<std::pair<std::int64_t, std::string>> ends;
    for (const Node& t : terms)
        for (const Json& ct : s.db.query("SELECT cable_id, cable_end FROM dcim_cabletermination WHERE termination_type_id = ?1 AND termination_id = ?2",
                                         {t.entry->content_type, t.id}))
            ends.insert({ct["cable_id"], ct["cable_end"] == "A" ? "B" : "A"});
    for (const auto& [cable, end] : ends)
        for (const Json& ct : s.db.query("SELECT termination_type_id, termination_id FROM dcim_cabletermination WHERE cable_id = ?1 AND cable_end = ?2 ORDER BY id",
                                         {cable, end}))
            push_unique(out, {s.cat.by_content_type(ct["termination_type_id"]), ct["termination_id"]});
    return out;
}

struct Mapping { std::int64_t id; int position; };

std::vector<Mapping> mappings(Store& s, const Nodes& ports, const std::string& near, const std::string& far, const Positions* at) {
    std::vector<Mapping> out;
    for (const Node& p : ports)
        for (const Json& m : s.db.query("SELECT " + far + "_id AS id, " + far + "_position AS pos, " + near + "_position AS near FROM dcim_portmapping WHERE " +
                                        near + "_id = ?1 ORDER BY " + near + "_position", {p.id}))
            if (!at || std::ranges::contains(*at, m["near"].get<int>())) out.push_back({m["id"], m["pos"]});
    return out;
}

}  // namespace

bool is_cabled(const Entry& e) { return find_field(*e.model, "cable") && find_field(*e.model, "cable_end") && e.key != "dcim.cabletermination"; }
bool is_path_endpoint(const Entry& e) { return find_field(*e.model, "_path") != nullptr; }

std::optional<Node> link_of(Store& s, const Node& t) {
    const Json& r = row(s, t);
    if (auto it = r.find("cable_id"); it != r.end() && !it->is_null()) return Node{&s.cat.at("dcim.cable"), *it};
    if (auto it = r.find("wireless_link_id"); it != r.end() && !it->is_null()) return Node{&s.cat.at("wireless.wirelesslink"), *it};
    return {};
}

std::vector<Node> link_peers(Store& s, const Node& t) {
    const auto link = link_of(s, t);
    if (!link) return {};
    if (link->entry->key == "wireless.wirelesslink") {
        const Json& w = row(s, *link);
        return {{t.entry, w["interface_a_id"] == t.id ? w["interface_b_id"] : w["interface_a_id"]}};
    }
    const std::string profile = profile_of(s, *link);
    if (profile.empty()) return far_end(s, {t});
    Nodes out;
    for (int p : cable_positions(s, t))
        if (const Peer peer = profile_peer(s, *link, profile, t, p); peer.node) push_unique(out, *peer.node);
    return out;
}

std::optional<CablePath> trace(Store& s, Nodes terms) {
    if (terms.empty()) return {};
    const Entry &front = s.cat.at("dcim.frontport"), &rear = s.cat.at("dcim.rearport"), &circuit_end = s.cat.at("circuits.circuittermination"),
                &network = s.cat.at("circuits.providernetwork"), &cable = s.cat.at("dcim.cable");
    CablePath path;
    std::vector<Positions> stack;
    bool fanout = false, diverged = false;  // a multi-position front port was crossed without knowing which position

    for (const Node& t : terms)
        if (link_of(s, t) != link_of(s, terms[0])) throw UnsupportedPath("All originating terminations must be attached to the same link");

    // Real paths are short; the bound only guards against cabling loops.
    for (int segment = 0; !terms.empty() && segment < 1000; ++segment) {
        if (!same_type(terms)) throw UnsupportedPath("All mid-span terminations must have the same termination type");
        const Entry& type = *terms[0].entry;
        if (!is_path_endpoint(type) && &type != &circuit_end &&
            std::ranges::any_of(terms, [&](const Node& t) { return parent(s, t) != parent(s, terms[0]); })) {
            if (!fanout) throw UnsupportedPath("All mid-span terminations must have the same parent object");
            diverged = true;
            break;
        }
        std::set<std::optional<Node>> distinct;
        for (const Node& t : terms) distinct.insert(link_of(s, t));
        if (distinct.size() > 1 && !stack.empty() && terms.size() != stack.back().size()) {
            path.split = true;
            break;
        }

        path.hops.push_back(terms);
        if (is_path_endpoint(type))
            if (Positions p = cable_positions(s, terms[0]); !p.empty()) stack.push_back(std::move(p));

        Nodes links;
        for (const Node& t : terms)
            if (auto l = link_of(s, t)) push_unique(links, *l);
        if (links.empty()) {
            if (path.hops.size() == 1) return {};
            break;
        }
        if (!same_type(links)) throw UnsupportedPath("All links must match first link type");
        if (std::ranges::any_of(terms, [&](const Node& t) { return !link_of(s, t); })) path.split = true;
        path.hops.push_back(links);
        for (const Node& l : links)
            if (row(s, l)["status"] != "connected") path.active = false;

        Nodes remote;
        if (links[0].entry != &cable) {
            for (const Node& l : links) {
                const Json& w = row(s, l);
                remote.push_back({&type, w["interface_a_id"] == terms[0].id ? w["interface_b_id"] : w["interface_a_id"]});
            }
        } else if (const std::string profile = profile_of(s, links[0]); !profile.empty()) {
            Positions at;
            if (!stack.empty()) at = stack.back(), stack.pop_back();
            else
                for (const Node& t : terms) at.append_range(cable_positions(s, t));
            // Match the positions being followed to the terminations that occupy them.
            std::map<int, int> remaining;
            for (int p : at) ++remaining[p];
            std::vector<std::pair<Node, std::optional<int>>> pairs;
            for (const Node& t : terms)
                for (int p : cable_positions(s, t))
                    if (remaining[p] > 0) pairs.push_back({t, p}), --remaining[p];
            if (pairs.empty()) {
                for (int p : at) pairs.push_back({terms[0], p});
                if (at.empty()) pairs.push_back({terms[0], {}});
            }
            Positions next;
            for (const auto& [t, p] : pairs) {
                Peer peer = profile_peer(s, links[0], profile, t, p);
                if (peer.node && peer.position)  // a channelized interface stands for its channel at that position
                    if (const Json& r = row(s, *peer.node); r.contains("channels") && !r["channels"].is_null() && r["channels"] != 0) {
                        const Json child = s.db.scalar("SELECT id FROM dcim_interface WHERE parent_id = ?1 AND channel_id = ?2", {peer.node->id, *peer.position});
                        peer.node = child.is_null() ? std::nullopt : std::optional(Node{peer.node->entry, child});
                    }
                if (!peer.node) continue;
                push_unique(remote, *peer.node);
                if (peer.position) next.push_back(*peer.position);
            }
            stack.push_back(std::move(next));
        } else {
            remote = far_end(s, terms);
        }

        if (!remote.empty() && !same_type(remote)) {
            path.split = true;
            break;
        }
        path.hops.push_back(remote);
        if (remote.empty()) break;

        const Entry* at = remote[0].entry;
        if (at == &front || at == &rear) {
            const bool from_front = at == &front;
            const bool multi = positions(s, remote[0]) > 1;
            std::vector<Mapping> found;
            const std::string near = from_front ? "front_port" : "rear_port", far = from_front ? "rear_port" : "front_port";
            if (multi && !stack.empty()) {
                const Positions wanted = stack.back();
                stack.pop_back();
                found = mappings(s, remote, near, far, &wanted);
            } else if (multi && !from_front) {
                path.split = true;  // a rear port fans out and nothing says which strand we are on
                break;
            } else {
                if (std::ranges::any_of(remote, [&](const Node& n) { return positions(s, n) > 1; })) fanout = true;
                found = mappings(s, remote, near, far, nullptr);
            }
            if (found.empty()) break;
            terms.clear();
            for (const Mapping& m : found) push_unique(terms, {from_front ? &rear : &front, m.id});
            if (std::ranges::any_of(terms, [&](const Node& n) { return positions(s, n) > 1; })) {
                Positions p;
                for (const Mapping& m : found) p.push_back(m.position);
                stack.push_back(std::move(p));
            }
        } else if (at == &circuit_end) {
            Nodes others;
            for (const Node& r : remote)
                for (const Json& ct : s.db.query("SELECT id FROM circuits_circuittermination WHERE circuit_id = ?1 AND term_side = ?2 ORDER BY id",
                                                 {row(s, r)["circuit_id"], row(s, r)["term_side"] == "A" ? "Z" : "A"}))
                    push_unique(others, {&circuit_end, ct["id"]});
            if (others.empty()) break;
            auto all = [&](auto test) { return std::ranges::all_of(others, [&](const Node& n) { return test(row(s, n)); }); };
            if (all([](const Json& r) { return !r["_provider_network_id"].is_null(); })) {
                Nodes networks;
                for (const Node& n : others) networks.push_back({&network, row(s, n)["_provider_network_id"]});
                path.hops.push_back(others);
                path.hops.push_back(networks);
                path.complete = true;
                break;
            }
            if (all([](const Json& r) { return !r["termination_id"].is_null() && r["cable_id"].is_null(); })) {
                Nodes places;
                for (const Node& n : others) places.push_back({s.cat.by_content_type(row(s, n)["termination_type_id"]), row(s, n)["termination_id"]});
                path.hops.push_back(others);
                path.hops.push_back(places);
                break;
            }
            if (std::ranges::any_of(others, [&](const Node& n) { const auto l = link_of(s, n); return l && std::ranges::contains(links, *l); })) {
                path.split = true;
                break;
            }
            terms = others;
        } else {
            if (fanout && links.size() > 1) diverged = true;
            else path.complete = true;
            break;
        }
    }
    if (diverged) path.complete = false, path.split = true;
    return path;
}

std::vector<std::vector<Node>> stored_hops(Store& s, const Json& endpoint) {
    std::vector<std::vector<Node>> out;
    std::set<Json> seen;
    for (Json at = endpoint; !at.is_null() && !at.value("_path_id", Json()).is_null() && seen.insert(at["_path_id"]).second;) {
        const Json path = s.get(s.cat.at("dcim.cablepath"), at["_path_id"]);
        if (path.is_null()) break;
        for (const Json& hop : Json::parse(path["path"].get<std::string>())) {
            std::vector<Node>& nodes = out.emplace_back();
            for (const Json& x : hop) {
                const std::string text = x;
                const auto colon = text.find(':');
                const Entry* e = s.cat.by_content_type(std::stoll(text.substr(0, colon)));
                const std::int64_t id = std::stoll(text.substr(colon + 1));
                if (e && !s.get(*e, id).is_null()) nodes.push_back({e, id});
            }
        }
        const std::vector<Node> last = out.empty() ? std::vector<Node>{} : out.back();
        if (out.size() % 3 == 1) out.resize(out.size() + 2);  // an unconnected port
        else if (out.size() % 3 == 2) out.insert(out.end() - 1, std::vector<Node>{});  // attached to a site or network
        at = path["is_complete"] == 1 && last.size() == 1 && last[0].entry->key == "dcim.interface" ? s.get(*last[0].entry, s.get(*last[0].entry, last[0].id)["bridge_id"]) : Json();
    }
    return out;
}

}  // namespace nbx
