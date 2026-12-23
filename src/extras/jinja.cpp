#include "extras/jinja.hpp"

#include <algorithm>
#include <deque>
#include <format>
#include <random>

namespace nbx::jinja {
namespace {

using namespace py;
using std::string_view;

constexpr size_t most_output = 64 * 1024 * 1024;

[[noreturn]] void syntax(const std::string& message, int line, const std::string& name, const char* type = "TemplateSyntaxError") {
    Error e(type, message, line, true);
    e.source = name;
    throw e;
}
[[noreturn]] void at_run_time(const std::string& message) { throw Error("TemplateRuntimeError", message, 0, true); }

// --- words ---

struct Token {
    string_view type;
    std::string text;
    int line;
    Value value = {};
};
bool is(const Token& t, string_view wanted) {  // "comma", or "name:endif"
    const auto colon = wanted.find(':');
    return t.type == wanted.substr(0, colon) && (colon == string_view::npos || t.text == wanted.substr(colon + 1));
}
const std::vector<std::pair<string_view, string_view>> operators{  // longer ones first
    {"//", "floordiv"}, {"**", "pow"}, {"==", "eq"}, {"!=", "ne"}, {">=", "gteq"}, {"<=", "lteq"}, {"+", "add"}, {"-", "sub"}, {"/", "div"}, {"*", "mul"}, {"%", "mod"}, {"~", "tilde"},
    {"[", "lbracket"}, {"]", "rbracket"}, {"(", "lparen"}, {")", "rparen"}, {"{", "lbrace"}, {"}", "rbrace"}, {">", "gt"}, {"<", "lt"}, {"=", "assign"}, {".", "dot"}, {":", "colon"}, {"|", "pipe"}, {",", "comma"}, {";", "semicolon"}};
std::string type_words(string_view type) {
    static const std::map<string_view, string_view> words{{"block_begin", "begin of statement block"}, {"block_end", "end of statement block"}, {"variable_begin", "begin of print statement"},
                                                          {"variable_end", "end of print statement"}, {"data", "template data / text"}, {"eof", "end of template"}};
    if (const auto it = words.find(type); it != words.end()) return std::string(it->second);
    for (const auto& [sign, name] : operators) if (name == type) return std::string(sign);
    return std::string(type);
}
std::string words(const Token& t) { return t.type == "name" ? t.text : type_words(t.type); }
std::string wanted_words(string_view w) { return w.starts_with("name:") ? std::string(w.substr(5)) : type_words(w); }

class Lexer {
public:
    Lexer(std::string source, const Options& o, const std::string& name) : s(std::move(source)), o(o), name(name) {
        std::string plain;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '\r') { plain += '\n'; if (i + 1 < s.size() && s[i + 1] == '\n') ++i; }
            else plain += s[i];
        }
        s = std::move(plain);
        if (!o.keep_trailing_newline && s.ends_with('\n')) s.pop_back();
        starts = {{o.variable_start, 'v'}, {o.comment_start, 'c'}, {o.block_start, 'b'}};
        std::ranges::stable_sort(starts, std::greater{}, [](const auto& x) { return x.first.size(); });
    }
    std::vector<Token> run() {  // an error becomes the last token: what stands before it is judged first
        try { while (pos < s.size()) text(); add("eof", ""); }
        catch (const Error& e) { problem = e; add("error", ""); }
        return std::move(out);
    }
    std::optional<Error> problem;

private:
    std::string s;
    const Options& o;
    const std::string& name;
    std::vector<std::pair<std::string, char>> starts;
    std::vector<Token> out;
    size_t pos = 0;
    int line = 1;

    void add(string_view type, std::string text, Value v = {}) { out.push_back({type, std::move(text), line, std::move(v)}); }
    void move(size_t to) { line += int(std::count(s.begin() + long(pos), s.begin() + long(to), '\n')), pos = to; }
    bool at(size_t i, const std::string& what) const { return !what.empty() && s.compare(i, what.size(), what) == 0; }
    size_t spaces(size_t i) const { while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i; return i; }
    [[noreturn]] void bad(const std::string& why) const { syntax(why, line, name); }

    size_t raw_begin(size_t i) const {  // where the text of a raw block starts, if one opens here
        if (!at(i, o.block_start)) return 0;
        i += o.block_start.size();
        if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
        i = spaces(i);
        if (!at(i, "raw")) return 0;
        i = spaces(i + 3);
        if (i < s.size() && s[i] == '-' && at(i + 1, o.block_end)) return spaces(i + 1 + o.block_end.size());
        return at(i, o.block_end) ? i + o.block_end.size() : 0;
    }
    size_t block_close(size_t i) const {  // the end of a tag's closing part, or 0
        if (i < s.size() && s[i] == '+' && at(i + 1, o.block_end)) return i + 1 + o.block_end.size();
        if (i < s.size() && s[i] == '-' && at(i + 1, o.block_end)) return spaces(i + 1 + o.block_end.size());
        if (!at(i, o.block_end)) return 0;
        i += o.block_end.size();
        return i + (o.trim_blocks && i < s.size() && s[i] == '\n');
    }
    void data(size_t end, char sign, bool lstrip) {  // the text before a tag
        size_t stop = end;
        if (sign == '-') while (stop > pos && std::isspace(static_cast<unsigned char>(s[stop - 1]))) --stop;
        else if (sign != '+' && o.lstrip_blocks && lstrip) {
            const auto nl = end > pos ? s.rfind('\n', end - 1) : std::string::npos;
            const bool inside = nl != std::string::npos && nl >= pos;
            const size_t from = inside ? nl + 1 : pos;
            if ((inside || pos == 0 || s[pos - 1] == '\n') && std::all_of(s.begin() + long(from), s.begin() + long(end), [](unsigned char c) { return std::isspace(c); })) stop = from;
        }
        if (stop > pos) add("data", py::replace(s.substr(pos, stop - pos), "\n", o.newline));
        move(end);
    }

    void text() {
        for (size_t i = pos; i < s.size(); ++i) {
            if (!o.line_statement.empty() && (i == 0 || s[i - 1] == '\n')) {
                size_t j = i;
                while (j < s.size() && (s[j] == ' ' || s[j] == '\t' || s[j] == '\v')) ++j;
                if (at(j, o.line_statement) && !at(j, o.line_comment)) {
                    data(i, 0, false), move(j + o.line_statement.size());
                    if (pos < s.size() && (s[pos] == '-' || s[pos] == '+')) move(pos + 1);
                    add("block_begin", "");
                    return code('l');
                }
            }
            if (!o.line_comment.empty() && (i == 0 || s[i - 1] == '\n' || !std::isspace(static_cast<unsigned char>(s[i - 1])))) {
                size_t j = i;
                while (j < s.size() && s[j] != '\n' && std::isspace(static_cast<unsigned char>(s[j]))) ++j;
                if (at(j, o.line_comment)) {
                    data(i, 0, false), move(std::min(s.find('\n', j), s.size()));
                    return;
                }
            }
            if (const size_t begin = raw_begin(i)) return raw(i, begin);
            for (const auto& [start, kind] : starts) {
                if (!at(i, start)) continue;
                const size_t after = i + start.size();
                const char sign = after < s.size() && (s[after] == '-' || s[after] == '+') ? s[after] : char(0);
                data(i, sign, kind != 'v');
                if (kind != 'c') add(kind == 'v' ? "variable_begin" : "block_begin", "");
                move(after + (sign != 0));
                return kind == 'c' ? comment() : code(kind);
            }
        }
        data(s.size(), '+', false);
    }
    void comment() {
        const auto end = s.find(o.comment_end, pos);
        if (end == std::string::npos) bad("Missing end of comment tag");
        size_t after = end + o.comment_end.size();
        const char sign = end > pos ? s[end - 1] : char(0);
        if (sign == '-') after = spaces(after);
        else if (sign != '+' && o.trim_blocks && after < s.size() && s[after] == '\n') ++after;
        move(after);
    }
    void raw(size_t tag, size_t begin) {
        const char sign = s[tag + o.block_start.size()];
        data(tag, sign, true), move(begin);
        for (size_t i = pos; i < s.size(); ++i) {
            if (!at(i, o.block_start)) continue;
            size_t j = i + o.block_start.size();
            const char mark = j < s.size() && (s[j] == '-' || s[j] == '+') ? s[j++] : char(0);
            j = spaces(j);
            if (!at(j, "endraw")) continue;
            if (const size_t end = block_close(spaces(j + 6))) return data(i, mark, true), move(end);
        }
        bad("Missing end of raw directive");
    }

