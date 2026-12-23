#!/usr/bin/env python3
"""Every kind of page in light and dark, measured in a real browser: text contrast, backgrounds that do not change with the mode,
anything wider than the window, and pictures. Not part of the test run:
LANE=browser tools/light.sh python3 tests/browser_looks.py build/bin/netbox-cxx FOLDER [--os dark|light] [--part I/N] [--size 1400x1000]
--os is what the computer prefers (used where no choice is kept yet); the choice is made with a cookie, as the button does."""
import argparse, json, os, pathlib, sys

sys.path[:0] = [os.path.dirname(__file__), os.path.dirname(__file__) + "/../tools"]
import browser, web
import time
from web import yes

# Luminance and contrast of what the browser shows, measured on a real canvas so any colour syntax works.
MEASURE = r'''() => {
  const px = document.createElement('canvas'); px.width = px.height = 1;
  const g = px.getContext('2d', { willReadFrequently: true });
  const rgba = (s) => { g.clearRect(0, 0, 1, 1); g.fillStyle = s; g.fillRect(0, 0, 1, 1); return [...g.getImageData(0, 0, 1, 1).data].map((v, i) => i < 3 ? v : v / 255); };
  const lin = (v) => { v /= 255; return v <= .03928 ? v / 12.92 : ((v + .055) / 1.055) ** 2.4; };
  const lum = (c) => .2126 * lin(c[0]) + .7152 * lin(c[1]) + .0722 * lin(c[2]);
  const chroma = (c) => Math.max(...c.slice(0, 3)) - Math.min(...c.slice(0, 3));
  const over = (fg, bg) => [0, 1, 2].map((i) => fg[i] * fg[3] + bg[i] * (1 - fg[3])).concat([1]);
  const under = (el) => {  // what is behind an element: its opaque ancestors' backgrounds, stacked
    const layers = [];
    for (let e = el; e; e = e.parentElement) {
      const c = rgba(getComputedStyle(e).backgroundColor);
      if (c[3] > 0) layers.push(c);
      if (c[3] >= 1) break;
    }
    let base = [255, 255, 255, 1];
    for (let i = layers.length - 1; i >= 0; i--) base = over(layers[i], base);
    return base;
  };
  const name = (e) => {
    if (e.id && e.id.length < 30) return e.tagName.toLowerCase() + '#' + e.id;
    const cls = [...e.classList].filter((c) => !c.startsWith('htmx') && c !== 'hidden').slice(0, 2);
    return e.tagName.toLowerCase() + cls.map((c) => '.' + c).join('');
  };
  const shown = (e) => { for (let x = e; x && x.nodeType === 1; x = x.parentElement) { const s = getComputedStyle(x); if (s.display === 'none' || s.visibility === 'hidden' || x.hidden) return false; } return e.getClientRects().length > 0; };
  const text = [], walk = document.createTreeWalker(document.body, NodeFilter.SHOW_TEXT);
  const low = [];
  for (let n; (n = walk.nextNode());) {
    if (!n.textContent.trim() || !n.parentElement || n.parentElement.closest('script, style, .skip')) continue;
    const e = n.parentElement;
    if (!shown(e)) continue;
    const s = getComputedStyle(e), fg = rgba(s.color), bg = under(e);
    if (+s.opacity === 0 || e.closest('.free')) continue;  // hidden until hover, e.g. the + in an empty rack slot
    const a = fg[3] * (s.opacity ? +s.opacity : 1);
    const mixed = over([fg[0], fg[1], fg[2], a], bg);
    const big = parseFloat(s.fontSize) >= 24 || (parseFloat(s.fontSize) >= 18.66 && +s.fontWeight >= 700) || e.tagName === 'I';  // <i> is a required mark: 3:1
    const L1 = lum(mixed), L2 = lum(bg), ratio = (Math.max(L1, L2) + .05) / (Math.min(L1, L2) + .05);
    if (ratio < (big ? 3 : 4.5)) low.push({ sel: name(e), ratio: +ratio.toFixed(2), text: n.textContent.trim().slice(0, 40), fg: mixed.slice(0, 3).map(Math.round), bg: bg.slice(0, 3).map(Math.round) });
  }
  // Boxes that keep their background whatever the mode: the caller compares two modes.
  const boxes = {};
  let i = 0;
  for (const e of document.querySelectorAll('body *')) {
    i++;
    if (e.closest('svg, img, picture, canvas, .rack, .path, .run, .cable, .floor, .swatch')) continue;  // swatches show the colour of data
    const r = e.getBoundingClientRect();
    if (r.width * r.height < 300 || !shown(e)) continue;
    const c = rgba(getComputedStyle(e).backgroundColor);
    if (c[3] < .5) continue;
    boxes[i] = { sel: name(e), bg: c.slice(0, 3).map(Math.round), L: +lum(c).toFixed(3), chroma: chroma(c), text: (e.innerText || '').trim().slice(0, 30) };
  }
  // Anything out of the window, and text cut off by its box.
  const wide = document.documentElement.scrollWidth - innerWidth;
  const spill = [];
  for (const e of document.querySelectorAll('main *')) {
    const r = e.getBoundingClientRect();
    if (r.width && r.right > innerWidth + 1 && !e.closest('.scroll, .tabs, .run, .floor, .peers, .wall, .frame, svg, pre, table')) spill.push(name(e));
    if (e.children.length === 0 && e.scrollWidth > e.clientWidth + 2 && getComputedStyle(e).overflow === 'visible' && e.clientWidth > 0 && getComputedStyle(e).textOverflow !== 'ellipsis' && shown(e)) spill.push('cut ' + name(e));
  }
  // A control whose centre is taken by another element (a menu under the header), and dialog text cut by its box or a scroll frame.
  const covered = [];
  const modal = document.querySelector('dialog[open]');
  for (const e of document.querySelectorAll('a, button, input, summary, select')) {
    // Firefox gives a link around a nested svg a box that is moved by the svg's offset twice: its own shape has the right one.
    const box = () => (e.querySelector(':scope > svg > rect') || e).getBoundingClientRect(), r = box();
    if (!r.width || !shown(e) || r.top < 0 || r.bottom > innerHeight) continue;
    if (e.closest('details:not([open])') && !e.closest('summary')) continue;  // closed menus keep boxes under the open ones
    if (modal && !modal.contains(e)) continue;  // behind an open dialog everything is covered on purpose
    const cx = r.left + r.width / 2, cy = r.top + r.height / 2;
    let shownIn = true;  // scrolled out of a scrolling box: reached by scrolling, not covered
    for (let x = e.parentElement; x; x = x.parentElement) { const q = x.getBoundingClientRect(); if (getComputedStyle(x).overflow !== 'visible' && (cx < q.left || cx > q.right || cy < q.top || cy > q.bottom)) { shownIn = false; break; } }
    if (!shownIn) continue;
    const top = document.elementFromPoint(cx, cy);
    // named exception: popups (search results, bell, open pickers, filter panel, bulk bar) lie over what is under them on purpose
    // a click at the centre reaches the control: it is the control, inside it, inside its label, or a link to the same place
    const reach = (t) => {
      if (e.contains(t) || t.contains(e)) return true;
      const lab = t.closest('label');
      if (lab && (lab.control === e || lab.contains(e))) return true;
      const link = t.closest('a[href]'), mine = e.closest('a[href]');
      return !!link && !!mine && link.getAttribute('href') === mine.getAttribute('href');
    };
    if (top && !reach(top)) {  // under a bar that stays in the window: a fault only when scrolling does not bring it out
      let bar = top;
      while (bar && !['sticky', 'fixed'].includes(getComputedStyle(bar).position)) bar = bar.parentElement;
      if (bar) {
        const was = [scrollX, scrollY];
        e.scrollIntoView({ block: 'center', behavior: 'instant' });
        const n = box(), now = document.elementFromPoint(n.left + n.width / 2, n.top + n.height / 2);
        scrollTo({ left: was[0], top: was[1], behavior: 'instant' });
        if (now && reach(now)) continue;
      }
    }
    if (top && !reach(top) && !top.closest('#found, .bell, [data-picker], .fp-form, #bulk')) covered.push(name(e) + ' under ' + name(top));
  }
  const cut = [];
  for (const e of document.querySelectorAll('dialog[open] *')) {
    if (!(e.innerText || '').trim() || !shown(e)) continue;
    const r = e.getBoundingClientRect();
    const box = getComputedStyle(e), scroller = ['auto', 'scroll'].includes(box.overflowX) || ['auto', 'scroll'].includes(box.overflowY);  // a scrolling box keeps its own overflow: reached by scrolling, not cut
    const own = !scroller && box.overflow !== 'visible' && (e.scrollHeight > e.clientHeight + 2 || e.scrollWidth > e.clientWidth + 2);
    let clip = e.closest('dialog');
    for (let x = e.parentElement; x && x !== clip; x = x.parentElement) if (getComputedStyle(x).overflow !== 'visible') { clip = x; break; }
    const c = clip.getBoundingClientRect();
    const scrolls = ['auto', 'scroll'].includes(getComputedStyle(clip).overflowY);  // a scrolling box keeps its text: scrolled to, not cut
    if (own || r.left < Math.max(c.left, 0) - 1 || r.right > Math.min(c.right, innerWidth) + 1 || (!scrolls && (r.top < c.top - 1 || r.bottom > c.bottom + 1))) cut.push(name(e));
  }
  return { low, boxes, wide, spill: [...new Set(spill)].slice(0, 12), covered: [...new Set(covered)].slice(0, 12), cut: [...new Set(cut)].slice(0, 12), ink: getComputedStyle(document.body).color };
}'''


