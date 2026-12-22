#include "core/ip.hpp"

#include <arpa/inet.h>

#include <algorithm>
#include <charconv>
#include <cmath>

namespace nbx {

std::string ip_text(const Json& blob, bool with_prefix) {
    if (!blob.is_binary()) return {};
    const auto& b = blob.get_binary();
    if (b.size() != 6 && b.size() != 18) return {};
    char buffer[INET6_ADDRSTRLEN];
    inet_ntop(b[0] == 4 ? AF_INET : AF_INET6, b.data() + 1, buffer, sizeof buffer);
    return with_prefix ? std::string(buffer) + "/" + std::to_string(b.back()) : buffer;
}

IpRange ip_range(const Json& prefix) {
    std::vector<std::uint8_t> low = prefix.get_binary(), high = low;
    const int length = low.back(), bits = int(low.size() - 2) * 8;
    for (int i = 0; i < bits / 8; ++i) {
        const int fixed = std::clamp(length - i * 8, 0, 8);  // network bits in this byte
        const auto host = std::uint8_t(0xff >> fixed);
        low[size_t(i) + 1] &= std::uint8_t(~host), high[size_t(i) + 1] |= host;
    }
    low.back() = 0, high.back() = 255;
    return {Json::binary(low), Json::binary(high), std::exp2(bits - length)};
}

std::optional<Json> ip_parse(const std::string& text) {
    const auto slash = text.find('/');
    const std::string host = text.substr(0, slash);
    const bool v6 = host.contains(':');
    std::uint8_t raw[16];
    if (inet_pton(v6 ? AF_INET6 : AF_INET, host.c_str(), raw) != 1) return {};
    const int size = v6 ? 16 : 4;
    int length = size * 8;
    if (slash != std::string::npos) {
        const char *first = text.data() + slash + 1, *last = text.data() + text.size();
        const auto r = std::from_chars(first, last, length);
        if (r.ec != std::errc() || r.ptr != last || length < 0 || length > size * 8) return {};
    }
    std::vector<std::uint8_t> out{std::uint8_t(v6 ? 6 : 4)};
    out.insert(out.end(), raw, raw + size);
    out.push_back(std::uint8_t(length));
    return Json::binary(out);
}

}  // namespace nbx
