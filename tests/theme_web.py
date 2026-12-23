"""Light or dark stays as chosen: pages come in it from the server, with nothing kept in the browser but a cookie."""
import http.client, re, sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    site = s.add("/api/dcim/sites/", {"name": "A", "slug": "a"})
    start = lambda path, who=s: re.search(r"<html[^>]*>", who.page(path)[1])[0]
    want = lambda theme: '<html lang="en"' + (f' data-theme="{theme}"' if theme else "") + ">"
    pages = ("/", "/dcim/sites/", f"/dcim/sites/{site}/", f"/dcim/sites/{site}/edit/", "/core/config-revisions/", "/core/system/", "/core/api/", "/dcim/sites/999/")
    same({start(p) for p in pages}, {want("")}, "without a choice, as the computer has it")
    for theme in ("light", "dark", "light"):
        same(s.post("/user/theme/", {"theme": theme})[0], 204, f"choosing {theme}")
        same({start(p) for p in pages}, {want(theme)}, f"every page in {theme}, with no cookie but the session")
    same(s.post("/user/theme/", {"theme": 'x" onload="y'})[0], 400, "nothing else is taken")
    same(s.post("/user/theme/", {"theme": "light", "back": "/dcim/sites/"})[0], 303, "without scripts it leads back")
    session = s.cookie
    s.cookie = session + f"; theme=dark; netbox_cxx_theme_{s.port}=dark"
    same(start("/"), want("light"), "no cookie overrides the choice, also not one of another program")
    s.cookie = session
    again = web.Client(s.port, "admin", web.PASSWORD)
    same(start("/", again), want("light"), "another browser of the same person has it too")
    eva = s.user("eva", [])
    same(start("/", eva), want(""), "another person does not")
    csrf, s.csrf = s.csrf, "wrong"
    yes(s.post("/user/theme/", {"theme": "dark"})[0] in (400, 403), "not from other sites")
    s.csrf = csrf
    s.post("/user/preferences/", {"ui.color_mode": "default"})
    same(start("/"), want(""), "back to what the computer has")
    for cookie, theme in ((f"netbox_cxx_theme_{s.port}=light", "light"), (f"netbox_cxx_theme_{s.port}=dark", "dark"), ("theme=light", ""), (f'netbox_cxx_theme_{s.port}=light" onload="x', "")):
        s.cookie = cookie
        same(start("/login/"), want(theme), f"the sign-in page with {cookie}")
    s.cookie = session

    # After an update no old script or style is used: their addresses change with them
    def fetch(path, headers={}):
        c = http.client.HTTPConnection("127.0.0.1", s.port, timeout=10)
        c.request("GET", path, headers=headers)
        r = c.getresponse()
        r.read()
        return r
    files = re.findall(r'(?:href|src)="(/static/[^"]*)"', s.page("/")[1]) + re.findall(r'(?:href|src)="(/static/[^"]*)"', web.Client(s.port, "x", "y").page("/login/")[1])
    same([f for f in files if not re.fullmatch(r"/static/[\w.]+\?v=[0-9a-f]+", f)], [], "every file has its version in the address")
    same({(fetch(f).status, fetch(f).getheader("Cache-Control")) for f in set(files)}, {(200, "public, max-age=31536000, immutable")}, "and is kept by the browser")
    plain = fetch("/static/theme.js")
    same(plain.getheader("Cache-Control"), "no-cache", "without a version it is asked for each time")
    same(fetch("/static/theme.js?v=1").getheader("Cache-Control"), "no-cache", "nor is anything kept under an old version")
    same(fetch("/static/theme.js", {"If-None-Match": plain.getheader("ETag")}).status, 304, "cheaply")
web.done()
