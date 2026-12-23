#!/usr/bin/env python3
"""A device component list without a sort is in the original's table order: by device, then name, with numbers by value:
Ethernet2 before Ethernet10, in the page as in the API.
Three interfaces are made on device 1 of the demo data.

Usage: order_web.py BINARY (run by the test runner)"""
import os, re, sys
import web
from web import same

demo = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "reference", "demo.sqlite")

with web.Site(sys.argv[1], database=demo) as s:
    made = {name: s.add("/api/dcim/interfaces/", {"device": 1, "name": name, "type": "1000base-t"}) for name in ("Ethernet2", "Ethernet10", "Ethernet1")}
    status, page = s.page("/dcim/interfaces/?device_id=1&per_page=500")
    same(status, 200, "the interface list of device 1 answers")
    shown = list(dict.fromkeys(int(i) for i in re.findall(r'href="/dcim/interfaces/(\d+)/"', page)))
    same([i for i in shown if i in made.values()], [made["Ethernet1"], made["Ethernet2"], made["Ethernet10"]], "the page orders the names naturally")
    status, api = s.api("GET", "/api/dcim/interfaces/?device_id=1&limit=500")
    same(status, 200, "the API list of device 1 answers")
    got = [r["id"] for r in api["results"] if r["id"] in made.values()]
    same(got, [made["Ethernet1"], made["Ethernet2"], made["Ethernet10"]], "the API orders the names naturally")
web.done()
