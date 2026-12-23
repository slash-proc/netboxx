#include "core/jwt.hpp"

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ecdsa.h>
#include <openssl/param_build.h>
#include <openssl/rsa.h>

#include "core/auth.hpp"

namespace nbx::jwt {

namespace {

const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

struct Alg {
    const char* name;
    const char* kind;
    const char* curve;  // EC only
    const EVP_MD* md;
    bool pss;
    size_t raw_len;     // EC only: r and s together
};

const Alg* find_alg(const std::string& name) {
    static const Alg algs[] = {
        {"RS256", "RSA", "", EVP_sha256(), false, 0}, {"RS384", "RSA", "", EVP_sha384(), false, 0},
        {"RS512", "RSA", "", EVP_sha512(), false, 0}, {"PS256", "RSA", "", EVP_sha256(), true, 0},
        {"PS384", "RSA", "", EVP_sha384(), true, 0}, {"PS512", "RSA", "", EVP_sha512(), true, 0},
        {"ES256", "EC", "P-256", EVP_sha256(), false, 64}, {"ES384", "EC", "P-384", EVP_sha384(), false, 96},
    };
    for (const auto& a : algs) if (name == a.name) return &a;
    return nullptr;  // none, HS*, anything else
}

std::string bytes_of(const Json& v, const char* what) {
    if (!v.is_string()) throw Invalid(std::string("key has no ") + what);
    return base64url_decode(v.get<std::string>());
}

// The public key of a JWK, owned by the caller; nullptr when the parameters do not make a key.
EVP_PKEY* make_key(const Json& k, const std::string& kind) {
    const bool rsa = kind == "RSA";
    const std::string curve = rsa ? std::string() : k.value("crv", std::string());
    const size_t size = curve == "P-256" ? 32 : curve == "P-384" ? 48 : 0;
    if (!rsa && !size) return nullptr;
    const std::string a = bytes_of(k.value(rsa ? "n" : "x", Json()), "parameter"), b = bytes_of(k.value(rsa ? "e" : "y", Json()), "parameter");
    if (!rsa && (a.size() != size || b.size() != size)) return nullptr;
    const std::string point = std::string("\x04", 1) + a + b;
    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    BIGNUM* n = rsa ? BN_bin2bn(reinterpret_cast<const unsigned char*>(a.data()), int(a.size()), nullptr) : nullptr;
    BIGNUM* e = rsa ? BN_bin2bn(reinterpret_cast<const unsigned char*>(b.data()), int(b.size()), nullptr) : nullptr;
    bool ok = bld != nullptr;
    if (rsa) ok = ok && n && e && OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_N, n) == 1 && OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_E, e) == 1;
    else ok = ok && OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, curve.c_str(), curve.size()) == 1 &&
              OSSL_PARAM_BLD_push_octet_string(bld, OSSL_PKEY_PARAM_PUB_KEY, point.data(), point.size()) == 1;
    OSSL_PARAM* params = ok ? OSSL_PARAM_BLD_to_param(bld) : nullptr;
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, rsa ? "RSA" : "EC", nullptr);
    EVP_PKEY* raw = nullptr;
    if (!params || !ctx || EVP_PKEY_fromdata_init(ctx) != 1 || EVP_PKEY_fromdata(ctx, &raw, EVP_PKEY_PUBLIC_KEY, params) != 1) raw = nullptr;
    EVP_PKEY_CTX_free(ctx);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    BN_free(n);
    BN_free(e);
    return raw;
}

