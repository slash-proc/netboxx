"""The overview: customising through the API and the page, other people, hidden counts, broken stored layouts, csrf."""
import http.client, json, sys, urllib.parse, web
from web import same, yes

NOTE = {"id": "n1", "w": 4, "h": 3, "x": 0, "y": 0}


def layout(*places, extra=None):
    config = {p["id"]: {"class": "extras.NoteWidget", "title": "Note", "color": None, "config": {"content": "hello"}} for p in places}
    return {"layout": list(places), "config": {**config, **(extra or {})}}


def without_csrf(s, path, form):  # the session cookie, but no token
    c = http.client.HTTPConnection("127.0.0.1", s.port, timeout=30)
    c.request("POST", path, urllib.parse.urlencode(form), {"Cookie": s.cookie, "Content-Type": "application/x-www-form-urlencoded"})
    return c.getresponse().status


with web.Site(sys.argv[1]) as s:
    site = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    s.add("/api/dcim/manufacturers/", {"name": "Bell", "slug": "bell"})
    bob = s.user("bob", [("view", ["dcim.site"]), ("view", ["extras.dashboard"]), ("change", ["extras.dashboard"]), ("add", ["extras.dashboard"]), ("delete", ["extras.dashboard"])])
    nobody = s.user("nobody", [("view", ["dcim.site"])])

    # --- a note, and the page ---
    status, made = s.api("PUT", "/api/extras/dashboard/", layout(NOTE, extra={}))
    same(status, 200, "the layout is stored through the API")
    status, text = s.page("/")
    yes("hello" in text, "the note is on the overview")
    status, got = s.api("GET", "/api/extras/dashboard/")
    same(got["layout"][0]["id"], "n1", "GET gives it back")
    s.api("DELETE", "/api/extras/dashboard/")
    same(s.api("GET", "/api/extras/dashboard/")[1]["layout"], None, "DELETE removes it, GET then has nothing")

    # --- another person: their own dashboard only ---
    s.api("PUT", "/api/extras/dashboard/", layout(NOTE))
    bob.api("PUT", "/api/extras/dashboard/", {"layout": [{"id": "b1", "w": 4, "h": 2, "x": 0, "y": 0}], "config": {"b1": {"class": "extras.NoteWidget", "title": "", "color": None, "config": {"content": "bobs note"}}}})
    yes("hello" in s.page("/")[1] and "bobs note" not in s.page("/")[1], "admin does not see bob's overview")
    yes("bobs note" in bob.page("/")[1] and "hello" not in bob.page("/")[1], "each person sees their own overview")
    same(bob.api("GET", "/api/extras/dashboard/")[1]["layout"][0]["id"], "b1", "bob sees bob's layout")
    same(nobody.api("GET", "/api/extras/dashboard/")[0], 403, "a person without the permission is refused")
    same(nobody.api("PUT", "/api/extras/dashboard/", layout(NOTE))[0], 403, "...and cannot change it")
    same(bob.api("DELETE", "/api/extras/dashboard/")[0], 204, "bob deletes his own")
    yes("hello" in s.page("/")[1], "admin's overview is untouched")

    # --- counts only show what the viewer may see ---
    s.api("PUT", "/api/extras/dashboard/", {"layout": [{"id": "c1", "w": 12, "h": 1, "x": 0, "y": 0}], "config": {"c1": {"class": "cxx.NumbersWidget", "title": "", "color": None, "config": {"models": ["dcim.site", "dcim.manufacturer"]}}}})
    bob.api("PUT", "/api/extras/dashboard/", {"layout": [{"id": "c1", "w": 12, "h": 1, "x": 0, "y": 0}], "config": {"c1": {"class": "cxx.NumbersWidget", "title": "", "color": None, "config": {"models": ["dcim.site", "dcim.manufacturer"]}}}})
    bob_page = bob.page("/")[1]
    yes("Sites" in bob_page, "bob sees the sites he may view")
    yes("Manufacturers" not in bob_page, "bob sees no manufacturers count")
    yes("Manufacturers" in s.page("/")[1], "admin sees manufacturers")

    # --- broken stored layouts never give a 500 ---
    broken = [
        {"layout": "nope", "config": []},
        {"layout": [1, "x", None, {"id": 5}], "config": {"5": 1}},
        {"layout": [{"id": "u1", "x": 0, "y": 0}], "config": {"u1": {"class": "no.Such"}}},
        {"layout": [{"id": "m1"}], "config": {"m1": {"class": "extras.NoteWidget"}}},
        {"layout": [{"id": "q\"'/x", "x": 0, "y": 0, "w": 3, "h": 2}], "config": {"q\"'/x": {"class": "extras.NoteWidget", "title": "<b>t</b>", "config": {"content": 7}}}},
        {"layout": [{"id": "big", "x": 2147483647, "y": 2147483647, "w": 99999, "h": -9}], "config": {"big": {"class": "extras.NoteWidget", "config": {"content": "x"}}}},
        {"layout": [{"id": "r", "x": 0, "y": 0}], "config": {"r": {"class": "extras.RSSFeedWidget", "config": {"feed_url": "http://127.0.0.1:9/x"}}}},
        {"layout": [{"id": "o", "x": 0, "y": 0}], "config": {"o": {"class": "extras.ObjectListWidget", "config": {"model": "no.such"}}}},
        {"layout": [{"id": "f", "x": 0, "y": 0}], "config": {"f": {"class": "extras.ObjectCountsWidget", "config": {"models": "dcim.site", "filters": "x"}}}},
    ]
    for stored in broken:
        same(s.api("PUT", "/api/extras/dashboard/", stored)[0], 200, f"stored: {json.dumps(stored)[:60]}")
        status, text = s.page("/")
        same(status, 200, f"the overview with {json.dumps(stored)[:60]}")
    many = {"layout": [{"id": f"w{i}", "x": 0, "y": 0, "w": 1, "h": 1} for i in range(10000)], "config": {f"w{i}": {"class": "extras.NoteWidget", "config": {"content": "x"}} for i in range(10000)}}
    same(s.api("PUT", "/api/extras/dashboard/", many)[0] in (200, 400, 413), True, "10,000 widgets")
    same(s.page("/")[0], 200, "the overview with many widgets")

    # --- notes are harmless ---
    s.api("PUT", "/api/extras/dashboard/", layout({"id": "x1", "w": 4, "h": 3, "x": 0, "y": 0}, extra={"x1": {"class": "extras.NoteWidget", "title": "T", "color": None, "config": {"content": "<script>alert(1)</script> [bad](javascript:alert(2))"}}}))
    text = s.page("/")[1]
    yes("<script>alert" not in text, "a note's script is not run")
    yes("javascript:" not in text, "a note's javascript link is removed")

    # --- bad bodies are 400 and the server answers afterwards ---
    for path, method in [("/api/extras/dashboard/", "PUT"), ("/api/extras/dashboard/", "PATCH")]:
        for body in ("[" * 100000, '{"a":' * 100000, "{" * 100000):
            same(s.ask(method, path, body, headers={"Content-Type": "application/json"})[0], 400, f"{method} with a body that is too deep")
    same(s.page("/")[0], 200, "still answering")
    for body in ("[" * 100000, '{"a":' * 100000):
        same(s.ask("POST", "/extras/dashboard/layout/", body=urllib.parse.urlencode({"csrf": s.csrf, "layout": body}), headers={"Content-Type": "application/x-www-form-urlencoded"})[0] in (400, 403), True, "layout POST too deep")
    same(s.page("/")[0], 200, "still answering after the layout POST")

    # --- csrf: every POST without the token is refused ---
    for path, form in [("/extras/dashboard/layout/", {"layout": "[]"}), ("/extras/dashboard/widgets/add/", {"widget_class": "extras.NoteWidget", "content": "x"}), ("/extras/dashboard/reset/", {})]:
        yes(without_csrf(s, path, form) in (400, 403), f"POST without csrf refused: {path}")
    same(s.page("/")[0], 200, "after the refused posts")

    # --- layout save: the server answers with the places it chose ---
    s.api("PUT", "/api/extras/dashboard/", layout({"id": "p1", "x": 0, "y": 0, "w": 4, "h": 3}, {"id": "p2", "x": 0, "y": 0, "w": 4, "h": 3}))
    status, text = s.post("/extras/dashboard/layout/", {"layout": json.dumps([{"id": "p1", "x": 0, "y": 0, "w": 4, "h": 3}, {"id": "p2", "x": 0, "y": 0, "w": 12, "h": 3}])})
    same(status, 200, "layout saved")
    places = json.loads(text)
    yes(len(places) == 2 and all(p["w"] >= 1 for p in places), "the answer lists the places")
    yes(sum(1 for p in places if p["x"] == 0 and p["y"] == 0) <= 1, "nothing left overlapping at the origin")
web.done()
