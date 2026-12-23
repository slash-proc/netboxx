#include "core/yaml.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <map>
#include <optional>

namespace nbx {
namespace {

constexpr size_t most_bytes = 16 * 1024 * 1024, most_values = 1'000'000;
constexpr int most_depth = 100;

// --- what a plain word means ---

enum class Tag { Text, Null, Boolean, Integer, Float, Time, Special };

bool digit(char c) { return c >= '0' && c <= '9'; }
template <class F> bool each(string_view s, F f) { return !s.empty() && std::ranges::all_of(s, f); }
bool one_of(string_view s, std::initializer_list<string_view> words) { return std::ranges::find(words, s) != words.end(); }

// "1:30:00": a number in base sixty
bool sexagesimal(string_view s) {
    size_t at = s.find(':');
    if (at == std::string::npos || !each(s.substr(0, at), [](char c) { return digit(c) || c == '_'; }) || !digit(s[0])) return false;
    while (at < s.size()) {
        const size_t next = std::min(s.find(':', at + 1), s.size()), n = next - at - 1;
        if (n < 1 || n > 2 || !each(s.substr(at + 1, n), digit) || (n == 2 && s[at + 1] > '5')) return false;
        at = next;
    }
    return true;
}

bool is_time(string_view s) {
    const auto digits = [&](size_t least, size_t most) {
        size_t n = 0;
        while (n < s.size() && n < most && digit(s[n])) ++n;
        s.remove_prefix(n);
        return n >= least;
    };
    const auto skip = [&](char c) {
        if (!s.starts_with(c)) return false;
        s.remove_prefix(1);
        return true;
    };
    const string_view whole = s;
    if (!digits(4, 4) || !skip('-') || !digits(1, 2) || !skip('-') || !digits(1, 2)) return false;
    if (s.empty()) return whole.size() == 10;
    if (!skip('T') && !skip('t')) {
        if (s[0] != ' ' && s[0] != '\t') return false;
        while (!s.empty() && (s[0] == ' ' || s[0] == '\t')) s.remove_prefix(1);
    }
    if (!digits(1, 2) || !skip(':') || !digits(2, 2) || !skip(':') || !digits(2, 2)) return false;
    if (skip('.')) digits(0, s.size());
    while (!s.empty() && (s[0] == ' ' || s[0] == '\t')) s.remove_prefix(1);
    if (skip('Z') || s.empty()) return s.empty();
    if (!skip('+') && !skip('-')) return false;
    return digits(1, 2) && (!skip(':') || digits(2, 2)) && s.empty();
}

Tag tag_of(string_view s) {
    if (s.empty() || one_of(s, {"~", "null", "Null", "NULL"})) return Tag::Null;
    if (one_of(s, {"yes", "Yes", "YES", "no", "No", "NO", "true", "True", "TRUE", "false", "False", "FALSE", "on", "On", "ON", "off", "Off", "OFF"})) return Tag::Boolean;
    if (s == "<<" || s == "=") return Tag::Special;
    if (is_time(s)) return Tag::Time;
    const string_view n = s[0] == '+' || s[0] == '-' ? s.substr(1) : s;
    if (one_of(n, {".inf", ".Inf", ".INF"}) || one_of(s, {".nan", ".NaN", ".NAN"})) return Tag::Float;
    if (n.empty() || (!digit(n[0]) && n[0] != '.')) return Tag::Text;
    if (const auto dot = n.find('.'); dot != std::string::npos) {
        if (sexagesimal(n.substr(0, dot))) return std::ranges::all_of(n.substr(dot + 1), [](char c) { return digit(c) || c == '_'; }) ? Tag::Float : Tag::Text;
        if (!std::ranges::all_of(n.substr(0, dot), [](char c) { return digit(c) || c == '_'; })) return Tag::Text;
        string_view rest = n.substr(dot + 1);
        if (dot == 0 && (n.size() != s.size() || rest.empty() || !digit(rest[0]))) return Tag::Text;
        while (!rest.empty() && (digit(rest[0]) || rest[0] == '_')) rest.remove_prefix(1);
        if (rest.empty()) return Tag::Float;
        if (rest.size() < 3 || (rest[0] != 'e' && rest[0] != 'E') || (rest[1] != '+' && rest[1] != '-')) return Tag::Text;
        return each(rest.substr(2), digit) ? Tag::Float : Tag::Text;
    }
    const auto all = [&](size_t from, auto f) { return each(n.substr(from), f); };
    if (n.starts_with("0b")) return all(2, [](char c) { return c == '0' || c == '1' || c == '_'; }) ? Tag::Integer : Tag::Text;
    if (n.starts_with("0x")) return all(2, [](char c) { return digit(c) || c == '_' || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }) ? Tag::Integer : Tag::Text;
    if (n == "0") return Tag::Integer;
    if (n[0] == '0') return all(1, [](char c) { return (c >= '0' && c <= '7') || c == '_'; }) ? Tag::Integer : Tag::Text;
    if (all(0, [](char c) { return digit(c) || c == '_'; }) || sexagesimal(n)) return Tag::Integer;
    return Tag::Text;
}

Json number_of(std::string s, Tag tag) {
    const std::string text = s;
    std::erase(s, '_');
    const bool minus = s[0] == '-';
    if (s[0] == '-' || s[0] == '+') s.erase(0, 1);
    if (tag == Tag::Float) {
        if (s[0] == '.' && s.size() > 1 && !digit(s[1])) return text;  // infinity and "not a number" have no place in JSON
        double sum = 0;
        for (size_t at = 0; at <= s.size();) {
            const size_t next = std::min(s.find(':', at), s.size());
            sum = sum * 60 + std::strtod(s.substr(at, next - at).c_str(), nullptr);
            at = next + 1;
        }
        return minus ? -sum : sum;
    }
    int base = 10;
    if (s.starts_with("0b")) base = 2, s.erase(0, 2);
    else if (s.starts_with("0x")) base = 16, s.erase(0, 2);
    else if (s.size() > 1 && s[0] == '0') base = 8, s.erase(0, 1);
    if (s.empty()) return text;
    std::int64_t sum = 0;
    for (size_t at = 0; at <= s.size();) {
        const size_t next = std::min(s.find(':', at), s.size());
        std::int64_t part = 0;
        const auto [end, wrong] = std::from_chars(s.data() + at, s.data() + next, part, base);
        if (wrong != std::errc() || end != s.data() + next || sum > (INT64_MAX - part) / 60) return text;  // too big to keep as a number
        sum = at ? sum * 60 + part : part;
        at = next + 1;
    }
    return minus ? -sum : sum;
}

void put_utf8(std::string& out, char32_t c) {
    if (c < 0x80) out += char(c);
    else if (c < 0x800) out += char(0xC0 | c >> 6), out += char(0x80 | (c & 63));
    else if (c < 0x10000) out += char(0xE0 | c >> 12), out += char(0x80 | (c >> 6 & 63)), out += char(0x80 | (c & 63));
    else out += char(0xF0 | c >> 18), out += char(0x80 | (c >> 12 & 63)), out += char(0x80 | (c >> 6 & 63)), out += char(0x80 | (c & 63));
}

std::u32string characters(const std::string& s) {  // s is valid UTF-8, or this throws
    std::u32string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const int more = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : -1;
        char32_t x = more <= 0 ? c : c & (0x3F >> more);
        bool good = more >= 0 && i + size_t(more) < s.size();
        for (int n = 1; good && n <= more; ++n) {
            const unsigned char next = static_cast<unsigned char>(s[i + size_t(n)]);
            good = (next & 0xC0) == 0x80, x = x << 6 | (next & 0x3F);
        }
        if (!good || (more == 2 && (x < 0x800 || (x >= 0xD800 && x < 0xE000))) || (more == 3 && (x < 0x10000 || x > 0x10FFFF))) throw YamlError("This is not valid UTF-8 text.");
        out += x;
        i += size_t(more) + 1;
    }
    return out;
}

// --- reading ---

class Reader {
public:
    explicit Reader(const std::string& text) {
        if (text.size() > most_bytes) throw YamlError("This is too long.");
        characters(text);
        s_.reserve(text.size());
        for (size_t i = text.starts_with("\xEF\xBB\xBF") ? 3 : 0; i < text.size(); ++i) {
            const char c = text[i];
            if (c == '\r') {
                if (i + 1 == text.size() || text[i + 1] != '\n') s_ += '\n';
                continue;
            }
            s_ += c;
            if ((c >= 0 && c < 32 && c != '\n' && c != '\t') || c == 127) at_ = s_.size() - 1, fail("special characters are not allowed");
        }
    }

