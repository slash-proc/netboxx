// News feeds: which addresses may be asked, and what is made of what comes back.
#include "extras/feeds.hpp"
#include "check.hpp"

using namespace nbx;

int main() {
    for (const char* ip : {"1.1.1.1", "9.255.255.255", "11.0.0.0", "100.63.255.255", "100.128.0.0", "172.15.0.1", "172.32.0.1", "192.167.1.1", "192.169.0.1", "198.17.0.1", "198.20.0.1", "223.255.255.255",
                           "2606:4700::1111", "2a00:1450:4001::1", "2001:4860:4860::8888"})
        yes(public_address(ip), std::string("public: ") + ip);
    for (const char* ip : {"127.0.0.1", "127.255.0.9", "0.0.0.0", "10.0.0.1", "10.255.255.255", "100.64.0.1", "100.127.255.255", "169.254.169.254", "172.16.0.1", "172.31.255.255", "192.168.1.1", "192.0.0.8", "192.0.2.1",
                           "198.18.0.1", "198.19.255.255", "224.0.0.1", "240.0.0.1", "255.255.255.255", "::", "::1", "::ffff:127.0.0.1", "::ffff:8.8.8.8", "::7f00:1", "64:ff9b::7f00:1", "fc00::1", "fd12::1",
                           "fe80::1", "fe80::1%lo", "ff02::1", "2002:7f00:1::1", "2001::1", "2001:db8::1", "", "localhost", "1.1.1", "0x7f.1"})
        yes(!public_address(ip), std::string("not public: ") + ip);

    const auto items = parse_feed(R"(<?xml version="1.0"?><rss><channel><title>T</title>
<item><title>One &amp; &lt;b&gt;two&lt;/b&gt;</title><link>https://a.example/1?x=1&amp;y=2</link><pubDate>Mon, 21 Dec 2026 10:00:00 GMT</pubDate><description><![CDATA[<p>Hi <script>alert(1)</script></p>]]></description></item>
<item><title>Bad link</title><link>javascript:alert(1)</link></item><item><link> data:text/html,x</link></item></channel></rss>)");
    same(items.size(), 3u, "three items");
    same(items[0]["title"], "One & two", "a title is text");
    same(items[0]["href"], "https://a.example/1?x=1&y=2", "a link");
    same(items[0]["when"], "21 Dec 2026", "a date");
    same(items[1]["href"], "", "no scripts as links");
    same(items[2]["href"], "", "nor data"), same(items[2]["title"], "Untitled", "without a title");
    same(parse_feed(R"(<feed><entry><title>A</title><link rel="self" href="https://a.example/self"/><link href="https://a.example/x"/><updated>2026-12-22T01:02:03Z</updated></entry></feed>)")[0]["href"], "https://a.example/x", "Atom");
    for (const std::string bad : {"", "plain", "<html><body></body></html>", "<!DOCTYPE x [<!ENTITY a \"b\">]><html/>"}) {
        bool refused = false;
        try { (void)parse_feed(bad); } catch (const std::runtime_error&) { refused = true; }
        yes(refused, "not a feed: " + bad);
    }
    for (const std::string cut : {"<rss", "<rss><item><title>x", "<rss><item><![CDATA[", "<rss><item></item></item></rss></rss>", "<rss><!-- ", "<rss><item><title a='"}) (void)parse_feed(cut);  // cut off: no crash
    std::string deep = "<rss>";
    for (int i = 0; i < 200000; ++i) deep += "<a>";
    same(parse_feed(deep).size(), 0u, "deeply nested");
    return report();
}
