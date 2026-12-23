"""Markdown preview and quick add, over HTTP: sign-in, csrf, rights, escaping, validation."""
import json, sys, web
from web import same, yes

BINARY = sys.argv[1]
with web.Site(BINARY) as s:
    # Markdown preview: the same renderer as the pages, escaped, for a signed-in person only.
    status, text = s.ask("POST", "/render/markdown/", form={"text": "## Hello <script>alert(1)</script>\n\n[x](javascript:alert(1)) *soft*"})
    same(status, 200, "preview by a signed-in person")
    yes("Hello" in text and "<script>" not in text and "&lt;script&gt;" in text, "preview escapes HTML")
    yes("javascript:" not in text and "<em>soft</em>" in text, "preview keeps unsafe links out")
    csrf = s.csrf
    s.csrf = "wrong"
    same(s.ask("POST", "/render/markdown/", form={"text": "x"})[0], 403, "preview needs the csrf token")
    s.csrf = csrf
    cookie = s.cookie
    s.cookie = ""
    status, text = s.ask("POST", "/render/markdown/", form={"text": "secret"})
    yes(status != 200 and "secret" not in text, "preview needs a sign-in")
    s.cookie = cookie
    same(s.page("/render/markdown/")[0] != 200, True, "preview is only a POST")

    # Quick add: the "+" beside a picker, the add form in a dialog, the new object back as JSON.
    status, text = s.page("/dcim/sites/add/")
    same(status, 200, "the site form")
    yes('data-quick="/dcim/regions/add/?quick=1"' in text and 'aria-label="Add Region"' in text, "a plus beside the region picker")
    yes("data-quick" not in s.page("/dcim/sites/add/?quick=1")[1], "no plus inside the dialog")
    status, text = s.page("/dcim/regions/add/?quick=1")
    yes(status == 200 and '<form class="edit"' in text and 'name="quick"' in text and "<html" not in text and "<nav" not in text, "the dialog holds only the form")
    same(s.post("/dcim/regions/add/", {"name": "", "slug": "", "quick": "1"})[0], 400, "a dialog form with errors is refused")
    status, text = s.ask("POST", "/dcim/regions/add/", form={"name": "", "slug": "", "quick": "1"}, headers={"Accept": "application/json"})
    yes(status == 400 and "This field" in text and "name" in text, "the messages are shown in the dialog")
    status, text = s.ask("POST", "/dcim/regions/add/", form={"name": "Nord", "slug": "nord", "quick": "1"}, headers={"Accept": "application/json"})
    made = json.loads(text) if status == 200 else {}
    same((status, made.get("text")), (200, "Nord"), "saved and answered with the object")
    same(s.api("GET", f"/api/dcim/regions/{made.get('id', 0)}/")[1].get("slug"), "nord", "the region exists")
    csrf = s.csrf
    s.csrf = "wrong"
    same(s.ask("POST", "/dcim/regions/add/", form={"name": "Sud", "slug": "sud", "quick": "1"})[0], 403, "quick add needs the csrf token")
    s.csrf = csrf
    ann = s.user("ann", [("add", ["dcim.site"]), ("view", ["dcim.region"])])
    yes('data-quick' not in ann.page("/dcim/sites/add/")[1], "no plus for a type one may not add")
    same(ann.ask("POST", "/dcim/regions/add/", form={"name": "Ost", "slug": "ost", "quick": "1"}, headers={"Accept": "application/json"})[0] in (401, 403), True, "no quick add without the right")
    same(s.api("GET", "/api/dcim/regions/?slug=ost")[1]["count"], 0, "and nothing is saved")
web.done()
