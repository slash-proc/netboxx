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
    const Session& session;       // user 0 when nobody is signed in and login_required is off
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

    // a rendered template; first: the templates folder of a plugin, where it and what it includes are looked for before ours
    std::string text(const std::string& name, const Json& from, const std::string& first = {}) const;
    void render(int status, const std::string& name);                   // a template by itself
    void show(int status, const std::string& name, const std::string& title);  // a template inside the site's layout
    void message(int status, const std::string& title, const std::string& text);
    void not_found() { message(404, "Not found", "There is nothing here, or you may not see it."); }
    void not_allowed();  // asks those who are not signed in to do so
    void go(const std::string& to) { res.set_redirect(to, 303); }
    void send(const std::string& body, const std::string& type, const std::string& save_as = {});  // a file; save_as makes browsers download it
    Writer writer() const;  // finish with w.commit(transaction)
};

void ask_to_sign_in(const httplib::Request& req, httplib::Response& res);

// "/dcim/sites/24/" -> {"/dcim/sites/", "24"}
std::pair<std::string, std::string> split_id(const std::string& path);
std::string safe_next(const std::string& next);  // the address if it is on this site, else "/"
std::string first_error(const Json& body);             // of a Rejected, as one sentence
bool all_digits(const std::string& s);
std::string capital(string_view s);

}  // namespace nbx