# Form fields in a probe form added to the page: normal, refused (.bad), disabled, and each text field focused.
# Text and placeholder against the field's own background, borders against what the field sits on.
FIELDS = r'''(classes) => {
  const cv = document.createElement('canvas').getContext('2d', { willReadFrequently: true });
  const rgba = (s) => { cv.clearRect(0, 0, 1, 1); cv.fillStyle = s; cv.fillRect(0, 0, 1, 1); return [...cv.getImageData(0, 0, 1, 1).data].map((v, i) => i < 3 ? v : v / 255); };
  const lin = (v) => { v /= 255; return v <= .03928 ? v / 12.92 : ((v + .055) / 1.055) ** 2.4; };
  const lum = (c) => .2126 * lin(c[0]) + .7152 * lin(c[1]) + .0722 * lin(c[2]);
  const over = (fg, bg) => [0, 1, 2].map((i) => fg[i] * fg[3] + bg[i] * (1 - fg[3])).concat([1]);
  const ratio = (a, b) => { const x = lum(a), y = lum(b); return (Math.max(x, y) + .05) / (Math.min(x, y) + .05); };
  const under = (el) => {
    const layers = [];
    for (let e = el; e; e = e.parentElement) { const c = rgba(getComputedStyle(e).backgroundColor); if (c[3] > 0) layers.push(c); if (c[3] >= 1) break; }
    let base = [255, 255, 255, 1];
    for (let i = layers.length - 1; i >= 0; i--) base = over(layers[i], base);
    return base;
  };
  const out = [];
  const rec = (state, kind, part, fg, bg, el) => out.push({ state, kind, part, ratio: +ratio(over(fg, bg), bg).toFixed(2), bg: bg.slice(0, 3).map(Math.round), fg: over(fg, bg).slice(0, 3).map(Math.round), text: (el.value || el.placeholder || '').toString().slice(0, 20) });
  const probe = (cls) => {
    const f = document.createElement('form');
    f.className = 'edit probe ' + cls; f.setAttribute('onsubmit', 'return false');
    f.innerHTML = `<label>Text<input type="text" value="Ada" placeholder="Name"></label>
      <label>Search<input type="search" placeholder="Search"></label>
      <label>Number<input type="number" value="5"></label>
      <label>Date<input type="date" value="2026-12-22"></label>
      <label>Colour<input type="color" value="#336699"></label>
      <label>Select<select><option>One</option><option>Two</option></select></label>
      <label>Text area<textarea placeholder="Notes">Long</textarea></label>
      <div class="picker"><input role="combobox" placeholder="Pick"></div>`;
    document.querySelector('main').appendChild(f);
    return f;
  };
  const fields = (f) => [...f.querySelectorAll('input:not([type=color]), select, textarea')];
  const measure = (state, f) => {
    for (const el of fields(f)) {
      const st = getComputedStyle(el), surface = under(el);
      const kind = el.type || el.tagName.toLowerCase();
      rec(state, kind, 'text', rgba(st.color), surface, el);
      if (el.placeholder) rec(state, kind, 'placeholder', rgba(getComputedStyle(el, '::placeholder').color), surface, el);
      if (!el.closest('.picker')) rec(state, kind, 'border', rgba(st.borderTopColor), under(el.parentElement), el);
    }
    for (const p of f.querySelectorAll('.picker')) rec(state, 'picker', 'border', rgba(getComputedStyle(p).borderTopColor), under(p.parentElement), p);
    const c = f.querySelector('input[type=color]'); if (c) rec(state, 'colour', 'border', rgba(getComputedStyle(c).borderTopColor), under(c.parentElement), c);
  };
  const normal = probe(''), refused = probe('bad'), disabled = probe('dis');
  for (const el of [...disabled.querySelectorAll('input, select, textarea')]) el.disabled = true;
  measure('normal', normal);
  measure('refused', refused);
  measure('disabled', disabled);
  // Focus each text-like field in turn; the focus ring is part of the border, so the border is measured as it is when focused.
  for (const el of fields(normal)) {
    // Programmatic focus does not match :focus-visible in this browser, so the focus rule's border colour (var(--hue), forms.css) is set inline.
    el.focus();
    el.style.borderColor = 'var(--hue)';
    const st = getComputedStyle(el), surface = under(el.parentElement);
    rec('focused', el.type || el.tagName.toLowerCase(), 'border', rgba(st.borderTopColor), surface, el);
    el.style.borderColor = '';
  }
  for (const f of [normal, refused, disabled]) f.remove();
  return out;
}'''


