// One page request by someone signed in, and what a handler needs to answer it.
#pragma once
#include <map>

#include <httplib.h>

#include "core/auth.hpp"
#include "core/store.hpp"
#include "core/write.hpp"
#include "web/view.hpp"

namespace nbx {

struct Visit {
    const httplib::Request& req;
    httplib::Response& res;
    const Session& session;
    Store& store;
    View& view;
    const Peppers& peppers;
    const std::string& root;      // where spec/, web/ and generated/ are
    const std::string& database;  // the database file
    Json data;                    // what the template sees
    bool posted;
    bool partial;                 // htmx asked for a piece of a page
    std::map<std::string, std::string> slots = {};  // ready-made HTML: takes the place of <!--slot name--> in the page

    Query::Args args() const { return {req.params.begin(), req.params.end()}; }
    std::string arg(const std::string& name) const { return req.get_param_value(name); }

    std::string text(const std::string& name, const Json& from) const;  // a rendered template
    void render(int status, const std::string& name);                   // a template by itself
    void show(int status, const std::string& name, const std::string& title);  // a template inside the site's layout
    void message(int status, const std::string& title, const std::string& text);
    void not_found() { message(404, "Not found", "There is nothing here, or you may not see it."); }
    void not_allowed() { message(403, "Not allowed", "Your account does not have permission to do this."); }
    void go(const std::string& to) { res.set_redirect(to, 303); }
    void send(const std::string& body, const std::string& type, const std::string& save_as = {});  // a file; save_as makes browsers download it
    Writer writer() const;  // finish with w.commit(transaction)
};

// "/dcim/sites/24/" -> {"/dcim/sites/", "24"}
std::pair<std::string, std::string> split_id(const std::string& path);
bool all_digits(const std::string& s);
std::string capital(string_view s);

}  // namespace nbx
