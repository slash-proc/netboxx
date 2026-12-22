#include <algorithm>
#include <cmath>
#include <format>

#include "core/ip.hpp"
#include "core/rules.hpp"

namespace nbx {
namespace {

using Bytes = Json::binary_t;
int family(const Json& ip) { return ip.get_binary()[0]; }
int length(const Json& ip) { return ip.get_binary().back(); }
int host_bits(const Json& ip) { return family(ip) == 4 ? 32 : 128; }

Json network(const Json& ip, int bits) {  // the prefix of this length around an address
    Bytes b = ip.get_binary();
    for (size_t i = 1; i + 1 < b.size(); ++i) {
        const int keep = std::clamp(bits - int(i - 1) * 8, 0, 8);
        b[i] &= std::uint8_t(0xFF << (8 - keep));
    }
    b.back() = std::uint8_t(bits);
    return Json(b);
}
// Addresses compare without their masks: family and address, no length.
Json host(const Json& ip) {
    Bytes b = ip.get_binary();
    b.pop_back();
    return Json(b);
}
const std::string host_of(const char* column) { return std::format("substr(\"{0}\", 1, length(\"{0}\") - 1)", column); }

std::string covering(const Json& ip, int shortest_first_to, Params& params) {  // "?, ?, ...": every prefix around this one
    std::string list;
    for (int bits = 0; bits <= shortest_first_to; ++bits) params.push_back(network(ip, bits)), list += (list.empty() ? "?" : ", ?") + std::to_string(params.size());
    return list.empty() ? "NULL" : list;
}

void check_prefix(const Json& prefix, const char* what) {
    if (const Json clean = network(prefix, length(prefix)); clean != prefix) invalid("prefix", ip_text(prefix) + " is not a valid prefix. Did you mean " + ip_text(clean) + "?");
    if (length(prefix) == 0) invalid("prefix", std::string("Cannot create ") + what + " with /0 mask.");
}

bool enforce_unique(Writer& w, const Object& o) {
    return o["vrf_id"].is_null() ? w.s.config.flag("ENFORCE_GLOBAL_UNIQUE") : w.get("ipam.vrf", o["vrf_id"])["enforce_unique"] == 1;
}
std::string table_name(Writer& w, const Object& o) { return o["vrf_id"].is_null() ? "global table" : "VRF " + w.name("ipam.vrf", o["vrf_id"]); }

void clean_aggregate(Writer& w, Object& o) {
    const Json& p = o["prefix"];
    check_prefix(p, "aggregate");
    Params params{o.id()};
    const std::string around = covering(p, length(p), params);
    if (const Json by = w.db.scalar("SELECT prefix FROM ipam_aggregate WHERE id IS NOT ?1 AND prefix IN (" + around + ") ORDER BY prefix LIMIT 1", params); !by.is_null())
        invalid("prefix", std::format("Aggregates cannot overlap. {} is already covered by an existing aggregate ({}).", ip_text(p), ip_text(by)));
    const IpRange r = ip_range(p);
    if (const Json in = w.db.scalar("SELECT prefix FROM ipam_aggregate WHERE id IS NOT ?1 AND prefix BETWEEN ?2 AND ?3 ORDER BY prefix LIMIT 1", {o.id(), r.first, r.last}); !in.is_null())
        invalid("prefix", std::format("Prefixes cannot overlap aggregates. {} covers an existing aggregate ({}).", ip_text(p), ip_text(in)));
}

void clean_prefix(Writer& w, Object& o) {
    check_prefix(o["prefix"], "prefix");
    if (enforce_unique(w, o) && !w.db.scalar("SELECT 1 FROM ipam_prefix WHERE id IS NOT ?1 AND vrf_id IS ?2 AND prefix = ?3 LIMIT 1", {o.id(), o["vrf_id"], o["prefix"]}).is_null())
        invalid("prefix", "Duplicate prefix found in " + table_name(w, o) + ": " + ip_text(o["prefix"]));
}

// Prefixes know how many others surround them and how many they contain.
void recount(Writer& w, const Json& vrf, const Json& prefix) {
    Params params{vrf};
    const std::string list = covering(prefix, length(prefix), params);
    std::vector<Json> open;  // distinct prefixes around the current one
    for (const Json& r : w.db.query("SELECT id, prefix FROM ipam_prefix WHERE vrf_id IS ?1 AND prefix IN (" + list + ") ORDER BY prefix", params)) {
        const IpRange in = ip_range(r["prefix"]);
        const auto within = w.db.scalar("SELECT count(*) FROM ipam_prefix WHERE vrf_id IS ?1 AND prefix BETWEEN ?2 AND ?3 AND substr(prefix, -1) > substr(?4, -1)", {vrf, in.first, in.last, r["prefix"]});
        w.db.query("UPDATE ipam_prefix SET _children = ?1 WHERE id = ?2", {within, r["id"]});
        if (length(r["prefix"]) < length(prefix) && (open.empty() || open.back() != r["prefix"])) open.push_back(r["prefix"]);
    }
    std::ranges::sort(open, {}, length);
    const IpRange in = ip_range(prefix);
    for (const Json& r : w.db.query("SELECT id, prefix, _depth FROM ipam_prefix WHERE vrf_id IS ?1 AND prefix BETWEEN ?2 AND ?3 ORDER BY prefix, id", {vrf, in.first, in.last})) {
        const Json& p = r["prefix"];
        while (!open.empty() && (length(open.back()) > length(p) || network(p, length(open.back())) != open.back())) open.pop_back();
        const int depth = int(open.size()) - (!open.empty() && open.back() == p);
        if (r["_depth"] != depth) w.db.query("UPDATE ipam_prefix SET _depth = ?1 WHERE id = ?2", {depth, r["id"]});
        if (open.empty() || open.back() != p) open.push_back(p);
    }
    w.s.forget();
}

void clean_range(Writer& w, Object& o) {
    const Json &a = o["start_address"], &b = o["end_address"];
    if (family(a) != family(b)) invalid("end_address", "Starting and ending IP address versions must match");
    if (length(a) != length(b)) invalid("end_address", "Starting and ending IP address masks must match");
    const Json first = host(a), last = host(b);
    if (last.get_binary() < first.get_binary()) invalid("end_address", "Ending address must be greater than or equal to the starting address (" + ip_text(a) + ")");
    const Json other = w.db.scalar("SELECT id FROM ipam_iprange WHERE id IS NOT ?1 AND vrf_id IS ?2 AND " + host_of("start_address") + " <= ?4 AND " + host_of("end_address") + " >= ?3 ORDER BY start_address, id LIMIT 1",
                                   {o.id(), o["vrf_id"], first, last});
    if (!other.is_null()) invalid(all_fields, "Defined addresses overlap with range " + w.name("ipam.iprange", other) + " in VRF " + (o["vrf_id"].is_null() ? "None" : w.name("ipam.vrf", o["vrf_id"])));
    double size = 0;
    for (size_t i = 1; i < first.get_binary().size(); ++i) size = size * 256 + last.get_binary()[i] - first.get_binary()[i];
    if (size + 1 > 4294967295.0) invalid(all_fields, "Defined range exceeds maximum supported size (4294967295)");
    o["size"] = std::int64_t(size) + 1;
}

// The device or virtual machine an address or interface belongs to.
std::optional<std::pair<const char*, Json>> parent_of(Writer& w, const Json& type, const Json& id) {
    const Entry* e = type.is_null() ? nullptr : w.s.cat.by_content_type(type);
    if (!e || id.is_null()) return {};
    if (e->key == "dcim.interface") return {{"dcim.device", w.s.get(*e, id)["device_id"]}};
    if (e->key == "virtualization.vminterface") return {{"virtualization.virtualmachine", w.s.get(*e, id)["virtual_machine_id"]}};
    return {{"", id}};
}

void clean_address(Writer& w, Object& o) {
    const Json& ip = o["address"];
    const int bits = length(ip), all = host_bits(ip);
    const std::string bare = ip_text(ip, false);
    if (bits == 0) invalid("address", "Cannot create IP address with /0 mask.");
    if (!o["assigned_object_id"].is_null() && !o["assigned_object_type_id"].is_null()) {
        const Entry* e = w.s.cat.by_content_type(o["assigned_object_type_id"]);
        if (e && !w.s.get(*e, o["assigned_object_id"]).is_null() && bits < all - 1) {
            if (host(network(ip, bits)) == host(ip)) invalid(all_fields, bare + " is a network ID, which may not be assigned to an interface.");
            Bytes top = ip_range(network(ip, bits)).last.get_binary();
            top.pop_back();
            if (all == 32 && host(ip) == Json(top)) invalid(all_fields, bare + " is a broadcast address, which may not be assigned to an interface.");
        }
    }
    static const std::set<std::string> shared{"anycast", "vip", "vrrp", "hsrp", "glbp", "carp"};
    const auto exempt = [](const Json& role) { return role.is_string() && shared.contains(role.get<std::string>()); };
    if (enforce_unique(w, o)) {
        const auto twins = w.db.query("SELECT address, role FROM ipam_ipaddress WHERE id IS NOT ?1 AND vrf_id IS ?2 AND " + host_of("address") + " = ?3 ORDER BY address, id", {o.id(), o["vrf_id"], host(ip)});
        if (!twins.empty() && (!exempt(o["role"]) || std::ranges::any_of(twins, [&](const Json& t) { return !exempt(t["role"]); })))
            invalid("address", "Duplicate IP address found in " + table_name(w, o) + ": " + ip_text(twins[0]["address"]));
    }
    if (o.adding())
        if (const Json r = w.db.scalar("SELECT id FROM ipam_iprange WHERE vrf_id IS ?1 AND mark_populated = 1 AND " + host_of("start_address") + " <= ?2 AND " + host_of("end_address") + " >= ?2 ORDER BY start_address LIMIT 1", {o["vrf_id"], host(ip)}); !r.is_null())
            invalid("address", "Cannot create IP address " + ip_text(ip) + " inside range " + w.name("ipam.iprange", r) + ".");
    if (!o.adding()) {
        const auto was = parent_of(w, o.old("assigned_object_type_id"), o.old("assigned_object_id")), now = parent_of(w, o["assigned_object_type_id"], o["assigned_object_id"]);
        if (was && *was->first && was != now) {
            const Json row = w.get(was->first, was->second);
            const Json primary = row[family(ip) == 4 ? "primary_ip4_id" : "primary_ip6_id"];
            if (primary == o.id()) invalid(all_fields, "Cannot reassign IP address while it is designated as the primary IP for the parent object");
            if (row.contains("oob_ip_id") && row["oob_ip_id"] == o.id()) invalid(all_fields, "Cannot reassign IP address while it is designated as the OOB IP for the parent object");
        }
    }
    if (o["status"] == "slaac" && family(ip) != 6) invalid("status", "Only IPv6 addresses can be assigned SLAAC status");
}

std::string ranges_text(const Json& ranges) {
    std::string out;
    for (const Json& r : ranges) out += (out.empty() ? "" : ",") + r[0].dump() + (r[0] == r[1] ? "" : "-" + r[1].dump());
    return out;
}

void clean_vlan_group(Writer& w, Object& o) {
    if (o.truthy("scope_type_id") && !o.truthy("scope_id")) invalid(all_fields, "Please select a " + std::string(w.s.cat.by_content_type(o["scope_type_id"])->model->name) + ".");
    if (o.truthy("scope_id") && !o.truthy("scope_type_id")) invalid("scope_type", "Please select a scope type.");
    Json ranges = Json::parse(o["vid_ranges"].get<std::string>());
    for (const Json& r : ranges) {
        const auto low = r[0].get<std::int64_t>(), high = r[1].get<std::int64_t>();
        if (low < 1) invalid("vid_ranges", std::format("Starting VLAN ID in range ({}) cannot be less than 1", low));
        if (high > 4094) invalid("vid_ranges", std::format("Ending VLAN ID in range ({}) cannot exceed 4094", high));
        if (low > high) invalid("vid_ranges", std::format("Ending VLAN ID in range must be greater than or equal to the starting VLAN ID ({}-{})", low, high));
    }
    std::sort(ranges.begin(), ranges.end(), [](const Json& a, const Json& b) { return a[0].get<int>() < b[0].get<int>(); });
    for (size_t i = 1; i < ranges.size(); ++i)
        if (ranges[i - 1][1].get<int>() >= ranges[i][0].get<int>()) invalid("vid_ranges", "Ranges cannot overlap.");
}

void clean_vlan(Writer& w, Object& o) {
    const Json group = w.get("ipam.vlangroup", o["group_id"]);
    if (!group.is_null() && !o["site_id"].is_null() && !group["scope_type_id"].is_null()) {
        const Entry& scope = *w.s.cat.by_content_type(group["scope_type_id"]);
        const std::string site = w.name("dcim.site", o["site_id"]), name = w.name("ipam.vlangroup", o["group_id"]), of = w.s.display(scope, w.s.get(scope, group["scope_id"]));
        if (scope.key == "dcim.site" && group["scope_id"] != o["site_id"])
            invalid(all_fields, std::format("VLAN is assigned to group {} (scope: {}); cannot also assign to site {}.", name, of, site));
        if (scope.key == "dcim.sitegroup" && w.get("dcim.site", o["site_id"])["group_id"] != group["scope_id"])
            invalid(all_fields, std::format("The assigned site {} is not a member of the assigned group {} (scope: {}).", site, name, of));
    }
    if (!group.is_null()) {
        const Json ranges = Json::parse(group["vid_ranges"].get<std::string>());
        const auto vid = o["vid"].get<int>();
        if (std::ranges::none_of(ranges, [&](const Json& r) { return r[0].get<int>() <= vid && vid <= r[1].get<int>(); }))
            invalid("vid", "VID must be in ranges " + ranges_text(ranges) + " for VLANs in group " + w.name("ipam.vlangroup", o["group_id"]));
    }
    if (!o["qinq_svlan_id"].is_null() && o["qinq_role"] != "cvlan") invalid("qinq_svlan", "Only Q-in-Q customer VLANs maybe assigned to a service VLAN.");
    if (o["qinq_role"] == "cvlan" && o["qinq_svlan_id"].is_null()) invalid("qinq_role", "A Q-in-Q customer VLAN must be assigned to a service VLAN.");
}

}  // namespace

void ip_rules(RuleMap& m) {
    m["ipam.aggregate"].clean = clean_aggregate;
    Rules& prefix = m["ipam.prefix"];
    prefix.clean = [](Writer& w, Object& o) { check_scope(w, o); clean_prefix(w, o); };
    prefix.before_save = [](Writer& w, Object& o) {
        o["prefix"] = network(o["prefix"], length(o["prefix"]));
        cache_scope(w, o);
    };
    prefix.after_save = [](Writer& w, Object& o) {
        if (!o.changed("prefix") && !o.changed("vrf_id")) return;
        recount(w, o["vrf_id"], o["prefix"]);
        if (!o.adding()) recount(w, o.old("vrf_id"), o.old("prefix"));
    };
    prefix.after_delete = [](Writer& w, Object& o) { recount(w, o["vrf_id"], o["prefix"]); };
    m["ipam.iprange"].clean = clean_range;
    Rules& address = m["ipam.ipaddress"];
    address.clean = clean_address;
    address.before_save = [](Writer& w, Object& o) { o["dns_name"] = w.db.scalar("SELECT lower(?1)", {o["dns_name"]}); };
    Rules& group = m["ipam.vlangroup"];
    group.clean = clean_vlan_group;
    group.before_save = [](Writer&, Object& o) {
        std::int64_t total = 0;
        for (const Json& r : Json::parse(o["vid_ranges"].get<std::string>())) total += r[1].get<std::int64_t>() - r[0].get<std::int64_t>() + 1;
        o["total_vlan_ids"] = total;
    };
    m["ipam.vlan"].clean = clean_vlan;
    m["ipam.asnrange"].clean = [](Writer&, Object& o) {
        if (o["end"].get<std::int64_t>() <= o["start"].get<std::int64_t>())
            invalid(all_fields, std::format("Starting ASN ({}) must be lower than ending ASN ({}).", o["start"].dump(), o["end"].dump()));
    };
    for (const char* k : {"ipam.service", "ipam.servicetemplate"}) {
        m[k].validate = [](Writer&, Object& o) {  // "protocol" and "ports", from before mappings existed
            Json protocol = o.special["protocol"], ports = o.special["ports"];
            if (protocol == "") protocol = nullptr;
            if (protocol.is_null() && ports.is_null()) return;
            const auto [had, open] = single_protocol(Json::parse(o["port_mappings"].get<std::string>()));
            if (o.special.contains("mapped")) {
                if (ports.is_array()) std::sort(ports.begin(), ports.end());
                if ((!protocol.is_null() && protocol != had) || (!ports.is_null() && ports != (open.is_null() ? Json::array() : open)))
                    invalid(all_fields, "Specify either 'port_mappings' or the deprecated 'protocol'/'ports' fields, not both.");
                return;
            }
            if (ports.is_array() && ports.empty()) invalid("ports", "At least one port mapping is required.");
            if (protocol.is_null() && !o.adding()) protocol = had;
            if (ports.is_null() && !o.adding()) ports = open;
            if (protocol.is_null() || ports.is_null() || ports.empty()) invalid(all_fields, "Both 'protocol' and 'ports' are required when writing via the deprecated legacy format; use port_mappings instead.");
            Json all = Json::array();
            for (const Json& p : ports) all.push_back(protocol.get<std::string>() + "/" + p.dump());
            try { o["port_mappings"] = port_mappings(all).dump(); } catch (const Rejected& why) { throw Rejected(400, {{"ports", why.body["port_mappings"]}}); }
        };
        m[k].clean = [](Writer&, Object& o) {
            const Json given = Json::parse(o["port_mappings"].get<std::string>());
            if (given.empty()) invalid("port_mappings", "At least one port mapping is required.");
            o["port_mappings"] = port_mappings(given).dump();
        };
    }
}

// Region, site group, site and location behind a "scope", kept on the object for filtering.
void cache_scope(Writer& w, Object& o, const char* type, const char* id) {
    for (const char* c : {"_region_id", "_site_group_id", "_site_id", "_location_id"}) o[c] = nullptr;
    const Entry* e = o[type].is_null() ? nullptr : w.s.cat.by_content_type(o[type]);
    if (!e || o[id].is_null()) return;
    Json site;
    if (e->key == "dcim.region") o["_region_id"] = o[id];
    else if (e->key == "dcim.sitegroup") o["_site_group_id"] = o[id];
    else if (e->key == "dcim.site") site = o[id];
    else if (e->key == "dcim.location") o["_location_id"] = o[id], site = w.get("dcim.location", o[id])["site_id"];
    if (site.is_null()) return;
    const Json row = w.get("dcim.site", site);
    o["_site_id"] = site, o["_region_id"] = row["region_id"], o["_site_group_id"] = row["group_id"];
}
void check_scope(Writer& w, Object& o) {
    if (!o["scope_type_id"].is_null() && o["scope_id"].is_null())
        invalid(all_fields, "Please select a " + std::string(w.s.cat.by_content_type(o["scope_type_id"])->model->name) + ".");
}

}  // namespace nbx