// JWS signatures for ECDSA are r and s, raw; OpenSSL wants DER.
std::string ecdsa_der(const std::string& raw) {
    const size_t half = raw.size() / 2;
    ECDSA_SIG* sig = ECDSA_SIG_new();
    BIGNUM* r = BN_bin2bn(reinterpret_cast<const unsigned char*>(raw.data()), int(half), nullptr);
    BIGNUM* s = BN_bin2bn(reinterpret_cast<const unsigned char*>(raw.data()) + half, int(half), nullptr);
    if (!sig || !r || !s || ECDSA_SIG_set0(sig, r, s) != 1) {
        BN_free(r);
        BN_free(s);
        ECDSA_SIG_free(sig);
        throw Invalid("bad signature");
    }
    const int len = i2d_ECDSA_SIG(sig, nullptr);
    std::string der(size_t(len > 0 ? len : 0), '\0');
    unsigned char* p = reinterpret_cast<unsigned char*>(der.data());
    if (len <= 0 || i2d_ECDSA_SIG(sig, &p) != len) der.clear();
    ECDSA_SIG_free(sig);
    if (der.empty()) throw Invalid("bad signature");
    return der;
}

bool signature_ok(EVP_PKEY* key, const Alg& alg, const std::string& input, std::string sig) {
    if (alg.raw_len) {
        if (sig.size() != alg.raw_len) return false;
        sig = ecdsa_der(sig);
    }
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    EVP_PKEY_CTX* pctx = nullptr;
    bool ok = ctx && EVP_DigestVerifyInit(ctx, &pctx, alg.md, nullptr, key) == 1;
    if (ok && alg.pss)
        ok = EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) == 1 && EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST) == 1;
    if (ok)
        ok = EVP_DigestVerify(ctx, reinterpret_cast<const unsigned char*>(sig.data()), sig.size(),
                              reinterpret_cast<const unsigned char*>(input.data()), input.size()) == 1;
    EVP_MD_CTX_free(ctx);
    return ok;
}

bool fits(const Key& k, const Alg& alg) {
    if (k.kind != alg.kind) return false;
    if (!alg.raw_len) return true;
    return k.curve == alg.curve;
}

Json object_part(const std::string& part) {
    Json v = parse_json(base64url_decode(part));
    if (!v.is_object()) throw Invalid("part is not a JSON object");
    return v;
}

}  // namespace

std::string base64url_encode(const std::string& bytes) {
    std::string out;
    size_t i = 0;
    for (; i + 2 < bytes.size(); i += 3) {
        const unsigned v = (unsigned(uint8_t(bytes[i])) << 16) | (unsigned(uint8_t(bytes[i + 1])) << 8) | uint8_t(bytes[i + 2]);
        for (int s = 18; s >= 0; s -= 6) out += alphabet[(v >> s) & 63];
    }
    const size_t rest = bytes.size() - i;
    if (rest) {
        unsigned v = unsigned(uint8_t(bytes[i])) << 16;
        if (rest == 2) v |= unsigned(uint8_t(bytes[i + 1])) << 8;
        out += alphabet[(v >> 18) & 63];
        out += alphabet[(v >> 12) & 63];
        if (rest == 2) out += alphabet[(v >> 6) & 63];
    }
    return out;
}

std::string base64url_decode(const std::string& text) {
    if (text.size() % 4 == 1) throw Invalid("bad base64url length");
    std::string out;
    unsigned acc = 0;
    int bits = 0;
    for (const char c : text) {
        const char* at = c ? std::char_traits<char>::find(alphabet, 64, c) : nullptr;
        if (!at) throw Invalid("bad base64url character");
        acc = (acc << 6) | unsigned(at - alphabet);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += char((acc >> bits) & 0xff);
        }
    }
    return out;
}

std::vector<Key> keys_from_jwks(const Json& jwks) {
    std::vector<Key> keys;
    if (!jwks.is_object() || !jwks.contains("keys") || !jwks["keys"].is_array()) return keys;
    size_t seen = 0;
    for (const Json& k : jwks["keys"]) {
        if (++seen > 100) break;
        if (!k.is_object()) continue;
        const std::string kty = k.value("kty", std::string()), use = k.value("use", std::string()), alg = k.value("alg", std::string());
        if (!use.empty() && use != "sig") continue;
        if (kty != "RSA" && kty != "EC") continue;
        if (!alg.empty() && !find_alg(alg)) continue;
        try {
            EVP_PKEY* raw = make_key(k, kty);
            if (!raw) continue;
            Key key;
            key.kid = k.value("kid", std::string());
            key.kind = kty;
            key.curve = kty == "EC" ? k.value("crv", std::string()) : std::string();
            key.alg = alg;
            key.pkey = std::shared_ptr<EVP_PKEY>(raw, EVP_PKEY_free);
            keys.push_back(std::move(key));
        } catch (const Invalid&) {
            continue;  // a broken entry is skipped; the rest still count
        }
    }
    return keys;
}

