// Parts of the site that plug into the server: each may answer pages and API requests of its own, and add to the
// pages of objects and lists. parts.cpp has the list.
#pragma once
#include <functional>
#include <optional>
#include <vector>

#include "web/api.hpp"
#include "web/visit.hpp"

namespace nbx {

struct Extras {                  // what parts add to the page of an object or a list
    Json tabs = Json::array();     // {"label", "href", "count" (or null)}; objects only
    Json actions = Json::array();  // {"label", "href", "post" (bool, optional: a button that posts)}
    std::vector<std::string> top, bottom;  // HTML from Visit::text(), above and below the object's own panels
};

struct ApiCall {
    Store& store;
    const ApiRequest& req;
    const Peppers& peppers;
    bool reading() const { return req.method == "GET" || req.method == "HEAD" || req.method == "OPTIONS"; }
};

struct Part {
    bool (*page)(Visit&) = nullptr;                                // true when it answered
    std::optional<Reply> (*api)(ApiCall&) = nullptr;               // may throw BadRequest, Rejected; must check permissions and r.may_write itself
    void (*object)(Visit&, const Entry&, const Json& row, Extras&) = nullptr;
    void (*list)(Visit&, const Entry&, Extras&) = nullptr;
};

const std::vector<Part>& parts();

// The heading and tabs of an object. Call before Visit::show() with a template that extends "layout.html" and starts its
// content with {% include "_object.html" %} (blocks do not nest further). tab_href: which tab is open.
void object_header(Visit& v, const Entry& e, const Json& row, const std::string& tab_href);

}  // namespace nbx