    Json documents() {
        Json out = Json::array();
        for (;;) {
            bool directives = false;
            next_content();
            while (peek() == '%' && column() == 0) at_ = line_end(), directives = true, next_content();
            if (end()) {
                if (directives) fail("expected '---' here");
                return out;
            }
            if (marker("...")) { at_ += 3, rest_of_line(); continue; }
            anchors_.clear();
            const bool open = marker("---");
            if (open) at_ += 3;
            else if (directives) fail("expected '---' here");
            out.push_back(node(-1, !open, false, 0));
            next_content();
            if (!end() && !marker("---") && !marker("...")) fail("expected the end of the document here");
        }
    }

private:
    [[noreturn]] void fail(const std::string& why) const { throw YamlError(std::format("line {}, column {}: {}", std::count(s_.begin(), s_.begin() + long(std::min(at_, s_.size())), '\n') + 1, column() + 1, why)); }
    char peek(size_t n = 0) const { return at_ + n < s_.size() ? s_[at_ + n] : '\0'; }
    bool end() const { return at_ >= s_.size(); }
    static bool gap(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\0'; }
    size_t line_end() const { return std::min(s_.find('\n', at_), s_.size()); }
    int column() const {
        const size_t start = at_ == 0 ? std::string::npos : s_.rfind('\n', at_ - 1);
        return int(at_ - (start == std::string::npos ? 0 : start + 1));
    }
    bool marker(const char* what) const { return s_.compare(at_, 3, what) == 0 && gap(peek(3)) && column() == 0; }
    void blanks() { while (peek() == ' ' || peek() == '\t') ++at_; }
    void rest_of_line() {  // nothing but a comment may follow
        const size_t from = at_;
        blanks();
        if (peek() == '#' && at_ > from) at_ = line_end();
        if (!end() && peek() != '\n') fail("unexpected text here");
    }
    bool next_content() {  // past blanks, comments and line ends; true when it left the line
        bool left = at_ == 0;
        for (;;) {
            const size_t from = at_;
            blanks();
            if (peek() == '#' && (at_ > from || from == 0 || s_[from - 1] == '\n' || gap(s_[from - 1]))) at_ = line_end();
            if (peek() != '\n') {
                if (left && s_.find('\t', from) < at_ && !end()) fail("tabs cannot be used to indent");
                return left;
            }
            ++at_, left = true;
        }
    }
    void count(const Json& v) {
        if (++values_ > most_values) fail("there is too much in this document");
        if (v.is_structured()) for (const Json& x : v) count(x);
    }

    struct Marks { std::string anchor, tag; bool any() const { return !anchor.empty() || !tag.empty(); } };
    std::string word() {
        const size_t from = at_;
        while (!gap(peek()) && !std::string(",[]{}").contains(peek())) ++at_;
        return s_.substr(from, at_ - from);
    }
    void marks(Marks& m) {
        for (;; blanks()) {
            if (peek() == '&' && m.anchor.empty()) {
                ++at_;
                if ((m.anchor = word()).empty()) fail("an anchor needs a name");
            } else if (peek() == '!' && m.tag.empty()) {
                const size_t from = at_;
                m.tag = peek(1) == '<' ? s_.substr(at_, std::min(s_.find('>', at_), s_.size() - 1) - at_ + 1) : word();
                at_ = from + m.tag.size();
                const std::string plain = m.tag.starts_with("!<tag:yaml.org,2002:") ? "!!" + m.tag.substr(20, m.tag.size() - 21) : m.tag;
                if (m.tag != "!" && !one_of(plain, {"!!str", "!!int", "!!float", "!!bool", "!!null", "!!map", "!!seq", "!!timestamp"})) at_ = from, fail("the tag '" + m.tag + "' is not supported");
                m.tag = plain;
            } else return;
        }
    }
    Json marked(Json v, const Marks& m) {
        count(v);
        if (!m.tag.empty() && m.tag != "!" && (m.tag == "!!map" ? !v.is_object() : m.tag == "!!seq" ? !v.is_array() : v.is_structured())) fail("the tag '" + m.tag + "' does not fit what follows");
        if (!m.anchor.empty()) anchors_[m.anchor] = v;
        return v;
    }
    Json meaning(const std::string& text, bool plain, const std::string& tag) {
        if (tag == "!!str" || tag == "!!timestamp" || (!plain && tag.empty())) return text;
        const Tag found = tag_of(text);
        if (tag == "!!null") return nullptr;
        if ((tag == "!!int" && found != Tag::Integer) || (tag == "!!bool" && found != Tag::Boolean) || (tag == "!!float" && found != Tag::Float && found != Tag::Integer)) fail("'" + text + "' does not fit the tag '" + tag + "'");
        switch (found) {
            case Tag::Null: return nullptr;
            case Tag::Boolean: return one_of(text, {"yes", "Yes", "YES", "true", "True", "TRUE", "on", "On", "ON"});
            case Tag::Integer: case Tag::Float: {
                const Json n = number_of(text, found);
                return tag == "!!float" && n.is_number() ? Json(n.get<double>()) : n;
            }
            default: return text;
        }
    }
    static std::string key_text(const Json& v) { return v.is_string() ? v.get<std::string>() : v.is_number_float() ? python_float(v) : v.dump(); }
    Json alias() {
        const size_t from = at_++;
        const std::string name = word();
        const auto it = anchors_.find(name);
        if (it == anchors_.end()) at_ = from, fail("nothing is called '" + name + "' above");
        count(it->second);
        return it->second;
    }
    void add(Json& map, const Json& key, Json value) {
        if (key.is_structured()) fail("a list or a map cannot be a key");
        if (merging_) {
            merging_ = false;
            const auto merge = [&](const Json& from) {
                if (!from.is_object()) fail("'<<' needs a map or a list of maps");
                for (const auto& [k, v] : from.items())
                    if (!map.contains(k)) map[k] = v;
            };
            if (value.is_array()) for (const Json& x : value) merge(x);
            else merge(value);
            return;
        }
        map[key_text(key)] = std::move(value);
    }

    // parent: the indentation of what this belongs to. block: a list or map may start here on this line.
    // under_key: this is the value of a map, whose lists may be indented no further than itself.
    Json node(int parent, bool block, bool under_key, int depth) {
        if (depth > most_depth) fail("this is nested too deeply");
        Marks m;
        bool left = next_content();
        const auto outside = [&] {
            if (end() || marker("---") || marker("...")) return true;
            if (!left || column() > parent) return false;
            return !(under_key && column() == parent && peek() == '-' && gap(peek(1)));
        };
        if (outside()) return marked(nullptr, m);
        const size_t before = at_;
        marks(m);
        bool own = m.any();  // marks on this line, which belong to a first key if there is one
        if (m.any() && next_content()) {
            left = true, own = false;
            if (outside()) return marked(m.tag == "!!str" ? Json("") : Json(), m);
        }
        const bool may = block || left;
        const char c = peek();
        if (c == '-' && gap(peek(1))) {
            if (!may || own) fail("a list cannot start here");
            return marked(list(depth), m);
        }
        if (may && ((c == '?' && gap(peek(1))) || is_key())) {
            if (own) at_ = before, m = {};
            return marked(map(depth), m);
        }
        if (c == '|' || c == '>') return marked(meaning(block_text(parent), false, m.tag), m);
        if (c == '*') {
            Json v = alias();
            rest_of_line();
            return v;
        }
        Json v;
        if (c == '[' || c == '{') v = flow(depth + 1);
        else {
            const bool quoted = c == '"' || c == '\'';
            const std::string text = quoted ? quoted_text() : plain_text(parent, false);
            v = meaning(text, !quoted, m.tag);
        }
        blanks();
        if (peek() == ':' && gap(peek(1))) fail("a key is not allowed here");
        if (at_ > 0 && !gap(s_[at_ - 1]) && peek() == '#') fail("unexpected '#'");
        if (peek() != '#' && !end() && peek() != '\n') fail("unexpected text here");
        return marked(std::move(v), m);
    }

    bool is_key() {  // "word:", "'word':" or "*name :" on this line
        const size_t from = at_;
        const size_t stop = line_end();
        bool found = false;
        try {
            Marks m;
            marks(m);
            const char c = peek();
            if (c == '*') ++at_, word();
            else if (c == '"' || c == '\'') quoted_text();
            else if (c == '[' || c == '{' || c == '|' || c == '>' || c == '#') at_ = stop;
            else skip_plain(false);
            blanks();
            found = at_ <= stop && peek() == ':' && gap(peek(1));
        } catch (const YamlError&) {}
        at_ = from;
        return found;
    }

    Json list(int depth) {
        Json out = Json::array();
        const int indent = column();
        while (!end() && column() == indent && peek() == '-' && gap(peek(1)) && !marker("---")) {
            ++at_;
            out.push_back(node(indent, true, false, depth + 1));
            next_content();
        }
        if (!end() && column() > indent) fail("this line is indented too far");
        return out;
    }

    Json map(int depth) {
        Json out = Json::object();
        const int indent = column();
        while (!end() && column() == indent && !marker("---") && !marker("...")) {
            Json key, value;
            merging_ = false;
            bool merge = false;
            if (peek() == '?' && gap(peek(1))) {
                ++at_;
                key = node(indent, true, false, depth + 1);
                next_content();
                if (column() == indent && peek() == ':' && gap(peek(1))) ++at_, value = node(indent, true, false, depth + 1);
            } else {
                if (peek() == '-' && gap(peek(1))) fail("expected a key, not a list");
                if (!is_key()) fail("expected a key followed by ':'");
                Marks m;
                marks(m);
                if (peek() == '*') key = alias();
                else {
                    const bool quoted = peek() == '"' || peek() == '\'';
                    const size_t from = at_;
                    std::string text;
                    if (quoted) text = quoted_text();
                    else skip_plain(false), text = s_.substr(from, at_ - from);
                    merge = !quoted && text == "<<";
                    key = marked(meaning(text, !quoted, m.tag), m);
                }
                blanks();
                ++at_;
                value = node(indent, false, true, depth + 1);
            }
            merging_ = merge;
            add(out, key, std::move(value));
            next_content();
        }
        if (!end() && column() > indent) fail("this line is indented too far");
        return out;
    }

    // Past one line of a plain word, without the blanks behind it.
    void skip_plain(bool inside, bool word_start = true) {
        const char c = peek();
        const auto closes = [&](char x) { return inside && (x == ',' || x == '[' || x == ']' || x == '{' || x == '}'); };
        if (word_start && std::string(",[]{}#&*!|>'\"%@`").contains(c) && c) fail(std::format("a value cannot start with '{}'", c));
        if (word_start && (c == '-' || c == '?' || c == ':') && (gap(peek(1)) || (c != '-' && closes(peek(1))))) fail(std::format("unexpected '{}'", c));
        size_t last = at_;
        while (!end() && peek() != '\n') {
            const char x = peek();
            if (closes(x) || (x == ':' && (gap(peek(1)) || closes(peek(1)))) || (x == '#' && at_ && (s_[at_ - 1] == ' ' || s_[at_ - 1] == '\t'))) break;
            ++at_;
            if (x != ' ' && x != '\t') last = at_;
        }
        at_ = last;
    }

    std::string plain_text(int parent, bool inside) {
        std::string out;
        for (bool first = true;; first = false) {
            const size_t from = at_;
            skip_plain(inside, first);
            out += s_.substr(from, at_ - from);
            // Does the next line go on with it?
            const size_t stop = at_;
            blanks();
            size_t breaks = 0;
            if (peek() == '\n') {
                while (peek() == '\n') {
                    ++at_, ++breaks;
                    while (peek() == ' ') ++at_;
                }
                const bool more = !end() && peek() != '#' && peek() != '\t' && (inside || column() > parent) && !marker("---") && !marker("...") &&
                                  !(inside && std::string(",[]{}").contains(peek())) && !(peek() == ':' && (gap(peek(1)) || inside));
                if (more) {
                    out += breaks > 1 ? std::string(breaks - 1, '\n') : " ";
                    if (!inside && is_key()) at_ = stop, fail("a key is not allowed here");
                    continue;
                }
            }
            at_ = stop;
            return out;
        }
    }

    std::string quoted_text() {
        const char quote = peek();
        const size_t from = at_++;
        std::string out;
        for (;;) {
            if (end()) at_ = from, fail("this quote is never closed");
            const char c = peek();
            if (c == quote) {
                if (quote == '\'' && peek(1) == '\'') { out += '\'', at_ += 2; continue; }
                ++at_;
                return out;
            }
            if (c == ' ' || c == '\t' || c == '\n') {  // line ends fold into a space, and take the blanks around them along
                const size_t start = at_;
                blanks();
                if (peek() != '\n') { out += s_.substr(start, at_ - start); continue; }
                size_t breaks = 0;
                while (peek() == '\n') {
                    ++at_, ++breaks;
                    if (marker("---") || marker("...")) fail("the document ends inside this quote");
                    blanks();
                }
                out += breaks > 1 ? std::string(breaks - 1, '\n') : " ";
                continue;
            }
            if (quote == '"' && c == '\\') { escape(out); continue; }
            out += c, ++at_;
        }
    }
    void escape(std::string& out) {
        static const std::map<char, char32_t> all{{'0', 0}, {'a', 7}, {'b', 8}, {'t', 9}, {'\t', 9}, {'n', 10}, {'v', 11}, {'f', 12}, {'r', 13}, {'e', 27}, {' ', ' '}, {'"', '"'}, {'\\', '\\'}, {'/', '/'}, {'N', 0x85}, {'_', 0xA0}, {'L', 0x2028}, {'P', 0x2029}};
        const char c = peek(1);
        if (c == '\n') {
            at_ += 2, blanks();
            while (peek() == '\n') out += '\n', ++at_, blanks();
            return;
        }
        if (const size_t n = c == 'x' ? 2 : c == 'u' ? 4 : c == 'U' ? 8 : 0; n) {
            char32_t code = 0;
            const std::string hex = s_.substr(at_ + 2, n);
            unsigned value = 0;
            const auto [stop, wrong] = std::from_chars(hex.data(), hex.data() + hex.size(), value, 16);
            code = value;
            if (hex.size() != n || wrong != std::errc() || stop != hex.data() + n || code > 0x10FFFF) fail(std::format("'\\{}' needs {} hexadecimal digits", c, n));
            at_ += 2 + n;
            if (code >= 0xD800 && code < 0xDC00 && peek() == '\\' && peek(1) == 'u') {  // two halves, as JSON writes them
                const std::string low = s_.substr(at_ + 2, 4);
                unsigned half = 0;
                std::from_chars(low.data(), low.data() + low.size(), half, 16);
                if (half >= 0xDC00 && half < 0xE000) code = 0x10000 + ((code - 0xD800) << 10) + (half - 0xDC00), at_ += 6;
            }
            if (code >= 0xD800 && code < 0xE000) fail("this is half a character");
            return put_utf8(out, code);
        }
        const auto it = all.find(c);
        if (it == all.end()) fail(c > 32 ? std::format("unknown escape '\\{}'", c) : "unknown escape");
        put_utf8(out, it->second), at_ += 2;
    }

    std::string block_text(int parent) {
        const bool fold = peek() == '>';
        char keep = 0;
        int indent = 0;
        ++at_;
        for (int i = 0; i < 2; ++i)
            if (peek() == '+' || peek() == '-') keep = peek(), ++at_;
            else if (digit(peek())) {
                if (peek() == '0') fail("an indentation of 0 is not possible");
                indent = peek() - '0', ++at_;
            }
        rest_of_line();
        if (!end()) ++at_;
        const int least = std::max(parent + 1, 1);
        if (indent) indent += least - 1;
        else {  // as far as its first line with text
            size_t look = at_;
            int widest = 0;
            for (;;) {
                size_t x = look;
                while (x < s_.size() && s_[x] == ' ') ++x;
                widest = std::max(widest, int(x - look));
                if (x >= s_.size() || s_[x] != '\n') break;
                look = x + 1;
            }
            indent = std::max(least, widest);
        }
        std::string out, breaks;
        bool first = true, was_far = false;  // lines indented further are not folded
        while (!end()) {
            const size_t start = at_;
            int have = 0;
            while (have < indent && peek() == ' ') ++at_, ++have;
            if (peek() == '\n') { breaks += '\n', ++at_; continue; }
            if (end() || have < indent) { at_ = end() ? at_ : start; break; }
            const size_t stop = line_end();
            const bool far = peek() == ' ' || peek() == '\t';
            if (first) out += breaks;
            else if (fold && !far && !was_far) out += breaks.size() == 1 ? " " : breaks.substr(1);
            else out += breaks;
            out += s_.substr(at_, stop - at_);
            first = false, was_far = far;
            at_ = stop, breaks.clear();
            if (!end()) breaks = "\n", ++at_;
        }
        if (keep == '+') out += breaks;
        else if (keep != '-' && !first && !breaks.empty()) out += '\n';
        return out;
    }

    Json flow(int depth) {
        if (depth > most_depth) fail("this is nested too deeply");
        const size_t from = at_;
        const bool is_map = peek() == '{';
        const char close = is_map ? '}' : ']';
        Json out = is_map ? Json::object() : Json::array();
        ++at_;
        const auto inside = [&] {
            next_content();
            if (end() || marker("---") || marker("...")) at_ = from, fail(std::format("this '{}' is never closed", is_map ? '{' : '['));
        };
        for (;;) {
            inside();
            if (peek() == close) { ++at_; return out; }
            if (peek() == ',') fail("unexpected ','");
            const bool asked = peek() == '?' && gap(peek(1));
            if (asked) ++at_, inside();
            bool plain = false;
            Json key = peek() == ':' && gap(peek(1)) ? Json() : flow_value(depth, plain);
            const bool merge = plain && key == "<<";
            inside();
            if (peek() == ':') {
                ++at_, inside();
                bool ignored;
                Json value = peek() == ',' || peek() == close ? Json() : flow_value(depth, ignored);
                Json one = Json::object();
                Json& to = is_map ? out : one;
                merging_ = merge;
                add(to, key, std::move(value));
                if (!is_map) out.push_back(one);
            } else if (is_map || asked) {
                Json one = Json::object();
                add(is_map ? out : one, key, nullptr);
                if (!is_map) out.push_back(one);
            } else out.push_back(std::move(key));
            inside();
            if (peek() == ',') ++at_;
            else if (peek() != close) fail(std::format("expected ',' or '{}' here", close));
        }
    }
    Json flow_value(int depth, bool& plain) {
        plain = false;
        Marks m;
        marks(m);
        if (m.any()) next_content();
        const char c = peek();
        if (c == '*') return alias();
        if (c == '[' || c == '{') return marked(flow(depth + 1), m);
        if (c == '"' || c == '\'') return marked(meaning(quoted_text(), false, m.tag), m);
        if (m.any() && (c == ',' || c == ']' || c == '}')) return marked(m.tag == "!!str" ? Json("") : Json(), m);
        plain = true;
        return marked(meaning(plain_text(-1, true), true, m.tag), m);
    }

    std::string s_;
    size_t at_ = 0, values_ = 0;
    bool merging_ = false;  // the pair being added is "<<: *other"
    std::map<std::string, Json> anchors_;
};

// --- writing, step by step as PyYAML's emitter does it ---

class Emitter {
public:
    explicit Emitter(bool sorted) : sorted_(sorted) {}
    std::string document(const Json& v) {
        node(v, true, false, false);
        if (column_) line_break();
        if (open_) out_ += "...\n";
        return out_;
    }

private:
    static constexpr int width = 80;
    static constexpr int none = -1;

