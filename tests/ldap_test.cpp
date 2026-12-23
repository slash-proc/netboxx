// LDAP wire format and filters: lengths, parsing of bad input, escaping of user names.
#include "core/db.hpp"
#include "core/ldap.hpp"
#include "check.hpp"

using namespace nbx::ldap;

int main() {
    const std::string long_value(200, 'x');
    const std::string encoded = tlv(0x04, long_value);
    yes(encoded.substr(0, 3) == std::string("\x04\x81\xc8", 3), "a 200-byte value has the long length form");
    yes(parse(encoded).value == long_value, "a value reads back");
    yes(parse(integer(-129)).value == std::string("\xff\x7f", 2), "a negative integer is two's complement");
    bool refused = false;
    try { parse(encoded.substr(0, 10)); } catch (const Error&) { refused = true; }
    yes(refused, "a length beyond the input is refused");
    refused = false;
    try { parse(std::string("\x30\x80", 2)); } catch (const Error&) { refused = true; }
    yes(refused, "an indefinite length is refused");

    yes(filter("(uid=a*b)")[0] == char(0xa4), "a substring filter");
    yes(filter("(uid=*)") == tlv(0x87, "uid"), "a presence filter");
    yes(filter("(&(uid=x)(!(cn=y)))")[0] == char(0xa0), "and, not");
    refused = false;
    try { filter("(uid=*)(x"); } catch (const Error&) { refused = true; }
    yes(refused, "a filter with trailing text is refused");
    refused = false;
    try { filter("(uid=a(b)"); } catch (const Error&) { refused = true; }
    yes(refused, "an unescaped parenthesis in a value is refused");

    const std::string hostile = "*)(uid=*";
    const std::string escaped = escape_filter(hostile);
    yes(escaped == "\\2a\\29\\28uid=\\2a", "a name with filter characters is escaped");
    yes(filter("(uid=" + escaped + ")")[0] == char(0xa3), "the escaped name stays one equality test");
    yes(escape_dn("a,b") == "a\\,b", "a comma is escaped in a DN");
    yes(substitute("uid=%(user)s,dc=x", "al") == "uid=al,dc=x", "the name goes into the template");
    return report();
}
