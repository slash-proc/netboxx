#include "core/markdown.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <optional>

namespace nbx {
namespace {

using std::string;
using std::string_view;
using Lines = std::vector<string>;

constexpr size_t longest = 512 * 1024;
constexpr int deepest = 12;

string_view trim(string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}
bool blank(string_view s) { return trim(s).empty(); }
size_t indent(string_view s) { return std::min(s.find_first_not_of(' '), s.size()); }
bool word(char c) { return std::isalnum(static_cast<unsigned char>(c)) || (static_cast<unsigned char>(c) & 0x80); }

class Renderer {
public:
    explicit Renderer(const std::vector<string>& schemes) : schemes_(schemes) {}

    string run(const string& text) {
        Lines lines(1);
        for (const char c : text) {
            if (c == '\n') lines.emplace_back();
            else if (c == '\t') lines.back().append(4 - lines.back().size() % 4, ' ');
            else if (c != '\r') lines.back() += c;
        }
        std::erase_if(lines, [&](const string& l) { return definition(l); });
        return blocks(lines, 0);
    }

private:
    struct Target { string url, title; };

    // [name]: address "title"
    bool definition(const string& line) {
        const string_view s = trim(line);
        const auto close = s.find("]:");
        if (indent(line) > 3 || !s.starts_with('[') || close == string_view::npos || close < 2) return false;
        const string_view rest = trim(s.substr(close + 2));
        if (rest.empty()) return false;
        links_[lower(s.substr(1, close - 1))] = target(rest);
        return true;
    }
    static string lower(string_view s) {
        string out(s);
        std::ranges::transform(out, out.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return out;
    }
    static Target target(string_view s) {
        s = trim(s);
        const auto space = s.starts_with('<') ? s.find('>') : s.find(' ');
        string_view url = s.substr(0, space), title = space == string_view::npos ? "" : trim(s.substr(space + 1));
        if (url.starts_with('<')) url.remove_prefix(1);
        if (title.size() > 1 && (title.front() == '"' || title.front() == '\'') && title.back() == title.front()) title = title.substr(1, title.size() - 2);
        else if (!title.empty()) url = "";  // an address with a blank in it is none
        return {string(url), string(title)};
    }

    // --- blocks ---

    static int heading(string_view s) {
        const auto n = std::min(s.find_first_not_of('#'), s.size());
        return n >= 1 && n <= 6 && (s.size() == n || s[n] == ' ') ? int(n) : 0;
    }
    static bool rule(string_view s) {
        s = trim(s);
        return s.size() >= 3 && (s[0] == '-' || s[0] == '*' || s[0] == '_') && std::ranges::all_of(s, [&](char c) { return c == s[0] || c == ' '; }) && std::ranges::count(s, s[0]) >= 3;
    }
    static string_view fence(string_view s) {
        s = s.substr(indent(s));
        const auto n = s.empty() ? 0 : std::min(s.find_first_not_of(s[0]), s.size());
        return n >= 3 && (s[0] == '`' || s[0] == '~') && s.substr(n).find('`') == string_view::npos ? s.substr(0, n) : string_view();
    }
    struct Marker { bool ordered; size_t width; string number; };  // width: where the item's text starts
    static std::optional<Marker> marker(string_view s) {
        const size_t at = indent(s);
        if (at + 1 >= s.size() || rule(s)) return {};
        if ((s[at] == '-' || s[at] == '*' || s[at] == '+') && s[at + 1] == ' ') return Marker{false, at + 1 + std::min<size_t>(indent(s.substr(at + 1)), 4), ""};
        size_t n = at;
        while (n < s.size() && std::isdigit(static_cast<unsigned char>(s[n]))) ++n;
        if (n > at && n - at < 9 && n + 1 < s.size() && (s[n] == '.' || s[n] == ')') && s[n + 1] == ' ') return Marker{true, n + 1 + std::min<size_t>(indent(s.substr(n + 1)), 4), string(s.substr(at, n - at))};
        return {};
    }
    static std::vector<string> table_cells(string_view s) {
        s = trim(s);
        if (s.starts_with('|')) s.remove_prefix(1);
        if (s.ends_with('|') && !s.ends_with("\\|")) s.remove_suffix(1);
        std::vector<string> cells(1);
        bool code = false;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == '|') cells.back() += '|', ++i;
            else if (s[i] == '|' && !code) cells.emplace_back();
            else code ^= s[i] == '`', cells.back() += s[i];
        }
        return cells;
    }
    static bool table_line(string_view s) {
        s = trim(s);
        return s.find('-') != string_view::npos && s.find('|') != string_view::npos && s.find_first_not_of("|-: ") == string_view::npos;
    }