# Pages that need a step first: (name, path, step, who). who: admin, anon (signed out), bob (no permissions).
def step_fn(name):
    return {
        "bell": lambda p, b, s: (p.js("document.querySelector('.bell summary').click()"), time.sleep(1.2), p.settle()),
        "search": lambda p, b, s: (p.fill("[name=q]", "sw"), p.wait("() => !!document.querySelector('#found .results')")),
        "picker open": lambda p, b, s: (p.js("document.querySelector('[role=combobox]').focus()"), p.write("s"), p.wait("() => !!document.querySelector('[data-picker] [role=option]')")),
        "bulk select": lambda p, b, s: (p.click("[data-select-page]"), p.wait("() => !document.querySelector('#bulk').hidden")),
        "bulk delete confirm": lambda p, b, s: (p.click("[data-select-page]"), p.wait("() => !document.querySelector('#bulk').hidden"), p.follow("Delete", "#bulk")),
        "bulk edit": lambda p, b, s: (p.click("[data-select-page]"), p.wait("() => !document.querySelector('#bulk').hidden"), p.follow("Edit", "#bulk")),
        "import error": lambda p, b, s: (p.js("(t) => { document.querySelector('textarea[name=data]').value = t; }", "name\n,"), p.click("Import")),
        "import success": lambda p, b, s: (p.js("(t) => { document.querySelector('textarea[name=data]').value = t; }", "name,slug\nImported " + b.mode + ",imp-" + b.mode), p.click("Import")),
        "sign-in error": lambda p, b, s: (p.js("(n, pw) => { document.querySelector('[name=username]').value = n; document.querySelector('[name=password]').value = pw; setTimeout(() => document.querySelector('form').requestSubmit(), 0); }", "admin", "wrong"), time.sleep(1), p.settle()),
        "form error": lambda p, b, s: p.click("Save", "form.edit"),
        "menu open": lambda p, b, s: p.click(".menu-button"),
        "filter panel": lambda p, b, s: (p.click(".fp > summary"), p.wait("() => !!document.querySelector('.fp-form')")),
        "change": lambda p, b, s: p.open(p.js("document.querySelector('main a[href^=\"/core/changelog/\"]:not([href=\"/core/changelog/\"])')?.getAttribute('href') ?? '/core/changelog/'")),
        "all columns": lambda p, b, s: (p.js("() => { for (const c of document.querySelectorAll('input[name=column]')) c.checked = true; }"), p.click("Save", "form.edit")),
        "standard columns": lambda p, b, s: p.click("Standard", "form.edit"),
        "markdown preview": lambda p, b, s: (p.js("(t) => { document.querySelector('form.edit textarea').value = t; }", "**Ada** in `rack 3`.\n\n| a | b |\n|---|---|\n| 1 | 2 |"), p.click("Preview", "form.edit"), p.wait("() => !!document.querySelector('.md-preview:not([hidden])')")),
        "quick open": lambda p, b, s: (p.click(".quick"), p.wait("() => !!document.querySelector('.quick-dialog form')")),
        "quick signed out": lambda p, b, s: (p.click(".quick"), p.wait("() => !!document.querySelector('.quick-dialog form')"), p.js("() => { window.fetch = async () => ({ redirected: true, ok: false, status: 200 }); document.querySelector('.quick-dialog form').requestSubmit(); }"), p.wait("() => /signed out/.test(document.querySelector('.quick-dialog')?.textContent ?? '')")),
    }.get(name)


