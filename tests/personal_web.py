"""The first page of an empty database, bookmarks, subscriptions, notifications, journal and API tokens, over HTTP."""
import http.client, re, sys, urllib.parse, web
from web import same, yes

HTMX = {"HX-Request": "true"}


def without_csrf(s, path, form):  # the session cookie, but no token
    c = http.client.HTTPConnection("127.0.0.1", s.port, timeout=30)
    c.request("POST", path, urllib.parse.urlencode(form), {"Cookie": s.cookie, "Content-Type": "application/x-www-form-urlencoded"})
    return c.getresponse().status

with web.Site(sys.argv[1]) as s:
    # --- the first page of an empty database ---
    status, text = s.page("/")
    same(status, 200, "the overview opens")
    for step in ("Add a site", "Add a device type", "Add a device", "Add a prefix"):
        yes(f"{step}</a>" in text, f"first step: {step}")
    yes('class="steps"' in text and "Overview" in text, "steps shown on an empty database")

    site = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    status, text = s.page("/")
    yes("Add a site</a>" not in text and "Add a device type</a>" in text, "a site ends its step only")
    s.add("/api/ipam/prefixes/", {"prefix": "10.0.0.0/24"})
    status, text = s.page("/")
    yes("Add a prefix</a>" not in text, "a prefix ends its step")
    yes("Add a device type</a>" in text and "Add a device</a>" in text, "the others stay")

    # --- bookmarks: a toggle on the object, the list, and nobody else's ---
    bob = s.user("bob", [("view", ["dcim.site"])])
    status, text = s.page(f"/dcim/sites/{site}/")
    ct = re.search(r"/extras/bookmarks/add/\?object_type=(\d+)", text)
    yes(ct is not None, "the bookmark toggle is on the site")
    bookmark_add = f"/extras/bookmarks/add/?object_type={ct[1]}&object_id={site}" if ct else ""
    status, _ = s.post(bookmark_add)
    same(status, 303, "bookmark: the toggle redirects")
    status, text = s.page("/user/bookmarks/")
    yes(status == 200 and "Rome" in text, "bookmark is in my list")
    mine = re.search(r"/extras/bookmarks/(\d+)/delete/", text)
    yes(mine is not None, "bookmark has a delete link")
    status, text = bob.page("/user/bookmarks/")
    yes(status == 200 and "Rome" not in text, "another person does not see it")
    if mine:
        same(bob.page(f"/extras/bookmarks/{mine[1]}/delete/")[0], 404, "another person, guessing the id: not found")
        same(bob.post(f"/extras/bookmarks/{mine[1]}/delete/")[0], 404, "another person cannot delete it")
        yes("Rome" in s.page("/user/bookmarks/")[1], "it is still there after that")
        yes(without_csrf(s, f"/extras/bookmarks/{mine[1]}/delete/", {}) in (400, 403), "a POST without the csrf token is refused")
        yes("Rome" in s.page("/user/bookmarks/")[1], "still there after the refused POST")
        s.post(f"/extras/bookmarks/{mine[1]}/delete/", {})
        yes("Rome" not in s.page("/user/bookmarks/")[1], "bookmark removed by its owner")

    # --- subscriptions and notifications ---
    s.post(f"/extras/subscriptions/add/?object_type={ct[1]}&object_id={site}", {})
    s.api("PATCH", f"/api/dcim/sites/{site}/", {"description": "changed"})
    status, text = s.page("/user/notifications/")
    yes(status == 200 and "Rome" in text, "a change to a subscribed site is a notification")
    note = re.search(r"/extras/notifications/(\d+)/read/", text)
    yes(note is not None, "notification can be marked read")
    bell = s.ask("GET", "/extras/notifications/", headers=HTMX)[1]
    yes("Rome" in bell, "the bell shows the unread notification")
    if note:
        same(bob.page("/user/notifications/")[1].count("Rome"), 0, "another person has no notifications of mine")
        same(bob.post(f"/extras/notifications/{note[1]}/read/")[0], 404, "another person cannot mark it read")
        status, _ = s.post(f"/extras/notifications/{note[1]}/read/", {})
        same(status, 303, "marking read redirects")
        yes("Rome" not in s.ask("GET", "/extras/notifications/", headers=HTMX)[1], "read ones leave the bell")
    s.api("PATCH", f"/api/dcim/sites/{site}/", {"description": "again"})
    s.post("/extras/notifications/dismiss-all/", {})
    yes("Rome" not in s.ask("GET", "/extras/notifications/", headers=HTMX)[1], "dismiss all empties the bell")
    s.api("PATCH", f"/api/dcim/sites/{site}/", {"description": "third"})
    text = s.page("/user/notifications/")[1]
    dismiss = re.search(r"/extras/notifications/(\d+)/dismiss/", text)
    yes(dismiss is not None, "notification can be dismissed")
    if dismiss:
        s.post(f"/extras/notifications/{dismiss[1]}/dismiss/", {})
        yes("Rome" not in s.page("/user/notifications/")[1], "dismissed is gone from the list")
    s.post(f"/extras/subscriptions/add/?object_type={ct[1]}&object_id={site}", {})
    subs = re.search(r"/extras/subscriptions/(\d+)/delete/", s.page("/user/subscriptions/")[1])
    yes(subs is not None, "subscription is listed")
    if subs:
        same(bob.post(f"/extras/subscriptions/{subs[1]}/delete/")[0], 404, "another person cannot unsubscribe me")
        s.post(f"/extras/subscriptions/{subs[1]}/delete/", {})
        yes("Rome" not in s.page("/user/subscriptions/")[1], "unsubscribed")

    # --- journal ---
    entries = f"/dcim/sites/{site}/journal/"
    status, text = s.page(entries)
    same(status, 200, "journal tab opens")
    status, _ = s.post(entries, {"kind": "info", "comments": "**bold** <script>alert(1)</script>"})
    same(status, 303, "journal entry is saved and redirects")
    text = s.page(entries)[1]
    yes("<strong>bold</strong>" in text, "journal text is Markdown")
    yes("<script>alert(1)</script>" not in text, "journal text is sanitised")
    entry = re.search(r"/extras/journal-entries/(\d+)/", text)
    yes(entry is not None, "journal entry has a link")
    if entry:
        same(bob.page(entries)[0], 403, "another person without the journal permission is refused")
        status, _ = s.post(f"{entries}?edit={entry[1]}", {"kind": "success", "comments": "marker-edited"})
        same(status, 303, "journal entry edited")
        yes("marker-edited" in s.page(entries)[1], "edit is shown")
        same(bob.post(f"/extras/journal-entries/{entry[1]}/delete/", {})[0], 404, "another person cannot delete it")
        yes(without_csrf(s, entries, {"kind": "info", "comments": "x"}) in (400, 403), "a journal POST without the csrf token is refused")
        s.post(f"/extras/journal-entries/{entry[1]}/delete/", {})
        same(s.api("GET", f"/api/extras/journal-entries/{entry[1]}/")[0], 404, "journal entry deleted")

    # --- API tokens: the secret is shown once ---
    status, text = s.page("/user/api-tokens/")
    same(status, 200, "API tokens page opens")
    status, text = s.post("/user/api-tokens/add/", {"description": "for the test", "write_enabled": "on"})
    same(status, 200, "token added")
    secret = re.search(r"nbt_\w+\.\w+", text)
    yes(secret is not None, "the secret is shown after adding")
    text = s.page("/user/api-tokens/")[1]
    yes(secret is not None and secret[0] not in text, "the secret is not shown again")
    token = re.search(r"/user/api-tokens/(\d+)/edit/", text)
    yes(token is not None, "token can be edited")
    if token:
        same(s.page(f"/user/api-tokens/{token[1]}/edit/")[0], 200, "the edit page opens")
        same(bob.page(f"/user/api-tokens/{token[1]}/edit/")[0], 404, "another person cannot open it")
        same(bob.post(f"/user/api-tokens/{token[1]}/delete/", {})[0], 404, "another person cannot delete it")
        s.post(f"/user/api-tokens/{token[1]}/edit/", {"description": "renamed"})
        yes("renamed" in s.page("/user/api-tokens/")[1], "token edited")
        s.post(f"/user/api-tokens/{token[1]}/delete/", {})
        yes("for the test" not in s.page("/user/api-tokens/")[1], "token deleted")
web.done()
