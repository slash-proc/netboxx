// LDAPv3 over sockets and OpenSSL: the wire format, one connection, bind and paged search.
#include "core/ldap.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <format>
#include <print>

namespace nbx::ldap {
namespace {
constexpr size_t max_message = 1 << 20;  // 1 MiB
constexpr size_t max_entries = 1000;
constexpr int max_depth = 20;
constexpr int timeout_seconds = 8;  // the answer comes within 10 s even when the local password check follows
constexpr const char* paging_oid = "1.2.840.113556.1.4.319";
constexpr const char* starttls_oid = "1.3.6.1.4.1.1466.20037";

std::uint8_t u8(char c) { return static_cast<std::uint8_t>(c); }

std::string length_of(size_t n) {
    if (n < 0x80) return std::string(1, char(n));
    std::string out;
    for (size_t m = n; m; m >>= 8) out.insert(out.begin(), char(m & 0xff));
    return std::string(1, char(0x80 | out.size())) + out;
}

// Reads one element; every length is checked against what is there and against the enclosing element.
class Reader {
public:
    explicit Reader(const std::string& bytes) : s_(bytes) {}
    Node element(size_t end, int depth) {
        if (depth > max_depth) throw Error("LDAP message nested too deeply");
        if (at_ + 2 > end) throw Error("LDAP message is cut short");
        Node n;
        n.tag = u8(s_[at_++]);
        if ((n.tag & 0x1f) == 0x1f) throw Error("unsupported BER tag");
        const std::uint8_t first = u8(s_[at_++]);
        size_t len = first;
        if (first & 0x80) {
            const size_t count = first & 0x7f;
            if (count == 0 || count > 4 || at_ + count > end) throw Error("unsupported or cut-short BER length");
            len = 0;
            for (size_t i = 0; i < count; ++i) len = (len << 8) | u8(s_[at_++]);
            if (len < 0x80) throw Error("BER length is not minimal");
        }
        if (len > end - at_) throw Error("BER length goes beyond its message");
        const size_t stop = at_ + len;
        if (n.tag & 0x20) {
            while (at_ < stop) n.kids.push_back(element(stop, depth + 1));
        } else {
            n.value = s_.substr(at_, len);
            at_ = stop;
        }
        return n;
    }
    bool done() const { return at_ == s_.size(); }
    size_t size() const { return s_.size(); }

private:
    const std::string& s_;
    size_t at_ = 0;
};

const Node& kid(const Node& n, size_t i, std::uint8_t tag) {
    if (i >= n.kids.size() || n.kids[i].tag != tag) throw Error("LDAP answer has an unexpected shape");
    return n.kids[i];
}

std::int64_t as_int(const Node& n) {
    if (n.value.empty() || n.value.size() > 8) throw Error("bad integer in LDAP answer");
    std::uint64_t v = (u8(n.value[0]) & 0x80) ? ~0ULL : 0;
    for (const char c : n.value) v = (v << 8) | u8(c);
    return static_cast<std::int64_t>(v);
}

// --- search filters (RFC 4515), written straight to BER
class FilterParser {
public:
    explicit FilterParser(const std::string& text) : t_(text) {}
    std::string all() {
        std::string out = filter_at(0);
        if (at_ != t_.size()) fail();
        return out;
    }

private:
    const std::string& t_;
    size_t at_ = 0;

    [[noreturn]] void fail() const { throw Error("bad search filter"); }
    char peek() const { return at_ < t_.size() ? t_[at_] : '\0'; }
    void want(char c) {
        if (at_ >= t_.size() || t_[at_] != c) fail();
        ++at_;
    }
    static bool name_char(char c) { return std::isalnum(u8(c)) || c == '-' || c == '.'; }

    std::string filter_at(int depth) {
        if (depth > max_depth) fail();
        want('(');
        std::string out;
        const char c = peek();
        if (c == '&' || c == '|') {
            ++at_;
            while (peek() == '(') out += filter_at(depth + 1);
            if (out.empty()) fail();
            out = tlv(c == '&' ? 0xa0 : 0xa1, out);
        } else if (c == '!') {
            ++at_;
            out = tlv(0xa2, filter_at(depth + 1));
        } else {
            out = item();
        }
        want(')');
        return out;
    }