    string blocks(const Lines& in, int depth, bool tight = false) {
        string out;
        for (size_t i = 0; i < in.size();) {
            const string& line = in[i];
            if (blank(line)) { ++i; continue; }
            if (depth >= deepest) { out += "<p>" + escape_html(line) + "</p>\n", ++i; continue; }
            const size_t at = indent(line);
            if (const string_view mark = fence(line); at < 4 && !mark.empty()) {
                string code;
                for (++i; i < in.size(); ++i) {
                    if (const string_view s = trim(in[i]); s.size() >= mark.size() && s.find_first_not_of(mark[0]) == string_view::npos) { ++i; break; }
                    code += in[i].substr(std::min(at, indent(in[i]))) + "\n";
                }
                out += "<pre><code>" + escape_html(code) + "</code></pre>\n";
            } else if (at >= 4) {
                string code;
                size_t end = i;
                for (size_t k = i; k < in.size() && (blank(in[k]) || indent(in[k]) >= 4); ++k)
                    if (!blank(in[k])) end = k + 1;
                for (; i < end; ++i) code += (in[i].size() > 4 ? in[i].substr(4) : "") + "\n";
                out += "<pre><code>" + escape_html(code) + "</code></pre>\n";
            } else if (const int level = heading(string_view(line).substr(at))) {
                string_view s = trim(string_view(line).substr(at + size_t(level)));
                while (s.ends_with('#')) s.remove_suffix(1);
                const string tag = "h" + std::to_string(std::min(level + 2, 6));  // the page's own headings come first
                out += "<" + tag + ">" + inlines(trim(s)) + "</" + tag + ">\n", ++i;
            } else if (rule(line)) {
                out += "<hr>\n", ++i;
            } else if (line[at] == '>') {
                Lines inner;
                for (; i < in.size() && !blank(in[i]); ++i) {
                    string_view s = string_view(in[i]).substr(indent(in[i]));
                    if (s.starts_with('>')) s.remove_prefix(s.starts_with("> ") ? 2 : 1);
                    inner.emplace_back(s);
                }
                out += "<blockquote>\n" + blocks(inner, depth + 1) + "</blockquote>\n";
            } else if (const auto first = marker(line)) {
                out += list(in, i, *first, depth);
            } else if (i + 1 < in.size() && line.find('|') != string::npos && table_line(in[i + 1]) && table_cells(line).size() == table_cells(in[i + 1]).size()) {
                out += table(in, i);
            } else if (i + 1 < in.size() && string_view(in[i + 1]).substr(indent(in[i + 1])).starts_with(": ")) {
                out += "<dl><dt>" + inlines(trim(line)) + "</dt>";
                for (++i; i < in.size() && string_view(in[i]).substr(indent(in[i])).starts_with(": "); ++i) out += "<dd>" + inlines(trim(string_view(in[i]).substr(indent(in[i]) + 2))) + "</dd>";
                out += "</dl>\n";
            } else {
                string text = line.substr(at);
                int under = 0;
                for (++i; i < in.size() && !blank(in[i]); ++i) {
                    const string_view s = trim(in[i]);
                    if (s.find_first_not_of(s[0]) == string_view::npos && (s[0] == '=' || (s[0] == '-' && s.size() > 1))) { under = s[0] == '=' ? 1 : 2, ++i; break; }
                    if (indent(in[i]) < 4 && (heading(s) || rule(s) || s[0] == '>' || !fence(in[i]).empty() || (marker(in[i]) && (!marker(in[i])->ordered || marker(in[i])->number == "1")))) break;
                    text += "\n" + in[i].substr(indent(in[i]));
                }
                const string body = inlines(string_view(text).substr(0, text.find_last_not_of(' ') + 1));
                if (under) out += under == 1 ? "<h3>" + body + "</h3>\n" : "<h4>" + body + "</h4>\n";
                else out += tight ? body + "\n" : "<p>" + body + "</p>\n";
            }
        }
        return out;
    }

    string list(const Lines& in, size_t& i, const Marker& first, int depth) {
        const size_t base = indent(in[i]);
        std::vector<Lines> items;
        bool loose = false, gap = false;
        size_t width = first.width;
        for (; i < in.size(); ++i) {
            if (blank(in[i])) {
                gap = true;
                if (!items.empty()) items.back().emplace_back();
                continue;
            }
            const auto m = marker(in[i]);
            if (m && indent(in[i]) < base + 2 && indent(in[i]) + 2 > base) {
                if (m->ordered != first.ordered) break;
                loose |= gap && !items.empty();
                width = m->width;
                items.push_back({in[i].substr(width)});
            } else if (indent(in[i]) >= base + 2) {
                loose |= gap && indent(in[i]) < width + 2 && !m;
                items.back().push_back(in[i].substr(std::min(indent(in[i]), width)));
            } else if (!gap) items.back().push_back(in[i]);  // a line that carries on without being indented
            else break;
            gap = false;
        }
        const string tag = first.ordered ? "ol" : "ul";
        string out = "<" + tag + (first.ordered && first.number != "1" ? " start=\"" + first.number + "\"" : "") + ">\n";
        for (Lines& item : items) {
            string body = blocks(item, depth + 1, !loose);
            string box;
            for (const auto& [mark, on] : {std::pair{"[ ] ", ""}, {"[x] ", " checked"}, {"[X] ", " checked"}})
                if (const string start = (loose ? "<p>" : "") + string(mark); body.starts_with(start)) box = string("<input type=\"checkbox\" disabled") + on + "> ", body.replace(0, start.size(), loose ? "<p>" + box : box);
            out += "<li>" + body + "</li>\n";
        }
        return out + "</" + tag + ">\n";
    }