    void code(char kind) {
        std::vector<char> open;
        while (true) {
            if (open.empty()) {
                if (kind == 'v') {
                    if (s[std::min(pos, s.size() - 1)] == '-' && at(pos + 1, o.variable_end)) return add("variable_end", ""), move(spaces(pos + 1 + o.variable_end.size()));
                    if (at(pos, o.variable_end)) return add("variable_end", ""), move(pos + o.variable_end.size());
                } else if (kind == 'b') {
                    if (const size_t end = block_close(pos)) return add("block_end", ""), move(end);
                } else {
                    const size_t end = std::min(s.find('\n', pos), s.size());
                    if (spaces(pos) >= end) return add("block_end", ""), move(std::min(end + 1, s.size()));
                }
            }
            if (pos >= s.size()) return;
            const unsigned char c = s[pos];
            if (std::isspace(c)) { move(spaces(pos)); continue; }
            if (std::isdigit(c)) { number(); continue; }
            if (std::isalpha(c) || c == '_' || c >= 0x80) {
                size_t end = pos;
                while (end < s.size() && (std::isalnum(static_cast<unsigned char>(s[end])) || s[end] == '_' || (s[end] & 0x80))) ++end;
                const std::string word = s.substr(pos, end - pos);
                if (!std::ranges::all_of(decode(word), is_word)) {
                    if (!is_word(decode(word)[0])) unexpected();
                    bad("Invalid character in identifier");
                }
                add("name", word), move(end);
                continue;
            }
            if (c == '"' || c == '\'') {
                size_t end = pos + 1;
                while (end < s.size() && char(c) != s[end]) end += s[end] == '\\' ? 2 : 1;
                if (end >= s.size()) unexpected();
                add("string", "", Value(unescaped(s.substr(pos + 1, end - pos - 1)))), move(end + 1);
                continue;
            }
            const auto op = std::ranges::find_if(operators, [&](const auto& x) { return s.compare(pos, x.first.size(), x.first) == 0; });
            if (op == operators.end()) unexpected();
            if (c == '(' || c == '[' || c == '{') open.push_back(c == '(' ? ')' : c == '[' ? ']' : '}');
            if (c == ')' || c == ']' || c == '}') {
                if (open.empty()) bad(std::format("unexpected '{}'", char(c)));
                const char wanted = open.back();
                open.pop_back();
                if (wanted != char(c)) bad(std::format("unexpected '{}', expected '{}'", char(c), wanted));
            }
            add(op->second, std::string(op->first)), move(pos + op->first.size());
        }
    }
    [[noreturn]] void unexpected() const { bad("unexpected char " + quote_text(encode(decode(s.substr(pos, 4)).substr(0, 1))) + " at " + std::to_string(characters(s.substr(0, pos)))); }

    void number() {
        const auto digits = [&](size_t i, auto&& fits) { while (i < s.size() && (fits(s[i]) || (s[i] == '_' && i + 1 < s.size() && fits(s[i + 1])))) ++i; return i; };
        const auto decimal = [](unsigned char c) { return std::isdigit(c) != 0; };
        const size_t whole = digits(pos, decimal);
        size_t end = whole;
        if (pos == 0 || s[pos - 1] != '.') {
            if (end + 1 < s.size() && s[end] == '.' && decimal(s[end + 1])) end = digits(end + 1, decimal);
            if (end < s.size() && (s[end] == 'e' || s[end] == 'E')) {
                const size_t sign = end + 1 + (end + 1 < s.size() && (s[end + 1] == '+' || s[end + 1] == '-'));
                if (sign < s.size() && decimal(s[sign])) end = digits(sign, decimal);
            }
        }
        std::string text;
        if (end > whole) {
            text = s.substr(pos, end - pos);
            std::erase(text, '_');
            return add("float", "", Value(to_float(Value(text)))), move(end);
        }
        int base = 10;
        if (s[pos] == '0') {
            const char mark = pos + 1 < s.size() ? char(std::tolower(s[pos + 1])) : char(0);
            const int by = mark == 'x' ? 16 : mark == 'o' ? 8 : mark == 'b' ? 2 : 0;
            const auto fits = [&](unsigned char c) { return std::isxdigit(c) && (std::isdigit(c) ? c - '0' : 10) < by; };
            const size_t last = by ? digits(pos + 2, fits) : 0;
            if (last > pos + 2) base = by, end = last;
            else end = digits(pos, [](char c) { return c == '0'; });
        }
        text = s.substr(pos, end - pos);
        std::erase(text, '_');
        add("integer", "", Value(to_int(Value(text), base, true))), move(end);
    }
    std::string unescaped(const std::string& in) const {
        std::string t;
        for (size_t i = 0; i < in.size(); ++i) {
            if (in[i] != '\\') { t += in[i]; continue; }
            const char c = in[++i];
            const auto hex = [&](size_t n) {
                char32_t x = 0;
                for (size_t k = 1; k <= n; ++k) {
                    if (i + k >= in.size() || !std::isxdigit(static_cast<unsigned char>(in[i + k]))) bad(std::format("truncated \\{}{} escape", c, std::string(n, 'X')));
                    x = x * 16 + char32_t(std::isdigit(static_cast<unsigned char>(in[i + k])) ? in[i + k] - '0' : std::tolower(in[i + k]) - 'a' + 10);
                }
                i += n;
                if (x > 0x10FFFF) bad("illegal Unicode character");
                return encode(std::u32string(1, x));
            };
            switch (c) {
                case '\n': break;
                case 'n': t += '\n'; break;
                case 'r': t += '\r'; break;
                case 't': t += '\t'; break;
                case 'a': t += '\a'; break;
                case 'b': t += '\b'; break;
                case 'f': t += '\f'; break;
                case 'v': t += '\v'; break;
                case '\\': case '\'': case '"': t += c; break;
                case 'x': t += hex(2); break;
                case 'u': t += hex(4); break;
                case 'U': t += hex(8); break;
                case 'N': bad("unknown Unicode character name");
                default:
                    if (c >= '0' && c <= '7') {
                        char32_t x = 0;
                        size_t n = 0;
                        for (; n < 3 && i + n < in.size() && in[i + n] >= '0' && in[i + n] <= '7'; ++n) x = x * 8 + char32_t(in[i + n] - '0');
                        i += n - 1, t += encode(std::u32string(1, x));
                    } else t += '\\', t += c;
            }
        }
        return py::replace(t, "\n", o.newline);
    }
};

// --- structure ---

enum class K { Data, Print, If, For, Set, SetBlock, With, Autoescape, Block, Extends, Include, Import, From, Macro, CallBlock, FilterBlock, Debug,
               Const, Name, NamespaceRef, Tuple, List, Dict, And, Or, Not, Compare, Binary, Negative, Positive, Concat, Cond, Attribute, Item, Slice, Call, Filter, Test };

struct Node {  // which parts are used depends on the kind; statements first, then expressions
    K k;
    int line;
    std::string s{};                                           // a name, an operator or text
    Value v{};
    std::vector<Node*> a{};                                    // arguments, parts
    std::vector<std::pair<std::string, Node*>> named{};
    Node *x = nullptr, *y = nullptr, *z = nullptr, *star = nullptr, *stars = nullptr;
    std::vector<Node*> body{}, other{};
    std::vector<std::string> names{};                          // parameters; imported names in pairs
    bool flag = false, flag2 = false;
    Filter filter = nullptr;
    Test test = nullptr;
};
struct Template {
    std::string name;
    std::deque<Node> nodes;                                    // all of them live here
    std::vector<Node*> body;
    std::map<std::string, Node*> blocks;
};

class Parser {
public:
    Parser(const std::string& source, const Options& o, std::string name) : o(o), out(std::make_shared<Template>()) {
        out->name = std::move(name);
        Lexer lexer(source, o, out->name);
        tokens = lexer.run(), problem = lexer.problem;
        look_at(0);
    }
    std::shared_ptr<Template> run() {
        out->body = parts({});
        if (!unknown.empty()) syntax(unknown[0].first, unknown[0].second, out->name, "TemplateAssertionError");
        return std::move(out);
    }

private:
    using Ends = std::vector<string_view>;
    const Options& o;
    std::shared_ptr<Template> out;
    std::vector<Token> tokens;
    std::optional<Error> problem;
    size_t at = 0;
    std::vector<std::string> tags;
    std::vector<Ends> ends;
    std::vector<std::pair<std::string, int>> unknown;  // filters and tests that do not exist
    int soft = 0;                                      // inside a condition those only fail when reached

    void look_at(size_t i) { at = std::min(i, tokens.size() - 1); if (tokens[at].type == "error") throw *problem; }
    const Token& now() const { return tokens[at]; }
    Token next() { Token t = now(); look_at(at + 1); return t; }
    const Token& after() { const size_t i = std::min(at + 1, tokens.size() - 1); if (tokens[i].type == "error") throw *problem; return tokens[i]; }
    bool skip(string_view w) { if (!is(now(), w)) return false; look_at(at + 1); return true; }
    [[noreturn]] void bad(const std::string& why, int line = 0, const char* type = "TemplateSyntaxError") const { syntax(why, line ? line : now().line, out->name, type); }
    Token expect(string_view w) {
        if (!is(now(), w)) bad(now().type == "eof" ? "unexpected end of template, expected " + quote_text(wanted_words(w)) + "." : "expected token " + quote_text(wanted_words(w)) + ", got " + quote_text(words(now())));
        return next();
    }
    Node* node(K k, int line, std::string s = {}) { return &out->nodes.emplace_back(Node{.k = k, .line = line, .s = std::move(s)}); }

    [[noreturn]] void lost(const std::string* tag, const std::vector<Ends>& stack, int line) const {
        std::string all, message = tag ? "Encountered unknown tag " + quote_text(*tag) + "." : "Unexpected end of template.";
        bool expected = false;
        for (const Ends& e : stack) for (string_view w : e) expected |= tag && wanted_words(w) == *tag;
        if (!stack.empty()) {
            for (string_view w : stack.back()) all += (all.empty() ? "" : " or ") + quote_text(wanted_words(w));
            message += expected ? " You probably made a nesting mistake. Jinja is expecting this tag, but currently looking for " + all + "." : " Jinja was looking for the following tags: " + all + ".";
        }
        if (!tags.empty()) message += " The innermost block that needs to be closed is " + quote_text(tags.back()) + ".";
        bad(message, line);
    }

