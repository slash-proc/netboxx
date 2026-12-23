#include <chrono>

#include "core/markdown.hpp"
#include "core/preferences.hpp"
#include "bench.hpp"

int main(int, char** argv) {
    const auto md = [](const std::string& s) { return markdown_html(s); };
    same(md("Hello *you* and **all** of ~~them~~ ***now***"), "<p>Hello <em>you</em> and <strong>all</strong> of <del>them</del> <strong><em>now</em></strong></p>\n", "emphasis");
    same(md("snake_case_name and 2 * 3 * 4"), "<p>snake_case_name and 2 * 3 * 4</p>\n", "signs that are not emphasis");
    same(md("**a *b* c**"), "<p><strong>a <em>b</em> c</strong></p>\n", "nested emphasis");
    same(md("# One\nText\n\nTwo\n---"), "<h3>One</h3>\n<p>Text</p>\n<h4>Two</h4>\n", "headings");
    same(md("- a\n- b\n  - c\n- d"), "<ul>\n<li>a\n</li>\n<li>b\n<ul>\n<li>c\n</li>\n</ul>\n</li>\n<li>d\n</li>\n</ul>\n", "lists");
    same(md("3. a\n4. b"), "<ol start=\"3\">\n<li>a\n</li>\n<li>b\n</li>\n</ol>\n", "numbers");
    same(md("```\n<b>*x*\n```"), "<pre><code>&lt;b&gt;*x*\n</code></pre>\n", "code");
    same(md("Use `a < b` or ``c ` d``"), "<p>Use <code>a &lt; b</code> or <code>c ` d</code></p>\n", "code in a line");
    same(md("| a | b |\n|---|--:|\n| 1 | `x|y` |"), "<table>\n<thead>\n<tr><th>a</th><th align=\"right\">b</th></tr>\n</thead>\n<tbody>\n<tr><td>1</td><td align=\"right\"><code>x|y</code></td></tr>\n</tbody>\n</table>\n", "tables");
    same(md("> q\n> r"), "<blockquote>\n<p>q\nr</p>\n</blockquote>\n", "quotes");
    same(md("a  \nb"), "<p>a<br>\nb</p>\n", "a line break");
    same(md("[x](https://example.com/?a=1&b=2 \"T\")"), "<p><a href=\"https://example.com/?a=1&amp;b=2\" title=\"T\" rel=\"noopener noreferrer\">x</a></p>\n", "links");
    same(md("[x][1]\n\n[1]: /dcim/sites/"), "<p><a href=\"/dcim/sites/\" rel=\"noopener noreferrer\">x</a></p>\n", "links by name");
    same(md("[x](javascript:alert(1)) [y](JavaScript:alert) [z](java\tscript:a)"), "<p>x y z</p>\n", "no scripts in links");
    same(md("<script>alert(1)</script> <img src=x onerror=a>"), "<p>&lt;script&gt;alert(1)&lt;/script&gt; &lt;img src=x onerror=a&gt;</p>\n", "HTML is text");
    same(md("[a](https://x/\"onmouseover=\"b)").contains("\"onmouseover"), false, "no way out of an attribute");
    same(md("![p](/media/a.png) ![q](https://e.com/b.png)"), "<p><img src=\"/media/a.png\" alt=\"p\" loading=\"lazy\"> <a href=\"https://e.com/b.png\" rel=\"noopener noreferrer\">q</a></p>\n", "pictures");
    same(safe_link("vbscript:x", {"http"}) || safe_link("//a\nb", {"http"}) || safe_link("data:text/html,x", {"http"}), false, "addresses that are refused");
    for (const char* s : {"*", "_", "[", "`", "~~", "> ", "- ", "![", "<", "**a", "|", "(", "[a](", "\\", "*a _b "}) {  // must not take forever
        std::string many;
        while (many.size() < 60000) many += s;
        const auto before = std::chrono::steady_clock::now();
        md(many);
        const auto took = std::chrono::duration<double>(std::chrono::steady_clock::now() - before).count();
        same(took < 1, true, std::string("60 KB of ") + s + " took " + std::to_string(took));
    }

    Bench b(argv[1]);
    Store& s = *b.store;
    same(preference(s, "pagination.per_page", 25), 25, "nothing set yet");
    same(set_preference(s, "pagination.per_page", 100), true, "setting one");
    same(set_preference(s, "tables.SiteTable.columns", {"name", "status"}), true, "and another");
    same(preferences(s), Json::parse(R"({"pagination":{"per_page":100},"tables":{"SiteTable":{"columns":["name","status"]}}})"), "both are there");
    same(set_preference(s, "pagination.per_page.x", 1) || set_preference(s, "pagination", 1), false, "names cannot be both");
    set_preference(s, "tables.SiteTable", nullptr);
    same(preference(s, "tables.SiteTable.columns"), nullptr, "removing");
    return report();
}
