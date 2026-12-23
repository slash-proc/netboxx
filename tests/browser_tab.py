#!/usr/bin/env python3
"""Going through a long form with the Tab key: no field comes to rest behind the bar with the buttons, which stays in the window.
Not part of the test run: LANE=browser tools/light.sh python3 tests/browser_tab.py build/bin/netbox-cxx"""
import os, sys

sys.path.insert(0, os.path.dirname(__file__) + "/../tools")
import browser, web
from web import same, yes

AT = """(bar) => { const e = document.activeElement, r = e.getBoundingClientRect(), b = document.querySelector(bar).getBoundingClientRect();
  return e === document.body ? null : [e.id || e.name || e.textContent.trim().slice(0, 20), !e.closest(bar) && r.bottom > b.top + 2 && r.top < b.bottom]; }"""

with web.Site(sys.argv[1]) as s, browser.Browser() as b:
    p = b.page(f"http://127.0.0.1:{s.port}")
    p.sign_in("admin", web.PASSWORD)
    for path, bar in (("/dcim/devices/add/", ".edit .actions"), ("/core/config-revisions/add/", ".save")):
        p.open(path)
        if not p.has(bar): print("no such bar on", p.path); yes(False, path); continue
        p.js("(bar) => document.querySelector(bar).closest('form').querySelector('input:not([type=hidden]), select, textarea').focus()", bar)
        seen, hidden = set(), []
        for _ in range(60):
            if at := p.js(AT, bar):
                seen.add(at[0])
                if at[1]: hidden.append(at[0])
            p.keys("\ue004")
        yes(len(seen) > 10, f"{path}: Tab goes through the form, {len(seen)} stops")
        same(hidden, [], f"{path}: nothing rests behind the bar")
web.done()
