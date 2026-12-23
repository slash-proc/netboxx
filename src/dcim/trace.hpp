// Cable path tracing: follow cables, wireless links, patch panels and circuits from one end to the other.
#pragma once
#include <compare>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/store.hpp"

namespace nbx {

struct Node {
    const Entry* entry;
    std::int64_t id;
    auto operator<=>(const Node&) const = default;
};

struct CablePath {
    std::vector<std::vector<Node>> hops;  // termination(s), link(s), termination(s), ...
    bool complete = false, active = true, split = false;
};

struct UnsupportedPath : std::runtime_error { using std::runtime_error::runtime_error; };

bool is_cabled(const Entry& e);
bool is_path_endpoint(const Entry& e);
std::optional<Node> link_of(Store& s, const Node& termination);  // cable or wireless link
std::vector<Node> link_peers(Store& s, const Node& termination);
std::optional<CablePath> trace(Store& s, std::vector<Node> origins);
// The path of connection() as a picture: a column per hop, cables drawn between them, dashed while planned.
std::string trace_drawing(const Json& path);
// The stored path of an endpoint in threes (ends, link, ends), going on where it leads to a bridged interface. Empty if it has none.
std::vector<std::vector<Node>> stored_hops(Store& s, const Json& endpoint);

}  // namespace nbx
