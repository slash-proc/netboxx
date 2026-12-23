#!/usr/bin/env python3
"""A news feed on the first page: never from internal networks unless the server's owner allows it, and never anything but text."""
import http.server, os, re, sys, threading, time

from web import Site, done, same, yes

asked = []
FEED = b"""<rss><channel><item><title>Fresh &lt;img src=x onerror=alert(1)&gt; news</title><link>https://a.example/1</link></item>
<item><title>Trap</title><link>javascript:alert(1)</link></item></channel></rss>"""


class Local(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        asked.append((self.path, self.headers.get("Host")))
        if self.path.startswith("/moved"):
            self.send_response(302), self.send_header("Location", "/feed"), self.end_headers()
            return
        body = FEED if self.path == "/feed" else b"<rss>" + b"x" * (5 << 20) if self.path == "/huge" else b"<html>Internal secret 4711</html>"
        self.send_response(200), self.send_header("Content-Length", str(len(body))), self.end_headers()
        try:
            self.wfile.write(body)
        except OSError:
            pass

    def log_message(self, *a):
        pass


local = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Local)
threading.Thread(target=local.serve_forever, daemon=True).start()
port = local.server_port


def widget(s, url):
    """Adds a feed and returns what it shows once it has an answer."""
    before = set(re.findall(r'id="w-([^"]+)"', s.page("/")[1]))
    status, _ = s.post("/extras/dashboard/widgets/add/", {"widget_class": "extras.RSSFeedWidget", "title": "News", "feed_url": url, "max_entries": "10", "cache_timeout": "3600", "request_timeout": "3"})
    same(status, 303, f"added: {url}")
    # The new widget is the one that was not on the page before: the page lists widgets by place, not by when they were added.
    id = next(x for x in re.findall(r'id="w-([^"]+)"', s.page("/")[1]) if x not in before)
    for _ in range(100):
        text = s.page(f"/extras/dashboard/widgets/{id}/")[1]
        if "delay:2s" not in text:
            break
        time.sleep(0.1)
    return text


os.environ.pop("NBX_PRIVATE_FEEDS", None)
with Site(sys.argv[1]) as s:
    for url in (f"http://127.0.0.1:{port}/feed", f"http://localhost:{port}/feed", f"http://127.1:{port}/feed", f"http://2130706433:{port}/feed", f"http://0x7f000001:{port}/feed", f"http://[::ffff:127.0.0.1]:{port}/feed", f"http://0.0.0.0:{port}/feed"):
        text = widget(s, url)
        yes("internal networks" in text or "cannot be used" in text, f"refused: {url}: {re.sub(chr(60) + "[^>]*>", " ", text)[-160:].split()}")
    same(asked, [], "and nobody was asked")
    for url in ("file:///etc/passwd", "ftp://a.example/x", "javascript:alert(1)", "//a.example"):
        same(s.post("/extras/dashboard/widgets/add/", {"widget_class": "extras.RSSFeedWidget", "title": "News", "feed_url": url})[0], 400, f"no feed address: {url}")

os.environ["NBX_PRIVATE_FEEDS"] = "on"
with Site(sys.argv[1]) as s:
    text = widget(s, f"http://localhost:{port}/moved")
    yes('href="https://a.example/1"' in text and "news" in text, "a feed, after a redirect")
    yes("<img" not in text and "javascript:" not in text, "as text, without scripts")
    same(asked[-1][1], f"localhost:{port}", "asked for by its name")
    text = widget(s, f"http://127.0.0.1:{port}/page")
    yes("There is no feed" in text and "4711" not in text, "other pages are not shown")
    yes("too long" in widget(s, f"http://127.0.0.1:{port}/huge"), "nor endless ones")
done()