    std::vector<Node*> parts(const Ends& until) {
        const Deeper guard;
        std::vector<Node*> body;
        if (!until.empty()) ends.push_back(until);
        while (now().type != "eof") {
            if (now().type == "data") {
                Node* n = node(K::Data, now().line, now().text);
                body.push_back(n), next();
            } else if (now().type == "variable_begin") {
                next();
                Node* n = node(K::Print, now().line);
                n->a = {tuple_or_one()}, body.push_back(n);
                expect("variable_end");
            } else {
                expect("block_begin");
                if (std::ranges::any_of(until, [&](string_view w) { return is(now(), w); })) break;
                body.push_back(statement());
                expect("block_end");
            }
        }
        if (!until.empty()) ends.pop_back();
        return body;
    }
    std::vector<Node*> inside(const Ends& until, bool drop = false) {
        skip("colon"), expect("block_end");
        auto body = parts(until);
        if (now().type == "eof") {
            auto stack = ends;
            stack.push_back(until);
            lost(nullptr, stack, now().line);
        }
        if (drop) next();
        return body;
    }

    Node* statement() {
        const Token t = now();
        if (t.type != "name") bad("tag name expected", t.line);
        using Rule = Node* (Parser::*)();
        static const std::map<std::string, Rule> rules{{"for", &Parser::for_}, {"if", &Parser::if_}, {"block", &Parser::block}, {"extends", &Parser::extends}, {"print", &Parser::print}, {"macro", &Parser::macro}, {"include", &Parser::include},
                                                       {"from", &Parser::from}, {"import", &Parser::import}, {"set", &Parser::set}, {"with", &Parser::with}, {"autoescape", &Parser::autoescape}, {"call", &Parser::call_block}, {"filter", &Parser::filter_block}};
        if (t.text == "debug" && o.debug) return next(), node(K::Debug, t.line);
        const auto rule = rules.find(t.text);
        if (rule == rules.end()) lost(&t.text, ends, t.line);
        tags.push_back(t.text);
        Node* n = (this->*rule->second)();
        tags.pop_back();
        return n;
    }

    Node* set() {
        const int line = next().line;
        Node* target = goal(false, {}, true);
        if (skip("assign")) {
            Node* n = node(K::Set, line);
            n->x = target, n->y = tuple_or_one();
            return n;
        }
        Node* n = node(K::SetBlock, line);
        n->x = target, n->y = filters_on(nullptr), n->body = inside({"name:endset"}, true);
        return n;
    }
    Node* for_() {
        Node* n = node(K::For, next().line);
        n->x = goal(false, {"name:in"});
        expect("name:in");
        n->y = tuple_or_one(false, {"name:recursive"});
        if (skip("name:if")) n->z = expression();
        n->flag = skip("name:recursive");
        n->body = inside({"name:endfor", "name:else"});
        if (next().text == "else") n->other = inside({"name:endfor"}, true), n->flag2 = true;
        return n;
    }
    Node* if_() {  // a: conditions, each with a node that holds its part
        Node* n = node(K::If, now().line);
        ++soft;
        do {
            next();
            Node* arm = node(K::If, now().line);
            arm->x = tuple_or_one(false), arm->body = inside({"name:elif", "name:else", "name:endif"});
            n->a.push_back(arm);
        } while (is(now(), "name:elif"));
        if (next().text == "else") n->other = inside({"name:endif"}, true);
        --soft;
        return n;
    }
    Node* with() {
        Node* n = node(K::With, next().line);
        while (now().type != "block_end") {
            if (!n->a.empty()) expect("comma");
            n->a.push_back(goal());
            expect("assign");
            n->a.push_back(expression());
        }
        n->body = inside({"name:endwith"}, true);
        return n;
    }
    Node* autoescape() {
        Node* n = node(K::Autoescape, next().line);
        n->x = expression(), n->body = inside({"name:endautoescape"}, true);
        return n;
    }
    Node* block() {
        Node* n = node(K::Block, next().line);
        n->s = expect("name").text;
        n->flag = skip("name:scoped"), n->flag2 = skip("name:required");
        if (now().type == "sub") bad("Block names in Jinja have to be valid Python identifiers and may not contain hyphens, use an underscore instead.");
        n->body = inside({"name:endblock"}, true);
        if (n->flag2 && std::ranges::any_of(n->body, [](const Node* x) { return x->k != K::Data || !strip(x->s).empty(); })) bad("Required blocks can only contain comments or whitespace");
        skip("name:" + n->s);
        if (!out->blocks.emplace(n->s, n).second) unknown.push_back({"block " + quote_text(n->s) + " defined twice", n->line});
        return n;
    }
    Node* extends() {
        Node* n = node(K::Extends, next().line);
        n->x = expression();
        return n;
    }
    bool context_choice(bool otherwise) {
        if ((is(now(), "name:with") || is(now(), "name:without")) && is(after(), "name:context")) {
            otherwise = next().text == "with";
            next();
        }
        return otherwise;
    }
    Node* include() {
        Node* n = node(K::Include, next().line);
        n->x = expression();
        if (is(now(), "name:ignore") && is(after(), "name:missing")) next(), next(), n->flag2 = true;
        n->flag = context_choice(true);
        return n;
    }
    Node* import() {
        Node* n = node(K::Import, next().line);
        n->x = expression();
        expect("name:as");
        n->s = goal(true)->s, n->flag = context_choice(false);
        return n;
    }
    Node* from() {
        Node* n = node(K::From, next().line);
        n->x = expression();
        expect("name:import");
        while (true) {
            if (!n->names.empty()) expect("comma");
            if (now().type != "name") expect("name");
            const auto context = [&] { const size_t before = at; n->flag = context_choice(n->flag); return at != before; };
            if (context()) break;
            const Node* name = goal(true);
            if (name->s.starts_with('_')) bad("names starting with an underline can not be imported", name->line, "TemplateAssertionError");
            n->names.push_back(name->s), n->names.push_back(skip("name:as") ? goal(true)->s : name->s);
            if (context() || now().type != "comma") break;
        }
        return n;
    }
    void signature(Node* n) {  // names, and in a their defaults, the last ones first in line
        expect("lparen");
        while (now().type != "rparen") {
            if (!n->names.empty()) expect("comma");
            n->names.push_back(goal(true)->s);
            if (skip("assign")) n->a.push_back(expression());
            else if (!n->a.empty()) bad("non-default argument follows default argument");
        }
        expect("rparen");
    }
    void special_names(Node* n, size_t from) {  // whether a macro speaks of its caller and further arguments
        for (size_t i = from; i < at; ++i)
            if (tokens[i].type == "name" && (i == 0 || tokens[i - 1].type != "dot"))
                for (const char* w : {"caller", "varargs", "kwargs"})
                    if (tokens[i].text == w && !std::ranges::contains(n->names, w)) n->named.emplace_back(w, nullptr);
    }
    Node* macro() {
        Node* n = node(K::Macro, next().line);
        n->s = goal(true)->s;
        signature(n);
        const size_t begin = at;
        n->body = inside({"name:endmacro"}, true);
        special_names(n, begin);
        return n;
    }
    Node* call_block() {
        Node* n = node(K::CallBlock, next().line);
        if (now().type == "lparen") signature(n);
        n->x = expression();
        if (n->x->k != K::Call) bad("expected call", n->line);
        const size_t begin = at;
        n->body = inside({"name:endcall"}, true);
        special_names(n, begin);
        return n;
    }
    Node* filter_block() {
        Node* n = node(K::FilterBlock, next().line);
        n->x = filters_on(nullptr, true), n->body = inside({"name:endfilter"}, true);
        return n;
    }
    Node* print() {
        Node* n = node(K::Print, next().line);
        while (now().type != "block_end") {
            if (!n->a.empty()) expect("comma");
            n->a.push_back(expression());
        }
        return n;
    }

    static bool assignable(const Node* n) { return n->k == K::NamespaceRef || (n->k == K::Name && n->s != "true" && n->s != "false" && n->s != "none" && n->s != "True" && n->s != "False" && n->s != "None") || (n->k == K::Tuple && std::ranges::all_of(n->a, assignable)); }
    Node* goal(bool name_only = false, const Ends& extra = {}, bool namespaces = false) {
        Node* n;
        if (name_only) { const Token t = expect("name"); n = node(K::Name, t.line, t.text); }
        else n = tuple_or_one(true, extra, false, true, namespaces);
        if (!assignable(n)) bad(std::string("can't assign to ") + (n->k == K::Const ? "'const'" : n->k == K::List ? "'list'" : n->k == K::Dict ? "'dict'" : n->k == K::Tuple ? "'tuple'" : n->k == K::Name ? "'name'" : "'expression'"), n->line);
        return n;
    }

    // --- expressions ---

