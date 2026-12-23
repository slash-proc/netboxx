// An identity from outside (a reverse proxy, LDAP, OpenID Connect) becomes a local account.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/db.hpp"

namespace nbx {

struct Outside {
    std::string source;    // "proxy", "ldap", or the provider's name
    std::string subject;   // what never changes: LDAP entry DN; OIDC issuer + " " + sub; empty for the proxy
    std::string username, first_name, last_name, email;
    std::optional<std::vector<std::string>> groups{};  // nothing = the source says nothing about groups: leave them
    std::optional<bool> superuser{}, active{};         // nothing = leave as is
    bool by_name = false;       // an unclaimed account of this name with no usable password may be linked (LDAP only)
    bool create = true;         // false: no account is made for a name that has none
    bool make_groups = false;   // a group the source names that does not exist is created
};

struct Admission { std::int64_t user = 0; std::string refused; };  // refused: one sentence for the log, user 0

// Finds or creates the account, links it to (source, subject), and applies what the source says. No write when nothing changed.
Admission admit(Db& db, const Outside& who);

}  // namespace nbx
