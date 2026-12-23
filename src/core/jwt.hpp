// JSON Web Tokens as OpenID Connect uses them: keys from a JWKS, signatures checked with OpenSSL, claims checked.
#pragma once
#include <cstdint>
#include <ctime>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <openssl/evp.h>

#include "core/db.hpp"

namespace nbx::jwt {

struct Invalid : std::runtime_error { using std::runtime_error::runtime_error; };
// The token names a kid that no key has. The caller may load the keys again, at most once a minute.
struct UnknownKey : Invalid { using Invalid::Invalid; };

std::string base64url_encode(const std::string& bytes);
std::string base64url_decode(const std::string& text);  // strict: no padding, no other characters; throws Invalid

struct Key {
    std::string kid, kind, curve, alg;  // kind "RSA" or "EC"; curve "P-256" or "P-384" for EC; alg from the key when it names one
    std::shared_ptr<EVP_PKEY> pkey;
};

// Keys of a JWKS document (RSA, and EC P-256 / P-384 for signatures). Entries of other kinds or uses are skipped, and so are
// entries whose parameters do not make a key. More than 100 entries are ignored.
std::vector<Key> keys_from_jwks(const Json& jwks);

// Algorithms accepted: RS256/384/512, PS256/384/512, ES256 and ES384. "none" and the HS algorithms are refused, as is any header
// with "crit". The algorithm must fit the key, and a key that names an algorithm must be used with that one.
// Returns the claims when a key verifies the signature. Throws Invalid, or UnknownKey when the kid matches no key.
Json verify(const std::string& token, const std::vector<Key>& keys);

struct Expect {
    std::string issuer, client_id, nonce;  // nonce is checked when it is not empty
    std::time_t now = 0;
    std::int64_t leeway = 60;              // seconds
};
// iss equals the issuer; aud contains the client (and azp is the client when there are several audiences); exp is required and
// not past; nbf and iat are not in the future, and iat is required; nonce equals the expected one. Throws Invalid naming the check.
void check_claims(const Json& claims, const Expect& expect);

}  // namespace nbx::jwt
