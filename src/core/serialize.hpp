// REST representation of objects, following the serializer shapes in spec/connections.json.
#pragma once
#include <set>
#include <string>

#include "core/store.hpp"

namespace nbx {

std::string primary_ip_column(const Store& s, const Json& row);  // IPv6 wins unless PREFER_IPV4 is on

class Serializer {
public:
    Serializer(Store& store, std::string base_url) : s_(store), base_(std::move(base_url)) {}
    Json full(const Entry& e, const Json& row) { return object(e, row, e.serializer, true); }
    Json nested(const Entry& e, const Json& row) { return object(e, row, e.nested); }
    const std::set<std::string>& missing() const { return missing_; }  // fields we could not produce

private:
    Json object(const Entry& e, const Json& row, int shape, bool top = false);
    Json field(const Entry& e, const Json& row, const Json& def, bool top, bool& known);
    Json computed(const Entry& e, const Json& row, const std::string& name, bool& known);
    Json custom_fields(const Entry& e, const Json& row);
    Json config_context(const Entry& e, const Json& row);  // of a device or virtual machine

    Store& s_;
    std::string base_;
    std::set<std::string> missing_;

    // Active config contexts in the order they apply, each with the objects it is limited to.
    struct Context { Json data; std::map<std::string, std::set<std::int64_t>> only; };
    std::optional<std::vector<Context>> contexts_;  // loaded once, on first use
};

}  // namespace nbx
