// Who is asking, and what they may do: passwords, browser sessions, API tokens and NetBox's object permissions.
#pragma once
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/query.hpp"

namespace nbx {

struct User {
    std::int64_t id = 0;
    std::string name, full_name;
    bool superuser = false;
    std::map<std::string, std::vector<Json>, std::less<>> grants;  // "view dcim.site" -> constraints, null meaning every object

    bool can(string_view action, const Entry& e) const;  // on at least some objects
    void restrict(Query& q, string_view action, const Entry& e) const;
    static User load(Db& db, const Catalog& cat, std::int64_t id);
    static const User& system();  // may do anything; for work done by the program itself
};

std::string hash_password(const std::string& password);
bool check_password(const std::string& password, const std::string& stored);
std::string weak_password(const std::string& password);  // what is wrong with it, or ""
Json password_errors(const std::string& password);       // everything that is wrong, as a list

std::string random_text(size_t length);  // letters and digits
std::string sha256_hex(const std::string& text);
bool same_secret(const std::string& a, const std::string& b);

// Tables of our own that NetBox's schema does not have.
void prepare_database(Db& db);
void prepare_scripts_table(Db& db);  // for databases made before scripts were stored

struct Session { std::string key, csrf; std::int64_t user = 0; };
std::optional<Session> sign_in(Db& db, const std::string& username, const std::string& password, bool read_only);
std::optional<Session> sign_in_user(Db& db, std::int64_t user, bool read_only);  // the account is known to be allowed in (LDAP)
Session start_session(Db& db, std::int64_t user);   // a new one; the caller ends the old one
std::optional<Session> find_session(Db& db, const std::string& key);
void end_session(Db& db, const std::string& key);

struct NotAuthenticated : std::runtime_error { using std::runtime_error::runtime_error; };

// A reverse proxy names the user (Settings::remote_auth). The arguments are the values of each header as received. Returns the
// account's id, 0 when the name has no account and may not get one (then nobody is signed in), or nothing when the proxy says
// nothing: no header, or a sender that is not a trusted proxy (ignored and logged). Throws NotAuthenticated when the header is refused or the account is inactive.
std::optional<std::int64_t> remote_user(Db& db, const std::string& peer, const std::vector<std::string>& names, const std::vector<std::string>& groups);

// API tokens. Version 2 tokens are stored as a digest keyed with a "pepper" that lives outside the database.
struct Peppers { std::map<std::int64_t, std::string> keys; };
Peppers load_peppers(const std::string& database_path);  // made on first use, next to the database
std::string token_digest(const std::string& pepper, const std::string& token);
struct TokenUse { std::int64_t user = 0; bool write = false; };
TokenUse use_token(Db& db, const Peppers& peppers, const std::string& header, const std::string& address, bool read_only);

}  // namespace nbx
