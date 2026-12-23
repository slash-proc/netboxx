// Rack elevations: what is mounted where, and drawings of it.
#pragma once
#include "core/store.hpp"

namespace nbx {

struct RackDrawing {
    std::string face = "front";
    int unit_width = 0, unit_height = 0, legend_width = 30, margin_width = 15;  // 0: as configured
    bool images = true;
    bool standalone = false;             // a file of its own, with its style inside; else part of a page
    std::string base = {};               // before links
    std::vector<std::int64_t> highlight = {};  // devices; the others fade
};

// Several racks at once, so a wall of them needs few queries.
class Racks {
public:
    Racks(Store& s, const std::vector<Json>& racks);
    std::string draw(const Json& rack, const RackDrawing& how);
    Json units(const Json& rack, const std::string& face, std::int64_t except, bool expand) const;  // [{"id", "device" (row or null), "occupied"}], top to bottom
    double used(const Json& rack) const;  // percent, reservations included
    std::vector<Json> loose(const Json& rack) const;  // devices without a position

private:
    struct Mounted { Json device, type; bool visible = false; };
    Store& s_;
    std::map<std::int64_t, std::vector<Mounted>> mounted_;
    std::map<std::int64_t, std::vector<Json>> reservations_, loose_;
};

double rack_weight(Store& s, const Json& rack);          // kilograms, with everything in it
double rack_power(Store& s, const Json& rack);           // percent of what its feeds can give
std::string contrast(const std::string& hex);            // black or white text on a colour, as NetBox decides

}  // namespace nbx