    void raw(const std::string& s) { out_ += s, column_ += int(s.size()); }
    void put(const std::u32string& s, size_t from, size_t to) {
        for (size_t i = from; i < to; ++i) put_utf8(out_, s[i]);
        column_ += int(to - from);
    }
    void indicator(const std::string& s, bool need_space, bool space = false, bool indention = false) {
        raw(space_ || !need_space ? s : " " + s);
        space_ = space, indention_ = indention_ && indention;
        open_ = false;
    }
    void line_break() { out_ += '\n', space_ = indention_ = true, column_ = 0; }
    void indent() {
        const int to = std::max(indent_, 0);
        if (!indention_ || column_ > to || (column_ == to && !space_)) line_break();
        if (column_ < to) space_ = true, raw(std::string(size_t(to - column_), ' '));
    }

    struct Look { bool empty = false, multiline = false, plain = true, single = true; };
    static Look look_at(const std::u32string& s) {
        if (s.empty()) return {.empty = true};
        bool indicators = s.starts_with(U"---") || s.starts_with(U"..."), breaks = false, special = false, edge = false, break_space = false, space_break = false, was_space = false, was_break = false;
        const auto white = [](char32_t c) { return c == 0 || c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 0x85 || c == 0x2028 || c == 0x2029; };
        const auto line = [](char32_t c) { return c == '\n' || c == 0x85 || c == 0x2028 || c == 0x2029; };
        for (size_t i = 0; i < s.size(); ++i) {
            const char32_t c = s[i];
            const bool before = i == 0 || white(s[i - 1]), after = i + 1 >= s.size() || white(s[i + 1]);
            if (i == 0) indicators |= std::u32string(U"#,[]{}&*!|>'\"%@`").contains(c) || ((c == '?' || c == ':' || c == '-') && after);
            else indicators |= (c == ':' && after) || (c == '#' && before);
            breaks |= line(c);
            special |= !(c == '\n' || (c >= 0x20 && c <= 0x7E));
            if (c == ' ') {
                edge |= i == 0 || i + 1 == s.size();
                break_space |= was_break;
                was_space = true, was_break = false;
            } else if (line(c)) {
                edge |= i == 0 || i + 1 == s.size();
                space_break |= was_space;
                was_space = false, was_break = true;
            } else was_space = was_break = false;
        }
        return {.empty = false, .multiline = breaks, .plain = !(edge || break_space || space_break || special || breaks || indicators), .single = !(break_space || space_break || special)};
    }

