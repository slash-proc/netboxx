// A small LDAPv3 client: BER, search filters, simple bind and paged search over ldap://, ldaps:// or StartTLS.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace nbx::ldap {

// The server or the network failed or answered badly. A wrong password is not an Error: bind() returns false.
struct Error : std::runtime_error { using std::runtime_error::runtime_error; };

// --- BER and filters, exposed for tests
struct Node { std::uint8_t tag = 0; std::string value; std::vector<Node> kids; };  // value: contents of a primitive
std::string tlv(std::uint8_t tag, const std::string& body);
std::string integer(std::int64_t v, std::uint8_t tag = 0x02);
Node parse(const std::string& bytes);                 // exactly one element that fills the input; throws Error otherwise
std::string filter(const std::string& text);          // RFC 4515 text to BER; throws Error
std::string escape_filter(const std::string& value);  // RFC 4515
std::string escape_dn(const std::string& value);      // RFC 4514
std::string substitute(const std::string& pattern, const std::string& escaped);  // every %(user)s in the pattern

struct Entry { std::string dn; std::map<std::string, std::vector<std::string>, std::less<>> attributes; };  // names in lower case

struct Options {
    std::string uri;                 // ldaps://host, ldap://host, or several separated by spaces or commas: tried in order
    bool start_tls = false;          // ldap:// upgraded with StartTLS before anything is sent
    std::string ca_file;             // empty: the system's certificate authorities
    bool ignore_certificate = false; // only by an explicit setting; logged
    bool allow_plain = false;        // ldap:// (no TLS) to a server other than this computer
};

enum class Scope { base = 0, one = 1, subtree = 2 };  // RFC 4511 search scope

struct Wire;  // the socket and TLS state, in ldap.cpp

class Connection {
public:
    explicit Connection(const Options& options);  // throws Error when no server answers
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    // False when the server refuses; an empty password is refused without asking the server.
    bool bind(const std::string& dn, const std::string& password);
    // Paged search, at most 1000 entries (Error beyond that). Referrals are not followed.
    std::vector<Entry> search(const std::string& base, const std::string& filter_text, const std::vector<std::string>& attributes, Scope scope = Scope::subtree);

private:
    std::unique_ptr<Wire> wire_;
    std::int64_t next_id_ = 1;
    Node exchange(const std::string& op, const std::string& controls = {});
};

}  // namespace nbx::ldap
