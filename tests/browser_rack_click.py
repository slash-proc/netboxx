#!/usr/bin/env python3
"""A rack elevation in a browser: a free unit leads to the add form at that position, a device to its page; taken units have no add link.
Not part of the test run: LANE=browser tools/light.sh python3 tests/browser_rack_click.py build/bin/netbox-cxx"""
import os, sys

sys.path.insert(0, os.path.dirname(__file__) + "/../tools")
import browser, web
from web import same, yes

FREE = "() => [...document.querySelectorAll('svg.rack[aria-label$=\"front\"] a.free')].map((a) => a.getAttribute('href').split('position=')[1])"
HERE = "() => location.pathname + location.search"
# Firefox reports the box of a link around a nested svg too low; the shape inside it has the right one. The click is the mouse's.
SPOT = """(href) => { const r = document.querySelector(`svg.rack[aria-label$="front"] a.device[href$="${href}"] rect`).getBoundingClientRect();
  return [Math.floor(r.x + r.width / 2), Math.floor(r.y + r.height / 2)]; }"""

with web.Site(sys.argv[1]) as s, browser.Browser() as b:
    site = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    kind = s.add("/api/dcim/device-types/", {"model": "SW", "slug": "sw", "manufacturer": maker, "u_height": 1})
    rack = s.add("/api/dcim/racks/", {"name": "R1", "site": site, "u_height": 6})
    device = s.add("/api/dcim/devices/", {"name": "sw-1", "device_type": kind, "role": role, "site": site, "rack": rack, "position": 2, "face": "front"})
    p = b.page(f"http://127.0.0.1:{s.port}")
    p.sign_in("admin", web.PASSWORD)
    p.open(f"/dcim/racks/{rack}/")
    same(sorted(p.js(FREE), key=int), ["1", "3", "4", "5", "6"], "the front face links only its free units")
    p.click('svg.rack[aria-label$="front"] a.free[href$="position=1"]')
    where = p.js(HERE)
    same(where.startswith("/dcim/devices/add/") and "face=front" in where and where.endswith("position=1"), True, "a free unit leads to the add form at that position")
    p.open(f"/dcim/racks/{rack}/")
    p.press_at(*p.js(SPOT, f"/dcim/devices/{device}/"))
    p.settle()
    same(p.js(HERE), f"/dcim/devices/{device}/", "a device leads to its page")
web.done()