    void text(const std::string& s, bool as_text, bool root, bool key) {
        const std::u32string u = characters(s);
        const Look look = look_at(u);
        const int before = indent_;
        indent_ = indent_ == none ? 2 : indent_ + 2;
        if ((!as_text || tag_of(s) == Tag::Text) && !(key && (look.empty || look.multiline)) && look.plain) plain(u, !key, root);
        else if (look.single && !(key && look.multiline)) single(u, !key);
        else twice(u, !key);
        indent_ = before;
    }
    void plain(const std::u32string& s, bool split, bool root) {
        open_ = open_ || root;
        if (s.empty()) return;
        if (!space_) raw(" ");
        space_ = indention_ = false;
        bool spaces = false;
        for (size_t start = 0, end = 0; end <= s.size(); ++end) {
            const bool space = end < s.size() && s[end] == ' ';
            if (spaces && !space) {
                if (start + 1 == end && column_ > width && split) indent(), space_ = indention_ = false;
                else put(s, start, end);
                start = end;
            } else if (!spaces && (space || end == s.size())) put(s, start, end), start = end;
            spaces = space;
        }
    }
    void single(const std::u32string& s, bool split) {
        indicator("'", true);
        bool spaces = false, breaks = false;
        for (size_t start = 0, end = 0; end <= s.size(); ++end) {
            const bool stop = end == s.size(), space = !stop && s[end] == ' ', line = !stop && s[end] == '\n', quote = !stop && s[end] == '\'';
            if (spaces) {
                if (!space) {
                    if (start + 1 == end && column_ > width && split && start != 0 && !stop) indent();
                    else put(s, start, end);
                    start = end;
                }
            } else if (breaks) {
                if (!line) {
                    line_break();
                    for (size_t i = start; i < end; ++i) line_break();
                    indent();
                    start = end;
                }
            } else if (stop || space || line || quote) put(s, start, end), start = end;
            if (quote) raw("''"), start = end + 1;
            spaces = space, breaks = line;
        }
        indicator("'", false);
    }
    void twice(const std::u32string& s, bool split) {
        static const std::map<char32_t, const char*> names{{0, "\\0"}, {7, "\\a"}, {8, "\\b"}, {9, "\\t"}, {10, "\\n"}, {11, "\\v"}, {12, "\\f"}, {13, "\\r"}, {27, "\\e"}, {'"', "\\\""}, {'\\', "\\\\"}, {0x85, "\\N"}, {0xA0, "\\_"}, {0x2028, "\\L"}, {0x2029, "\\P"}};
        indicator("\"", true);
        for (size_t start = 0, end = 0; end <= s.size(); ++end) {
            const bool stop = end == s.size();
            const char32_t c = stop ? 0 : s[end];
            if (stop || c == '"' || c == '\\' || c < 0x20 || c > 0x7E) {
                if (start < end) put(s, start, end), start = end;
                if (!stop) {
                    const auto name = names.find(c);
                    raw(name != names.end() ? name->second : c <= 0xFF ? std::format("\\x{:02X}", unsigned(c)) : c <= 0xFFFF ? std::format("\\u{:04X}", unsigned(c)) : std::format("\\U{:08X}", unsigned(c)));
                    start = end + 1;
                }
            }
            if (end > 0 && end + 1 < s.size() && (c == ' ' || start >= end) && column_ + (int(end) - int(start)) > width && split) {
                if (start < end) put(s, start, end), start = end;
                raw("\\");
                indent(), space_ = indention_ = false;
                if (s[start] == ' ') raw("\\");
            }
        }
        indicator("\"", false);
    }