def states(s, p, size_wide_enough):
    """Every page of the list, plus the states a person reaches by doing something."""
    out = [("/", "overview", None, "admin"), ("/?edit=1", "customise", None, "admin"), ("/login/", "login", None, "anon"),
           ("/login/", "sign-in error", "sign-in error", "anon"), ("/nope/", "404", None, "admin"), ("/dcim/sites/?limit=abc", "400?", None, "admin"),
           ("/dcim/sites/", "403 for bob", None, "bob"), ("/dcim/sites/add/", "form fields", None, "admin"), ("/search/?q=sw", "search", None, "admin"), ("/", "search results", "search", "admin"),
           ("/", "bell", "bell", "admin"), ("/dcim/devices/add/", "picker open", "picker open", "admin"), ("/dcim/sites/add/", "form error", "form error", "admin"),
           ("/dcim/sites/", "filter panel", "filter panel", "admin"), ("/dcim/devices/", "bulk select", "bulk select", "admin"), ("/dcim/devices/", "bulk edit", "bulk edit", "admin"),
           ("/dcim/devices/", "bulk delete confirm", "bulk delete confirm", "admin"), ("/dcim/sites/import/", "import empty", None, "admin"),
           ("/dcim/sites/import/", "import error", "import error", "admin"), ("/dcim/sites/import/", "import success", "import success", "admin"),
           ("/core/changelog/", "change log", None, "admin"), ("/core/changelog/", "one change", "change", "admin"),
           ("/core/config-revisions/", "config revisions", None, "admin"), ("/core/system/", "system", None, "admin"), ("/core/jobs/", "jobs", None, "admin"),
           ("/core/api/", "api", None, "admin"), ("/user/", "profile", None, "admin"), ("/user/password/", "password", None, "admin"),
           ("/user/preferences/", "preferences", None, "admin"), ("/user/api-tokens/", "tokens", None, "admin"), ("/user/bookmarks/", "bookmarks", None, "admin"),
           ("/user/notifications/", "notifications", None, "admin"), ("/user/subscriptions/", "subscriptions", None, "admin")]
    if size_wide_enough is False: out.append(("/", "menu open", "menu open", "admin"))
    p.open("/")
    lists = [h for h in p.js("[...document.querySelectorAll('.side a')].map((a) => a.getAttribute('href'))") if h and h != "/"]
    for h in lists:
        out.append((h, h.strip("/").replace("/", "-") or "home", None, "admin"))
        if not h.endswith("/add/"): out.append((h + "add/", h.strip("/").replace("/", "-") + "-add", None, "admin"))
    for base in ["/dcim/sites/", "/dcim/devices/", "/dcim/racks/", "/dcim/cables/", "/ipam/prefixes/", "/ipam/vlans/", "/virtualization/virtual-machines/", "/circuits/circuits/"]:
        obj = s.api("GET", "/api" + base + "?limit=1")[1]
        if not (isinstance(obj, dict) and obj.get("results")): continue
        i = obj["results"][0]["id"]
        p.open(f"{base}{i}/")
        tabs = p.js("[...document.querySelectorAll('.tabs a')].map((a) => a.getAttribute('href'))")
        for t in [f"{base}{i}/"] + tabs:
            out.append((t, "tab " + t.strip("/").replace("/", "-"), None, "admin"))
    out.append((f"/dcim/interfaces/{s.api('GET', '/api/dcim/interfaces/?cabled=true&limit=1')[1]['results'][0]['id']}/trace/", "cable trace", None, "admin"))  # traces start at an endpoint, not at a cable
    jobs = s.api("GET", "/api/core/jobs/?limit=1")[1]["results"][0]["id"]
    rack = s.api("GET", "/api/dcim/racks/?limit=1")[1]["results"][0]["id"]
    out += [(f"/dcim/racks/{rack}/reservations/", "rack reservations", None, "admin"), (f"/core/jobs/{jobs}/log/", "job log", None, "admin"),
            ("/dcim/sites/add/", "markdown preview", "markdown preview", "admin"), ("/dcim/interfaces/", "bulk edit interfaces", "bulk edit", "admin"),
            ("/dcim/devices/add/", "quick long", "quick open", "admin"), ("/dcim/sites/add/", "quick short", "quick open", "admin"),
            ("/dcim/devices/add/", "quick signed out", "quick signed out", "admin"),
            ("/dcim/devices/columns/", "devices all columns", "all columns", "admin"), ("/dcim/devices/columns/", "devices standard columns", "standard columns", "admin")]
    return out


