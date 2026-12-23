// How much power a device draws from what feeds it.
#pragma once
#include "core/store.hpp"

namespace nbx {

struct Draw {
    std::int64_t allocated = 0, maximum = 0, outlets = 0;
    struct Leg { std::string name; std::int64_t allocated = 0, outlets = 0; };
    std::vector<Leg> legs;  // of a three-phase feed
};
Draw power_draw(Store& s, const Json& port);     // what it says, or else what hangs on its outlets
Json feed_of(Store& s, const Json& port);        // the power feed at the end of its path, or null
Json draw_of_feed(Store& s, const Json& feed);   // {"allocated", "available", "percent"} of the port it feeds, or null

}  // namespace nbx
