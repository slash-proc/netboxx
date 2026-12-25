// A decimal someone sent, taken apart as Python's decimal.Decimal does it: NetBox's fields count its digits and its exponent,
// never the length of a formatted text. A JSON number is first what Python's str() makes of it.
#pragma once
#include <cstdint>
#include <optional>
#include <string>

#include "core/db.hpp"

namespace nbx {

struct DecimalParts {
    std::int64_t length = 1, exponent = 0;  // digits of the coefficient without leading zeros (zero has one); the power of ten
    bool zero = true;
    std::string text;  // as std::strtod reads it
};

std::optional<DecimalParts> decimal_parts(const Json& value);  // of a string or number; empty when it is not a finite decimal

}  // namespace nbx