    std::string item() {
        const size_t start = at_;
        while (at_ < t_.size() && name_char(t_[at_])) ++at_;
        const std::string attr = t_.substr(start, at_ - start);
        if (attr.empty() || !std::isalpha(u8(attr[0]))) fail();
        if (peek() == ':') {  // extensible match: attr:rule:=value, the rule an OID
            ++at_;
            const size_t r = at_;
            while (at_ < t_.size() && (std::isdigit(u8(t_[at_])) || t_[at_] == '.')) ++at_;
            const std::string rule = t_.substr(r, at_ - r);
            if (rule.empty() || peek() != ':') fail();
            ++at_;
            want('=');
            const auto pieces = values();
            if (pieces.size() != 1) fail();
            return tlv(0xa9, tlv(0x81, rule) + tlv(0x82, attr) + tlv(0x83, pieces[0]));
        }
        char kind = '=';
        if (peek() == '=') ++at_;
        else if (peek() == '>' || peek() == '<' || peek() == '~') {
            kind = peek();
            ++at_;
            want('=');
        } else fail();
        const auto pieces = values();
        if (kind == '=') {
            if (pieces.size() == 2 && pieces[0].empty() && pieces[1].empty()) return tlv(0x87, attr);  // presence
            if (pieces.size() == 1) return tlv(0xa3, tlv(0x04, attr) + tlv(0x04, pieces[0]));
            std::string parts;
            for (size_t i = 0; i < pieces.size(); ++i) {
                if (pieces[i].empty()) continue;
                const std::uint8_t tag = i == 0 ? 0x80 : i + 1 == pieces.size() ? 0x82 : 0x81;
                parts += tlv(tag, pieces[i]);
            }
            if (parts.empty()) fail();
            return tlv(0xa4, tlv(0x04, attr) + tlv(0x30, parts));
        }
        if (pieces.size() != 1) fail();
        const std::uint8_t tag = kind == '>' ? 0xa5 : kind == '<' ? 0xa6 : 0xa8;
        return tlv(tag, tlv(0x04, attr) + tlv(0x04, pieces[0]));
    }

    // The value up to the closing parenthesis, split at each unescaped '*'; \XX escapes are decoded.
    std::vector<std::string> values() {
        std::vector<std::string> out(1);
        while (at_ < t_.size() && t_[at_] != ')') {
            const char c = t_[at_];
            if (c == '(' || c == '\0') fail();
            if (c == '*') {
                out.emplace_back();
                ++at_;
            } else if (c == '\\') {
                if (at_ + 2 >= t_.size()) fail();
                const auto hex = [&](char h) -> int {
                    if (!std::isxdigit(u8(h))) fail();
                    return std::isdigit(u8(h)) ? h - '0' : std::tolower(u8(h)) - 'a' + 10;
                };
                out.back() += char(hex(t_[at_ + 1]) * 16 + hex(t_[at_ + 2]));
                at_ += 3;
            } else {
                out.back() += c;
                ++at_;
            }
        }
        return out;
    }
};

// Strings in an LDAP answer are plain bytes; a value of attribute names is folded to lower case.
std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(u8(c)));
    return s;
}
}  // namespace

std::string tlv(std::uint8_t tag, const std::string& body) { return std::string(1, char(tag)) + length_of(body.size()) + body; }

std::string integer(std::int64_t v, std::uint8_t tag) {
    std::string out;
    std::int64_t x = v;
    for (;;) {
        out.insert(out.begin(), char(x & 0xff));
        x >>= 8;
        const bool top = u8(out[0]) & 0x80;
        if ((x == 0 && !top) || (x == -1 && top)) break;
    }
    return tlv(tag, out);
}

Node parse(const std::string& bytes) {
    Reader r(bytes);
    Node n = r.element(bytes.size(), 0);
    if (!r.done()) throw Error("extra bytes after an LDAP element");
    return n;
}

std::string filter(const std::string& text) {
    if (text.size() > 4096) throw Error("search filter too long");
    return FilterParser(text).all();
}

std::string escape_filter(const std::string& value) {
    std::string out;
    for (const char c : value) {
        if (c == '*' || c == '(' || c == ')' || c == '\\' || c == '\0') out += std::format("\\{:02x}", u8(c));
        else out += c;
    }
    return out;
}

