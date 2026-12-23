// Sign-in with an identity provider (OpenID Connect): the settings, the request to the provider and the answer that comes back.
// Who the verified identity becomes is decided by the shared admission (core/outside.hpp), not here.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "core/db.hpp"
#include "core/outside.hpp"

namespace nbx::sso {

struct Provider {
    std::string name, kind, title, issuer, client_id, client_secret, scopes, username_claim, groups_claim, ca_file;
    std::vector<std::string> allowed_domains;
};

// From sso_NAME_... settings. Throws std::runtime_error naming the first setting that is wrong.
std::vector<Provider> providers();
const Provider* find_provider(const std::vector<Provider>& all, const std::string& name);

struct Started {
    std::string url;     // where to send the browser
    std::string cookie;  // the value of the browser's HttpOnly, SameSite=Lax cookie for this request
};
// next must already be through safe_next. Throws std::runtime_error with a sentence for the log.
Started start(Db& db, const Provider& p, const std::string& next);

struct Answer {
    Json claims;         // of the verified id token
    std::string next;
};
// Checks the state against the browser's cookie (used once, ten minutes), exchanges the code, verifies the id token and its
// claims. Throws std::runtime_error with a sentence for the log; the caller shows people only the one sentence for sign-in.
Answer complete(Db& db, const Provider& p, const std::string& code, const std::string& state, const std::string& cookie);

// The verified answer becomes an account: the known one, a linked existing one (sso_link_existing), or a new one. Returns its id.
// Throws std::runtime_error with a sentence for the log. The caller runs it in a transaction with the session start.
std::int64_t admit_answer(Db& db, const Provider& p, const Answer& a);

}  // namespace nbx::sso
