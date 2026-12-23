// Signed tokens made with fresh keys: a good RS256 and ES256 token, and the refusals none, HS256 with the public key, a wrong audience,
// an expired token, a changed signature and an unknown kid.
#include <ctime>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/x509.h>

#include "core/jwt.hpp"
#include "check.hpp"

using namespace nbx;

namespace {

const std::string issuer = "https://idp.example", client = "nbx-client";

std::string bn_bytes(const BIGNUM* n) {
    std::string out(size_t(BN_num_bytes(n)), '\0');
    BN_bn2bin(n, reinterpret_cast<unsigned char*>(out.data()));
    return out;
}

// Signs header and claims. Only RS256 and ES256 are made here; "none" and HS256 are made by hand in main.
std::string sign(const std::string& alg, const std::string& kid, const Json& claims, EVP_PKEY* key) {
    const std::string input = jwt::base64url_encode(Json{{"alg", alg}, {"kid", kid}}.dump()) + "." + jwt::base64url_encode(claims.dump());
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    EVP_DigestSignInit(ctx, nullptr, EVP_sha256(), nullptr, key);
    size_t len = 0;
    EVP_DigestSign(ctx, nullptr, &len, reinterpret_cast<const unsigned char*>(input.data()), input.size());
    std::string sig(len, '\0');
    EVP_DigestSign(ctx, reinterpret_cast<unsigned char*>(sig.data()), &len, reinterpret_cast<const unsigned char*>(input.data()), input.size());
    sig.resize(len);
    EVP_MD_CTX_free(ctx);
    if (alg == "ES256") {  // DER to the raw r and s that JWS uses
        const unsigned char* p = reinterpret_cast<const unsigned char*>(sig.data());
        ECDSA_SIG* s = d2i_ECDSA_SIG(nullptr, &p, long(sig.size()));
        const BIGNUM *r = nullptr, *v = nullptr;
        ECDSA_SIG_get0(s, &r, &v);
        std::string raw(64, '\0');
        BN_bn2binpad(r, reinterpret_cast<unsigned char*>(raw.data()), 32);
        BN_bn2binpad(v, reinterpret_cast<unsigned char*>(raw.data()) + 32, 32);
        ECDSA_SIG_free(s);
        sig = raw;
    }
    return input + "." + jwt::base64url_encode(sig);
}

}  // namespace

int main() {
    const std::time_t now = std::time(nullptr);
    EVP_PKEY* rsa = EVP_RSA_gen(2048);
    EVP_PKEY* ec = EVP_EC_gen("P-256");

    // The JWKS the provider would publish, from the same keys.
    BIGNUM *n = nullptr, *e = nullptr;
    EVP_PKEY_get_bn_param(rsa, OSSL_PKEY_PARAM_RSA_N, &n);
    EVP_PKEY_get_bn_param(rsa, OSSL_PKEY_PARAM_RSA_E, &e);
    std::string point(65, '\0');
    size_t point_len = 0;
    EVP_PKEY_get_octet_string_param(ec, OSSL_PKEY_PARAM_PUB_KEY, reinterpret_cast<unsigned char*>(point.data()), point.size(), &point_len);
    const Json jwks{{"keys", Json::array({
        {{"kty", "RSA"}, {"kid", "rsa"}, {"n", jwt::base64url_encode(bn_bytes(n))}, {"e", jwt::base64url_encode(bn_bytes(e))}},
        {{"kty", "EC"}, {"kid", "ec"}, {"crv", "P-256"}, {"x", jwt::base64url_encode(point.substr(1, 32))}, {"y", jwt::base64url_encode(point.substr(33, 32))}},
    })}};
    BN_free(n);
    BN_free(e);
    const auto keys = jwt::keys_from_jwks(jwks);
    same(keys.size(), 2u, "both keys of the JWKS are loaded");

    const Json claims{{"iss", issuer}, {"aud", client}, {"exp", now + 600}, {"iat", now}, {"sub", "user-1"}};
    jwt::Expect expect{issuer, client, "", now, 60};

    // Good tokens
    const std::string good_rsa = sign("RS256", "rsa", claims, rsa), good_ec = sign("ES256", "ec", claims, ec);
    same(jwt::verify(good_rsa, keys)["sub"].get<std::string>(), std::string("user-1"), "a good RS256 token");
    same(jwt::verify(good_ec, keys)["sub"].get<std::string>(), std::string("user-1"), "a good ES256 token");
    jwt::check_claims(claims, expect);

    // none: an unsigned token
    const std::string none = jwt::base64url_encode(Json{{"alg", "none"}}.dump()) + "." + jwt::base64url_encode(claims.dump()) + ".";
    throws<jwt::Invalid>([&] { jwt::verify(none, keys); }, "alg none is refused");

    // HS256 with the public key as the secret
    unsigned char* der = nullptr;
    const int der_len = i2d_PUBKEY(rsa, &der);
    const std::string secret(reinterpret_cast<char*>(der), size_t(der_len));
    OPENSSL_free(der);
    const std::string hs_input = jwt::base64url_encode(Json{{"alg", "HS256"}, {"kid", "rsa"}}.dump()) + "." + jwt::base64url_encode(claims.dump());
    unsigned char mac[32];
    unsigned int mac_len = 0;
    HMAC(EVP_sha256(), secret.data(), int(secret.size()), reinterpret_cast<const unsigned char*>(hs_input.data()), hs_input.size(), mac, &mac_len);
    const std::string hs = hs_input + "." + jwt::base64url_encode(std::string(reinterpret_cast<char*>(mac), mac_len));
    throws<jwt::Invalid>([&] { jwt::verify(hs, keys); }, "HS256 with the public key is refused");

    // Wrong audience, expired, and an audience with several entries but no azp
    Json wrong_aud = claims;
    wrong_aud["aud"] = "someone-else";
    throws<jwt::Invalid>([&] { jwt::check_claims(jwt::verify(sign("RS256", "rsa", wrong_aud, rsa), keys), expect); }, "a wrong audience is refused");
    Json expired = claims;
    expired["exp"] = now - 1000;
    throws<jwt::Invalid>([&] { jwt::check_claims(jwt::verify(sign("RS256", "rsa", expired, rsa), keys), expect); }, "an expired token is refused");
    Json several = claims;
    several["aud"] = Json::array({client, "other"});
    throws<jwt::Invalid>([&] { jwt::check_claims(jwt::verify(sign("RS256", "rsa", several, rsa), keys), expect); }, "several audiences without azp are refused");

    // A changed signature: the first character of the signature becomes another one
    std::string changed = good_rsa;
    changed[changed.rfind('.') + 1] = changed[changed.rfind('.') + 1] == 'A' ? 'B' : 'A';
    throws<jwt::Invalid>([&] { jwt::verify(changed, keys); }, "a changed signature is refused");

    // A kid that no key has
    throws<jwt::UnknownKey>([&] { jwt::verify(sign("RS256", "missing", claims, rsa), keys); }, "an unknown kid is reported");

    EVP_PKEY_free(rsa);
    EVP_PKEY_free(ec);
    return report();
}
