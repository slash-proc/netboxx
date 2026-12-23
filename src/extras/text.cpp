// The parts of Python's text: characters, methods of text and collections, and both ways of formatting.
#include <algorithm>
#include <cmath>
#include <format>
#include <map>

#include "extras/value.hpp"

namespace nbx::py {

bool is_ascii(const std::string& s) { return std::ranges::none_of(s, [](char c) { return c & 0x80; }); }
size_t characters(const std::string& s) { return size_t(std::ranges::count_if(s, [](char c) { return (c & 0xC0) != 0x80; })); }
std::u32string decode(const std::string& s) {
    std::u32string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = s[i];
        const size_t n = c < 0x80 ? 1 : c < 0xC0 ? 0 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : c < 0xF8 ? 4 : 0;
        char32_t x = n < 2 ? c : c & (0xFFu >> (n + 1));
        bool ok = n && i + n <= s.size();
        for (size_t k = 1; ok && k < n; ++k) (ok = (s[i + k] & 0xC0) == 0x80) ? void(x = x << 6 | (s[i + k] & 0x3F)) : void();
        out += ok ? x : 0xFFFD;
        i += ok ? n : 1;
    }
    return out;
}
std::string encode(const std::u32string& s) {
    std::string out;
    out.reserve(s.size());
    for (char32_t c : s) {
        if (c < 0x80) out += char(c);
        else if (c < 0x800) out += char(0xC0 | c >> 6), out += char(0x80 | (c & 0x3F));
        else if (c < 0x10000) out += char(0xE0 | c >> 12), out += char(0x80 | (c >> 6 & 0x3F)), out += char(0x80 | (c & 0x3F));
        else out += char(0xF0 | c >> 18), out += char(0x80 | (c >> 12 & 0x3F)), out += char(0x80 | (c >> 6 & 0x3F)), out += char(0x80 | (c & 0x3F));
    }
    return out;
}

bool is_space(char32_t c) { return (c >= 9 && c <= 13) || (c >= 28 && c <= 32) || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000; }

namespace {
// Upper and lower case for the alphabets of Europe.
char32_t up(char32_t c) {
    if (c < 0x80) return c >= 'a' && c <= 'z' ? c - 32 : c;
    if ((c >= 0xE0 && c <= 0xFE && c != 0xF7) || (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) || (c >= 0x430 && c <= 0x44F)) return c - 32;
    if (c == 0x3C2) return 0x3A3;
    if (c == 0xFF) return 0x178;
    if (c == 0xB5) return 0x39C;
    if (c >= 0x450 && c <= 0x45F) return c - 80;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177) || (c >= 0x460 && c <= 0x481) || (c >= 0x48A && c <= 0x4BF) || (c >= 0x1E00 && c <= 0x1EFF)) return c == 0x131 ? U'I' : c & 1 ? c - 1 : c;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return c & 1 ? c : c - 1;
    return c;
}
char32_t down(char32_t c) {
    if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if ((c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3A9) || (c >= 0x410 && c <= 0x42F)) return c + 32;
    if (c == 0x178) return 0xFF;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177) || (c >= 0x460 && c <= 0x481) || (c >= 0x48A && c <= 0x4BF) || (c >= 0x1E00 && c <= 0x1EFF)) return c == 0x130 ? U'i' : c & 1 ? c : c + 1;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return c & 1 ? c + 1 : c;
    return c;
}
bool is_upper(char32_t c) { return down(c) != c; }
bool is_lower(char32_t c) { return up(c) != c || c == 0xDF; }
bool is_digit(char32_t c) { return c >= '0' && c <= '9'; }
bool is_letter(char32_t c) { return c < 0x80 ? std::isalpha(int(c)) : c == 0xAA || c == 0xB5 || c == 0xBA || (c >= 0xC0 && c != 0xD7 && c != 0xF7 && !(c >= 0x2000 && c <= 0x2BFF) && !(c >= 0x3000 && c <= 0x3004) && !(c >= 0x1F000)); }

template <class F> std::string mapped(const std::string& s, F&& f) {
    if (is_ascii(s)) {
        std::string out = s;
        for (char& c : out) c = char(f(char32_t(c)));
        return out;
    }
    std::u32string all = decode(s);
    for (char32_t& c : all) c = f(c);
    return encode(all);
}
}  // namespace

bool is_word(char32_t c) { return is_letter(c) || is_digit(c) || c == '_'; }
std::string upper(const std::string& s) { return s.contains("ß") ? upper(replace(s, "ß", "SS")) : mapped(s, up); }
std::string lower(const std::string& s) { return mapped(s, down); }
std::string capitalized(const std::string& s) {
    std::u32string all = decode(lower(s));
    if (!all.empty()) all[0] = up(all[0]);
    return encode(all);
}
std::string strip(const std::string& s, const std::optional<std::string>& chars, int sides) {
    const std::u32string all = decode(s), some = chars ? decode(*chars) : std::u32string();
    const auto out = [&](char32_t c) { return chars ? some.contains(c) : is_space(c); };
    size_t a = 0, b = all.size();
    if (sides & 1) while (a < b && out(all[a])) ++a;
    if (sides & 2) while (b > a && out(all[b - 1])) --b;
    return a == 0 && b == all.size() ? s : encode(all.substr(a, b - a));
}
std::vector<std::string> lines(const std::string& s, bool keep_ends) {
    std::vector<std::string> out;
    size_t from = 0;
    const auto end = [&](size_t at, size_t size) { out.push_back(s.substr(from, at - from + (keep_ends ? size : 0))), from = at + size; };
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = s[i];
        if (c == '\r' && i + 1 < s.size() && s[i + 1] == '\n') end(i, 2), ++i;
        else if ((c >= 10 && c <= 13) || (c >= 0x1C && c <= 0x1E)) end(i, 1);
        else if (c == 0xC2 && i + 1 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0x85) end(i, 2), ++i;
        else if (c == 0xE2 && i + 2 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0x80 && (static_cast<unsigned char>(s[i + 2]) & 0xFE) == 0xA8) end(i, 3), i += 2;
    }
    if (from < s.size()) out.push_back(s.substr(from));
    return out;
}
std::string replace(const std::string& s, const std::string& a, const std::string& b, std::int64_t count) {
    std::string out;
    const auto grow = [&] { if (out.size() > 1 << 20) spend(out.size() / 1024), out.size() > (32u << 20) ? spend(out.size()) : void(); };
    if (a.empty()) {
        for (char c : s) {
            if ((c & 0xC0) != 0x80 && count != 0) out += b, --count, grow();
            out += c;
        }
        return count != 0 ? out + b : out;
    }
    size_t from = 0;
    for (size_t at; count != 0 && (at = s.find(a, from)) != std::string::npos; from = at + a.size(), --count) out.append(s, from, at - from), out += b, grow();
    return out.append(s, from);
}
std::string padded(const std::string& s, std::int64_t width, char align, const std::string& fill) {
    const std::int64_t n = std::int64_t(characters(s)), lack = width - n;
    if (lack <= 0) return s;
    spend(size_t(lack));
    const std::int64_t left = align == '<' ? 0 : align == '>' ? lack : align == '=' ? lack / 2 + (lack & width & 1) : lack / 2;  // '=' is how str.center() shares out
    std::string out;
    for (std::int64_t i = 0; i < left; ++i) out += fill;
    out += s;
    for (std::int64_t i = left; i < lack; ++i) out += fill;
    return out;
}

