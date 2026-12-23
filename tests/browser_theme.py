#!/usr/bin/env python3
"""Light mode has to stay when following links, even in a browser that keeps nothing for scripts and on a computer set to dark.
Not part of the test run: LANE=browser tools/light.sh python3 tests/browser_theme.py build/bin/netbox-cxx"""
import os, sys

sys.path.insert(0, os.path.dirname(__file__) + "/../tools")
import browser, web
from web import same

browser.PREFS["layout.css.prefers-color-scheme.content-override"] = 0
FORGET = """
  Object.defineProperty(Document.prototype, 'cookie', { get: () => '', set: () => {} });
  Object.defineProperty(window, 'localStorage', { get() { throw new DOMException('refused', 'SecurityError'); } });"""
browser.HELPERS = browser.HELPERS.replace("() => {", "() => {" + FORGET, 1)
with web.Site(sys.argv[1]) as s, browser.Browser() as b:
    s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    p = b.page(f"http://127.0.0.1:{s.port}")
    p.sign_in("admin", web.PASSWORD)
    bright = lambda: p.js("getComputedStyle(document.body).backgroundColor.match(/\\d+/g).slice(0, 3).every((n) => n > 200)")
    same(bright(), False, "dark at first, as the computer")
    p.click("[data-theme-toggle]")
    same(bright(), True, "the button makes it light")
    p.open("/dcim/sites/")
    same(bright(), True, "still light on another page")
    p.follow("Rome")
    same(bright(), True, "still light after a link")
    p.follow("Edit")
    same(bright(), True, "and the next")
    p.back()
    same(bright(), True, "and going back")
    p.click("[data-theme-toggle]")
    p.open("/")
    same(bright(), False, "and dark again when asked")
web.done()