    void node(const Json& v, bool root, bool under_key, bool key) {
        if (v.is_object() && !v.empty()) return map(v);
        if (v.is_array() && !v.empty()) return list(v, under_key);
        if (v.is_structured()) return indicator(v.is_array() ? "[" : "{", true, true), indicator(v.is_array() ? "]" : "}", false);
        if (v.is_string()) return text(v, true, root, key);
        std::string s = v.is_number_float() ? python_float(v) : v.dump();
        if (v.is_number_float() && !s.contains('.'))
            if (const auto e = s.find('e'); e != std::string::npos) s.insert(e, ".0");
        if (v.is_number_float() && !std::isfinite(v.get<double>())) s = std::isnan(v.get<double>()) ? ".nan" : v.get<double>() > 0 ? ".inf" : "-.inf";
        text(s, false, root, key);
    }
    void list(const Json& v, bool under_key) {
        const int before = indent_;
        if (indent_ == none) indent_ = 0;
        else if (!(under_key && !indention_)) indent_ += 2;
        for (const Json& x : v) {
            indent();
            indicator("-", true, false, true);
            node(x, false, false, false);
        }
        indent_ = before;
    }
    void map(const Json& v) {
        const int before = indent_;
        indent_ = indent_ == none ? 0 : indent_ + 2;
        std::vector<std::pair<std::string, const Json*>> items;
        for (const auto& [k, x] : v.items()) items.push_back({k, &x});
        if (sorted_) std::ranges::sort(items);
        for (const auto& [k, x] : items) {
            indent();
            const std::u32string u = characters(k);
            const Look look = look_at(u);
            if (u.size() + 5 < 128 && !look.empty && !look.multiline) {
                node(k, false, false, true);
                indicator(":", false);
                node(*x, false, true, false);
            } else {
                indicator("?", true, false, true);
                node(k, false, true, false);
                indent();
                indicator(":", true, false, true);
                node(*x, false, true, false);
            }
        }
        indent_ = before;
    }

    std::string out_;
    const bool sorted_;
    int column_ = 0, indent_ = none;
    bool space_ = true, indention_ = true, open_ = false;
};

}  // namespace

Json parse_yaml_all(const std::string& text) { return Reader(text).documents(); }

Json parse_yaml(const std::string& text) {
    Json all = parse_yaml_all(text);
    if (all.size() > 1) throw YamlError("Expected a single document, but found more.");
    return all.empty() ? Json() : all[0];
}

std::string to_yaml(const Json& value, bool sorted) { return Emitter(sorted).document(value); }

std::string python_float(double v) {
    if (!std::isfinite(v)) return std::isnan(v) ? "nan" : v > 0 ? "inf" : "-inf";
    char digits[40];
    const auto end = std::to_chars(digits, digits + sizeof digits, v, std::chars_format::scientific).ptr;
    const std::string s(digits, end);
    const int exponent = std::stoi(s.substr(s.find('e') + 1));
    if (exponent < -4 || exponent >= 16) return s;
    char fixed[60];
    std::string out(fixed, std::to_chars(fixed, fixed + sizeof fixed, v, std::chars_format::fixed).ptr);
    return out.contains('.') ? out : out + ".0";
}

}  // namespace nbx