    string table(const Lines& in, size_t& i) {
        const auto head = table_cells(in[i]), marks = table_cells(in[i + 1]);
        std::vector<string> align;
        for (const string& m : marks) {
            const string_view s = trim(m);
            const bool left = s.starts_with(':'), right = s.ends_with(':');
            align.push_back(left && right ? " align=\"center\"" : right ? " align=\"right\"" : left ? " align=\"left\"" : "");
        }
        const auto row = [&](const std::vector<string>& cells, const char* tag) {
            string out = "<tr>";
            for (size_t k = 0; k < align.size(); ++k) out += "<" + string(tag) + align[k] + ">" + (k < cells.size() ? inlines(trim(cells[k])) : "") + "</" + tag + ">";
            return out + "</tr>\n";
        };
        string out = "<table>\n<thead>\n" + row(head, "th") + "</thead>\n<tbody>\n";
        for (i += 2; i < in.size() && !blank(in[i]) && in[i].find('|') != string::npos; ++i) out += row(table_cells(in[i]), "td");
        return out + "</tbody>\n</table>\n";
    }

    // --- inside a line ---

    string anchor(const Target& to, const string& html) const {
        if (!safe_link(to.url, schemes_)) return html;
        return "<a href=\"" + escape_html(to.url) + "\"" + (to.title.empty() ? "" : " title=\"" + escape_html(to.title) + "\"") + " rel=\"noopener noreferrer\">" + html + "</a>";
    }

    string inlines(string_view s, int depth = 0) {
        if (depth >= deepest) return escape_html(s);
        string out;
        std::map<string, size_t, std::less<>> missing;  // what does not occur again, so nothing is searched for twice in vain
        const auto find = [&](const string& what, size_t from) {
            if (missing.contains(what)) return string_view::npos;
            const auto at = s.find(what, from);
            if (at == string_view::npos) missing.emplace(what, from);
            return at;
        };
        for (size_t i = 0; i < s.size();) {
            const char c = s[i];
            if (c == '\\' && i + 1 < s.size() && s[i + 1] == '\n') { out += "<br>\n", i += 2; continue; }
            if (c == '\\' && i + 1 < s.size() && std::ispunct(static_cast<unsigned char>(s[i + 1]))) { out += escape_html(s.substr(i + 1, 1)), i += 2; continue; }
            if (c == ' ' && s.substr(i).starts_with("  ")) {
                const auto end = std::min(s.find_first_not_of(' ', i), s.size());
                if (end < s.size() && s[end] == '\n') { out += "<br>\n", i = end + 1; continue; }
            }
            if (c == '`') {
                const auto n = std::min(s.find_first_not_of('`', i), s.size()) - i;
                const string ticks(n, '`');
                size_t end = find(ticks, i + n);
                while (end != string_view::npos && end + n < s.size() && s[end + n] == '`') end = find(ticks, std::min(s.find_first_not_of('`', end), s.size()));
                if (end != string_view::npos) { out += "<code>" + escape_html(trim(s.substr(i + n, end - i - n))) + "</code>", i = end + n; continue; }
                out += ticks, i += n;
                continue;
            }
            if (c == '[' || (c == '!' && i + 1 < s.size() && s[i + 1] == '[')) {
                if (const auto [html, length] = link(s.substr(i), depth); length) { out += html, i += length; continue; }
            }
            if (c == '<') {
                const auto end = find(">", i);
                if (end != string_view::npos && end - i < 2000) {
                    const string url(s.substr(i + 1, end - i - 1));
                    if (url.find_first_of(" \n<") == string::npos && (url.contains("://") || url.contains('@'))) {
                        out += anchor({url.contains("://") || url.starts_with("mailto:") ? url : "mailto:" + url, ""}, escape_html(url)), i = end + 1;
                        continue;
                    }
                    if (const string tag = lower(url); tag == "br" || tag == "br/" || tag == "br /") { out += "<br>", i = end + 1; continue; }
                }
            }
            if (c == '*' || c == '_' || (c == '~' && s.substr(i).starts_with("~~"))) {
                const size_t run = std::min(s.find_first_not_of(c, i), s.size()) - i;
                const bool opens = i + run < s.size() && !std::isspace(static_cast<unsigned char>(s[i + run])) && !(c == '_' && i && word(s[i - 1]));
                bool done = false;
                for (size_t n = c == '~' ? 2 : std::min<size_t>(run, 3); opens && run <= 3 && n >= (c == '~' ? 2u : 1u) && !done; --n) {
                    if (n != run) break;
                    const string mark(n, c);
                    for (size_t end = find(mark, i + n), tries = 0; end != string_view::npos && tries < 50; end = find(mark, end + 1), ++tries) {
                        if (end == i + n || std::isspace(static_cast<unsigned char>(s[end - 1])) || s[end - 1] == '\\') continue;
                        if (end + n < s.size() && (s[end + n] == c || (c == '_' && word(s[end + n])))) {  // part of a longer run
                            end = std::min(s.find_first_not_of(c, end), s.size()) - 1;
                            continue;
                        }
                        if (s[end - 1] == c) continue;
                        const string inner = inlines(s.substr(i + n, end - i - n), depth + 1);
                        out += c == '~' ? "<del>" + inner + "</del>" : n == 1 ? "<em>" + inner + "</em>" : n == 2 ? "<strong>" + inner + "</strong>" : "<strong><em>" + inner + "</em></strong>";
                        i = end + n, done = true;
                        break;
                    }
                }
                if (done) continue;
                out.append(run, c), i += run;
                continue;
            }
            const size_t next = std::min(s.find_first_of("\\ `[!<*_~", i + 1), s.size());
            out += escape_html(s.substr(i, next - i)), i = next;
        }
        return out;
    }