    Node* expression(bool conditional = true) {
        const Deeper guard;
        const int line = now().line;
        const size_t before = unknown.size();
        Node* n = either();
        while (conditional && skip("name:if")) {
            Node* c = node(K::Cond, line);
            c->y = n, c->x = either();
            if (skip("name:else")) c->z = expression();
            unknown.resize(before);
            n = c;
        }
        return n;
    }
    Node* pair(K k, int line, Node* x, Node* y, std::string s = {}) { Node* n = node(k, line, std::move(s)); n->x = x, n->y = y; return n; }
    Node* either() {
        Node* n = both();
        while (is(now(), "name:or")) { const int line = next().line; n = pair(K::Or, line, n, both()); }
        return n;
    }
    Node* both() {
        Node* n = opposite();
        while (is(now(), "name:and")) { const int line = next().line; n = pair(K::And, line, n, opposite()); }
        return n;
    }
    Node* opposite() {
        const Deeper guard;
        if (!is(now(), "name:not")) return comparison();
        Node* n = node(K::Not, next().line);
        n->x = opposite();
        return n;
    }
    Node* comparison() {
        Node *first = sum(), *n = nullptr;
        while (true) {
            std::string op;
            for (string_view t : {"eq", "ne", "lt", "lteq", "gt", "gteq"}) if (now().type == t) op = now().text;
            if (!op.empty()) next();
            else if (skip("name:in")) op = "in";
            else if (is(now(), "name:not") && is(after(), "name:in")) next(), next(), op = "not in";
            else return n ? n : first;
            if (!n) n = node(K::Compare, now().line), n->x = first;
            n->names.push_back(op), n->a.push_back(sum());
        }
    }
    Node* sum() {
        Node* n = concat();
        while (now().type == "add" || now().type == "sub") { const Token t = next(); n = pair(K::Binary, t.line, n, concat(), t.text); }
        return n;
    }
    Node* concat() {
        Node* n = product();
        if (now().type != "tilde") return n;
        Node* all = node(K::Concat, now().line);
        all->a = {n};
        while (skip("tilde")) all->a.push_back(product());
        return all;
    }
    Node* product() {
        Node* n = power();
        while (now().type == "mul" || now().type == "div" || now().type == "floordiv" || now().type == "mod") { const Token t = next(); n = pair(K::Binary, t.line, n, power(), t.text); }
        return n;
    }
    Node* power() {
        Node* n = unary();
        while (now().type == "pow") { const Token t = next(); n = pair(K::Binary, t.line, n, unary(), t.text); }
        return n;
    }
    Node* unary(bool with_filter = true) {
        const Deeper guard;
        Node* n;
        if (now().type == "sub" || now().type == "add") {
            const Token t = next();
            n = node(t.type == "sub" ? K::Negative : K::Positive, t.line), n->x = unary(false);
        } else n = primary();
        n = postfix(n);
        return with_filter ? filtered(n) : n;
    }
    Node* constant(int line, Value v) { Node* n = node(K::Const, line); n->v = std::move(v); return n; }
    Node* primary(bool namespaces = false) {
        const Token t = now();
        if (t.type == "name") {
            next();
            if (t.text == "true" || t.text == "True" || t.text == "false" || t.text == "False") return constant(t.line, t.text == "true" || t.text == "True");
            if (t.text == "none" || t.text == "None") return constant(t.line, {});
            if (namespaces && skip("dot")) { Node* n = node(K::NamespaceRef, t.line, t.text); n->names = {expect("name").text}; return n; }
            return node(K::Name, t.line, t.text);
        }
        if (t.type == "string") {
            std::string all;
            while (now().type == "string") all += now().value.as_text(), next();
            return constant(t.line, Value(all));
        }
        if (t.type == "integer" || t.type == "float") return next(), constant(t.line, t.value);
        if (t.type == "lparen") {
            next();
            Node* n = tuple_or_one(true, {}, true);
            expect("rparen");
            return n;
        }
        if (t.type == "lbracket" || t.type == "lbrace") {
            const bool dict = t.type == "lbrace";
            const string_view close = dict ? "rbrace" : "rbracket";
            next();
            Node* n = node(dict ? K::Dict : K::List, t.line);
            while (now().type != close) {
                if (!n->a.empty()) expect("comma");
                if (now().type == close) break;
                n->a.push_back(expression());
                if (dict) expect("colon"), n->a.push_back(expression());
            }
            expect(close);
            return n;
        }
        bad("unexpected " + quote_text(words(t)), t.line);
    }
    Node* tuple_or_one(bool conditional = true, const Ends& extra = {}, bool parentheses = false, bool simple = false, bool namespaces = false) {
        int line = now().line;
        std::vector<Node*> all;
        bool several = false;
        while (true) {
            if (!all.empty()) expect("comma");
            if (now().type == "variable_end" || now().type == "block_end" || now().type == "rparen" || std::ranges::any_of(extra, [&](string_view w) { return is(now(), w); })) break;
            all.push_back(simple ? primary(namespaces) : expression(conditional));
            if (now().type != "comma") break;
            several = true, line = now().line;
        }
        if (!several) {
            if (!all.empty()) return all[0];
            if (!parentheses) bad("Expected an expression, got " + quote_text(words(now())));
        }
        Node* n = node(K::Tuple, line);
        n->a = std::move(all);
        return n;
    }
    Node* postfix(Node* n) {
        while (true) {
            if (now().type == "dot" || now().type == "lbracket") n = subscript(n);
            else if (now().type == "lparen") n = call(n);
            else return n;
        }
    }
    Node* filtered(Node* n) {
        while (true) {
            if (now().type == "pipe") n = filters_on(n);
            else if (is(now(), "name:is")) n = test(n);
            else if (now().type == "lparen") n = call(n);
            else return n;
        }
    }
    Node* subscript(Node* of) {
        const Token t = next();
        if (t.type == "dot") {
            const Token name = next();
            if (name.type == "name") return pair(K::Attribute, t.line, of, nullptr, name.text);
            if (name.type != "integer") bad("expected name or number", name.line);
            return pair(K::Item, t.line, of, constant(name.line, name.value));
        }
        std::vector<Node*> all;
        while (now().type != "rbracket") {
            if (!all.empty()) expect("comma");
            all.push_back(index());
        }
        expect("rbracket");
        if (all.size() == 1) return pair(K::Item, t.line, of, all[0]);
        Node* n = node(K::Tuple, t.line);
        n->a = all;
        return pair(K::Item, t.line, of, n);
    }
    Node* index() {
        const int line = now().line;
        Node* first = nullptr;
        if (now().type != "colon") {
            first = expression();
            if (now().type != "colon") return first;
        }
        next();
        Node* n = node(K::Slice, line);
        n->x = first;
        const auto stop = [&] { return now().type == "rbracket" || now().type == "comma"; };
        if (now().type != "colon" && !stop()) n->y = expression();
        if (skip("colon") && !stop()) n->z = expression();
        return n;
    }
    void arguments(Node* n) {
        const int line = expect("lparen").line;
        const auto ensure = [&](bool ok) { if (!ok) bad("invalid syntax for function call expression", line); };
        bool comma = false;
        while (now().type != "rparen") {
            if (comma) {
                expect("comma");
                if (now().type == "rparen") break;
            }
            if (now().type == "mul") ensure(!n->star && !n->stars), next(), n->star = expression();
            else if (now().type == "pow") ensure(!n->stars), next(), n->stars = expression();
            else if (now().type == "name" && after().type == "assign") {
                ensure(!n->stars);
                const std::string name = next().text;
                next(), n->named.emplace_back(name, expression());
            } else ensure(!n->star && !n->stars && n->named.empty()), n->a.push_back(expression());
            comma = true;
        }
        expect("rparen");
    }
    Node* call(Node* what) {
        Node* n = node(K::Call, now().line);
        n->x = what, arguments(n);
        return n;
    }
    std::string dotted() {
        std::string name = expect("name").text;
        while (skip("dot")) name += "." + expect("name").text;
        return name;
    }
    Node* filters_on(Node* n, bool inline_ = false) {
        while (inline_ || now().type == "pipe") {
            if (!inline_) next();
            inline_ = false;
            Node* f = node(K::Filter, now().line);
            f->s = dotted(), f->x = n;
            if (now().type == "lparen") arguments(f);
            if (const auto own = o.filters.find(f->s); own != o.filters.end()) f->filter = own->second;
            else if (const auto it = filters().find(f->s); it != filters().end()) f->filter = it->second;
            else if (!soft) unknown.push_back({"No filter named " + quote_text(f->s) + ".", f->line});
            n = f;
        }
        return n;
    }
    Node* test(Node* of) {
        const int line = next().line;
        const bool negated = skip("name:not");
        Node* n = node(K::Test, line);
        n->s = dotted(), n->x = of;
        if (now().type == "lparen") arguments(n);
        else if (const string_view t = now().type; (t == "name" || t == "string" || t == "integer" || t == "float" || t == "lbracket" || t == "lbrace") && !is(now(), "name:else") && !is(now(), "name:or") && !is(now(), "name:and")) {
            if (is(now(), "name:is")) bad("You cannot chain multiple tests with is");
            n->a = {postfix(primary())};
        }
        if (const auto it = tests().find(n->s); it != tests().end()) n->test = it->second;
        else if (!soft) unknown.push_back({"No test named " + quote_text(n->s) + ".", n->line});
        if (!negated) return n;
        Node* no = node(K::Not, line);
        no->x = n;
        return no;
    }
};

// --- rendering ---

struct Scope {
    std::shared_ptr<Scope> outer;
    std::vector<std::pair<std::string, Value>> vars = {};
    Value* own(const std::string& name) {
        for (auto& [k, v] : vars) if (k == name) return &v;
        return nullptr;
    }
    void set(const std::string& name, Value v) { if (Value* old = own(name)) *old = std::move(v); else vars.emplace_back(name, std::move(v)); }
};
using ScopeP = std::shared_ptr<Scope>;

struct BlockUse { const Node* block; std::shared_ptr<Template> of; };
struct Page {  // one template being rendered, with those it extends
    std::shared_ptr<Template> self, parent = nullptr;
    ScopeP root;
    std::map<std::string, std::vector<BlockUse>> blocks = {};
};
using PageP = std::shared_ptr<Page>;

