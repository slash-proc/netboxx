#include "extras/s3.hpp"

#include <openssl/hmac.h>

#include <algorithm>
#include <stdexcept>

#include "core/auth.hpp"

namespace nbx {
namespace {

std::string bytes_hex(const std::string& bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (const unsigned char c : bytes) out += digits[c >> 4], out += digits[c & 15];
    return out;
}

std::string hmac(const std::string& key, const std::string& text) {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    if (!HMAC(EVP_sha256(), key.data(), int(key.size()), reinterpret_cast<const unsigned char*>(text.data()), text.size(), out, &n)) throw std::runtime_error("cannot sign the request");
    return std::string(reinterpret_cast<const char*>(out), n);
}

std::string trimmed(const std::string& s) {
    const auto first = s.find_first_not_of(" \t"), last = s.find_last_not_of(" \t");
    return first == std::string::npos ? "" : s.substr(first, last - first + 1);
}

// The text of the first <tag> in xml, with the entities XML uses for it. Empty when there is none.
std::string xml_text(const std::string& xml, const std::string& tag) {
    const std::string open = "<" + tag + ">", close = "</" + tag + ">";
    const auto start = xml.find(open);
    if (start == std::string::npos) return "";
    const auto end = xml.find(close, start);
    if (end == std::string::npos) return "";
    const std::string raw = xml.substr(start + open.size(), end - start - open.size());
    std::string out;
    for (size_t i = 0; i < raw.size();) {
        const size_t semi = raw[i] == '&' ? raw.find(';', i) : std::string::npos;
        if (semi == std::string::npos || semi - i > 8) { out += raw[i++]; continue; }
        const std::string name = raw.substr(i + 1, semi - i - 1);
        if (name == "amp") out += '&';
        else if (name == "lt") out += '<';
        else if (name == "gt") out += '>';
        else if (name == "quot") out += '"';
        else if (name == "apos") out += '\'';
        else if (name.size() > 1 && name[0] == '#') {
            const bool hex = name[1] == 'x';
            const std::string digits = name.substr(hex ? 2 : 1);
            if (digits.empty() || digits.size() > 6 || digits.find_first_not_of(hex ? "0123456789abcdefABCDEF" : "0123456789") != std::string::npos) { out += raw[i++]; continue; }
            const unsigned long code = std::stoul(digits, nullptr, hex ? 16 : 10);
            if (code == 0 || code >= 0x80) { out += raw[i++]; continue; }  // only ASCII as references; the rest comes as UTF-8 anyway
            out += char(code);
        } else { out += raw[i++]; continue; }
        i = semi + 1;
    }
    return out;
}

}  // namespace

std::string uri_encode(const std::string& text, bool keep_slashes) {
    static const char digits[] = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : text) {
        const bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~' || (keep_slashes && c == '/');
        if (plain) out += char(c);
        else out += '%', out += digits[c >> 4], out += digits[c & 15];
    }
    return out;
}

std::string sign_v4(const std::string& path, const std::string& query, Headers headers, const std::string& payload_hash, const std::string& access, const std::string& secret,
                    const std::string& region, const std::string& when) {
    std::ranges::sort(headers, {}, &std::pair<std::string, std::string>::first);
    std::string listed, names;
    for (const auto& [name, value] : headers) listed += name + ":" + trimmed(value) + "\n", names += (names.empty() ? "" : ";") + name;
    const std::string canonical = "GET\n" + path + "\n" + query + "\n" + listed + "\n" + names + "\n" + payload_hash;
    const std::string day = when.substr(0, 8), scope = day + "/" + region + "/s3/aws4_request";
    const std::string to_sign = "AWS4-HMAC-SHA256\n" + when + "\n" + scope + "\n" + sha256_hex(canonical);
    const std::string key = hmac(hmac(hmac(hmac("AWS4" + secret, day), region), "s3"), "aws4_request");
    return "AWS4-HMAC-SHA256 Credential=" + access + "/" + scope + ", SignedHeaders=" + names + ", Signature=" + bytes_hex(hmac(key, to_sign));
}

Listing parse_listing(const std::string& xml) {
    if (xml.contains("<Error>")) throw std::runtime_error("S3 answered " + xml_text(xml, "Code") + ": " + xml_text(xml, "Message"));
    Listing out;
    for (size_t at = xml.find("<Contents>"); at != std::string::npos;) {
        const size_t end = xml.find("</Contents>", at);
        if (end == std::string::npos) throw std::runtime_error("S3 answered with a broken listing.");
        const std::string item = xml.substr(at, end - at);
        const std::string size = xml_text(item, "Size");
        if (size.empty() || size.size() > 18 || size.find_first_not_of("0123456789") != std::string::npos) throw std::runtime_error("S3 answered with a broken size.");
        out.items.push_back({xml_text(item, "Key"), std::stoull(size)});
        at = xml.find("<Contents>", end);
    }
    out.truncated = xml_text(xml, "IsTruncated") == "true", out.next = xml_text(xml, "NextContinuationToken");
    return out;
}

std::string s3_error(int status, const std::string& xml) {
    const std::string code = xml_text(xml, "Code"), message = xml_text(xml, "Message");
    std::string said = "The bucket's server answered with status " + std::to_string(status);
    if (!code.empty()) said += " (" + code + ")";
    if (!message.empty()) said += ": " + message.substr(0, 200);
    return said.ends_with('.') ? said : said + ".";
}

}  // namespace nbx
