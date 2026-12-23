// News feeds (RSS and Atom) for the first page. Fetching happens on threads of its own, so asking never waits.
#pragma once
#include <string>

#include "core/db.hpp"

namespace nbx {

struct Feed {
    enum { Waiting, Ready, Failed } state = Waiting;
    std::string error;
    Json items = Json::array();  // {"title", "href" (or ""), "text", "when"}, all plain text
};
Feed read_feed(const std::string& url, int timeout, int keep);  // both in seconds; starts fetching when there is nothing recent
void stop_feeds();                                              // cuts off what is still being fetched

bool public_address(const std::string& ip);  // somewhere on the internet, not this computer or an internal network
// The address to connect to for a host name: throws std::runtime_error unless it is public, or the owner allows private_feeds.
std::string checked_address(const std::string& host);
Json parse_feed(const std::string& xml);  // the items; throws std::runtime_error if this is not a feed

}  // namespace nbx
