"""Saving while someone looks at what a deletion would take along: that page rehearses it device by device and holds the place for writing
each time; a save beside it gets its turn in between instead of waiting for all of them.

Usage: turns_web.py BINARY (run by the test runner)"""
import sys, threading, time
import web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    site = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    kind = s.add("/api/dcim/device-types/", {"model": "SW", "slug": "sw", "manufacturer": maker, "u_height": 1})
    same(s.api("POST", "/api/dcim/interface-templates/", [{"device_type": kind, "name": f"eth{i}", "type": "1000base-t"} for i in range(48)])[0], 201, "templates")
    same(s.api("POST", "/api/dcim/devices/", [{"name": f"sw-{i}", "device_type": kind, "role": role, "site": site} for i in range(40)])[0], 201, "devices")
    ids = [d["id"] for d in s.api("GET", "/api/dcim/devices/?limit=100")[1]["results"]]
    looker, saver = (web.Client(s.port, "admin", web.PASSWORD) for _ in range(2))
    page = []

    def confirm():
        begun = time.monotonic()
        page.append((looker.post("/dcim/devices/delete/", {"pk": ids})[0], time.monotonic() - begun))

    look = threading.Thread(target=confirm)
    look.start()
    time.sleep(0.1)
    took, states = [], set()
    while look.is_alive():
        begun = time.monotonic()
        states.add(saver.post("/user/theme/", {"theme": "dark"})[0])
        took.append(time.monotonic() - begun)
        time.sleep(0.01)
    look.join()
    print(f"page {page[0][1]:.2f} s, {len(took)} saves meanwhile, the slowest {max(took):.2f} s")
    same((page[0][0], states), (200, {204}), "the page and every save are answered")
    yes(len(took) >= 5, f"several saves get their turn while the page is made, not {len(took)}")
    same(s.api("GET", "/api/dcim/devices/")[1]["count"], 40, "nothing was deleted by looking")
web.done()