std::string escape_dn(const std::string& value) {
    std::string out;
    for (size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        const bool edge = (i == 0 && (c == '#' || c == ' ')) || (i + 1 == value.size() && c == ' ');
        if (c == '\0' || edge) out += std::format("\\{:02X}", u8(c));
        else if (std::string_view(",+\"\\<>;").find(c) != std::string_view::npos) out += std::format("\\{}", c);
        else out += c;
    }
    return out;
}

std::string substitute(const std::string& pattern, const std::string& escaped) {
    const std::string key = "%(user)s";
    std::string out;
    size_t at = 0;
    for (size_t hit; (hit = pattern.find(key, at)) != std::string::npos; at = hit + key.size()) out += pattern.substr(at, hit - at) + escaped;
    return out + pattern.substr(at);
}

// --- the connection

struct Wire {
    std::chrono::steady_clock::time_point until{};  // the time limit of the whole Connection
    int fd = -1;
    SSL_CTX* ctx = nullptr;
    SSL* ssl = nullptr;
    ~Wire() {
        if (ssl) SSL_free(ssl);
        if (ctx) SSL_CTX_free(ctx);
        if (fd >= 0) ::close(fd);
    }
};

namespace {
// Sets the socket's time limit to what is left of the Connection's limit, at most cap; false when nothing is left.
bool arm(int fd, std::chrono::steady_clock::time_point until, std::chrono::microseconds cap = std::chrono::seconds(10)) {
    const auto left = std::chrono::duration_cast<std::chrono::microseconds>(until - std::chrono::steady_clock::now());
    if (left.count() <= 0) return false;
    const auto t = std::max(std::min(left, cap), std::chrono::microseconds(1000));  // a zero limit would mean no limit
    const timeval tv{time_t(t.count() / 1000000), suseconds_t(t.count() % 1000000)};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    return true;
}

void send_all(Wire& w, const std::string& bytes) {
    size_t sent = 0;
    while (sent < bytes.size()) {
        if (!arm(w.fd, w.until)) throw Error("LDAP server did not answer in time");
        if (w.ssl) {
            const int n = SSL_write(w.ssl, bytes.data() + sent, int(bytes.size() - sent));
            if (n <= 0) throw Error("LDAP connection lost while sending");
            sent += size_t(n);
        } else {
            const ssize_t n = ::send(w.fd, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
            if (n <= 0) throw Error("LDAP connection lost while sending");
            sent += size_t(n);
        }
    }
}

std::string read_exact(Wire& w, size_t n) {
    std::string out(n, '\0');
    size_t got = 0;
    while (got < n) {
        if (!arm(w.fd, w.until)) throw Error("LDAP server did not answer in time");
        const int k = w.ssl ? SSL_read(w.ssl, out.data() + got, int(std::min<size_t>(n - got, 1 << 30)))
                            : int(::recv(w.fd, out.data() + got, n - got, 0));
        if (k <= 0) throw Error("LDAP server closed the connection or did not answer in time");
        got += size_t(k);
    }
    return out;
}

// One complete LDAPMessage, its length checked before anything is read past it.
std::string read_message(Wire& w) {
    std::string out = read_exact(w, 2);
    const std::uint8_t first = u8(out[1]);
    size_t len = first;
    if (first & 0x80) {
        const size_t count = first & 0x7f;
        if (count == 0 || count > 4) throw Error("unsupported BER length from the server");
        const std::string more = read_exact(w, count);
        out += more;
        len = 0;
        for (const char c : more) len = (len << 8) | u8(c);
    }
    if (len > max_message) throw Error("LDAP message too large");
    return out + read_exact(w, len);
}

void tls(Wire& w, const Options& o, const std::string& host) {
    w.ctx = SSL_CTX_new(TLS_client_method());
    if (!w.ctx) throw Error("TLS is not available");
    SSL_CTX_set_min_proto_version(w.ctx, TLS1_2_VERSION);
    if (o.ignore_certificate) {
        std::println(stderr, "warning: the LDAP server's certificate is not checked (ldap_ignore_certificate is on)");
        SSL_CTX_set_verify(w.ctx, SSL_VERIFY_NONE, nullptr);
    } else {
        SSL_CTX_set_verify(w.ctx, SSL_VERIFY_PEER, nullptr);
        const bool loaded = o.ca_file.empty() ? SSL_CTX_set_default_verify_paths(w.ctx) == 1 : SSL_CTX_load_verify_locations(w.ctx, o.ca_file.c_str(), nullptr) == 1;
        if (!loaded) throw Error("cannot load the certificate authority file");
    }
    w.ssl = SSL_new(w.ctx);
    if (!w.ssl || SSL_set_fd(w.ssl, w.fd) != 1) throw Error("TLS is not available");
    in_addr v4{};
    in6_addr v6{};
    const bool address = inet_pton(AF_INET, host.c_str(), &v4) == 1 || inet_pton(AF_INET6, host.c_str(), &v6) == 1;
    if (!o.ignore_certificate) {
        // The name in the certificate must be this host, or this address.
        const bool named = address ? X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(w.ssl), host.c_str()) == 1 : SSL_set1_host(w.ssl, host.c_str()) == 1;
        if (!named) throw Error("cannot check the server's name");
    }
    if (!address) SSL_set_tlsext_host_name(w.ssl, host.c_str());
    if (!arm(w.fd, w.until)) throw Error("LDAP server did not answer in time");
    if (SSL_connect(w.ssl) != 1) throw Error("TLS handshake or certificate check failed");
}

Node read_answer(Wire& w, std::int64_t id) {
    const Node m = parse(read_message(w));
    if (m.kids.size() < 2 || m.kids[0].tag != 0x02 || as_int(m.kids[0]) != id) throw Error("LDAP answer with the wrong message id");
    return m;
}

// Connects to one address; ldap, ldaps or StartTLS as the options say.
void open_one(Wire& w, const Options& o, const std::string& uri, std::int64_t& next_id) {
    const bool secure = uri.rfind("ldaps://", 0) == 0;
    if (!secure && uri.rfind("ldap://", 0) != 0) throw Error("unsupported LDAP address");
    if (secure && o.start_tls) throw Error("StartTLS is not used with ldaps://");
    std::string rest = uri.substr(secure ? 8 : 7), host = rest, port = secure ? "636" : "389";
    if (!rest.empty() && rest[0] == '[') {
        const size_t close = rest.find(']');
        if (close == std::string::npos) throw Error("bad IPv6 address");
        host = rest.substr(1, close - 1);
        if (close + 1 < rest.size()) {
            if (rest[close + 1] != ':') throw Error("bad LDAP address");
            port = rest.substr(close + 2);
        }
    } else if (const size_t colon = rest.find(':'); colon != std::string::npos) {
        host = rest.substr(0, colon);
        port = rest.substr(colon + 1);
    }
    if (host.empty() || port.empty() || port.size() > 5 || !std::ranges::all_of(port, [](unsigned char c) { return std::isdigit(c); }) || std::stoi(port) > 65535 || std::stoi(port) < 1)
        throw Error("bad LDAP address");
    const bool loopback = host == "localhost" || host == "127.0.0.1" || host == "::1";
    if (!secure && !o.start_tls && !loopback && !o.allow_plain)
        throw Error("refused: LDAP without TLS to another server; use ldaps:// or start_tls, or ldap_allow_plain");

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    if (::getaddrinfo(host.c_str(), port.c_str(), &hints, &found) != 0 || !found) throw Error("no address for " + host);
    std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> guard(found, freeaddrinfo);
    for (addrinfo* a = found; a && w.fd < 0; a = a->ai_next) {
        const int fd = ::socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, a->ai_protocol);
        if (fd < 0) continue;
        // at most 3 s per address, and never past the Connection's limit
        if (arm(fd, w.until, std::chrono::seconds(3)) && ::connect(fd, a->ai_addr, a->ai_addrlen) == 0) w.fd = fd;
        else ::close(fd);
    }
    if (w.fd < 0) throw Error("cannot connect to " + host);