    // [text](address "title"), [text][name], [name], each also as a picture with ! in front
    std::pair<string, size_t> link(string_view s, int depth) {
        const bool picture = s[0] == '!';
        size_t close = picture ? 1 : 0;
        for (int open = 0; close < s.size() && close < 4000; ++close) {
            if (s[close] == '\\') ++close;
            else if (s[close] == '[') ++open;
            else if (s[close] == ']' && --open == 0) break;
        }
        if (close >= s.size() || s[close] != ']') return {"", 0};
        const string_view text = s.substr(picture ? 2 : 1, close - (picture ? 2 : 1));
        Target to;
        size_t end = close + 1;
        if (end < s.size() && s[end] == '(') {
            int open = 0;
            size_t stop = end;
            for (; stop < s.size() && stop < end + 4000; ++stop)
                if (s[stop] == '(') ++open;
                else if (s[stop] == ')' && --open == 0) break;
            if (stop >= s.size() || s[stop] != ')') return {"", 0};
            to = target(s.substr(end + 1, stop - end - 1)), end = stop + 1;
        } else {
            string name = lower(text);
            if (end < s.size() && s[end] == '[')
                if (const auto stop = s.find(']', end); stop != string_view::npos) {
                    if (stop > end + 1) name = lower(s.substr(end + 1, stop - end - 1));
                    end = stop + 1;
                }
            const auto known = links_.find(name);
            if (known == links_.end()) return {"", 0};
            to = known->second;
        }
        if (!picture) return {anchor(to, inlines(text, depth + 1)), end};
        if (to.url.starts_with('/') && safe_link(to.url, schemes_)) return {"<img src=\"" + escape_html(to.url) + "\" alt=\"" + escape_html(text) + "\" loading=\"lazy\">", end};
        return {anchor(to, escape_html(text.empty() ? string_view(to.url) : text)), end};  // pictures from elsewhere would tell others who reads this
    }

    const std::vector<string>& schemes_;
    std::map<string, Target> links_;
};

}  // namespace

string escape_html(string_view text) {
    string out;
    out.reserve(text.size());
    for (const char c : text) switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&#39;"; break;
        default: out += c;
    }
    return out;
}

bool safe_link(const string& url, const std::vector<string>& schemes) {
    // Browsers skip control characters and blanks inside a scheme, so none may be there at all.
    if (url.empty() || std::ranges::any_of(url, [](unsigned char c) { return c <= ' ' || c == 127 || c == '\\'; })) return false;
    const auto colon = url.find(':'), other = url.find_first_of("/?#");
    if (colon == string::npos || other < colon) return true;
    string scheme = url.substr(0, colon);
    std::ranges::transform(scheme, scheme.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return std::ranges::contains(schemes, scheme);
}

string markdown_html(const string& text, const std::vector<string>& schemes) {
    if (text.size() > longest) return "<pre>" + escape_html(text) + "</pre>";
    return Renderer(schemes).run(text);
}

}  // namespace nbx
