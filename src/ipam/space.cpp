#include "ipam/space.hpp"

#include <algorithm>

#include "core/ip.hpp"

namespace nbx {
namespace {

Number size_of(Span s) { return s.last - s.first + 1; }
double total(const std::vector<Span>& spans) {
    double n = 0;
    for (const Span& s : spans) n += double(size_of(s));
    return n;
}

std::vector<Span> spans_of(Db& db, const Inside& in) {
    std::vector<Span> out;
    for (const Json& p : db.query("SELECT prefix FROM ipam_prefix WHERE " + in.where + " ORDER BY prefix", in.params)) out.push_back(prefix_span(p["prefix"]));
    join(out);
    return out;
}
std::vector<Span> ranges(Db& db, const Json& row, const char* mark) {
    const Inside in = ranges_in(row);
    std::vector<Span> out;
    for (const Json& r : db.query("SELECT start_address, end_address FROM ipam_iprange WHERE " + in.where + " AND " + mark + " = 1", in.params)) out.push_back(range_span(r));
    join(out);
    return out;
}

}  // namespace

Number ip_number(const Json& ip) {
    const auto& b = ip.get_binary();
    Number n = 0;
    for (size_t i = 1; i + 1 < b.size(); ++i) n = n << 8 | b[i];
    return n;
}
Json ip_stored(Number n, int family, int length) {
    const size_t size = size_t(ip_bits(family) / 8);
    std::vector<std::uint8_t> b(size + 2);
    b[0] = std::uint8_t(family), b.back() = std::uint8_t(length);
    for (size_t i = size; i > 0; --i, n >>= 8) b[i] = std::uint8_t(n);
    return Json::binary(b);
}
std::string ip_text(Number n, int family) { return ip_text(ip_stored(n, family, 0), false); }
std::string number_text(Number n) {
    std::string out;
    do out += char('0' + int(n % 10)), n /= 10;
    while (n);
    std::ranges::reverse(out);
    return out;
}

Span prefix_span(const Json& prefix) {
    const int host = ip_bits(ip_family(prefix)) - ip_length(prefix);
    const Number mask = host == 128 ? ~Number(0) : (Number(1) << host) - 1, n = ip_number(prefix);
    return {n & ~mask, n | mask};
}
Span usable_span(const Json& row) {
    const Json& p = row["prefix"];
    Span s = prefix_span(p);
    if (row["is_pool"] == 1 || ip_length(p) >= ip_bits(ip_family(p)) - 1) return s;
    ++s.first;
    if (ip_family(p) == 4) --s.last;
    return s;
}
Span range_span(const Json& row) { return {ip_number(row["start_address"]), ip_number(row["end_address"])}; }

void join(std::vector<Span>& spans) {
    std::ranges::sort(spans, {}, &Span::first);
    size_t n = 0;
    for (const Span& s : spans) {
        if (n && (s.first <= spans[n - 1].last || s.first - spans[n - 1].last == 1)) spans[n - 1].last = std::max(spans[n - 1].last, s.last);
        else spans[n++] = s;
    }
    spans.resize(n);
}
std::vector<Span> gaps(Span within, std::vector<Span> used) {
    join(used);
    std::vector<Span> out;
    for (const Span& u : used) {
        if (u.last < within.first) continue;
        if (u.first > within.last) break;
        if (u.first > within.first) out.push_back({within.first, u.first - 1});
        if (u.last >= within.last) return out;
        within.first = u.last + 1;
    }
    if (within.first <= within.last) out.push_back(within);
    return out;
}
std::vector<Block> blocks(Span s, int family) {
    std::vector<Block> out;
    while (true) {
        int host = 0;  // the largest block that starts here and fits
        while (host < ip_bits(family) && !(s.first >> host & 1) && ((host == 127 ? ~Number(0) : (Number(1) << (host + 1)) - 1) <= s.last - s.first)) ++host;
        out.push_back({s.first, ip_bits(family) - host});
        const Number last = s.first + (host == 128 ? ~Number(0) : (Number(1) << host) - 1);
        if (last >= s.last) return out;
        s.first = last + 1;
    }
}

Inside prefixes_in(const Json& row, bool own_vrf, bool or_equal) {
    const IpRange r = ip_range(row["prefix"]);
    Inside in{std::string("prefix BETWEEN ?1 AND ?2 AND substr(prefix, -1) ") + (or_equal ? ">=" : ">") + " substr(?3, -1)", {r.first, r.last, row["prefix"]}};
    if (row.contains("vrf_id") && (own_vrf || !row["vrf_id"].is_null() || row["status"] != "container")) in.where += " AND vrf_id IS ?4", in.params.push_back(row["vrf_id"]);
    return in;
}
Inside ranges_in(const Json& row) {
    const IpRange r = ip_range(row["prefix"]);
    return {"start_address BETWEEN ?1 AND ?2 AND end_address BETWEEN ?1 AND ?2 AND vrf_id IS ?3", {r.first, r.last, row["vrf_id"]}};
}
Inside addresses_in(const Json& row, bool range) {
    const int family = ip_family(row[range ? "start_address" : "prefix"]);
    const Span s = range ? range_span(row) : prefix_span(row["prefix"]);
    Inside in{"address BETWEEN ?1 AND ?2", {ip_stored(s.first, family, 0), ip_stored(s.last, family, 255)}};
    if (range || !row["vrf_id"].is_null() || row["status"] != "container") in.where += " AND vrf_id IS ?3", in.params.push_back(row["vrf_id"]);
    return in;
}

void free_addresses(Db& db, const Json& row, bool range, const std::function<bool(Span)>& found) {
    if (range && row["mark_populated"] == 1) return;
    const int family = ip_family(row[range ? "start_address" : "prefix"]);
    const Span all = range ? range_span(row) : usable_span(row);
    const std::vector<Span> open = range ? std::vector{all} : gaps(all, ranges(db, row, "mark_populated"));
    Inside in = addresses_in(row, range);
    // Addresses are read in batches: whoever wants the first free one need not wait for a full list.
    constexpr int batch = 2000;
    for (Span s : open) {
        while (true) {
            in.params[0] = ip_stored(s.first, family, 0), in.params[1] = ip_stored(s.last, family, 255);
            const auto taken = db.query("SELECT address FROM ipam_ipaddress WHERE " + in.where + " ORDER BY address LIMIT " + std::to_string(batch), in.params);
            bool done = false;
            for (const Json& a : taken) {
                const Number n = ip_number(a["address"]);
                if (n < s.first) continue;  // the same address again, with another mask or VRF
                if (n > s.first && !found({s.first, n - 1})) return;
                if ((done = n >= s.last)) break;
                s.first = n + 1;
            }
            if (done) break;
            if (int(taken.size()) == batch) continue;
            if (!found(s)) return;
            break;
        }
    }
}

std::vector<Block> free_prefixes(Db& db, const Json& row) {
    std::vector<Block> out;
    for (const Span& s : gaps(prefix_span(row["prefix"]), spans_of(db, prefixes_in(row, true))))
        for (const Block& b : blocks(s, ip_family(row["prefix"]))) out.push_back(b);
    return out;
}

std::vector<Span> marked_ranges(Db& db, const Json& row, const char* mark) { return ranges(db, row, mark); }

double prefix_used(Db& db, const Json& row) {
    if (row["mark_utilized"] == 1) return 100;
    const Json& p = row["prefix"];
    double size = ip_range(p).size, used;
    if (row["status"] == "container") {
        used = total(spans_of(db, prefixes_in(row, true)));
    } else {
        std::vector<Span> taken = ranges(db, row, "mark_utilized");
        used = total(taken);
        const Inside in = addresses_in(row, false);
        std::string outside;
        Params params = in.params;
        for (const Span& t : taken) {
            params.push_back(ip_stored(t.first, ip_family(p), 0)), params.push_back(ip_stored(t.last, ip_family(p), 255));
            outside += " AND address NOT BETWEEN ?" + std::to_string(params.size() - 1) + " AND ?" + std::to_string(params.size());
        }
        used += double(db.scalar("SELECT count(DISTINCT substr(address, 1, length(address) - 1)) FROM ipam_ipaddress WHERE " + in.where + outside, params).get<std::int64_t>());
        if (ip_family(p) == 4 && ip_length(p) < 31 && row["is_pool"] != 1) size -= 2;
    }
    return std::min(used / size * 100, 100.0);
}
double aggregate_used(Db& db, const Json& row) {
    return std::min(total(spans_of(db, prefixes_in(row, false, true))) / ip_range(row["prefix"]).size * 100, 100.0);
}
double range_used(Db& db, const Json& row) {
    if (row["mark_utilized"] == 1) return 100;
    const Inside in = addresses_in(row, true);
    return std::min(double(db.scalar("SELECT count(DISTINCT substr(address, 1, length(address) - 1)) FROM ipam_ipaddress WHERE " + in.where, in.params).get<std::int64_t>()) / row["size"].get<double>() * 100, 100.0);
}

}  // namespace nbx