    if (secure) tls(w, o, host);
    else if (o.start_tls) {
        const std::int64_t id = next_id++;
        send_all(w, tlv(0x30, integer(id) + tlv(0x77, tlv(0x80, starttls_oid))));
        const Node m = read_answer(w, id);
        if (kid(m, 1, 0x78).kids.empty() || as_int(kid(kid(m, 1, 0x78), 0, 0x0a)) != 0) throw Error("StartTLS refused by the server");
        tls(w, o, host);
    }
}
}  // namespace

Connection::Connection(const Options& options) : wire_(std::make_unique<Wire>()) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_seconds);  // one limit for all servers and steps
    wire_->until = until;
    std::string last = "no address given";
    const std::string list = options.uri;
    for (size_t at = 0; at < list.size();) {
        const size_t cut = std::min(list.find_first_of(" ,", at), list.size());
        const std::string uri = list.substr(at, cut - at);
        at = cut + 1;
        if (uri.empty()) continue;
        try {
            open_one(*wire_, options, uri, next_id_);
            return;
        } catch (const Error& e) {
            last = e.what();
            std::println(stderr, "LDAP server {} failed: {}", uri, e.what());
            wire_ = std::make_unique<Wire>();
            wire_->until = until;
        }
    }
    throw Error("no LDAP server answered: " + last);
}

