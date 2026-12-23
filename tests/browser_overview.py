#!/usr/bin/env python3
"""The overview and the personal pages in a real browser: dragging with the mouse, moving with the keyboard, and pictures of every page in dark and light.
Not part of the test run: LANE=browser tools/light.sh python3 tests/browser_overview.py build/bin/netbox-cxx FOLDER"""
import json, os, pathlib, re, sys

sys.path.insert(0, os.path.dirname(__file__) + "/../tools")
import browser, web
from web import same, yes

out = pathlib.Path(sys.argv[2])
out.mkdir(parents=True)
with web.Site(sys.argv[1]) as s, browser.Browser() as b:
    m = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    t = s.add("/api/dcim/device-types/", {"manufacturer": m, "model": "X1", "slug": "x1"})
    r = s.add("/api/dcim/device-roles/", {"name": "Switch", "slug": "switch"})
    for n in ("Rome", "Oslo", "Lima"):
        site = s.add("/api/dcim/sites/", {"name": n, "slug": n.lower()})
        for k in range(4):
            s.add("/api/dcim/devices/", {"name": f"{n.lower()}-{k}", "site": site, "role": r, "device_type": t})
    s.add("/api/ipam/prefixes/", {"prefix": "10.0.1.0/28"})
    for k in range(1, 12):
        s.add("/api/ipam/ip-addresses/", {"address": f"10.0.1.{k}/28"})
    kind = re.search(r"/extras/bookmarks/add/\?object_type=(\d+)", s.page("/dcim/sites/1/")[1])[1]
    for n in (1, 2):
        s.post(f"/extras/bookmarks/add/?object_type={kind}&object_id={n}")
        s.post(f"/extras/subscriptions/add/?object_type={kind}&object_id={n}")
        s.api("PATCH", f"/api/dcim/sites/{n}/", {"description": "Changed"})
    for sort, text in (("info", "**Checked** the racks.\n\n- cable 12 relabelled"), ("success", "Works again."), ("warning", "Feed B is near its limit."), ("danger", "Smoke in rack 3.")):
        s.post("/dcim/sites/1/journal/", {"kind": sort, "comments": text})
    s.post("/user/api-tokens/add/", {"description": "monitoring", "write_enabled": "on"})
    s.post("/extras/dashboard/widgets/add/", {"widget_class": "extras.NoteWidget", "title": "Note", "content": "Call **Ada** about the lease.\n\n1. one\n2. two\n3. three\n4. four\n5. five"})
    s.post("/extras/dashboard/widgets/add/", {"widget_class": "extras.BookmarksWidget", "title": "Bookmarks", "order_by": "-created"})

    p = b.page(f"http://127.0.0.1:{s.port}", size=(1400, 1000))
    p.sign_in("admin", web.PASSWORD)
    p.open("/?edit=1")
    places = lambda: {w["id"]: w for w in s.api("GET", "/api/extras/dashboard/")[1]["layout"]}
    boxes = lambda: p.js("Object.fromEntries([...document.querySelectorAll('.tile[data-id]')].map((t) => { const b = t.getBoundingClientRect(); return [t.dataset.id, [b.x, b.y + scrollY, b.width, b.height].map(Math.round)]; }))")

    def overlaps(all):
        v = list(all.values())
        return [(a, c) for i, a in enumerate(v) for c in v[i + 1:] if a[0] < c[0] + c[2] and c[0] < a[0] + a[2] and a[1] < c[1] + c[3] and c[1] < a[1] + a[3]]

    def drag(id, x, y):
        """Takes the block by its handle and lets go with its corner at x, y."""
        gx, gy, bx, by = p.js("(id) => { const t = [...document.querySelectorAll('.tile')].find((t) => t.dataset.id === id); t.scrollIntoView({ block: 'nearest' }); const g = t.querySelector('.grip').getBoundingClientRect(), b = t.getBoundingClientRect(); return [g.x + g.width / 2, g.y + g.height / 2, b.x, b.y].map(Math.round); }", id)
        steps = [{"type": "pointerMove", "x": gx, "y": gy}, {"type": "pointerDown", "button": 0}]
        steps += [{"type": "pointerMove", "x": round(gx + (x - bx) * k / 4), "y": round(gy + (y - by) * k / 4), "duration": 30} for k in (1, 2, 3, 4)] + [{"type": "pointerUp", "button": 0}]
        b.ask("input.performActions", context=p.id, actions=[{"type": "pointer", "id": "mouse", "actions": steps}])
        p.settle()

    before = places()
    note, marks = list(before)[-2:]
    a, c = boxes()[note], boxes()[marks]
    print("before", before[note], before[marks], a, c)
    if before[note]["y"] == before[marks]["y"]:
        drag(marks, a[0], a[1]) if c[0] > a[0] else drag(note, c[0], c[1])
    else:
        drag(marks, a[0] + a[2] + 16, a[1])
    after = places()
    print("after", after[note], after[marks])
    yes(after != before, "dragging with the mouse moves a block and is saved")
    same((after[marks]["x"], after[marks]["y"]), (before[note]["x"], before[note]["y"]), "it gets the place it was dropped on")
    yes(after[note]["y"] > before[note]["y"], "and the one that was there makes room")
    same(overlaps(boxes()), [], "nothing overlaps")
    shown = boxes()
    p.reload()
    same(boxes(), shown, "a reload shows the same")
    print("problems", p.problems)
    p.shot(str(out / "customise-first.png"))

    pages = {"overview": "/", "customise": "/?edit=1", "add": "/extras/dashboard/widgets/add/", "note": "/extras/dashboard/widgets/add/?widget_class=extras.NoteWidget", "profile": "/user/", "bookmarks": "/user/bookmarks/",
             "notifications": "/user/notifications/", "subscriptions": "/user/subscriptions/", "preferences": "/user/preferences/", "password": "/user/password/", "tokens": "/user/api-tokens/", "journal": "/dcim/sites/1/journal/", "site": "/dcim/sites/1/"}
    for mode in ("dark", "light"):
        p.js("async (m) => { await keepTheme(m); }", mode)
        for name, path in pages.items():
            p.open(path)
            p.shot(str(out / f"{name}-{mode}.png"))
    same(p.problems, [], "no errors in the console")
web.done()
