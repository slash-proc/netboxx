// Sign-in with LDAP or Active Directory: finds the entry, checks the password by binding as it, and lets admit() make or update the account.
#pragma once
#include <cstdint>
#include <optional>
#include <string>

#include "core/db.hpp"

namespace nbx {

// The account's id when LDAP accepts the name and password; nothing otherwise, with the reason logged (never the password).
std::optional<std::int64_t> ldap_sign_in(Db& db, const std::string& username, const std::string& password);

}  // namespace nbx