struct Named : Object {  // small helpers that only need a few attributes
    std::string kind, shown;
    std::vector<std::pair<std::string, Value>> attrs;
    Call f;
    Named(std::string kind, std::string shown, std::vector<std::pair<std::string, Value>> attrs = {}, Call f = {}) : kind(std::move(kind)), shown(std::move(shown)), attrs(std::move(attrs)), f(std::move(f)) {}
    std::string type() const override { return kind; }
    std::string repr() override { return shown; }
    std::string str() override { return text ? *text : shown; }
    std::optional<Value> attribute(const std::string& name) override {
        for (const auto& [k, v] : attrs) if (k == name) return v;
        return {};
    }
    bool callable() const override { return bool(f); }
    Value call(Args& a) override { return f(a); }
    std::optional<std::string> text;  // of an imported template
};
struct Namespace : Object {
    Value all = dict();
    std::string type() const override { return "jinja2.utils.Namespace"; }
    std::string repr() override { return "<Namespace " + py::repr(all) + ">"; }
    std::optional<Value> attribute(const std::string& name) override { const Value* v = all.dict()->find(name); return v ? std::optional(*v) : std::nullopt; }
};
struct Loop : Object {
    Values items;
    size_t index0 = 0;
    int depth0 = 0;
    std::optional<Value> last;  // given to changed()
    Call again;
    Engine& engine;
    explicit Loop(Engine& e) : engine(e) {}
    std::string type() const override { return "jinja2.runtime.LoopContext"; }
    std::string repr() override { return std::format("<LoopContext {}/{}>", index0 + 1, items.size()); }
    std::optional<size_t> length() override { return items.size(); }
    bool callable() const override { return true; }
    Value call(Args& a) override {
        if (!again) fail("TypeError", "The loop must have the 'recursive' marker to be called recursively.");
        return again(a);
    }
    std::optional<Value> attribute(const std::string& n) override {
        const auto count = std::int64_t(items.size()), i = std::int64_t(index0);
        if (n == "index") return i + 1;
        if (n == "index0") return i;
        if (n == "revindex") return count - i;
        if (n == "revindex0") return count - i - 1;
        if (n == "first") return i == 0;
        if (n == "last") return i + 1 == count;
        if (n == "length") return count;
        if (n == "depth") return depth0 + 1;
        if (n == "depth0") return depth0;
        if (n == "previtem") return i ? items[index0 - 1] : engine.undefined("there is no previous item");
        if (n == "nextitem") return i + 1 < count ? items[index0 + 1] : engine.undefined("there is no next item");
        if (n == "cycle") return function("cycle", [this, keep = shared_from_this()](Args& a) {
            if (a.list.empty()) fail("TypeError", "no items for cycling given");
            return a.list[index0 % a.list.size()]; });
        if (n == "changed") return function("changed", [this, keep = shared_from_this()](Args& a) {
            const Value now = tuple(a.list);
            if (last && equal(*last, now)) return Value(false);
            last = now;
            return Value(true); });
        return {};
    }
};

class Renderer : public Engine {
public:
    explicit Renderer(const Options& o) : o(o), globals(std::make_shared<Scope>()) {
        options = &o, autoescape = o.autoescape;
        set_globals();
    }
    ~Renderer() override {
        for (const auto& w : circles) if (const auto s = w.lock()) s->vars.clear();
        for (const auto& p : pages) p->root->vars.clear();
    }

    std::string run(const std::string& source, const Context& context) {
        auto given = std::make_shared<Scope>(Scope{globals});
        for (const auto& [k, v] : context) given->set(k, v);
        loaded[o.name] = std::nullopt;
        try {
            const auto t = Parser(source, o, o.name).run();
            if (!o.name.empty()) loaded[o.name] = t;
            std::string out;
            page(open(t, given), out);
            return out;
        } catch (Error& e) {
            if (e.trace.empty()) e.trace = std::format("  File \"{}\", line {}, in top-level template code\n", place_name.empty() ? "<template>" : place_name, e.line ? e.line : place);
            throw;
        }
    }

    // --- Engine ---

    Value undefined(const std::string& hint) override { return Value(std::shared_ptr<const Missing>(new Missing{.kind = o.undefined, .hint = hint, .name = {}, .owner = {}})); }
    Value no_name(const std::string& name) { return Value(std::shared_ptr<const Missing>(new Missing{.kind = o.undefined, .hint = {}, .name = name, .owner = {}})); }
    Value no_part(const Value& of, const Value& name) { return Value(std::shared_ptr<const Missing>(new Missing{.kind = o.undefined, .hint = {}, .name = name.text() ? name.as_text() : py::repr(name), .owner = type_text(of), .element = !name.text()})); }

    static bool private_name(const Value& v, const std::string& name) {  // of something that exists, but is none of a template's business
        if (!name.starts_with('_')) return false;
        static const std::set<std::string, std::less<>> everywhere{"__class__", "__delattr__", "__dir__", "__doc__", "__eq__", "__format__", "__ge__", "__getattribute__", "__getstate__", "__gt__", "__hash__", "__init__", "__init_subclass__", "__le__", "__lt__",
                                                                   "__ne__", "__new__", "__reduce__", "__reduce_ex__", "__repr__", "__setattr__", "__sizeof__", "__str__", "__subclasshook__"};
        return everywhere.contains(name) || (v.object() && v.object()->attribute(name)) || (v.object() && (name == "__dict__" || name == "__module__" || name == "__globals__" || name == "__code__" || name == "__self__"));
    }
    Value unsafe(const Value& v, const std::string& name) {
        return Value(std::shared_ptr<const Missing>(new Missing{.kind = o.undefined, .hint = "access to attribute " + quote_text(name) + " of " + quote_text(short_name(v)) + " object is unsafe.", .name = name, .owner = {}, .error = "SecurityError"}));
    }
    std::optional<Value> own_attribute(const Value& v, const std::string& name) {
        if (v.text() && (name == "format" || name == "format_map")) return function(name, [this, v, name](Args& a) {
            const bool map = name == "format_map";
            if (map && a.list.size() != 1) fail("TypeError", std::format("format_map() takes exactly one argument ({} given)", a.list.size()));
            const Value from = map ? a.list[0] : Value();
            return Value(format_fields(v.as_text(), map ? Args{} : a, map ? &from : nullptr, [this](const Value& x, const std::string& n, bool dot) { return dot ? attribute(x, n) : item(x, !n.empty() && n.size() < 10 && n.find_first_not_of("0123456789") == std::string::npos ? Value(std::stoi(n)) : Value(n)); }, v.safe()), v.safe());
        }, "str");
        if (private_name(v, name)) return unsafe(v, name);
        return py::attribute(v, name);
    }
    Value attribute(const Value& v, const std::string& name) override {
        step();
        if (const Missing* m = v.missing()) { if (m->kind == Missing::Chainable) return v; m->fail(); }
        if (auto found = own_attribute(v, name)) return *found;
        if (auto found = py::item(v, Value(name))) return *found;
        return no_part(v, Value(name));
    }
    Value item(const Value& v, const Value& index) override {
        step();
        if (const Missing* m = v.missing()) { if (m->kind == Missing::Chainable) return v; m->fail(); }
        if (auto found = py::item(v, index)) return *found;
        if (index.text()) if (auto found = own_attribute(v, index.as_text())) return *found;
        return no_part(v, index);
    }
    Value filter(const std::string& name, const Value& v, Args& args) override {
        if (const auto own = o.filters.find(name); own != o.filters.end()) return own->second(*this, v, args);
        const auto it = filters().find(name);
        if (it == filters().end()) at_run_time("No filter named " + quote_text(name) + ".");
        return it->second(*this, v, args);
    }
    bool test(const std::string& name, const Value& v, Args& args) override {
        const auto it = tests().find(name);
        if (it == tests().end()) at_run_time("No test named " + quote_text(name) + ".");
        return it->second(*this, v, args);
    }
    Value call(const Value& f, Args& args) override {
        const Deeper guard;
        step();
        if (const Missing* m = f.missing()) m->fail();
        Object* what = f.object();
        if (what && what->refused()) throw Error("SecurityError", what->repr() + " is not safely callable", 0, true);
        if (!what || !what->callable()) fail("TypeError", "'" + short_name(f) + "' object is not callable");
        const auto keep = what->shared_from_this();
        return what->call(args);
    }

private:
    const Options& o;
    ScopeP globals;
    std::map<std::string, std::optional<std::shared_ptr<Template>>> loaded;
    std::map<const Template*, Value> modules;
    std::vector<PageP> pages;                     // kept, as macros refer to them
    std::vector<std::weak_ptr<Scope>> circles;    // scopes held by a macro that they hold themselves
    int place = 0;
    std::string place_name;

    struct At { ScopeP scope; PageP page; bool top = false; };

    void put(std::string& out, string_view s) {
        if (out.size() + s.size() > most_output) fail("MemoryError", "The output is too large.");
        out += s;
    }
    void put(std::string& out, const Value& v) { put(out, string_view(autoescape ? escape(v) : str(v))); }
    Value made(std::string s) const { return Value(std::move(s), autoescape); }

    PageP open(std::shared_ptr<Template> t, ScopeP around) {
        auto p = std::make_shared<Page>(Page{.self = std::move(t), .root = std::make_shared<Scope>(Scope{std::move(around)})});
        for (const auto& [name, b] : p->self->blocks) p->blocks[name] = {{b, p->self}};
        pages.push_back(p);
        return p;
    }
    void page(const PageP& p, std::string& out) {
        const Deeper guard;
        auto t = p->self;
        const std::string before = place_name;
        while (true) {
            place_name = t->name, p->parent = nullptr;
            std::string mine;
            At at{p->root, p, true};
            body(t->body, at, p->self == t && out.empty() ? out : mine);
            if (!p->parent) { if (&out != &mine && !mine.empty()) put(out, string_view(mine)); break; }
            t = p->parent;
            step(100);
        }
        place_name = before;
    }