def main():
    a = argparse.ArgumentParser()
    a.add_argument("binary"), a.add_argument("folder")
    a.add_argument("--os", default="dark"), a.add_argument("--part", default="0/1"), a.add_argument("--size", default="1400x1000")
    a.add_argument("--modes", default="light,dark"), a.add_argument("--only", default="", help="comma-separated state names")
    a = a.parse_args()
    browser.PREFS["layout.css.prefers-color-scheme.content-override"] = 0 if a.os == "dark" else 1
    out = pathlib.Path(a.folder)
    out.mkdir(parents=True, exist_ok=True)
    size = tuple(map(int, a.size.split("x")))
    part, parts = map(int, a.part.split("/"))
    findings = {}  # problem -> examples
    backgrounds = {}  # page -> mode -> boxes
    fields_out = []  # every form field measured: state, kind, part, ratio, mode
    with web.Site(a.binary, database=os.path.dirname(os.path.abspath(__file__)) + "/../reference/demo.sqlite") as s, browser.Browser(size) as b:
        p = b.page(f"http://127.0.0.1:{s.port}", size=size)
        p.sign_in("admin", web.PASSWORD)
        # data the states need: widgets, a journal entry with rendered Markdown, a user with no permissions
        for kind, data in [("extras.NoteWidget", {"title": "Note", "content": "Call **Ada**.\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n```\nlet x = 1;\n```"}),
                           ("extras.BookmarksWidget", {"title": "Bookmarks", "order_by": "-created"}), ("extras.ObjectCountsWidget", {"title": "Counts"}), ("extras.ObjectListWidget", {"title": "List"})]:
            s.post("/extras/dashboard/widgets/add/", {"widget_class": kind, **data})
        s.post("/dcim/sites/1/journal/", {"kind": "info", "comments": "**Checked** rack 3.\n\n| port | state |\n|---|---|\n| eth1 | up |\n\n```\nshow interfaces\n```"})
        s.user("nobody", [])
        anon = b.page(f"http://127.0.0.1:{s.port}")
        bob = b.page(f"http://127.0.0.1:{s.port}")
        bob.sign_in("nobody", web.PASSWORD)
        anon.open("/login/")
        todo = states(s, p, size[0] >= 860)
        todo = todo[part::parts] if parts > 1 else todo
        if a.only: todo = [t for t in todo if t[1] in a.only.split(",")]
        for mode in a.modes.split(","):
            b.mode = mode
            for path, name, step, who in todo:
                page = {"admin": p, "anon": anon, "bob": bob}[who]
                page.theme(mode == "dark")
                try:
                    page.open(path)
                    if step: step_fn(step)(page, b, s)
                    m = page.js(MEASURE)
                    if name == "form fields":
                        fields_out += [dict(r, mode=mode) for r in page.js(FIELDS)]
                except Exception as why:
                    findings.setdefault("cannot do", []).append(f"{name} [{mode}]: {str(why)[:160]}")
                    continue
                tag = f"{name} [{mode}] {size[0]}px"
                page.shot(str(out / f"{mode}-{name}.png"), full=True)
                for r in m["low"]:
                    findings.setdefault(f"contrast {r['sel']}", []).append(f"{r['ratio']}:1 {r['fg']} on {r['bg']} '{r['text']}' {tag}")
                if m["wide"] > 0: findings.setdefault("wider than the window", []).append(f"{m['wide']}px {tag}")
                for sp in m["spill"]: findings.setdefault("spill", []).append(f"{sp} {tag}")
                for c in m["covered"]: findings.setdefault("covered", []).append(f"{c} {tag}")
                for c in m["cut"]: findings.setdefault("dialog text cut", []).append(f"{c} {tag}")
                backgrounds.setdefault(name, {})[mode] = m["boxes"]
                if step: page.open(path)  # leave the state
        for name, modes in backgrounds.items():
            if set(modes) != {"light", "dark"} or name in ("login", "sign-in error"): continue  # named exception: the sign-in page is the same in both modes by design
            for key, d in modes["dark"].items():
                l = modes["light"].get(key)
                if l and abs(d["L"] - l["L"]) < .08 and max(d["chroma"], l["chroma"]) < 30:
                    findings.setdefault(f"same background in both modes {d['sel']}", []).append(f"{name}: bg {l['bg']} light, {d['bg']} dark, '{d['text']}'")
        # Fields: text 4.5:1, placeholder and borders 3:1 (the task's numbers). The lowest value per state, part and kind is listed.
        need = {"text": 4.5, "placeholder": 3, "border": 3}
        worst = {}
        for r in fields_out:
            key = f"{r['state']} {r['part']} {r['kind']}"
            if r["ratio"] < need[r["part"]]:
                findings.setdefault(f"field {key}", []).append(f"{r['ratio']}:1 {r['fg']} on {r['bg']} '{r['text']}' [{r['mode']}] {size[0]}px")
            if key not in worst or r["ratio"] < worst[key]["ratio"]: worst[key] = r
        (out / "fields.json").write_text(json.dumps(fields_out, indent=1, ensure_ascii=False))
        for key, r in sorted(worst.items()): print(f"field {key:44} min {r['ratio']:5.2f} [{r['mode']}] fg {r['fg']} bg {r['bg']}")
        anon.close(), bob.close(), p.close()
    (out / "findings.json").write_text(json.dumps(findings, indent=1, ensure_ascii=False))
    for k, v in sorted(findings.items(), key=lambda kv: -len(kv[1])):
        print(f"{len(v):4} {k}")
        for ex in v[:3]: print(f"       {ex}")
    print("pages", len(todo), "part", part, "/", parts, "os", a.os, "size", a.size)
    # Every kind of finding is a failed check of its own; a finding that matches no kind fails too.
    kinds = ["contrast", "field", "wider than the window", "spill", "covered", "dialog text cut", "same background in both modes", "cannot do"]
    def kind_of(key): return next((k for k in kinds if key == k or key.startswith(k + " ")), None)
    for k in kinds:
        bad = sorted(key for key in findings if kind_of(key) == k)
        yes(not bad, f"no {k}" + (f": {len(bad)} ({'; '.join(bad)[:300]})" if bad else ""))
    yes(not [key for key in findings if kind_of(key) is None], "every finding has a check")
    web.done()


if __name__ == "__main__":
    main()