// --- format(value, spec) ---

namespace {
struct Spec {
    std::string fill = " ";
    char align = 0, sign = '-', group = 0, type = 0;
    bool alternate = false;
    int width = 0, precision = -1;
};
Spec parse_spec(const std::string& text, const Value& v) {
    const std::u32string s = decode(text);
    const auto wrong = [&] { fail("ValueError", std::format("Invalid format specifier '{}' for object of type '{}'", text, short_name(v))); };
    Spec out;
    size_t i = 0;
    const auto aligns = [](char32_t c) { return c == '<' || c == '>' || c == '=' || c == '^'; };
    if (s.size() > 1 && aligns(s[1])) out.fill = encode(s.substr(0, 1)), out.align = char(s[1]), i = 2;
    else if (!s.empty() && aligns(s[0])) out.align = char(s[0]), i = 1;
    if (i < s.size() && (s[i] == '+' || s[i] == '-' || s[i] == ' ')) out.sign = char(s[i++]);
    if (i < s.size() && s[i] == 'z') ++i;
    if (i < s.size() && s[i] == '#') out.alternate = true, ++i;
    if (i < s.size() && s[i] == '0') {
        if (!out.align) out.fill = "0", out.align = v.text() ? '<' : '=';
        ++i;
    }
    const auto number = [&] {
        std::int64_t n = 0;
        for (; i < s.size() && is_digit(s[i]); ++i)
            if ((n = n * 10 + (s[i] - '0')) > 100000000) fail("ValueError", "Too many decimal digits in format string");
        return int(n);
    };
    out.width = number();
    if (i < s.size() && (s[i] == ',' || s[i] == '_')) out.group = char(s[i++]);
    if (i < s.size() && s[i] == '.') {
        ++i;
        if (i >= s.size() || !is_digit(s[i])) fail("ValueError", "Format specifier missing precision");
        out.precision = number();
    }
    if (i + 1 < s.size()) wrong();
    if (i < s.size()) {
        if (s[i] > 0x7E) wrong();
        out.type = char(s[i]);
    }
    spend(size_t(out.width));
    return out;
}
[[noreturn]] void unknown_code(char c, const Value& v) { fail("ValueError", std::format("Unknown format code '{}' for object of type '{}'", c, short_name(v))); }

std::string in_base(Int n, int base) {
    std::string out;
    unsigned __int128 u = n < 0 ? -static_cast<unsigned __int128>(n) : static_cast<unsigned __int128>(n);
    do out += "0123456789abcdef"[int(u % unsigned(base))]; while (u /= unsigned(base));
    std::ranges::reverse(out);
    return out;
}
std::string grouped(const std::string& digits, char mark, size_t by, size_t least = 0) {
    std::string out;
    std::string all = digits;
    for (size_t n = 0;; ++n) {
        out.clear();
        const std::string d = std::string(n, '0') + all;
        for (size_t i = 0; i < d.size(); ++i) {
            if (i && (d.size() - i) % by == 0) out += mark;
            out += d[i];
        }
        if (out.size() >= least) return out;
    }
}
// Digits of a float the way format() and % write them, without its sign.
std::string float_digits(double d, char type, int precision, bool alternate) {
    d = std::abs(d);
    const char low = char(std::tolower(type));
    std::string s;
    if (!std::isfinite(d)) s = std::isnan(d) ? "nan" : "inf";
    else {
        if (precision > 100000) fail("ValueError", "precision too big");
        s = low == 'f' ? std::format("{:.{}f}", d, precision) : low == 'e' ? std::format("{:.{}e}", d, precision) : alternate ? std::format("{:#.{}g}", d, std::max(precision, 1)) : std::format("{:.{}g}", d, std::max(precision, 1));
        if (alternate && !s.contains('.') && low != 'g') s += '.';
    }
    if (type != low) std::ranges::transform(s, s.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    return s;
}
std::string finish(const Spec& spec, bool minus, const std::string& prefix, const std::string& body, size_t digits) {  // digits: how much of the body can be grouped
    const std::string sign = minus ? "-" : spec.sign == '+' ? "+" : spec.sign == ' ' ? " " : "";
    std::string whole = body;
    if (spec.group) {
        const size_t rest = body.size() - digits, used = sign.size() + prefix.size() + rest;
        const bool zeros = spec.fill == "0" && spec.align == '=';
        whole = grouped(body.substr(0, digits), spec.group, std::string_view("xXob").contains(spec.type) && spec.type ? 4 : 3, zeros && size_t(spec.width) > used ? size_t(spec.width) - used : 0) + body.substr(digits);
    }
    if (spec.align == '=') {
        const std::string head = sign + prefix;
        return head + padded(whole, spec.width - std::int64_t(head.size()), '>', spec.fill);
    }
    return padded(sign + prefix + whole, spec.width, spec.align ? spec.align : '>', spec.fill);
}
}  // namespace

std::string format_value(const Value& v, const std::string& text) {
    if (Object* o = v.object()) return o->format(text);
    if (const Missing* m = v.missing()) {
        if (m->kind == Missing::Strict) m->fail();
        if (!text.empty()) fail("TypeError", "unsupported format string passed to Undefined.__format__");
        return str(v);
    }
    if (text.empty()) return str(v);
    if (!v.number() && !v.text()) fail("TypeError", "unsupported format string passed to " + short_name(v) + ".__format__");
    Spec spec = parse_spec(text, v);
    if (v.text()) {
        if (spec.type && spec.type != 's') unknown_code(spec.type, v);
        if (spec.sign != '-' || text.starts_with('-')) fail("ValueError", spec.sign == ' ' ? "Space not allowed in string format specifier" : "Sign not allowed in string format specifier");
        if (spec.alternate) fail("ValueError", "Alternate form (#) not allowed in string format specifier");
        if (spec.align == '=') fail("ValueError", "'=' alignment not allowed in string format specifier");
        if (spec.group) fail("ValueError", std::format("Cannot specify '{}' with 's'.", spec.group));
        std::string s = v.as_text();
        if (spec.precision >= 0) s = encode(decode(s).substr(0, size_t(spec.precision)));
        return padded(s, spec.width, spec.align ? spec.align : '<', spec.fill);
    }
    if (v.integer() && (!spec.type || std::string_view("dnbcoxX").contains(spec.type))) {
        if (spec.precision >= 0) fail("ValueError", "Precision not allowed in integer format specifier");
        const Int n = v.as_int();
        if (spec.type == 'c') {
            if (n < 0 || n > 0x10FFFF) fail("OverflowError", "%c arg not in range(0x110000)");
            return padded(encode(std::u32string(1, char32_t(n))), spec.width, spec.align ? spec.align : '<', spec.fill);
        }
        const int base = spec.type == 'b' ? 2 : spec.type == 'o' ? 8 : spec.type == 'x' || spec.type == 'X' ? 16 : 10;
        if (base != 10 && spec.group == ',') fail("ValueError", std::format("Cannot specify ',' with '{}'.", spec.type));
        std::string digits = in_base(n, base), prefix = spec.alternate && base != 10 ? std::string("0") + spec.type : "";
        if (spec.type == 'X') digits = upper(digits);
        return finish(spec, n < 0, prefix, digits, digits.size());
    }
    const char low = char(std::tolower(spec.type));
    if (spec.type && !std::string_view("efgn%").contains(low)) unknown_code(spec.type, v);
    const bool minus = v.decimal() ? v.as_decimal().digits < 0 : std::signbit(v.as_double());
    std::string body;
    if (v.decimal() && (low == 'f' || low == '%' || (!spec.type && spec.precision < 0))) {
        Decimal d = v.as_decimal();
        if (low == '%') d = binary("*", v, Value(Int(100))).as_decimal();
        if (spec.precision >= 0) d = rounded(Value(d), spec.precision).as_decimal();
        body = decimal_text({d.digits < 0 ? -d.digits : d.digits, d.places});
        if (low == '%') body += '%';
    } else if (low == '%') body = float_digits(v.as_double() * 100, 'f', spec.precision < 0 ? 6 : spec.precision, spec.alternate) + "%";
    else if (!spec.type) {
        if (spec.precision < 0) body = float_text(std::abs(v.as_double()));
        else {
            body = float_digits(v.as_double(), 'g', spec.precision, spec.alternate);
            const auto e = body.find('e');
            if (e == std::string::npos && !body.contains('.') && std::isfinite(v.as_double())) {
                if (int(body.size()) >= std::max(spec.precision, 1)) body = float_digits(v.as_double(), 'e', std::max(spec.precision, 1) - 1, false), body.erase(body.find_last_not_of('0', body.find('e') - 1) + 1, body.contains('.') ? body.find('e') - 1 - body.find_last_not_of('0', body.find('e') - 1) : 0);
                else body += ".0";
            }
        }
    } else body = float_digits(v.as_double(), low == 'n' ? 'g' : spec.type, spec.precision < 0 ? 6 : spec.precision, spec.alternate);
    return finish(spec, minus, "", body, std::min(body.find_first_not_of("0123456789"), body.size()));
}

// --- "%s" % value ---

Value percent(const Value& format, const Value& args) {
    const std::u32string f = decode(format.as_text());
    const bool html = format.safe();
    const Seq* tuple_ = args.seq() && args.seq()->kind == Seq::Tuple ? args.seq() : nullptr;
    size_t used = 0;
    const auto next = [&]() -> Value {
        if (tuple_ ? used >= tuple_->v.size() : used) fail("TypeError", "not enough arguments for format string");
        ++used;
        return tuple_ ? tuple_->v[used - 1] : args;
    };
    std::string out;
    bool mapped = false;
    for (size_t i = 0; i < f.size(); ++i) {
        if (f[i] != '%') { out += f[i] < 0x80 ? std::string(1, char(f[i])) : encode(f.substr(i, 1)); continue; }
        if (++i >= f.size()) fail("ValueError", "incomplete format");
        std::optional<Value> given;
        if (f[i] == '(') {
            size_t end = i + 1;
            for (int depth = 1; end < f.size(); ++end)
                if ((f[end] == '(' && ++depth) || (f[end] == ')' && !--depth)) { if (!depth) break; }
            if (end >= f.size()) fail("ValueError", "incomplete format key");
            const std::string name = encode(f.substr(i + 1, end - i - 1));
            if (tuple_ || args.text() || (!args.dict() && !args.object())) fail("TypeError", "format requires a mapping");
            given = item(args, name);
            if (!given) fail("KeyError", quote_text(name));
            mapped = true, i = end + 1;
        }
        Spec spec;
        bool left = false, zero = false;
        for (; i < f.size() && std::u32string_view(U"-+ #0").contains(f[i]); ++i) {
            if (f[i] == '-') left = true;
            else if (f[i] == '0') zero = true;
            else if (f[i] == '#') spec.alternate = true;
            else if (spec.sign != '+') spec.sign = char(f[i]);
        }
        const auto number = [&] {
            if (i < f.size() && f[i] == '*') {
                const Value v = next();
                if (!v.integer()) fail("TypeError", "* wants int");
                ++i;
                return v.as_int() > 100000000 || v.as_int() < -100000000 ? (fail("ValueError", "width too big"), 0) : int(v.as_int());
            }
            std::int64_t n = 0;
            for (; i < f.size() && is_digit(f[i]); ++i)
                if ((n = n * 10 + (f[i] - '0')) > 100000000) fail("ValueError", "width too big");
            return int(n);
        };
        spec.width = number();
        if (spec.width < 0) left = true, spec.width = -spec.width;
        if (i < f.size() && f[i] == '.') ++i, spec.precision = std::max(number(), 0);
        while (i < f.size() && (f[i] == 'h' || f[i] == 'l' || f[i] == 'L')) ++i;
        if (i >= f.size()) fail("ValueError", "incomplete format");
        spend(size_t(spec.width));
        const char type = f[i] < 0x80 ? char(f[i]) : '?';
        if (type == '%') { out += '%'; continue; }
        const auto pad = [&](const std::string& s) { return padded(s, spec.width, left ? '<' : '>'); };
        const auto wrong = [&](const char* wanted, const Value& v) { fail("TypeError", std::format("%{} format: {} is required, not {}", type, wanted, short_name(v))); };
        if (!std::string_view("srac").contains(type) && !std::string_view("diuoxXeEfFgG").contains(type)) fail("ValueError", std::format("unsupported format character '{}' (0x{:x}) at index {}", type == '?' ? encode(f.substr(i, 1)) : std::string(1, type), unsigned(f[i]), i));
        const Value v = given ? *given : next();
        if (type == 's' || type == 'r' || type == 'a') {
            std::string s = type == 's' ? (html ? escape(v) : str(v)) : repr(v);
            if (type != 's' && html) s = escaped(s);
            if (spec.precision >= 0) s = encode(decode(s).substr(0, size_t(spec.precision)));
            out += pad(s);
        } else if (type == 'c') {
            if (v.text() && characters(v.as_text()) != 1) fail("TypeError", std::format("%c requires an int or a unicode character, not a string of length {}", characters(v.as_text())));
            if (!v.text() && !v.integer()) fail("TypeError", "%c requires an int or a unicode character, not " + short_name(v));
            if (v.integer() && (v.as_int() < 0 || v.as_int() > 0x10FFFF)) fail("OverflowError", "%c arg not in range(0x110000)");
            out += pad(v.text() ? v.as_text() : encode(std::u32string(1, char32_t(v.as_int()))));
        } else {
            std::string body, prefix;
            bool minus;
            if (const Missing* m = v.missing()) m->fail();
            if (std::string_view("diuoxX").contains(type)) {
                const bool based = type == 'o' || type == 'x' || type == 'X';
                if (based ? !v.integer() : !v.number()) wrong(based ? "an integer" : "a real number", v);
                const Int n = to_int(v);
                minus = n < 0, body = in_base(n, type == 'o' ? 8 : based ? 16 : 10);
                if (spec.precision > int(body.size())) spend(size_t(spec.precision)), body.insert(0, size_t(spec.precision) - body.size(), '0');
                if (type == 'X') body = upper(body);
                if (spec.alternate && based) prefix = std::string("0") + type;
            } else {
                if (!v.number()) fail("TypeError", "must be real number, not " + short_name(v));
                minus = std::signbit(v.as_double()), body = float_digits(v.as_double(), type, spec.precision < 0 ? 6 : spec.precision, spec.alternate);
            }
            spec.align = left ? '<' : zero ? '=' : '>';
            if (zero && !left) spec.fill = "0";
            out += finish(spec, minus, prefix, body, body.size());
        }
        if (out.size() > 1 << 20) spend(out.size() / 256);
    }
    if (!mapped && !args.dict() && (tuple_ ? used < tuple_->v.size() : !used)) fail("TypeError", "not all arguments converted during string formatting");
    return Value(std::move(out), html);
}

// --- "{}".format(value) ---

std::string format_fields(const std::string& format, const Args& args, const Value* mapping, const Lookup& look, bool html) {
    int automatic = 0;  // -1 once fields are numbered by hand
    const std::function<std::string(const std::string&, int)> run = [&](const std::string& f, int depth) {
        if (depth < 0) fail("ValueError", "Max string recursion exceeded");
        std::string out;
        for (size_t i = 0; i < f.size(); ++i) {
            if (f[i] != '{' && f[i] != '}') { out += f[i]; continue; }
            if (i + 1 < f.size() && f[i + 1] == f[i]) { out += f[i++]; continue; }
            if (f[i] == '}') fail("ValueError", "Single '}' encountered in format string");
            size_t end = i + 1, name_end = 0;
            for (int open = 1, bracket = 0; end < f.size(); ++end) {
                if (!name_end && f[end] == '[') bracket = 1;
                else if (!name_end && f[end] == ']') bracket = 0;
                if (bracket) continue;
                if (f[end] == '{') ++open;
                if (f[end] == '}' && !--open) break;
                if (!name_end && (f[end] == ':' || f[end] == '!')) name_end = end;
            }
            if (end >= f.size()) fail("ValueError", i + 1 == f.size() ? "Single '{' encountered in format string" : "expected '}' before end of string");
            if (!name_end) name_end = end;
            const std::string name = f.substr(i + 1, name_end - i - 1);
            char convert = 0;
            size_t at = name_end;
            if (f[at] == '!') {
                if (at + 1 >= end) fail("ValueError", "end of string while looking for conversion specifier");
                convert = f[at + 1], at += 2;
                if (at < end && f[at] != ':') fail("ValueError", "expected ':' after conversion specifier");
            }
            const std::string spec = at < end ? run(f.substr(at + 1, end - at - 1), depth - 1) : "";
            const size_t head_end = std::min(name.find_first_of(".["), name.size());
            std::string head = name.substr(0, head_end);
            Value v;
            const bool numbered = !head.empty() && head.find_first_not_of("0123456789") == std::string::npos;
            if (head.empty() || numbered) {
                if (numbered ? automatic > 0 : automatic < 0) fail("ValueError", numbered ? "cannot switch from automatic field numbering to manual field specification" : "cannot switch from manual field specification to automatic field numbering");
                const size_t n = numbered ? (head.size() > 9 ? size_t(1e9) : size_t(std::stoi(head))) : size_t(automatic);
                automatic = numbered ? -1 : automatic + 1;
                if (n >= args.list.size()) fail("IndexError", std::format("Replacement index {} out of range for positional args tuple", n));
                v = args.list[n];
            } else if (mapping) {
                const auto found = item(*mapping, head);
                if (!found) fail("KeyError", quote_text(head));
                v = *found;
            } else {
                const auto found = std::ranges::find(args.named, head, &std::pair<std::string, Value>::first);
                if (found == args.named.end()) fail("KeyError", quote_text(head));
                v = found->second;
            }
            for (size_t p = head_end; p < name.size();) {
                const bool dot = name[p] == '.';
                const size_t stop = dot ? std::min(name.find_first_of(".[", p + 1), name.size()) : name.find(']', p);
                if (stop == std::string::npos) fail("ValueError", "Missing ']' in format string");
                const std::string part = name.substr(p + 1, stop - p - 1);
                if (part.empty()) fail("ValueError", "Empty attribute in format string");
                v = look(v, part, dot);
                p = dot ? stop : stop + 1;
                if (!dot && p < name.size() && name[p] != '.' && name[p] != '[') fail("ValueError", "Only '.' or '[' may follow ']' in format field specifier");
            }
            if (convert == 's') v = Value(str(v));
            else if (convert == 'r' || convert == 'a') v = Value(repr(v));
            else if (convert) fail("ValueError", std::string("Unknown conversion specifier ") + convert);
            out += html ? (v.safe() && spec.empty() ? v.as_text() : escaped(format_value(v, spec))) : format_value(v, spec);
            if (out.size() > 1 << 20) spend(out.size() / 256);
            i = end;
        }
        return out;
    };
    return run(format, 1);
}

// --- methods ---

namespace {
using Method = Value (*)(const Value&, Args&);

std::string wanted_text(const Value& v, const char* function) {
    if (const Missing* m = v.missing()) m->fail();
    if (!v.text()) fail("TypeError", std::string(function) + "() argument must be str, not " + short_name(v));
    return v.as_text();
}
std::optional<std::string> chars(Args& a, const char* name) {
    const Bound b = bind(a, name, {"chars"});
    if (b.get(0).none()) return {};
    return wanted_text(b.get(0), name);
}
std::int64_t small(const Value& v) {
    if (const Missing* m = v.missing()) m->fail();
    if (!v.integer()) fail("TypeError", "'" + short_name(v) + "' object cannot be interpreted as an integer");
    return std::int64_t(std::clamp<Int>(v.as_int(), INT64_MIN, INT64_MAX));
}
Value texts(const Value& like, const std::vector<std::string>& all) {
    Values out;
    for (const auto& s : all) out.emplace_back(s, like.safe());
    return list(std::move(out));
}

template <int Sides> Value strip_(const Value& s, Args& a) { return Value(strip(s.as_text(), chars(a, Sides == 1 ? "lstrip" : Sides == 2 ? "rstrip" : "strip"), Sides), s.safe()); }
template <char Align> Value pad_(const Value& s, Args& a) {
    const Bound b = bind(a, Align == '=' ? "center" : Align == '<' ? "ljust" : "rjust", {"width", "fillchar"}, 1);
    const std::string fill = b.has(1) ? wanted_text(b.get(1), "center") : " ";
    if (characters(fill) != 1) fail("TypeError", "The fill character must be exactly one character long");
    return Value(padded(s.as_text(), small(b.get(0)), Align, s.safe() ? escaped(fill) : fill), s.safe());
}

template <bool Right> Value split_(const Value& v, Args& a) {
    const Bound b = bind(a, Right ? "rsplit" : "split", {"sep", "maxsplit"});
    std::int64_t most = b.has(1) ? small(b.get(1)) : -1;
    const std::string& s = v.as_text();
    std::vector<std::string> out;
    const Value sep = b.get(0);
    if (!sep.none() && !sep.text()) fail("TypeError", "must be str or None, not " + short_name(sep));
    if (sep.none()) {
        const std::u32string all = decode(s);
        if (!Right) {
            for (size_t i = 0; i < all.size();) {
                while (i < all.size() && is_space(all[i])) ++i;
                if (i >= all.size()) break;
                size_t end = i;
                if (most-- == 0) { end = all.size(); while (is_space(all[end - 1])) --end; out.push_back(encode(all.substr(i))); break; }
                while (end < all.size() && !is_space(all[end])) ++end;
                out.push_back(encode(all.substr(i, end - i))), i = end;
            }
        } else {
            for (size_t i = all.size(); i > 0;) {
                while (i > 0 && is_space(all[i - 1])) --i;
                if (!i) break;
                if (most-- == 0) { out.push_back(encode(all.substr(0, i))); break; }
                size_t from = i;
                while (from > 0 && !is_space(all[from - 1])) --from;
                out.push_back(encode(all.substr(from, i - from))), i = from;
            }
            std::ranges::reverse(out);
        }
        return texts(v, out);
    }
    const std::string& by = sep.as_text();
    if (by.empty()) fail("ValueError", "empty separator");
    if (!Right) {
        size_t from = 0;
        for (size_t at; most != 0 && (at = s.find(by, from)) != std::string::npos; from = at + by.size(), --most) out.push_back(s.substr(from, at - from)), step();
        out.push_back(s.substr(from));
    } else {
        size_t end = s.size();
        for (size_t at; most != 0 && end >= by.size() && (at = s.rfind(by, end - by.size())) != std::string::npos; end = at, --most) out.push_back(s.substr(at + by.size(), end - at - by.size())), step();
        out.push_back(s.substr(0, end));
        std::ranges::reverse(out);
    }
    return texts(v, out);
}
template <bool Right> Value partition_(const Value& v, Args& a) {
    const std::string by = wanted_text(bind(a, "partition", {"sep"}, 1).get(0), "partition"), &s = v.as_text();
    if (by.empty()) fail("ValueError", "empty separator");
    const size_t at = Right ? s.rfind(by) : s.find(by);
    const auto t = [&](const std::string& x) { return Value(x, v.safe()); };
    if (at == std::string::npos) return Right ? tuple({t(""), t(""), t(s)}) : tuple({t(s), t(""), t("")});
    return tuple({t(s.substr(0, at)), t(by), t(s.substr(at + by.size()))});
}
template <bool Right, bool Must> Value find_(const Value& v, Args& a) {
    const Bound b = bind(a, Must ? "index" : "find", {"sub", "start", "end"}, 1);
    const std::u32string s = decode(v.as_text()), sub = decode(wanted_text(b.get(0), "find"));
    const auto n = std::int64_t(s.size());
    const auto place = [&](size_t i, std::int64_t other) {
        if (b.get(i).none()) return other;
        std::int64_t x = small(b.get(i));
        return std::clamp<std::int64_t>(x < 0 ? x + n : x, 0, i == 1 ? n + 1 : n);
    };
    const std::int64_t from = place(1, 0), to = place(2, n);
    size_t at = std::u32string::npos;
    if (from <= to) {
        const std::u32string part = s.substr(size_t(from), size_t(to - from));
        at = Right ? part.rfind(sub) : part.find(sub);
    }
    if (at == std::u32string::npos) return Must ? (fail("ValueError", "substring not found"), Value()) : Value(-1);
    return std::int64_t(at) + from;
}
template <bool Start> Value edge_(const Value& v, Args& a) {
    const Bound b = bind(a, Start ? "startswith" : "endswith", {"prefix", "start", "end"}, 1);
    std::string s = v.as_text();
    if (b.has(1) || b.has(2)) s = slice(Value(s), b.get(1), b.get(2), {}).as_text();
    const Value what = b.get(0);
    const auto one = [&](const Value& x) {
        if (!x.text()) fail("TypeError", std::format("{} first arg must be str or a tuple of str, not {}", Start ? "startswith" : "endswith", short_name(x)));
        return Start ? s.starts_with(x.as_text()) : s.ends_with(x.as_text());
    };
    if (const Missing* m = what.missing()) m->fail();
    if (const Seq* all = what.seq(); all && all->kind == Seq::Tuple) return std::ranges::any_of(all->v, one);
    return one(what);
}
template <bool (*Test)(char32_t)> Value all_(const Value& v, Args&) {
    const std::u32string s = decode(v.as_text());
    return !s.empty() && std::ranges::all_of(s, Test);
}
bool letter_or_digit(char32_t c) { return is_letter(c) || is_digit(c); }
template <bool Upper> Value cased_(const Value& v, Args&) {
    const std::u32string s = decode(v.as_text());
    return std::ranges::any_of(s, Upper ? is_upper : is_lower) && std::ranges::none_of(s, Upper ? is_lower : is_upper);
}
std::string titled(const std::string& s) {
    std::u32string all = decode(s);
    for (bool inside = false; char32_t& c : all) {
        const bool letter = is_letter(c);
        c = letter ? (inside ? down(c) : up(c)) : c, inside = letter;
    }
    return encode(all);
}

const std::map<std::string, Method, std::less<>>& text_methods() {
    static const std::map<std::string, Method, std::less<>> all{
        {"upper", [](const Value& s, Args& a) { bind(a, "upper", {}); return Value(upper(s.as_text()), s.safe()); }},
        {"lower", [](const Value& s, Args& a) { bind(a, "lower", {}); return Value(lower(s.as_text()), s.safe()); }},
        {"casefold", [](const Value& s, Args&) { return Value(lower(replace(s.as_text(), "ß", "ss")), s.safe()); }},
        {"capitalize", [](const Value& s, Args&) { return Value(capitalized(s.as_text()), s.safe()); }},
        {"title", [](const Value& s, Args&) { return Value(titled(s.as_text()), s.safe()); }},
        {"swapcase", [](const Value& s, Args&) { return Value(mapped(s.as_text(), [](char32_t c) { return is_upper(c) ? down(c) : up(c); }), s.safe()); }},
        {"strip", strip_<3>}, {"lstrip", strip_<1>}, {"rstrip", strip_<2>}, {"center", pad_<'='>}, {"ljust", pad_<'<'>}, {"rjust", pad_<'>'>},
        {"split", split_<false>}, {"rsplit", split_<true>}, {"partition", partition_<false>}, {"rpartition", partition_<true>},
        {"find", find_<false, false>}, {"rfind", find_<true, false>}, {"index", find_<false, true>}, {"rindex", find_<true, true>}, {"startswith", edge_<true>}, {"endswith", edge_<false>},
        {"isdigit", all_<is_digit>}, {"isdecimal", all_<is_digit>}, {"isnumeric", all_<is_digit>}, {"isalpha", all_<is_letter>}, {"isalnum", all_<letter_or_digit>}, {"isspace", all_<is_space>}, {"isupper", cased_<true>}, {"islower", cased_<false>},
        {"istitle", [](const Value& s, Args&) { return Value(titled(s.as_text()) == s.as_text() && std::ranges::any_of(decode(s.as_text()), is_letter)); }},
        {"isascii", [](const Value& s, Args&) { return Value(is_ascii(s.as_text())); }},
        {"isprintable", [](const Value& s, Args&) { return Value(quote_text(s.as_text()).size() == s.as_text().size() + 2 || !quote_text(s.as_text()).contains('\\')); }},
        {"isidentifier", [](const Value& s, Args&) { const auto t = decode(s.as_text()); return Value(!t.empty() && !is_digit(t[0]) && std::ranges::all_of(t, is_word)); }},
        {"splitlines", [](const Value& s, Args& a) { return texts(s, lines(s.as_text(), truth(bind(a, "splitlines", {"keepends"}).get(0)))); }},
        {"join", [](const Value& s, Args& a) {
             const Value parts = bind(a, "join", {"iterable"}, 1).get(0);
             if (!parts.text() && !parts.seq() && !parts.dict() && !parts.object() && !parts.missing()) fail("TypeError", "can only join an iterable");
             return join(s, iterate(parts)); }},
        {"replace", [](const Value& s, Args& a) {
             const Bound b = bind(a, "replace", {"old", "new", "count"}, 2);
             return Value(replace(s.as_text(), wanted_text(b.get(0), "replace"), s.safe() ? escape(b.get(1)) : wanted_text(b.get(1), "replace"), b.has(2) ? small(b.get(2)) : -1), s.safe()); }},
        {"count", [](const Value& s, Args& a) {
             const std::string t = wanted_text(bind(a, "count", {"sub"}, 1).get(0), "count"), &all = s.as_text();
             if (t.empty()) return Value(std::int64_t(characters(all) + 1));
             std::int64_t n = 0;
             for (size_t at = 0; (at = all.find(t, at)) != std::string::npos; at += t.size()) ++n;
             return Value(n); }},
        {"zfill", [](const Value& s, Args& a) {
             std::string t = s.as_text();
             const auto width = small(bind(a, "zfill", {"width"}, 1).get(0));
             const bool sign = t.starts_with('-') || t.starts_with('+');
             const std::string head = sign ? t.substr(0, 1) : "";
             return Value(head + padded(t.substr(sign), width - sign, '>', "0"), s.safe()); }},
        {"expandtabs", [](const Value& s, Args& a) {
             const auto size = std::clamp<std::int64_t>(small(bind(a, "expandtabs", {"tabsize"}).get(0, 8)), 0, 1000);
             std::string out;
             for (std::int64_t column = 0; char c : s.as_text()) {
                 if (c == '\t') { const auto n = size ? size - column % size : 0; out.append(size_t(n), ' '), column += n; }
                 else out += c, column = c == '\n' || c == '\r' ? 0 : column + ((c & 0xC0) != 0x80);
             }
             return Value(std::move(out), s.safe()); }},
        {"removeprefix", [](const Value& s, Args& a) { const std::string t = wanted_text(bind(a, "removeprefix", {"prefix"}, 1).get(0), "removeprefix"); return Value(s.as_text().starts_with(t) ? s.as_text().substr(t.size()) : s.as_text(), s.safe()); }},
        {"removesuffix", [](const Value& s, Args& a) { const std::string t = wanted_text(bind(a, "removesuffix", {"suffix"}, 1).get(0), "removesuffix"); return Value(s.as_text().ends_with(t) ? s.as_text().substr(0, s.as_text().size() - t.size()) : s.as_text(), s.safe()); }},
    };
    return all;
}

void changed(const Value& v) {  // it may now hold itself
    if (!budget) return;
    if (Seq* s = v.seq()) {
        (void)s;
        budget->cleanup.push_back([v] { v.seq()->v.clear(); });
    } else budget->cleanup.push_back([v] { v.dict()->clear(); });
}

const std::map<std::string, Method, std::less<>>& list_methods() {
    static const std::map<std::string, Method, std::less<>> all{
        {"append", [](const Value& l, Args& a) {
             const Value x = bind(a, "append", {"object"}, 1).get(0);
             spend(sizeof(Value));
             if (x.seq() || x.dict() || x.object()) changed(l);
             l.seq()->v.push_back(x);
             return Value(); }},
        {"extend", [](const Value& l, Args& a) {
             Values more = iterate(bind(a, "extend", {"iterable"}, 1).get(0));
             spend(more.size() * sizeof(Value));
             changed(l);
             l.seq()->v.insert(l.seq()->v.end(), more.begin(), more.end());
             return Value(); }},
        {"insert", [](const Value& l, Args& a) {
             const Bound b = bind(a, "insert", {"index", "object"}, 2);
             auto& v = l.seq()->v;
             std::int64_t at = small(b.get(0)), n = std::int64_t(v.size());
             if (at < 0) at += n;
             spend(sizeof(Value)), step(n / 16), changed(l);
             v.insert(v.begin() + std::clamp<std::int64_t>(at, 0, n), b.get(1));
             return Value(); }},
        {"pop", [](const Value& l, Args& a) {
             auto& v = l.seq()->v;
             if (v.empty()) fail("IndexError", "pop from empty list");
             std::int64_t at = small(bind(a, "pop", {"index"}).get(0, -1)), n = std::int64_t(v.size());
             if (at < 0) at += n;
             if (at < 0 || at >= n) fail("IndexError", "pop index out of range");
             Value x = v[size_t(at)];
             v.erase(v.begin() + at);
             return x; }},
        {"remove", [](const Value& l, Args& a) {
             const Value x = bind(a, "remove", {"value"}, 1).get(0);
             auto& v = l.seq()->v;
             const auto at = std::ranges::find_if(v, [&](const Value& y) { step(); return equal(x, y); });
             if (at == v.end()) fail("ValueError", "list.remove(x): x not in list");
             v.erase(at);
             return Value(); }},
        {"clear", [](const Value& l, Args&) { l.seq()->v.clear(); return Value(); }},
        {"copy", [](const Value& l, Args&) { return list(l.seq()->v); }},
        {"reverse", [](const Value& l, Args&) { std::ranges::reverse(l.seq()->v); return Value(); }},
        {"sort", [](const Value& l, Args& a) {
             const Bound b = bind(a, "sort", {"key", "reverse"});
             Values v = l.seq()->v;
             const bool back = truth(b.get(1));
             std::vector<std::pair<Value, Value>> keyed;
             for (const Value& x : v) {
                 Args one{{x}};
                 keyed.emplace_back(b.get(0).object() ? b.get(0).object()->call(one) : x, x);
             }
             std::ranges::stable_sort(keyed, [&](const auto& x, const auto& y) { return back ? less(y.first, x.first) : less(x.first, y.first); });
             for (size_t i = 0; i < v.size(); ++i) v[i] = keyed[i].second;
             l.seq()->v = std::move(v);
             return Value(); }},
        {"index", [](const Value& l, Args& a) {
             const Value x = bind(a, "index", {"value"}, 1).get(0);
             const auto& v = l.seq()->v;
             const auto at = std::ranges::find_if(v, [&](const Value& y) { step(); return equal(x, y); });
             if (at == v.end()) fail("ValueError", l.seq()->kind == Seq::Tuple ? "tuple.index(x): x not in tuple" : "list.index(x): x not in list");
             return Value(std::int64_t(at - v.begin())); }},
        {"count", [](const Value& l, Args& a) {
             const Value x = bind(a, "count", {"value"}, 1).get(0);
             return Value(std::int64_t(std::ranges::count_if(l.seq()->v, [&](const Value& y) { step(); return equal(x, y); }))); }},
    };
    return all;
}

Value view(const Value& d, Seq::Kind kind) {
    Values out;
    for (const auto& [k, x] : d.dict()->items) out.push_back(kind == Seq::Keys ? k : kind == Seq::DictValues ? x : tuple({k, x}));
    return Value(std::make_shared<Seq>(kind, std::move(out)));
}
void update(const Value& d, const Value& from) {
    if (Dict* other = from.dict()) {
        const auto all = other->items;
        for (const auto& [k, x] : all) d.dict()->set(k, x);
    } else for (const Value& pair : iterate(from)) {
        const Values two = iterate(pair);
        if (two.size() != 2) fail("ValueError", std::format("dictionary update sequence element has length {}; 2 is required", two.size()));
        d.dict()->set(two[0], two[1]);
    }
}
const std::map<std::string, Method, std::less<>>& dict_methods() {
    static const std::map<std::string, Method, std::less<>> all{
        {"items", [](const Value& d, Args& a) { bind(a, "items", {}); return view(d, Seq::Items); }},
        {"keys", [](const Value& d, Args& a) { bind(a, "keys", {}); return view(d, Seq::Keys); }},
        {"values", [](const Value& d, Args& a) { bind(a, "values", {}); return view(d, Seq::DictValues); }},
        {"get", [](const Value& d, Args& a) {
             const Bound b = bind(a, "get", {"key", "default"}, 1);
             const Value* x = d.dict()->find(b.get(0));
             return x ? *x : b.get(1); }},
        {"pop", [](const Value& d, Args& a) {
             const Bound b = bind(a, "pop", {"key", "default"}, 1);
             if (const Value* x = d.dict()->find(b.get(0))) { Value out = *x; d.dict()->erase(b.get(0)); return out; }
             if (!b.has(1)) fail("KeyError", repr(b.get(0)));
             return b.get(1); }},
        {"popitem", [](const Value& d, Args&) {
             if (d.dict()->items.empty()) fail("KeyError", "'popitem(): dictionary is empty'");
             const auto last = d.dict()->items.back();
             d.dict()->erase(last.first);
             return tuple({last.first, last.second}); }},
        {"setdefault", [](const Value& d, Args& a) {
             const Bound b = bind(a, "setdefault", {"key", "default"}, 1);
             if (!d.dict()->find(b.get(0))) changed(d), d.dict()->set(b.get(0), b.get(1));
             return *d.dict()->find(b.get(0)); }},
        {"update", [](const Value& d, Args& a) {
             changed(d);
             for (const Value& x : a.list) update(d, x);
             for (const auto& [k, x] : a.named) d.dict()->set(k, x);
             return Value(); }},
        {"copy", [](const Value& d, Args&) { return dict(d.dict()->items); }},
        {"clear", [](const Value& d, Args&) { d.dict()->clear(); return Value(); }},
    };
    return all;
}
}  // namespace

std::optional<Value> attribute(const Value& v, const std::string& name) {
    const auto method = [&](const auto& all) -> std::optional<Value> {
        const auto it = all.find(name);
        if (it == all.end()) return {};
        return function(name, [v, f = it->second](Args& a) { return f(v, a); }, class_name(v));
    };
    if (v.text()) {
        if (name == "encode") return function(name, [](Args&) -> Value { fail("TypeError", "bytes are not supported in templates"); }, "str");
        if (v.safe() && name == "unescape") return function(name, [v](Args&) { return Value(replace(replace(replace(replace(replace(v.as_text(), "&lt;", "<"), "&gt;", ">"), "&#39;", "'"), "&#34;", "\""), "&amp;", "&")); }, "markupsafe.Markup");
        return method(text_methods());
    }
    if (const Seq* s = v.seq()) {
        for (size_t i = 0; i < s->names.size(); ++i)
            if (s->names[i] == name) return s->v[i];
        if (s->kind == Seq::List || ((s->kind == Seq::Tuple || s->kind == Seq::Range) && (name == "index" || name == "count"))) return method(list_methods());
        return {};
    }
    if (v.dict()) return method(dict_methods());
    if (v.number()) {
        if (name == "real") return v;
        if (name == "imag") return v.floating() ? Value(0.0) : Value(0);
        if (name == "numerator" && v.integer()) return v.as_int();
        if (name == "denominator" && v.integer()) return 1;
        if (name == "is_integer") return function(name, [v](Args&) { return Value(!v.floating() || std::trunc(v.as_double()) == v.as_double()); }, short_name(v));
        if (name == "bit_length" && v.integer()) return function(name, [v](Args&) { return Value(v.as_int() ? std::int64_t(in_base(v.as_int(), 2).size()) : 0); }, "int");
        if (name == "bit_count" && v.integer()) return function(name, [v](Args&) { return Value(std::int64_t(std::ranges::count(in_base(v.as_int(), 2), '1'))); }, "int");
        return {};
    }
    if (Object* o = v.object()) return o->attribute(name);
    return {};
}

}  // namespace nbx::py