    std::shared_ptr<Template> load(const std::string& name) {
        auto& kept = loaded[name];
        if (!kept) {
            const auto source = o.load ? o.load(name) : std::nullopt;
            if (!source) {
                Error e("TemplateNotFound", name, 0, true);
                e.source = name;
                throw e;
            }
            spend(source->size());
            kept = Parser(*source, o, name).run();
        }
        return *kept;
    }
    std::shared_ptr<Template> choose(const Value& v) {  // one name, or the first that exists of several
        if (v.text()) return load(v.as_text());
        if (const Missing* m = v.missing()) m->fail();
        std::string all;
        const Values names = iterate(v);
        for (const Value& n : names) {
            if (const Missing* m = n.missing()) m->fail();
            try { return load(str(n)); } catch (const Error& e) { if (e.type != "TemplateNotFound" || e.source != str(n)) throw; }
            all += (all.empty() ? "" : ", ") + str(n);
        }
        Error e("TemplatesNotFound", names.empty() ? "Tried to select from an empty list of templates." : "none of the templates given were found: " + all, 0, true);
        if (!names.empty()) e.source = str(names.back());
        throw e;
    }

    void set_globals() {
        const auto g = [&](const char* name, Call f) { globals->set(name, function(name, std::move(f))); };
        g("range", [](Args& a) {
            Int n[3] = {0, 0, 1};
            if (a.list.empty() || a.list.size() > 3) fail("TypeError", a.list.empty() ? "range expected at least 1 argument, got 0" : std::format("range expected at most 3 arguments, got {}", a.list.size()));
            for (const Value& v : a.list) {
                if (const Missing* m = v.missing()) m->fail();
                if (!v.integer()) fail("TypeError", "'" + short_name(v) + "' object cannot be interpreted as an integer");
            }
            if (a.list.size() == 1) n[1] = a.list[0].as_int();
            else for (size_t i = 0; i < a.list.size(); ++i) n[i] = a.list[i].as_int();
            if (n[2] == 0) fail("ValueError", "range() arg 3 must not be zero");
            const Int size = n[2] > 0 ? (n[1] > n[0] ? (n[1] - n[0] - 1) / n[2] + 1 : 0) : (n[0] > n[1] ? (n[0] - n[1] - 1) / -n[2] + 1 : 0);
            if (size > 100000) fail("OverflowError", "Range too big. The sandbox blocks ranges larger than MAX_RANGE (100000).");
            Values v;
            for (Int i = 0; i < size; ++i) v.emplace_back(n[0] + i * n[2]);
            auto s = std::make_shared<Seq>(Seq::Range, std::move(v));
            s->text = "range(" + int_text(n[0]) + ", " + int_text(n[1]) + (n[2] == 1 ? "" : ", " + int_text(n[2])) + ")";
            return Value(std::move(s)); });
        g("dict", [](Args& a) {
            Value d = dict();
            for (const Value& v : a.list) { Args one{{v}}; py::attribute(d, "update")->object()->call(one); }
            for (const auto& [k, v] : a.named) d.dict()->set(k, v);
            return d; });
        g("namespace", [](Args& a) {
            auto n = std::make_shared<Namespace>();
            for (const Value& v : a.list) { Args one{{v}}; py::attribute(n->all, "update")->object()->call(one); }
            for (const auto& [k, v] : a.named) n->all.dict()->set(k, v);
            if (budget) budget->cleanup.push_back([w = std::weak_ptr(n)] { if (const auto s = w.lock()) s->all = Value(); });
            return Value(std::shared_ptr<Namespace>(n)); });
        g("joiner", [](Args& a) {
            const std::string by = str(bind(a, "Joiner.__init__", {"sep"}).get(0, ", "));
            return Value(std::make_shared<Named>("jinja2.utils.Joiner", "<jinja2.utils.Joiner object>", std::vector<std::pair<std::string, Value>>{{"sep", by}}, [by, used = false](Args&) mutable { const bool first = !used; used = true; return Value(first ? "" : by); })); });
        g("cycler", [](Args& a) {
            if (a.list.empty()) throw Error("RuntimeError", "at least one item has to be provided");
            struct Cycler : Object {
                Values items;
                size_t at = 0;
                std::string type() const override { return "jinja2.utils.Cycler"; }
                std::optional<Value> attribute(const std::string& n) override {
                    if (n == "current") return items[at];
                    if (n == "items") return tuple(items);
                    if (n == "pos") return at;
                    if (n == "reset") return function(n, [this, keep = shared_from_this()](Args&) { at = 0; return Value(); });
                    if (n == "next") return function(n, [this, keep = shared_from_this()](Args&) { const Value v = items[at]; at = (at + 1) % items.size(); return v; });
                    return {};
                }
            };
            auto c = std::make_shared<Cycler>();
            c->items = a.list;
            return Value(std::move(c)); });
        g("lipsum", [](Args& a) {
            const Bound b = bind(a, "generate_lorem_ipsum", {"n", "html", "min", "max"});
            static const std::vector<std::string> some{"a", "ac", "accumsan", "adipiscing", "aliquam", "amet", "ante", "arcu", "at", "auctor", "bibendum", "consectetuer", "dolor", "elit", "et", "euismod", "felis", "ipsum", "lectus", "lorem", "magna", "nulla", "sit", "velit", "vitae"};
            std::minstd_rand dice(std::random_device{}());
            const int n = int(std::clamp<Int>(to_int(b.get(0, 5)), 0, 100)), low = int(std::clamp<Int>(to_int(b.get(2, 20)), 1, 1000)), high = int(std::clamp<Int>(to_int(b.get(3, 100)), low + 1, 2000));
            const bool html = truth(b.get(1, true));
            std::string out;
            for (int p = 0; p < n; ++p) {
                std::string text;
                for (int i = low + int(dice() % unsigned(high - low)); i > 0; --i) text += (text.empty() ? "" : " ") + some[dice() % some.size()];
                text = capitalized(text) + ".";
                out += (p ? (html ? "\n" : "\n\n") : "") + (html ? "<p>" + text + "</p>" : text);
            }
            return Value(out, html); });
    }

    // --- statements ---

    void body(const std::vector<Node*>& all, At& at, std::string& out) {
        const Deeper guard;
        for (const Node* n : all) {
            step();
            statement(*n, at, out);
        }
    }
    At inner(const At& at) { return {std::make_shared<Scope>(Scope{at.scope}), at.page, false}; }

    void statement(const Node& n, At& at, std::string& out) {
        place = n.line;
        const bool silent = at.top && at.page->parent;  // the parent decides what is shown from here on
        switch (n.k) {
            case K::Data: if (!silent) put(out, string_view(n.s)); break;
            case K::Print: if (!silent) for (const Node* x : n.a) put(out, eval(*x, at)); break;
            case K::If: {
                for (const Node* arm : n.a) if (truth(eval(*arm->x, at))) return body(arm->body, at, out);
                body(n.other, at, out);
                break;
            }
            case K::For: loop(n, at, eval(*n.y, at), 0, silent ? *std::make_unique<std::string>() : out); break;
            case K::Set: assign(*n.x, eval(*n.y, at), at); break;
            case K::SetBlock: {
                std::string text;
                At in = inner(at);
                body(n.body, in, text);
                Value v = made(std::move(text));
                assign(*n.x, n.y ? filter_chain(*n.y, v, at) : v, at);
                break;
            }
            case K::With: {
                At in = inner(at);
                Values v;
                for (size_t i = 0; i < n.a.size(); i += 2) v.push_back(eval(*n.a[i + 1], at));
                for (size_t i = 0; i < n.a.size(); i += 2) assign(*n.a[i], v[i / 2], in);
                nested(n.body, in, silent, out);
                break;
            }
            case K::Autoescape: {
                At in = inner(at);
                const bool before = autoescape;
                autoescape = truth(eval(*n.x, at));
                nested(n.body, in, silent, out);
                autoescape = before;
                break;
            }
            case K::Block:
                if (!silent) block(at.page, n.s, 0, n.flag ? at.scope : at.page->root, out);
                break;
            case K::Extends: extend(n, at); break;
            case K::Include: if (!silent) include(n, at, out); break;
            case K::Import: case K::From: import(n, at); break;
            case K::Macro: at.scope->set(n.s, macro(n, n.s, at)); break;
            case K::CallBlock: {
                Args args = arguments(*n.x, at);
                const Value f = eval(*n.x->x, at);
                args.named.emplace_back("caller", macro(n, "caller", at));
                const Value v = call(f, args);
                if (!silent) put(out, v);
                break;
            }
            case K::FilterBlock: {
                std::string text;
                At in = inner(at);
                body(n.body, in, text);
                const Value v = filter_chain(*n.x, made(std::move(text)), at);
                if (!silent) put(out, v);
                break;
            }
            case K::Debug: {
                Value all = dict();
                Value context = dict();
                for (const Scope* s = at.scope.get(); s; s = s->outer.get())
                    for (const auto& [k, v] : s->vars) if (!context.dict()->find(k)) context.dict()->set(k, v);
                Values f, t;
                for (const auto& [k, x] : filters()) f.emplace_back(k);
                for (const auto& [k, x] : tests()) t.emplace_back(k);
                all.dict()->set("context", context), all.dict()->set("filters", list(f)), all.dict()->set("tests", list(t));
                if (!silent) put(out, Value(pretty(all)));
                break;
            }
            default: break;
        }
    }
    void nested(const std::vector<Node*>& all, At& in, bool silent, std::string& out) {
        std::string nowhere;
        body(all, in, silent ? nowhere : out);
    }

