// The first page: widgets on a grid of twelve columns. Each person's own arrangement is kept the way NetBox keeps it
// (extras_dashboard: "layout" says where, "config" says what), so the REST API gives and takes the same.
#pragma once
#include <optional>

#include "web/parts.hpp"

namespace nbx {

struct Widget {
    std::string id, type, title, colour;  // type: "extras.NoteWidget", ...; ours begin with "cxx."
    Json config = Json::object();
    int x = -1, y = -1, w = 4, h = 3;     // x, y: -1 while it has no place yet
};

struct Dashboard {
    std::vector<Widget> widgets;
    bool own = false;  // arranged by this person, rather than the usual look
};
Dashboard load_dashboard(Store& s);            // never fails, whatever is stored
void save_dashboard(Store& s, const Dashboard& d);
void arrange(std::vector<Widget>& widgets);    // finds places for those without, then moves all up as far as they go

bool dashboard_page(Visit& v);                 // "/" and /extras/dashboard/...
std::optional<Reply> dashboard_api(ApiCall& c);

}  // namespace nbx
