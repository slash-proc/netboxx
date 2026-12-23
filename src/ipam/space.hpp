// Free room: addresses and prefixes that nothing uses yet, worked out with gaps rather than by listing addresses, so
// that an IPv6 prefix takes no longer than a small one.
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "core/store.hpp"

namespace nbx {

using Number = unsigned __int128;
struct Span { Number first, last; };        // both included
struct Block { Number first; int length; };  // a prefix

Number ip_number(const Json& ip);
Json ip_stored(Number n, int family, int length);
std::string ip_text(Number n, int family);
inline int ip_family(const Json& ip) { return ip.get_binary()[0]; }
inline int ip_length(const Json& ip) { return ip.get_binary().back(); }
inline int ip_bits(int family) { return family == 4 ? 32 : 128; }
std::string number_text(Number n);

Span prefix_span(const Json& prefix);              // every address in it
Span usable_span(const Json& row);                 // of a stored prefix: without network and broadcast addresses, where those exist
Span range_span(const Json& row);                  // of a stored IP range
void join(std::vector<Span>& spans);               // sorts, and merges those that touch
std::vector<Span> gaps(Span within, std::vector<Span> used);
std::vector<Block> blocks(Span span, int family);  // the fewest prefixes that cover exactly this

// SQL conditions for what lies inside. A container in the global table shows what it holds in every VRF, unless own_vrf.
struct Inside { std::string where; Params params; };
Inside prefixes_in(const Json& prefix_row, bool own_vrf = false, bool or_equal = false);  // or aggregate_row: prefixes of any VRF
Inside ranges_in(const Json& prefix_row);
Inside addresses_in(const Json& row, bool range);  // row: a prefix, or an IP range

// Calls found for each free span, in order, until it returns false.
void free_addresses(Db& db, const Json& row, bool range, const std::function<bool(Span)>& found);
std::vector<Block> free_prefixes(Db& db, const Json& row);
std::vector<Span> marked_ranges(Db& db, const Json& row, const char* mark);  // IP ranges of the row marked "mark_populated" or "mark_utilized"

double prefix_used(Db& db, const Json& row);      // percent
double aggregate_used(Db& db, const Json& row);
double range_used(Db& db, const Json& row);

}  // namespace nbx