    void assign(const Node& to, const Value& v, At& at) {
        if (to.k == K::Name) {
            at.scope->set(to.s, v);
        } else if (to.k == K::NamespaceRef) {
            const Value ns = name(to.s, at);
            const auto n = ns.held<Namespace>();
            if (!n) at_run_time("cannot assign attribute on non-namespace object");
            n->all.dict()->set(to.names[0], v);
        } else {
            if (!v.seq() && !v.dict() && !v.text() && !v.object() && !v.missing()) fail("TypeError", "cannot unpack non-iterable " + short_name(v) + " object");
            const Values all = iterate(v);
            if (all.size() < to.a.size()) fail("ValueError", std::format("not enough values to unpack (expected {}, got {})", to.a.size(), all.size()));
            if (all.size() > to.a.size()) fail("ValueError", std::format("too many values to unpack (expected {}, got {})", to.a.size(), all.size()));
            for (size_t i = 0; i < all.size(); ++i) assign(*to.a[i], all[i], at);
        }
    }

    void loop(const Node& n, const At& at, const Value& over, int depth, std::string& out) {
        const Deeper guard;
        auto l = std::make_shared<Loop>(static_cast<Engine&>(*this));
        l->items = iterate(over), l->depth0 = depth;
        const auto no_loop = [&](At& in) {
            if (!find("loop", in)) in.scope->set("loop", undefined(std::format("'loop' is undefined. the filter section of a loop as well as the else block don't have access to the special 'loop' variable of the current loop.  Because there is no parent loop it's undefined.  Happened in loop on line {} in {}", n.line, quote_text(at.page->self->name.empty() ? "None" : at.page->self->name))));
        };
        if (n.z) {
            Values some;
            for (const Value& v : l->items) {
                At in = inner(at);
                assign(*n.x, v, in), no_loop(in);
                if (truth(eval(*n.z, in))) some.push_back(v);
            }
            l->items = std::move(some);
        }
        if (n.flag) l->again = [this, &n, at, depth](Args& a) {
            std::string text;
            loop(n, at, bind(a, "loop", {"iterable"}, 1).get(0), depth + 1, text);
            return made(std::move(text));
        };
        for (; l->index0 < l->items.size(); ++l->index0) {
            At in = inner(at);
            in.scope->set("loop", Value(std::shared_ptr<Loop>(l)));
            assign(*n.x, l->items[l->index0], in);
            body(n.body, in, out);
        }
        if (l->items.empty() && n.flag2) {
            At in = inner(at);
            no_loop(in), body(n.other, in, out);
        }
        l->again = {};
    }

    void block(const PageP& p, const std::string& name, size_t depth, const ScopeP& around, std::string& out) {
        const Deeper guard;
        const BlockUse use = p->blocks.at(name).at(depth);
        if (use.block->flag2) at_run_time("Required block " + quote_text(name) + " not found");
        At in{std::make_shared<Scope>(Scope{around}), p, false};
        in.scope->set("super", parent_block(p, name, depth + 1, around));
        const std::string before = place_name;
        place_name = use.of->name;
        body(use.block->body, in, out);
        place_name = before;
    }
    Value parent_block(const PageP& p, const std::string& name, size_t depth, const ScopeP& around) {
        if (depth >= p->blocks.at(name).size()) return undefined("there is no parent block called " + quote_text(name) + ".");
        return block_value(p, name, depth, around);
    }
    Value block_value(const PageP& p, const std::string& name, size_t depth, const ScopeP& around) {
        auto v = std::make_shared<Named>("jinja2.runtime.BlockReference", "<BlockReference " + quote_text(name) + ">", std::vector<std::pair<std::string, Value>>{}, [this, p, name, depth, around](Args&) {
            std::string text;
            block(p, name, depth, around, text);
            return made(std::move(text)); });
        if (depth + 1 < p->blocks.at(name).size()) v->attrs.emplace_back("super", block_value(p, name, depth + 1, around));
        return Value(std::move(v));
    }

    void extend(const Node& n, At& at) {
        if (at.page->parent) at_run_time("extended multiple times");
        const Value v = eval(*n.x, at);
        if (const Missing* m = v.missing()) m->fail();
        const auto t = load(str(v));
        for (const auto& [name, b] : t->blocks) {
            auto& all = at.page->blocks[name];
            if (all.size() > 100) fail("RecursionError", "maximum recursion depth exceeded");
            all.push_back({b, t});
        }
        at.page->parent = t;
    }
    void include(const Node& n, At& at, std::string& out) {
        std::shared_ptr<Template> t;
        const Value v = eval(*n.x, at);
        try { t = choose(v); } catch (const Error& e) {
            if (n.flag2 && (e.type == "TemplateNotFound" || e.type == "TemplatesNotFound")) return;
            throw;
        }
        std::string text;
        page(open(t, n.flag ? at.scope : globals), text);
        put(out, string_view(text));
    }
    void import(const Node& n, At& at) {
        const Value v = eval(*n.x, at);
        if (const Missing* m = v.missing()) m->fail();
        const auto t = load(str(v));
        Value module = n.flag || !modules.contains(t.get()) ? Value() : modules[t.get()];
        if (module.none()) {
            std::string text;
            const PageP p = open(t, n.flag ? at.scope : globals);
            page(p, text);
            auto m = std::make_shared<Named>("jinja2.environment.TemplateModule", "<TemplateModule " + quote_text(t->name) + ">");
            for (const auto& [k, x] : p->root->vars) if (!k.starts_with('_')) m->attrs.emplace_back(k, x);
            m->text = text, module = Value(m);
            circles.push_back(p->root);
            if (!n.flag) modules[t.get()] = module;
        }
        if (n.k == K::Import) { circles.push_back(at.scope); return at.scope->set(n.s, module); }
        for (size_t i = 0; i < n.names.size(); i += 2) {
            auto x = module.object()->attribute(n.names[i]);
            const std::string here = at.page->self->name;
            at.scope->set(n.names[i + 1], x ? *x : undefined(std::format("the template {} (imported on line {} in {}) does not export the requested name {}", quote_text(t->name), n.line, here.empty() ? "an unknown template" : quote_text(here), quote_text(n.names[i]))));
        }
    }

    Value macro(const Node& n, const std::string& name, const At& at) {
        circles.push_back(at.scope);
        const auto speaks_of = [&n](const char* w) { return std::ranges::any_of(n.named, [&](const auto& x) { return x.first == w; }); };
        const bool caller = speaks_of("caller"), rest = speaks_of("varargs"), named = speaks_of("kwargs");
        Values params;
        for (const auto& p : n.names) params.emplace_back(p);
        const bool escaping = autoescape;
        const std::string from = place_name;
        return Value(std::make_shared<Named>("jinja2.runtime.Macro", n.k == K::CallBlock ? "<Macro 'caller'>" : "<Macro " + quote_text(name) + ">",
            std::vector<std::pair<std::string, Value>>{{"name", name}, {"arguments", tuple(params)}, {"catch_kwargs", named}, {"catch_varargs", rest}, {"caller", caller}},
            [this, &n, name, at, caller, rest, named, escaping, from](Args& a) {
            const Deeper guard;
            At in = inner(at);
            const size_t count = n.names.size();
            const auto taken = [&](const std::string& key) -> std::optional<Value> {
                const auto it = std::ranges::find(a.named, key, &std::pair<std::string, Value>::first);
                if (it == a.named.end()) return {};
                Value v = it->second;
                a.named.erase(it);
                return v;
            };
            std::vector<std::optional<Value>> given(count);
            for (size_t i = 0; i < count; ++i) given[i] = i < a.list.size() ? std::optional(a.list[i]) : taken(n.names[i]);
            if (caller) in.scope->set("caller", taken("caller").value_or(undefined("No caller defined")));
            if (named) {
                Value all = dict();
                for (const auto& [k, v] : a.named) all.dict()->set(k, v);
                in.scope->set("kwargs", all);
            } else if (!a.named.empty())
                fail("TypeError", a.named.front().first == "caller" ? "macro " + quote_text(name) + " was invoked with two values for the special caller argument. This is most likely a bug." : "macro " + quote_text(name) + " takes no keyword argument " + quote_text(a.named.front().first));
            if (rest) in.scope->set("varargs", tuple(Values(a.list.begin() + long(std::min(count, a.list.size())), a.list.end())));
            else if (a.list.size() > count) fail("TypeError", std::format("macro {} takes not more than {} argument(s)", quote_text(name), count));
            const bool before = autoescape;
            const std::string where = place_name;
            autoescape = escaping, place_name = from;
            for (size_t i = 0; i < count; ++i) {
                const size_t defaults = count - n.a.size();
                in.scope->set(n.names[i], given[i] ? *given[i] : i >= defaults ? eval(*n.a[i - defaults], in) : undefined("parameter " + quote_text(n.names[i]) + " was not provided"));
            }
            std::string text;
            body(n.body, in, text);
            autoescape = before, place_name = where;
            return Value(std::move(text), before);
        }));
    }

    // --- expressions ---