Json verify(const std::string& token, const std::vector<Key>& keys) {
    const auto p1 = token.find('.');
    const auto p2 = p1 == std::string::npos ? p1 : token.find('.', p1 + 1);
    if (p2 == std::string::npos || token.find('.', p2 + 1) != std::string::npos) throw Invalid("token does not have three parts");
    const std::string input = token.substr(0, p2);
    const Json header = object_part(token.substr(0, p1));
    if (!header.contains("alg") || !header["alg"].is_string()) throw Invalid("no algorithm");
    if (header.contains("crit")) throw Invalid("critical header is not supported");
    const std::string alg_name = header["alg"].get<std::string>();
    const Alg* alg = find_alg(alg_name);
    if (!alg) throw Invalid("algorithm " + alg_name + " is not allowed");
    const std::string sig = base64url_decode(token.substr(p2 + 1));
    const std::string kid = header.contains("kid") && header["kid"].is_string() ? header["kid"].get<std::string>() : std::string();

    bool any_kid = false;
    for (const Key& k : keys) {
        if (!kid.empty() && k.kid != kid) continue;
        any_kid = true;
        if (!fits(k, *alg) || (!k.alg.empty() && k.alg != alg_name)) continue;
        if (!signature_ok(k.pkey.get(), *alg, input, sig)) continue;
        Json claims = object_part(token.substr(p1 + 1, p2 - p1 - 1));
        return claims;
    }
    if (!kid.empty() && !any_kid) throw UnknownKey("no key has this kid");
    throw Invalid("no key verifies the signature");
}

void check_claims(const Json& c, const Expect& e) {
    if (!c.contains("iss") || !c["iss"].is_string() || c["iss"].get<std::string>() != e.issuer) throw Invalid("issuer does not match");
    std::vector<std::string> audience;
    if (c.contains("aud") && c["aud"].is_string()) audience.push_back(c["aud"].get<std::string>());
    else if (c.contains("aud") && c["aud"].is_array())
        for (const Json& a : c["aud"]) {
            if (!a.is_string()) throw Invalid("audience is not a string");
            audience.push_back(a.get<std::string>());
        }
    bool ours = false;
    for (const auto& a : audience) ours = ours || a == e.client_id;
    if (!ours) throw Invalid("audience is not this client");
    if (audience.size() > 1 && (!c.contains("azp") || !c["azp"].is_string() || c["azp"].get<std::string>() != e.client_id))
        throw Invalid("several audiences and azp is not this client");
    if (!c.contains("exp") || !c["exp"].is_number_integer()) throw Invalid("no expiry");
    if (e.now > c["exp"].get<std::int64_t>() + e.leeway) throw Invalid("token has expired");
    if (c.contains("nbf")) {
        if (!c["nbf"].is_number_integer()) throw Invalid("bad not-before");
        if (c["nbf"].get<std::int64_t>() > e.now + e.leeway) throw Invalid("token is not valid yet");
    }
    if (!c.contains("iat") || !c["iat"].is_number_integer()) throw Invalid("no issue time");
    if (c["iat"].get<std::int64_t>() > e.now + e.leeway) throw Invalid("token was issued in the future");
    if (!e.nonce.empty()) {
        if (!c.contains("nonce") || !c["nonce"].is_string() || !same_secret(c["nonce"].get<std::string>(), e.nonce))
            throw Invalid("nonce does not match");
    }
}

}  // namespace nbx::jwt
