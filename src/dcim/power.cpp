#include "dcim/power.hpp"

#include <format>
#include <set>

#include "dcim/trace.hpp"

namespace nbx {
namespace {

std::vector<Json> downstream(Store& s, const Json& port, const char* leg) {
    Params params{port["id"]};
    if (leg) params.push_back(leg);
    return s.db.query(std::format("SELECT DISTINCT p.* FROM dcim_poweroutlet o JOIN dcim_powerport p ON p.cable_id = o.cable_id AND p.cable_end = CASE o.cable_end WHEN 'A' THEN 'B' ELSE 'A' END WHERE o.power_port_id = ?1{} ORDER BY p.id",
                                  leg ? " AND o.feed_leg = ?2" : ""), params);
}

Draw draw(Store& s, const Json& port, std::set<Json>& seen) {
    Draw out;
    out.outlets = s.db.scalar("SELECT count(*) FROM dcim_poweroutlet WHERE power_port_id = ?1", {port["id"]});
    if (!port["allocated_draw"].is_null() || !port["maximum_draw"].is_null()) {
        const auto n = [](const Json& v) { return v.is_null() ? 0 : v.get<std::int64_t>(); };
        out.allocated = n(port["allocated_draw"]), out.maximum = n(port["maximum_draw"]);
        return out;
    }
    seen.insert(port["id"]);
    const auto total = [&](const char* leg, std::set<Json> visited) {
        std::pair<std::int64_t, std::int64_t> sum;
        for (const Json& p : downstream(s, port, leg))
            if (visited.insert(p["id"]).second) {
                const Draw d = draw(s, p, visited);
                sum.first += d.allocated, sum.second += d.maximum;
            }
        return sum;
    };
    std::tie(out.allocated, out.maximum) = total(nullptr, seen);
    const Entry& ports = s.cat.at("dcim.powerport");
    const auto peers = link_peers(s, {&ports, port["id"]});
    if (peers.size() == 1 && peers[0].entry->key == "dcim.powerfeed" && s.get(*peers[0].entry, peers[0].id)["phase"] == "three-phase")
        for (const char* leg : {"A", "B", "C"})
            out.legs.push_back({leg, total(leg, seen).first, s.db.scalar("SELECT count(*) FROM dcim_poweroutlet WHERE power_port_id = ?1 AND feed_leg = ?2", {port["id"], leg})});
    return out;
}

}  // namespace

Draw power_draw(Store& s, const Json& port) {
    std::set<Json> seen;
    return draw(s, port, seen);
}

Json feed_of(Store& s, const Json& port) {
    const auto hops = stored_hops(s, port);
    if (hops.empty() || hops.back().empty() || hops.back()[0].entry->key != "dcim.powerfeed") return nullptr;
    return s.get(*hops.back()[0].entry, hops.back()[0].id);
}

Json draw_of_feed(Store& s, const Json& feed) {
    const auto hops = stored_hops(s, feed);
    if (hops.empty() || hops.back().empty() || hops.back()[0].entry->key != "dcim.powerport") return nullptr;
    const Draw d = power_draw(s, s.get(*hops.back()[0].entry, hops.back()[0].id));
    const std::int64_t available = feed["available_power"];
    return {{"allocated", d.allocated}, {"available", available}, {"percent", available ? double(d.allocated) * 100 / double(available) : 0}};
}

}  // namespace nbx
