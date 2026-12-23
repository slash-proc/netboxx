// The filters and tests that come with Jinja 3.1.
#include <algorithm>
#include <cmath>
#include <format>
#include <random>
#include <regex>

#include "extras/jinja.hpp"

namespace nbx::jinja {
namespace {
using namespace py;
using Names = std::vector<const char*>;

std::string soft(const Value& v) { return v.text() ? v.as_text() : str(v); }
Value like(const Value& v, std::string s) { return Value(std::move(s), v.safe()); }  // ready-made HTML stays that
Value method(Engine& e, const Value& v, const char* name, Args a) {
    const Value s = v.text() ? v : Value(str(v));
    return e.call(*attribute(s, name), a);
}
[[noreturn]] void misuse(const std::string& message) { throw Error("FilterArgumentError", message, 0, true); }
std::int64_t small(const Value& v) {
    if (!v.integer()) fail("TypeError", "'" + short_name(v) + "' object cannot be interpreted as an integer");
    const Int n = v.as_int(), most = Int(1) << 40;
    return std::int64_t(std::clamp(n, -most, most));
}
Value folded(const Value& v) { return v.text() ? Value(lower(v.as_text())) : v; }

struct Path {  // "a.0.b": what "attribute" means in filters
    Engine& e;
    Values parts;
    Value fallback;
    bool fold = false;
    Path(Engine& e, const Value& attribute, bool fold = false, Value fallback = {}) : e(e), fallback(std::move(fallback)), fold(fold) {
        if (attribute.none()) return;
        if (!attribute.text()) { parts.push_back(attribute); return; }
        const std::string& s = attribute.as_text();
        for (size_t at = 0;;) {
            const auto dot = s.find('.', at);
            const std::string part = s.substr(at, dot == std::string::npos ? dot : dot - at);
            parts.push_back(!part.empty() && part.size() < 10 && part.find_first_not_of("0123456789") == std::string::npos ? Value(std::stoi(part)) : Value(part));
            if (dot == std::string::npos) break;
            at = dot + 1;
        }
    }
    Value operator()(Value v) const {
        for (const Value& p : parts) {
            v = e.item(v, p);
            if (!fallback.none() && v.missing()) v = fallback;
        }
        return fold ? folded(v) : v;
    }
};

std::vector<std::pair<Value, Value>> sorted(std::vector<std::pair<Value, Value>> all, bool reverse) {  // by .first; equal ones keep their order
    const auto before = [](const auto& a, const auto& b) { step(); return less(a.first, b.first); };
    if (reverse) std::ranges::reverse(all);
    std::ranges::stable_sort(all, before);
    if (reverse) std::ranges::reverse(all);
    return all;
}
Values seconds(const std::vector<std::pair<Value, Value>>& all) {
    Values out;
    for (const auto& p : all) out.push_back(p.second);
    return out;
}

// --- Numbers ---

Value abs_(Engine&, const Value& v, Args&) {
    if (v.missing()) v.missing()->fail();
    if (!v.number()) fail("TypeError", "bad operand type for abs(): '" + short_name(v) + "'");
    if (v.floating()) return std::fabs(v.as_double());
    return compare(v, Value(0)) < 0 ? negative(v) : v.boolean() ? Value(v.as_int()) : v;
}
Value int_(Engine&, const Value& v, Args& a) {
    const Bound b = bind(a, "do_int", {"default", "base"});
    const auto usual = [](const Error& e) { return e.type == "TypeError" || e.type == "ValueError"; };
    try {
        return v.text() ? to_int(v, int(small(b.get(1, 10))), true) : to_int(v);
    } catch (const Error& e) { if (!usual(e)) throw; }
    try {
        return to_int(Value(to_float(v)));
    } catch (const Error& e) { if (!usual(e) && e.type != "OverflowError") throw; }
    return b.get(0, 0);
}
Value float_(Engine&, const Value& v, Args& a) {
    const Bound b = bind(a, "do_float", {"default"});
    try { return to_float(v); } catch (const Error& e) { if (e.type != "TypeError" && e.type != "ValueError") throw; }
    return b.get(0, 0.0);
}
Value round_(Engine&, const Value& v, Args& a) {
    const Bound b = bind(a, "do_round", {"precision", "method"});
    const std::string how = b.has(1) ? str(b.get(1)) : "common";
    if (how != "common" && how != "ceil" && how != "floor") misuse("method must be common, ceil or floor");
    const int places = int(std::clamp<std::int64_t>(small(b.get(0, 0)), -400, 400));
    if (how == "common") return rounded(v, places);
    const double by = std::pow(10.0, places), x = to_float(v) * by;
    return (how == "ceil" ? std::ceil(x) : std::floor(x)) / by;
}
Value filesize_(Engine&, const Value& v, Args& a) {
    const bool binary = truth(bind(a, "do_filesizeformat", {"binary"}).get(0, false));
    const double n = to_float(v), base = binary ? 1024 : 1000;
    if (n == 1) return "1 Byte";
    if (n < base) return int_text(to_int(Value(n))) + " Bytes";
    double unit = base;
    const std::string letters = binary ? "KMGTPEZY" : "kMGTPEZY";
    size_t i = 0;
    for (unit *= base; i < 7 && n >= unit; ++i) unit *= base;
    return std::format("{:.1f} {}{}", base * n / unit, letters[i], binary ? "iB" : "B");
}
Value sum_(Engine& e, const Value& v, Args& a) {
    const Bound b = bind(a, "sync_do_sum", {"attribute", "start"});
    const Path get(e, b.get(0));
    Value all = b.get(1, 0);
    for (const Value& x : iterate(v)) step(), all = binary("+", all, get(x));
    return all;
}

// --- Text ---

Value upper_(Engine&, const Value& v, Args& a) { return bind(a, "do_upper", {}), like(v, upper(soft(v))); }
Value lower_(Engine&, const Value& v, Args& a) { return bind(a, "do_lower", {}), like(v, lower(soft(v))); }
Value capitalize_(Engine&, const Value& v, Args& a) { return bind(a, "do_capitalize", {}), like(v, capitalized(soft(v))); }
Value title_(Engine&, const Value& v, Args& a) {
    bind(a, "do_title", {});
    std::string out;
    std::u32string word;
    const auto done = [&] {
        if (!word.empty()) out += upper(encode(word.substr(0, 1))) + lower(encode(word.substr(1)));
        word.clear();
    };
    bool between = false;
    for (const char32_t c : decode(soft(v))) {
        const bool b = is_space(c) || c == '-' || c == '(' || c == '{' || c == '[' || c == '<';
        if (b != between) done(), between = b;
        word += c;
    }
    done();
    return like(v, out);
}
Value center_(Engine& e, const Value& v, Args& a) { return method(e, v, "center", {{bind(a, "do_center", {"width"}).get(0, 80)}}); }
Value trim_(Engine& e, const Value& v, Args& a) { return method(e, v, "strip", {{bind(a, "do_trim", {"chars"}).get(0)}}); }
Value string_(Engine&, const Value& v, Args& a) { return bind(a, "soft_str", {}), like(v, soft(v)); }
Value safe_(Engine&, const Value& v, Args& a) { return bind(a, "do_mark_safe", {}), Value(soft(v), true); }
Value escape_(Engine&, const Value& v, Args& a) { return bind(a, "escape", {}), Value(escape(v), true); }
Value forceescape_(Engine&, const Value& v, Args& a) { return bind(a, "do_forceescape", {}), Value(escaped(soft(v)), true); }
Value replace_(Engine& e, const Value& v, Args& a) {
    const Bound b = bind(a, "do_replace", {"old", "new", "count"}, 2);
    const std::int64_t count = b.get(2).none() ? -1 : small(b.get(2));
    const Value from = b.get(0), to = b.get(1);
    if (!e.autoescape) return Value(replace(str(v), str(from), str(to), count));
    const bool html = v.safe() || from.safe() || to.safe();
    return Value(replace(html ? escape(v) : soft(v), soft(from), html ? escape(to) : soft(to), count), html);
}
Value format_(Engine&, const Value& v, Args& a) {
    if (!a.list.empty() && !a.named.empty()) misuse("can't handle positional and keyword arguments at the same time");
    const Value format = v.text() ? v : Value(str(v));
    if (a.named.empty()) return percent(format, tuple(a.list));
    std::vector<std::pair<Value, Value>> named;
    for (const auto& [k, x] : a.named) named.emplace_back(Value(k), x);
    return percent(format, dict(std::move(named)));
}
Value indent_(Engine&, const Value& v, Args& a) {
    const Bound b = bind(a, "do_indent", {"width", "first", "blank"});
    const Value width = b.get(0, 4), whole = v.text() ? v : binary("+", v, Value("\n"));
    std::string by;
    if (width.text()) by = width.as_text();
    else if (const auto n = small(width); n > 0) spend(size_t(n)), by.assign(size_t(n), ' ');
    std::string s = whole.as_text();
    if (v.text()) s += '\n';
    std::string out;
    bool start = true;
    for (const std::string& line : lines(s)) {
        spend(by.size() + line.size() + 1);
        if (!start) out += '\n';
        if (start ? truth(b.get(1, false)) : truth(b.get(2, false)) || !line.empty()) out += by;
        out += line, start = false;
    }
    return like(v, out);
}
Value truncate_(Engine&, const Value& v, Args& a) {
    const Bound b = bind(a, "do_truncate", {"length", "killwords", "end", "leeway"});
    const std::int64_t length = small(b.get(0, 255)), leeway = b.get(3).none() ? 5 : small(b.get(3));
    const Value end = b.get(2, "...");
    const std::int64_t tail = std::int64_t(characters(soft(end)));
    if (length < tail) fail("AssertionError", std::format("expected length >= {}, got {}", tail, length));
    if (leeway < 0) fail("AssertionError", std::format("expected leeway >= 0, got {}", leeway));
    const std::u32string s = decode(soft(v));
    if (std::int64_t(s.size()) <= length + leeway) return v;
    std::u32string cut = s.substr(0, size_t(length - tail));
    if (!truth(b.get(1, false))) if (const auto blank = cut.rfind(U' '); blank != std::u32string::npos) cut.resize(blank);
    return add_text(like(v, encode(cut)), end);
}
Value wordcount_(Engine&, const Value& v, Args& a) {
    bind(a, "do_wordcount", {});
    std::int64_t n = 0;
    bool in = false;
    for (const char32_t c : decode(soft(v))) { const bool w = is_word(c); n += w && !in, in = w; }
    return n;
}

// As Python's textwrap breaks lines.
bool blank(char32_t c) { return c == ' ' || (c >= 9 && c <= 13); }
std::vector<std::u32string> pieces(const std::u32string& s, bool hyphens) {
    const size_t n = s.size();
    const auto word = [&](size_t i) { return i < n && is_word(s[i]); };
    const auto letter = [&](size_t i) { return word(i) && !(s[i] >= '0' && s[i] <= '9'); };
    const auto punct = [&](size_t i) { return word(i) || (i < n && std::u32string_view(U"!\"'&.,?").contains(s[i])); };
    const auto dash = [&](size_t i) -> size_t {  // where one that joins two words ends
        size_t j = i;
        while (j < n && s[j] == '-') ++j;
        return i > 0 && punct(i - 1) && j - i >= 2 && word(j) ? j : 0;
    };
    std::vector<std::u32string> out;
    for (size_t i = 0, j; i < n; i = j) {
        j = i + 1;
        if (blank(s[i])) { while (j < n && blank(s[j])) ++j; }
        else if (!hyphens) { while (j < n && !blank(s[j])) ++j; }
        else if (const size_t end = dash(i)) j = end;
        else for (; j < n && !blank(s[j]); ++j) {
            const bool joins = s[j] == '-' && ((j >= 2 && letter(j - 2) && letter(j - 1)) || (j >= 3 && letter(j - 3) && s[j - 2] == '-' && punct(j - 1)));
            if (joins && letter(j + 1) && (letter(j + 2) || (j + 2 < n && s[j + 2] == '-' && letter(j + 3)))) { ++j; break; }
            if (s[j] == '-' && dash(j)) break;
        }
        out.push_back(s.substr(i, j - i));
    }
    return out;
}
Value wordwrap_(Engine& e, const Value& v, Args& a) {
    const Bound b = bind(a, "do_wordwrap", {"width", "break_long_words", "wrapstring", "break_on_hyphens"});
    const std::int64_t width = small(b.get(0, 79));
    const bool cut = truth(b.get(1, true)), hyphens = truth(b.get(3, true));
    const std::string newline = !b.get(2).none() ? soft(b.get(2)) : e.options ? e.options->newline : "\n";
    std::string out;
    bool first = true;
    for (const std::string& line : lines(soft(v))) {
        if (!first) out += newline;
        first = false;
        if (width <= 0) fail("ValueError", std::format("invalid width {} (must be > 0)", width));
        auto chunks = pieces(decode(line), hyphens);
        std::ranges::reverse(chunks);
        const auto empty = [](const std::u32string& s) { return std::ranges::all_of(s, [](char32_t c) { return is_space(c); }); };
        bool any = false;
        while (!chunks.empty()) {
            step();
            std::vector<std::u32string> now;
            size_t used = 0;
            if (any && empty(chunks.back())) chunks.pop_back();
            while (!chunks.empty() && used + chunks.back().size() <= size_t(width)) used += chunks.back().size(), now.push_back(std::move(chunks.back())), chunks.pop_back();
            if (!chunks.empty() && chunks.back().size() > size_t(width)) {
                std::u32string& chunk = chunks.back();
                const size_t left = size_t(width) - used;
                if (cut) {
                    size_t end = left;
                    if (hyphens && left > 0)
                        if (const auto h = chunk.rfind(U'-', left - 1); h != std::u32string::npos && h > 0 && chunk.find_first_not_of(U'-') < h) end = h + 1;
                    now.push_back(chunk.substr(0, end)), chunk.erase(0, end);
                } else if (now.empty()) now.push_back(std::move(chunk)), chunks.pop_back();
            }
            if (!now.empty() && empty(now.back())) now.pop_back();
            if (now.empty()) continue;
            if (any) out += newline;
            any = true;
            for (const auto& s : now) out += encode(s);
        }
    }
    return like(v, out);
}

std::string quote_url(const Value& v, bool query) {
    std::string out;
    for (const char ch : soft(v)) {
        const auto c = static_cast<unsigned char>(ch);
        if ((c < 128 && std::isalnum(c)) || c == '_' || c == '.' || c == '-' || c == '~' || (c == '/' && !query)) out += ch;
        else if (c == ' ' && query) out += '+';
        else out += std::format("%{:02X}", c);
    }
    return out;
}
Value urlencode_(Engine&, const Value& v, Args& a) {
    bind(a, "do_urlencode", {});
    if (v.text() || (!v.seq() && !v.dict())) return quote_url(v, false);
    Values pairs;
    if (Dict* d = v.dict()) for (const auto& [k, x] : d->items) pairs.push_back(tuple({k, x}));
    else pairs = iterate(v);
    std::string out;
    for (const Value& p : pairs) {
        const Values two = iterate(p);
        if (two.size() != 2) fail("ValueError", two.size() > 2 ? "too many values to unpack (expected 2)" : std::format("not enough values to unpack (expected 2, got {})", two.size()));
        out += (out.empty() ? "" : "&") + quote_url(two[0], true) + "=" + quote_url(two[1], true);
    }
    return out;
}

size_t count_of(const std::string& s, string_view what) {
    size_t n = 0;
    for (size_t at = 0; (at = s.find(what, at)) != std::string::npos; at += what.size()) ++n;
    return n;
}
std::string linked(const std::string& word, const std::optional<size_t>& most, const std::string& attributes, const std::vector<std::string>& schemes) {
    if (word.size() > 2000) return word;  // no address, and too much for the expressions below
    std::string head, middle = word, tail;
    for (bool more = true; more;) {
        more = false;
        for (const string_view s : {"(", "<", "&lt;"}) if (middle.starts_with(s)) head += s, middle.erase(0, s.size()), more = true;
    }
    for (bool more = true; more;) {
        more = false;
        for (const string_view s : {")", ">", ".", ",", "&gt;"}) if (middle.ends_with(s)) tail.insert(0, s), middle.resize(middle.size() - s.size()), more = true;
    }
    for (const auto& [open, close] : {std::pair<string_view, string_view>{"(", ")"}, {"<", ">"}, {"&lt;", "&gt;"}}) {
        const size_t opened = count_of(middle, open);
        if (opened <= count_of(middle, close)) continue;
        for (size_t i = std::min(opened, count_of(tail, close)); i > 0; --i) {
            const size_t end = tail.find(close) + close.size();
            middle += tail.substr(0, end), tail.erase(0, end);
        }
    }
    static const std::regex http(R"(^((https?://|www\.)(([\w%-]+\.)+)?([a-z]{2,63}|xn--[\w%]{2,59})|([\w%-]{2,63}\.)+(com|net|int|edu|gov|org|info|mil)|(https?://)((\d{1,3}(\.\d{1,3}){3})|(\[([\da-f]{0,4}:){2}([\da-f]{0,4}:?){1,6}\])))(:\d{1,5})?([/?#]\S*)?$)", std::regex::icase);
    static const std::regex mail(R"(^\S+@\w[\w.-]*\.\w+$)");
    const auto shown = [&](const std::string& s) { const auto c = decode(s); return most && c.size() > *most ? encode(c.substr(0, *most)) + "..." : s; };
    if (regex_fits(middle, http)) middle = "<a href=\"" + std::string(middle.starts_with("http://") || middle.starts_with("https://") ? "" : "https://") + middle + "\"" + attributes + ">" + shown(middle) + "</a>";
    else if (middle.starts_with("mailto:") && regex_fits(middle.substr(7), mail)) middle = "<a href=\"" + middle + "\">" + middle.substr(7) + "</a>";
    else if (middle.contains('@') && !middle.starts_with("www.") && !middle.starts_with('@') && !middle.contains(':') && regex_fits(middle, mail)) middle = "<a href=\"mailto:" + middle + "\">" + middle + "</a>";
    else for (const std::string& s : schemes) if (middle != s && middle.starts_with(s)) middle = "<a href=\"" + middle + "\"" + attributes + ">" + middle + "</a>";
    return head + middle + tail;
}
Value urlize_(Engine& e, const Value& v, Args& a) {
    const Bound b = bind(a, "do_urlize", {"trim_url_limit", "nofollow", "target", "rel", "extra_schemes"});
    std::set<std::string> rel{"noopener"};
    if (truth(b.get(1, false))) rel.insert("nofollow");
    if (truth(b.get(3))) { std::string word; for (const char c : soft(b.get(3)) + " ") { if (c != ' ') word += c; else if (!word.empty()) rel.insert(word), word.clear(); } }
    std::string all, attributes, out, word;
    for (const std::string& r : rel) all += (all.empty() ? "" : " ") + r;
    attributes = " rel=\"" + escaped(all) + "\"";
    if (truth(b.get(2))) attributes += " target=\"" + escape(b.get(2)) + "\"";
    std::vector<std::string> schemes;
    if (!b.get(4).none()) for (const Value& s : iterate(b.get(4))) {
        static const std::regex scheme(R"(^[\w.+-]{2,}:/{0,2}$)");
        if (soft(s).size() > 100 || !regex_fits(soft(s), scheme)) misuse(repr(s) + " is not a valid URI scheme prefix.");
        schemes.push_back(soft(s));
    }
    std::optional<size_t> most;
    if (!b.get(0).none()) most = size_t(std::max<std::int64_t>(0, small(b.get(0))));
    for (const char32_t c : decode(escape(v))) {
        if (!is_space(c)) { word += encode({c}); continue; }
        out += linked(word, most, attributes, schemes), word.clear(), step(20);
        out += encode({c});
    }
    return Value(out + linked(word, most, attributes, schemes), e.autoescape);
}
Value striptags_(Engine&, const Value& v, Args& a) {
    bind(a, "do_striptags", {});
    std::string s = soft(v);
    for (const auto& [open, close] : {std::pair<string_view, string_view>{"<!--", "-->"}, {"<", ">"}}) {
        std::string kept;
        size_t at = 0;
        for (size_t start; (start = s.find(open, at)) != std::string::npos;) {
            const auto end = s.find(close, start);
            if (end == std::string::npos) break;
            kept.append(s, at, start - at), at = end + close.size();
        }
        s = kept + s.substr(at);
    }
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        const auto end = s[i] == '&' ? s.find(';', i) : std::string::npos;
        if (end == std::string::npos || end - i > 10) { out += s[i]; continue; }
        static const std::map<std::string, std::string, std::less<>> known{{"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""}, {"apos", "'"}, {"nbsp", "\u00a0"}};
        const std::string name = s.substr(i + 1, end - i - 1);
        if (const auto it = known.find(name); it != known.end()) { out += it->second, i = end; continue; }
        const bool hex = name.starts_with("#x") || name.starts_with("#X");
        const std::string digits = name.starts_with('#') ? name.substr(hex ? 2 : 1) : "";
        const auto code = !digits.empty() && digits.find_first_not_of(hex ? "0123456789abcdefABCDEF" : "0123456789") == std::string::npos ? std::stoul(digits, nullptr, hex ? 16 : 10) : 0;
        if (code >= 32 && code < 0x110000 && (code < 0xD800 || code > 0xDFFF)) out += encode({char32_t(code)}), i = end;
        else out += s[i];
    }
    std::string tidy;  // blanks are drawn together before entities are read; those entities give are none
    bool gap = false;
    for (const char32_t c : decode(out)) {
        if (is_space(c) && c != 0xA0) { gap = !tidy.empty(); continue; }
        if (gap) tidy += ' ', gap = false;
        tidy += encode({c});
    }
    return tidy;
}
Value xmlattr_(Engine& e, const Value& v, Args& a) {
    const Bound b = bind(a, "do_xmlattr", {"autospace"});
    if (v.missing()) v.missing()->fail();
    if (!v.dict()) fail("AttributeError", "'" + short_name(v) + "' object has no attribute 'items'");
    std::string out;
    for (const auto& [k, x] : v.dict()->items) {
        if (x.none() || x.missing()) continue;
        if (soft(k).find_first_of(" \t\n\r\f\v/>=") != std::string::npos) fail("ValueError", "Invalid character in attribute name: " + repr(k));
        out += (out.empty() ? "" : " ") + escape(k) + "=\"" + escape(x) + "\"";
    }
    if (truth(b.get(0, true)) && !out.empty()) out.insert(0, " ");
    return Value(out, e.autoescape);
}
Value tojson_(Engine&, const Value& v, Args& a) {
    const Value indent = bind(a, "do_tojson", {"indent"}).get(0);
    std::string out;
    for (const char c : to_json(v, indent.none() ? -1 : int(std::clamp<std::int64_t>(small(indent), 0, 100)))) {
        if (c == '<') out += "\\u003c"; else if (c == '>') out += "\\u003e"; else if (c == '&') out += "\\u0026"; else if (c == '\'') out += "\\u0027"; else out += c;
    }
    return Value(out, true);
}
Value pprint_(Engine&, const Value& v, Args& a) { return bind(a, "do_pprint", {}), Value(pretty(v)); }

// --- Lists and dictionaries ---

Value attr_(Engine& e, const Value& v, Args& a) {
    const Value name = bind(a, "do_attr", {"name"}, 1).get(0);
    const std::string n = soft(name);
    if (v.missing() || n.starts_with('_') || (v.text() && n.starts_with("format")) || py::attribute(v, n)) return e.attribute(v, n);
    return Value(std::shared_ptr<const Missing>(new Missing{.kind = e.options ? e.options->undefined : Missing::Plain, .hint = {}, .name = n, .owner = type_text(v)}));
}
Value default_(Engine&, const Value& v, Args& a) {
    const Bound b = bind(a, "do_default", {"default_value", "boolean"});
    return v.missing() || (truth(b.get(1, false)) && !truth(v)) ? b.get(0, "") : v;
}
Value first_(Engine& e, const Value& v, Args& a) {
    bind(a, "sync_do_first", {});
    const Values all = iterate(v);
    return all.empty() ? e.undefined("No first item, sequence was empty.") : all.front();
}
Value last_(Engine& e, const Value& v, Args& a) {
    bind(a, "do_last", {});
    if (v.seq() && v.seq()->kind == Seq::Generator) fail("TypeError", "'generator' object is not reversible");
    const Values all = iterate(v);
    return all.empty() ? e.undefined("No last item, sequence was empty.") : all.back();
}
Value random_(Engine& e, const Value& v, Args& a) {
    bind(a, "do_random", {});
    const Values all = iterate(v);
    thread_local std::mt19937_64 chance{std::random_device{}()};
    return all.empty() ? e.undefined("No random item, sequence was empty.") : all[chance() % all.size()];
}
Value length_(Engine&, const Value& v, Args& a) { return bind(a, "len", {}), Value(length(v)); }
Value list_(Engine&, const Value& v, Args& a) { return bind(a, "sync_do_list", {}), list(iterate(v)); }
Value items_(Engine&, const Value& v, Args& a) {
    bind(a, "do_items", {});
    if (v.missing()) return generator({}, "do_items");
    if (!v.dict()) fail("TypeError", "Can only get item pairs from a mapping.");
    Values out;
    for (const auto& [k, x] : v.dict()->items) out.push_back(tuple({k, x}));
    return generator(std::move(out), "do_items");
}
Value join_(Engine& e, const Value& v, Args& a) {
    const Bound b = bind(a, "sync_do_join", {"d", "attribute"});
    const Path get(e, b.get(1));
    const Value between = b.get(0, "");
    Values parts;
    bool html = false;
    for (const Value& x : iterate(v)) {
        const Value p = get(x);
        parts.push_back(p.text() ? p : Value(str(p)));
        html |= p.safe();
    }
    if (!e.autoescape) {
        for (Value& p : parts) p = Value(p.as_text());
        return join(Value(str(between)), parts);
    }
    return join(between.safe() ? between : html ? Value(escape(between), true) : Value(soft(between)), parts);
}
Value reverse_(Engine&, const Value& v, Args& a) {
    bind(a, "do_reverse", {});
    if (v.text()) { std::u32string s = decode(v.as_text()); std::ranges::reverse(s); return like(v, encode(s)); }
    try {
        Values all = iterate(v);
        std::ranges::reverse(all);
        return generator(std::move(all), "do_reverse");
    } catch (const Error& e) { if (e.type != "TypeError") throw; }
    misuse("argument must be iterable");
}
Value sort_(Engine& e, const Value& v, Args& a) {
    const Bound b = bind(a, "do_sort", {"reverse", "case_sensitive", "attribute"});
    const bool fold = !truth(b.get(1, false));
    std::vector<Path> by;
    if (const Value of = b.get(2); of.text()) {
        const std::string all = of.as_text();
        for (size_t at = 0;;) {
            const auto comma = all.find(',', at);
            by.emplace_back(e, Value(all.substr(at, comma == std::string::npos ? comma : comma - at)), fold);
            if (comma == std::string::npos) break;
            at = comma + 1;
        }
    } else by.emplace_back(e, of, fold);
    std::vector<std::pair<Value, Value>> all;
    for (const Value& x : iterate(v)) {
        Values keys;
        for (const Path& p : by) keys.push_back(p(x));
        all.emplace_back(list(std::move(keys)), x);
    }
    return list(seconds(sorted(std::move(all), truth(b.get(0, false)))));
}
Value dictsort_(Engine&, const Value& v, Args& a) {
    const Bound b = bind(a, "do_dictsort", {"case_sensitive", "by", "reverse"});
    const std::string by = b.has(1) ? str(b.get(1)) : "key";
    if (by != "key" && by != "value") misuse("You can only sort by either \"key\" or \"value\"");
    if (v.missing()) v.missing()->fail();
    if (!v.dict()) fail("AttributeError", "'" + short_name(v) + "' object has no attribute 'items'");
    std::vector<std::pair<Value, Value>> all;
    for (const auto& [k, x] : v.dict()->items) {
        const Value& key = by == "key" ? k : x;
        all.emplace_back(truth(b.get(0, false)) ? key : folded(key), tuple({k, x}));
    }
    return list(seconds(sorted(std::move(all), truth(b.get(2, false)))));
}
Value unique_(Engine& e, const Value& v, Args& a) {
    const Bound b = bind(a, "sync_do_unique", {"case_sensitive", "attribute"});
    const Path get(e, b.get(1), !truth(b.get(0, false)));
    std::set<std::string> seen;
    Values out;
    for (const Value& x : iterate(v)) if (seen.insert(key(get(x))).second) out.push_back(x);
    return generator(std::move(out), "sync_do_unique");
}
template <bool Max> Value best_(Engine& e, const Value& v, Args& a) {
    const Bound b = bind(a, Max ? "do_max" : "do_min", {"case_sensitive", "attribute"});
    const Values all = iterate(v);
    if (all.empty()) return e.undefined("No aggregated item, sequence was empty.");
    const Path get(e, b.get(1), !truth(b.get(0, false)));
    Value best = all[0], key = get(best);
    for (size_t i = 1; i < all.size(); ++i)
        if (const Value k = get(all[i]); compare(k, key, Max ? ">" : "<") == (Max ? 1 : -1)) best = all[i], key = k;
    return best;
}
Value groupby_(Engine& e, const Value& v, Args& a) {
    const Bound b = bind(a, "sync_do_groupby", {"attribute", "default", "case_sensitive"}, 1);
    const bool exact = truth(b.get(2, false));
    const Path key(e, b.get(0), !exact, b.get(1)), shown(e, b.get(0), false, b.get(1));
    std::vector<std::pair<Value, Value>> all;
    for (const Value& x : iterate(v)) all.emplace_back(key(x), x);
    all = sorted(std::move(all), false);
    Values out;
    for (size_t i = 0, j; i < all.size(); i = j) {
        Values group;
        for (j = i; j < all.size() && equal(all[i].first, all[j].first); ++j) group.push_back(all[j].second);
        if (group.empty()) group.push_back(all[j++].second);  // equal to nothing, not even itself
        auto t = std::make_shared<Seq>(Seq::Tuple, Values{shown(all[i].second), list(std::move(group))});
        t->names = {"grouper", "list"};
        out.emplace_back(std::move(t));
    }
    return list(std::move(out));
}
Value slice_(Engine&, const Value& v, Args& a) {
    const Bound b = bind(a, "sync_do_slice", {"slices", "fill_with"}, 1);
    const Values all = iterate(v);
    const std::int64_t n = small(b.get(0));
    if (n == 0) fail("ZeroDivisionError", "integer division or modulo by zero");
    Values out;
    size_t at = 0;
    for (std::int64_t i = 0; i < n; ++i) {
        step();
        const bool extra = i < std::int64_t(all.size()) % n;
        const size_t end = at + all.size() / size_t(n) + extra;
        Values part(all.begin() + std::ptrdiff_t(at), all.begin() + std::ptrdiff_t(end));
        if (!extra && !b.get(1).none()) part.push_back(b.get(1));
        out.push_back(list(std::move(part))), at = end;
    }
    return generator(std::move(out), "sync_do_slice");
}
Value batch_(Engine&, const Value& v, Args& a) {
    const Bound b = bind(a, "do_batch", {"linecount", "fill_with"}, 1);
    const std::int64_t n = small(b.get(0));
    Values out, now;
    for (const Value& x : iterate(v)) {
        if (std::int64_t(now.size()) == n) out.push_back(list(std::move(now))), now = {};
        now.push_back(x);
    }
    if (!now.empty()) {
        if (!b.get(1).none() && std::int64_t(now.size()) < n) step(n), spend(size_t(n) * sizeof(Value)), now.resize(size_t(n), b.get(1));
        out.push_back(list(std::move(now)));
    }
    return generator(std::move(out), "do_batch");
}
Value map_(Engine& e, const Value& v, Args& a) {
    Values out;
    if (!truth(v)) return generator({}, "sync_do_map");
    Args rest = a;
    if (a.list.empty() && std::ranges::any_of(a.named, [](const auto& p) { return p.first == "attribute"; })) {
        Value attribute, fallback;
        for (const auto& [k, x] : a.named) {
            if (k == "attribute") attribute = x;
            else if (k == "default") fallback = x;
            else misuse("Unexpected keyword argument " + repr(Value(k)));
        }
        const Path get(e, attribute, false, fallback);
        for (const Value& x : iterate(v)) step(), out.push_back(get(x));
    } else {
        if (a.list.empty()) misuse("map requires a filter argument");
        const std::string name = soft(a.list[0]);
        rest.list.erase(rest.list.begin());
        for (const Value& x : iterate(v)) { step(); Args each = rest; out.push_back(e.filter(name, x, each)); }
    }
    return generator(std::move(out), "sync_do_map");
}
template <bool Keep, bool OfAttribute> Value select_(Engine& e, const Value& v, Args& a) {
    const std::string own = std::string("sync_do_") + (Keep ? "select" : "reject") + (OfAttribute ? "attr" : "");
    if (!truth(v)) return generator({}, own);
    if (OfAttribute && a.list.empty()) misuse("Missing parameter for attribute name");
    const Path get(e, OfAttribute ? a.list[0] : Value());
    Args rest = a;
    if (OfAttribute) rest.list.erase(rest.list.begin());
    std::optional<std::string> name;
    if (!rest.list.empty()) name = soft(rest.list[0]), rest.list.erase(rest.list.begin());
    Values out;
    for (const Value& x : iterate(v)) {
        step();
        Args each = rest;
        const Value of = get(x);
        if ((name ? e.test(*name, of, each) : truth(of)) == Keep) out.push_back(x);
    }
    return generator(std::move(out), own);
}

// --- Tests ---

Value one(Args& a, const char* test, const char* name = "b") { return bind(a, test, {name}, 1).get(0); }
bool rest_of(const Value& v, int by, int want) { return equal(binary("%", v, Value(by)), Value(want)); }
template <char Kind> bool against(Engine&, const Value& v, Args& a) {
    const Value b = one(a, "operator");
    if (Kind == '=') return equal(v, b);
    if (Kind == '!') return !equal(v, b);
    const int c = compare(v, b, Kind == '<' ? "<" : Kind == '>' ? ">" : Kind == 'l' ? "<=" : ">=");
    return Kind == '<' ? c == -1 : Kind == '>' ? c == 1 : Kind == 'l' ? c == -1 || c == 0 : c == 0 || c == 1;
}
bool same_as(const Value& a, const Value& b) {
    if (a.seq() || b.seq()) return a.seq() == b.seq();
    if (a.dict() || b.dict()) return a.dict() == b.dict();
    if (a.object() || b.object()) return a.object() == b.object();
    if (a.missing() || b.missing()) return a.missing() == b.missing();
    return a.none() == b.none() && a.boolean() == b.boolean() && a.floating() == b.floating() && a.text() == b.text() && a.safe() == b.safe() && equal(a, b);
}
bool can_iterate(const Value& v) {
    if (v.missing() || v.text() || v.seq() || v.dict()) return true;
    return v.object() && v.object()->iterate().has_value();
}
}  // namespace

const std::map<std::string, Filter>& filters() {
    static const std::map<std::string, Filter> all{
        {"abs", abs_}, {"attr", attr_}, {"batch", batch_}, {"capitalize", capitalize_}, {"center", center_}, {"count", length_}, {"d", default_}, {"default", default_}, {"dictsort", dictsort_}, {"e", escape_}, {"escape", escape_},
        {"filesizeformat", filesize_}, {"first", first_}, {"float", float_}, {"forceescape", forceescape_}, {"format", format_}, {"groupby", groupby_}, {"indent", indent_}, {"int", int_}, {"items", items_}, {"join", join_}, {"last", last_},
        {"length", length_}, {"list", list_}, {"lower", lower_}, {"map", map_}, {"max", best_<true>}, {"min", best_<false>}, {"pprint", pprint_}, {"random", random_}, {"reject", select_<false, false>}, {"rejectattr", select_<false, true>},
        {"replace", replace_}, {"reverse", reverse_}, {"round", round_}, {"safe", safe_}, {"select", select_<true, false>}, {"selectattr", select_<true, true>}, {"slice", slice_}, {"sort", sort_}, {"string", string_}, {"striptags", striptags_},
        {"sum", sum_}, {"title", title_}, {"tojson", tojson_}, {"trim", trim_}, {"truncate", truncate_}, {"unique", unique_}, {"upper", upper_}, {"urlencode", urlencode_}, {"urlize", urlize_}, {"wordcount", wordcount_}, {"wordwrap", wordwrap_}, {"xmlattr", xmlattr_}};
    return all;
}

const std::map<std::string, Test>& tests() {
#define IS(name, ...) {name, [](Engine& e, const Value& v, Args& a) -> bool { (void)e, (void)v; bind(a, "test_" name, {}); return __VA_ARGS__; }}
    static const std::map<std::string, Test> all{
        IS("odd", rest_of(v, 2, 1)), IS("even", rest_of(v, 2, 0)), IS("defined", !v.missing()), IS("undefined", v.missing() != nullptr), IS("none", v.none()), IS("boolean", v.boolean()), IS("true", v.boolean() && v.as_int() == 1),
        IS("false", v.boolean() && v.as_int() == 0), IS("integer", v.integer() && !v.boolean()), IS("float", v.floating()), IS("number", v.number()), IS("string", v.text()), IS("mapping", v.dict() != nullptr),
        IS("sequence", v.missing() || v.text() || v.dict() || (v.seq() && v.seq()->kind != Seq::Generator) || (v.object() && v.object()->length() && v.object()->iterate())), IS("iterable", can_iterate(v)),
        IS("callable", v.missing() || (v.object() && v.object()->callable())), IS("escaped", v.safe()), IS("lower", soft(v) == lower(soft(v)) && soft(v) != upper(soft(v))), IS("upper", soft(v) == upper(soft(v)) && soft(v) != lower(soft(v))),
        IS("filter", v.text() && (filters().contains(v.as_text()) || (e.options && e.options->filters.contains(v.as_text())))), IS("test", v.text() && tests().contains(v.as_text())),
        {"divisibleby", [](Engine&, const Value& v, Args& a) { return equal(binary("%", v, one(a, "test_divisibleby", "num")), Value(0)); }},
        {"sameas", [](Engine&, const Value& v, Args& a) { return same_as(v, one(a, "test_sameas", "other")); }},
        {"in", [](Engine&, const Value& v, Args& a) { return contains(one(a, "test_in", "seq"), v); }},
        {"eq", against<'='>}, {"==", against<'='>}, {"equalto", against<'='>}, {"ne", against<'!'>}, {"!=", against<'!'>}, {"lt", against<'<'>}, {"<", against<'<'>}, {"lessthan", against<'<'>},
        {"gt", against<'>'>}, {">", against<'>'>}, {"greaterthan", against<'>'>}, {"le", against<'l'>}, {"<=", against<'l'>}, {"ge", against<'g'>}, {">=", against<'g'>}};
#undef IS
    return all;
}

}  // namespace nbx::jinja