    Value* find(const std::string& n, const At& at) {
        for (Scope* s = at.scope.get(); s; s = s->outer.get()) if (Value* v = s->own(n)) return v;
        return nullptr;
    }
    Value name(const std::string& n, const At& at) {
        if (const Value* v = find(n, at)) return *v;
        if (n == "self") {
            std::vector<std::pair<std::string, Value>> all;
            for (const auto& [b, x] : at.page->blocks) all.emplace_back(b, block_value(at.page, b, 0, at.page->root));
            return Value(std::make_shared<Named>("jinja2.runtime.TemplateReference", "<TemplateReference " + quote_text(at.page->self->name) + ">", all));
        }
        return no_name(n);
    }

    Args arguments(const Node& n, const At& at) {
        Args out;
        out.list.reserve(n.a.size());
        for (const Node* x : n.a) out.list.push_back(eval(*x, at));
        for (const auto& [k, x] : n.named) out.named.emplace_back(k, eval(*x, at));
        if (n.star) for (Value& v : iterate(eval(*n.star, at))) out.list.push_back(std::move(v));
        if (n.stars) {
            const Value more = eval(*n.stars, at);
            if (!more.dict()) fail("TypeError", "argument after ** must be a mapping, not " + short_name(more));
            for (const auto& [k, v] : more.dict()->items) {
                if (!k.text()) fail("TypeError", "keywords must be strings");
                if (std::ranges::any_of(out.named, [&](const auto& x) { return x.first == k.as_text(); })) fail("TypeError", "got multiple values for keyword argument " + quote_text(k.as_text()));
                out.named.emplace_back(k.as_text(), v);
            }
        }
        return out;
    }
    Value filter_chain(const Node& n, const Value& start, const At& at) {  // of a block: the innermost filter gets the text
        const Value v = n.x ? filter_chain(*n.x, start, at) : start;
        Args args = arguments(n, at);
        return n.filter ? n.filter(*this, v, args) : filter(n.s, v, args);
    }

    bool compared(const std::string& op, const Value& a, const Value& b) {
        step();
        if (op == "==") return equal(a, b);
        if (op == "!=") return !equal(a, b);
        if (op == "in") return contains(b, a);
        if (op == "not in") return !contains(b, a);
        const int r = compare(a, b, op.c_str());
        return r != 2 && (op == "<" ? r < 0 : op == "<=" ? r <= 0 : op == ">" ? r > 0 : r >= 0);
    }
    Value comparison(const Node& n, const At& at) {
        Value left = eval(*n.x, at);
        for (size_t i = 0; i < n.a.size(); ++i) {
            Value right = eval(*n.a[i], at);
            if (!compared(n.names[i], left, right)) return false;
            left = std::move(right);
        }
        return true;
    }
    Value concat(const Node& n, const At& at) {
        std::string plain;
        Values parts;
        bool html = false;
        for (const Node* x : n.a) parts.push_back(eval(*x, at)), html |= autoescape && parts.back().safe();
        for (const Value& v : parts) plain += html ? escape(v) : str(v);
        return Value(std::move(plain), html);
    }
    Value collection(const Node& n, const At& at) {
        if (n.k == K::Dict) {
            Value d = dict();
            for (size_t i = 0; i < n.a.size(); i += 2) { const Value k = eval(*n.a[i], at); d.dict()->set(k, eval(*n.a[i + 1], at)); }
            return d;
        }
        Values v;
        v.reserve(n.a.size());
        for (const Node* x : n.a) v.push_back(eval(*x, at));
        return n.k == K::Tuple ? tuple(std::move(v)) : list(std::move(v));
    }
    Value part(const Node& n, const At& at) {
        const Value of = eval(*n.x, at);
        if (n.y->k != K::Slice) return item(of, eval(*n.y, at));
        if (const Missing* m = of.missing()) { if (m->kind == Missing::Chainable) return of; m->fail(); }
        const auto edge = [&](const Node* x) { return x ? eval(*x, at) : Value(); };
        const Value from = edge(n.y->x), to = edge(n.y->y), by = edge(n.y->z);
        if (!of.text() && !of.seq() && !of.object()) return no_part(of, Value("slice(" + py::repr(from) + ", " + py::repr(to) + ", " + py::repr(by) + ")"));
        return slice(of, from, to, by);
    }
    Value apply(const Node& n, const At& at) {
        if (n.k == K::Call) {
            const Value f = eval(*n.x, at);
            Args args = arguments(n, at);
            return call(f, args);
        }
        const Value v = eval(*n.x, at);
        Args args = arguments(n, at);
        if (n.k == K::Filter) return n.filter ? n.filter(*this, v, args) : filter(n.s, v, args);
        return n.test ? n.test(*this, v, args) : test(n.s, v, args);
    }

    Value eval(const Node& n, const At& at) {
        const Deeper guard;
        step();
        switch (n.k) {
            case K::Const: return n.v;
            case K::Name: return name(n.s, at);
            case K::Tuple: case K::List: case K::Dict: return collection(n, at);
            case K::And: { Value v = eval(*n.x, at); return truth(v) ? eval(*n.y, at) : v; }
            case K::Or: { Value v = eval(*n.x, at); return truth(v) ? v : eval(*n.y, at); }
            case K::Not: return !truth(eval(*n.x, at));
            case K::Compare: return comparison(n, at);
            case K::Binary: { const Value a = eval(*n.x, at); return binary(n.s, a, eval(*n.y, at)); }
            case K::Negative: return negative(eval(*n.x, at));
            case K::Positive: { const Value v = eval(*n.x, at); if (!v.number()) (void)negative(v); return v.boolean() ? Value(v.as_int()) : v; }
            case K::Concat: return concat(n, at);
            case K::Cond:
                if (truth(eval(*n.x, at))) return eval(*n.y, at);
                return n.z ? eval(*n.z, at) : undefined(std::format("the inline if-expression on line {} evaluated to false and no else section was defined.", n.line));
            case K::Attribute: return attribute(eval(*n.x, at), n.s);
            case K::Item: return part(n, at);
            case K::Call: case K::Filter: case K::Test: return apply(n, at);
            default: return {};
        }
    }
};

struct Limits {  // of one rendering; those inside another count against the outer one
    Budget own;
    Budget* before = budget;
    Limits() { if (!budget) budget = &own; }
    ~Limits() {
        for (size_t i = 0; i < own.cleanup.size(); ++i) own.cleanup[i]();
        budget = before;
    }
};

}  // namespace

std::string render(const std::string& source, const Context& context, const Options& options) {
    const Limits limits;
    if (source.find(options.block_start) == std::string::npos && source.find(options.variable_start) == std::string::npos && source.find(options.comment_start) == std::string::npos && options.line_comment.empty() && options.line_statement.empty() && source.find('\r') == std::string::npos && options.newline == "\n")
        return source.ends_with('\n') && !options.keep_trailing_newline ? source.substr(0, source.size() - 1) : source;
    Renderer r(options);
    return r.run(source, context);
}
void check(const std::string& source, const Options& options) {
    const Limits limits;
    (void)Parser(source, options, options.name).run();
}

Options options_from(const Json& params) {
    Options o;
    if (!params.is_object()) return o;
    const auto on = [](const Json& v) { return truth(from_json(v)); };
    static const std::map<std::string, bool Options::*> flags{{"autoescape", &Options::autoescape}, {"trim_blocks", &Options::trim_blocks}, {"lstrip_blocks", &Options::lstrip_blocks}, {"keep_trailing_newline", &Options::keep_trailing_newline}};
    static const std::map<std::string, std::string Options::*> texts{{"block_start_string", &Options::block_start}, {"block_end_string", &Options::block_end}, {"variable_start_string", &Options::variable_start}, {"variable_end_string", &Options::variable_end},
        {"comment_start_string", &Options::comment_start}, {"comment_end_string", &Options::comment_end}, {"line_statement_prefix", &Options::line_statement}, {"line_comment_prefix", &Options::line_comment}, {"newline_sequence", &Options::newline}};
    for (const auto& [k, v] : params.items()) {
        if (const auto f = flags.find(k); f != flags.end()) o.*f->second = on(v);
        else if (const auto t = texts.find(k); t != texts.end()) {
            const bool optional = k == "line_statement_prefix" || k == "line_comment_prefix";
            if (v.is_string()) o.*t->second = v.get<std::string>();
            else if (!optional || !v.is_null()) fail("TypeError", "expected string for '" + k + "'");
        } else if (k == "undefined" && v.is_string()) {
            const std::string u = v;
            o.undefined = u == "jinja2.StrictUndefined" ? Missing::Strict : u == "jinja2.ChainableUndefined" ? Missing::Chainable : u == "jinja2.DebugUndefined" ? Missing::Debug : Missing::Plain;
        }
    }
    if (o.block_start.empty() || o.variable_start.empty() || o.comment_start.empty() || o.block_start == o.variable_start || o.variable_start == o.comment_start || o.block_start == o.comment_start)
        fail("AssertionError", "block, variable and comment start strings must be different");
    if (o.block_end.empty() || o.variable_end.empty() || o.comment_end.empty()) fail("AssertionError", "block, variable and comment end strings must not be empty");
    if (o.newline != "\n" && o.newline != "\r\n" && o.newline != "\r") fail("AssertionError", "newline_sequence set to unknown line ending string.");
    return o;
}

std::string error_text(const Error& e, bool debug) {
    const std::string what = e.type + ": " + e.what();
    if (debug) return "Traceback (most recent call last):\n" + e.trace + (e.of_template ? "jinja2.exceptions." : "") + what + "\n";
    if (!e.of_template) return what;
    return what + (e.source.empty() ? "" : "\nTemplate: " + e.source) + (e.line ? "\nLine: " + std::to_string(e.line) : "");
}

}  // namespace nbx::jinja