Connection::~Connection() {
    if (!wire_ || wire_->fd < 0) return;
    try {
        send_all(*wire_, tlv(0x30, integer(next_id_) + tlv(0x42, "")));  // unbind, best effort
    } catch (const Error&) {
    }
}

Node Connection::exchange(const std::string& op, const std::string& controls) {
    const std::int64_t id = next_id_++;
    send_all(*wire_, tlv(0x30, integer(id) + op + controls));
    return read_answer(*wire_, id);
}

bool Connection::bind(const std::string& dn, const std::string& password) {
    if (password.empty()) {
        std::println(stderr, "refused an empty LDAP password without asking the server");
        return false;
    }
    const Node m = exchange(tlv(0x60, integer(3) + tlv(0x04, dn) + tlv(0x80, password)));
    const Node& r = kid(m, 1, 0x61);
    return !r.kids.empty() && as_int(kid(r, 0, 0x0a)) == 0;
}

std::vector<Entry> Connection::search(const std::string& base, const std::string& filter_text, const std::vector<std::string>& attributes, Scope scope) {
    const std::string f = filter(filter_text);
    std::string wanted;
    for (const std::string& a : attributes) wanted += tlv(0x04, a);
    std::vector<Entry> out;
    std::string cookie;
    do {
        const std::string op = tlv(0x63, tlv(0x04, base) + integer(int(scope), 0x0a) + integer(0, 0x0a) + integer(max_entries) + integer(timeout_seconds) +
                                             tlv(0x01, std::string(1, '\0')) + f + tlv(0x30, wanted));
        const std::string paging = tlv(0x30, integer(100) + tlv(0x04, cookie));
        const std::string controls = tlv(0xa0, tlv(0x30, tlv(0x04, paging_oid) + tlv(0x04, paging)));
        const std::int64_t id = next_id_++;
        send_all(*wire_, tlv(0x30, integer(id) + op + controls));
        cookie.clear();
        for (;;) {
            const Node m = read_answer(*wire_, id);
            const Node& answer = m.kids[1];
            if (answer.tag == 0x64) {  // entry
                if (answer.kids.size() < 2) throw Error("LDAP entry has an unexpected shape");
                Entry e;
                e.dn = kid(answer, 0, 0x04).value;
                for (const Node& attr : kid(answer, 1, 0x30).kids) {
                    if (attr.kids.size() != 2) throw Error("LDAP attribute has an unexpected shape");
                    auto& values = e.attributes[lower(kid(attr, 0, 0x04).value)];
                    for (const Node& v : kid(attr, 1, 0x31).kids) {
                        if (v.tag != 0x04) throw Error("LDAP value has an unexpected shape");
                        values.push_back(v.value);
                    }
                }
                if (out.size() >= max_entries) throw Error("more than 1000 entries found");
                out.push_back(std::move(e));
            } else if (answer.tag == 0x65) {  // done
                if (answer.kids.empty() || as_int(kid(answer, 0, 0x0a)) != 0) throw Error("LDAP search failed");
                if (m.kids.size() > 2) {  // paging response: the cookie to ask for the next page
                    for (const Node& c : m.kids[2].kids) {
                        if (c.kids.empty() || c.kids[0].value != paging_oid) continue;
                        const Node page = parse(c.kids.back().value);
                        cookie = kid(page, 1, 0x04).value;
                    }
                }
                break;
            } else if (answer.tag != 0x73) {  // referrals (0x73) are not followed
                throw Error("unexpected LDAP answer to a search");
            }
        }
    } while (!cookie.empty());
    return out;
}

}  // namespace nbx::ldap
