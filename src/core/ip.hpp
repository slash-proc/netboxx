// Addresses are stored as bytes: 4|6, address, prefix length.
#pragma once
#include <optional>
#include <string>

#include "core/db.hpp"

namespace nbx {
std::string ip_text(const Json& blob, bool with_prefix = true);
struct IpRange { Json first, last; double size; };  // stored values bracketing every address inside, usable with BETWEEN
IpRange ip_range(const Json& prefix);
std::optional<Json> ip_parse(const std::string& text);  // prefix length defaults to a full host mask
}
