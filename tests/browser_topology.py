#!/usr/bin/env python3
"""The map of netbox_topology_views in a real browser. A small network, dark and light: nodes are drawn, the panel, search and
card work, a dragged node is saved. A network of 60 devices: menu, filters, panel, hover, card, search, dragging that lasts
over a reload, PNG and draw.io, full screen, the options and images pages. Nothing in the console; pictures. Not part of the test run:
LANE=browser tools/light.sh python3 tests/browser_topology.py build/bin/netbox-cxx FOLDER"""
import base64, json, os, pathlib, sys, time, xml.dom.minidom

sys.path[:0] = [os.path.dirname(os.path.abspath(__file__)), os.path.dirname(os.path.abspath(__file__)) + "/../tools"]
import browser, web
from topology_web import HOME, API, ON, network, query
from web import same, yes

binary, folder = sys.argv[1], pathlib.Path(sys.argv[2])
folder.mkdir(parents=True, exist_ok=True)

# Pixels of the canvas that are clearly a colour, not background: the tiles of the nodes and the cables.
COLOURED = """() => { const c = document.querySelector('#tv-map canvas'); const d = c.getContext('2d').getImageData(0, 0, c.width, c.height).data;
  let n = 0; for (let i = 0; i < d.length; i += 4) if (d[i + 3] > 200 && Math.max(d[i], d[i+1], d[i+2]) - Math.min(d[i], d[i+1], d[i+2]) > 60) n++; return n; }"""
READY = "() => 'ready' in document.getElementById('tv').dataset"
COUNT = "() => document.getElementById('tv-count').textContent"


def picture(b, p, name):
    time.sleep(.6)
    shot = b.ask('browsingContext.captureScreenshot', context=p.id)
    (folder / name).write_bytes(base64.b64decode(shot['data']))


def drag(b, p, x, y, dx, dy):
    moves = [{'type': 'pointerMove', 'x': x, 'y': y}, {'type': 'pointerDown', 'button': 0}]
    moves += [{'type': 'pointerMove', 'x': x + dx * i // 8, 'y': y + dy * i // 8, 'duration': 30} for i in range(1, 9)]
    moves += [{'type': 'pointerUp', 'button': 0}]
    b.ask('input.performActions', context=p.id, actions=[{'type': 'pointer', 'id': 'mouse', 'actions': moves}])


# ---- 60 devices, as a small company has them ----
ROLES = [("Router", "router", "e91e63"), ("Firewall", "firewall", "f44336"), ("Core switch", "core-switch", "673ab7"),
         ("Access switch", "access-switch", "2196f3"), ("Server", "server", "607d8b"), ("Storage", "storage", "795548"),
         ("Patch panel", "patch-panel", "eceff1"), ("Wireless AP", "wireless-ap", "00bcd4"), ("PDU", "pdu", "ff9800")]


def company(s):
    n = {"roles": {}, "dev": {}, "used": {}}
    berlin = n["berlin"] = s.add("/api/dcim/sites/", {"name": "Berlin", "slug": "berlin"})
    hamburg = s.add("/api/dcim/sites/", {"name": "Hamburg", "slug": "hamburg"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    kind = s.add("/api/dcim/device-types/", {"manufacturer": maker, "model": "Box", "slug": "box"})
    for name, slug, colour in ROLES:
        n["roles"][slug] = s.add("/api/dcim/device-roles/", {"name": name, "slug": slug, "color": colour})
    halls = [s.add("/api/dcim/locations/", {"site": berlin, "name": f"Hall {i}", "slug": f"hall-{i}"}) for i in (1, 2)]
    racks = [s.add("/api/dcim/racks/", {"site": berlin, "location": halls[i // 3], "name": f"Rack {'ABCDEF'[i]}"}) for i in range(6)]

    def device(name, role, rack=None, site=None):
        more = {"rack": racks[rack], "location": halls[rack // 3]} if rack is not None else {}
        n["dev"][name] = s.add("/api/dcim/devices/", {"name": name, "device_type": kind, "role": n["roles"][role], "site": site or berlin, **more})

    for i in (1, 2):
        device(f"rt{i}", "router", 0), device(f"fw{i}", "firewall", 0), device(f"core{i}", "core-switch", 0)
    for i in range(1, 9):
        device(f"acc{i}", "access-switch", (i - 1) % 5 + 1)
    for i in range(1, 25):
        device(f"srv{i:02}", "server", (i - 1) % 5 + 1)
    for i in range(1, 5):
        device(f"nas{i}", "storage", 5), device(f"pp{i}", "patch-panel", i), device(f"pdu{i}", "pdu", i)
    for i in range(1, 9):
        device(f"ap{i}", "wireless-ap")
    device("hh-rt", "router", site=hamburg), device("hh-sw", "access-switch", site=hamburg)

    def port(path, name, **more):
        i = n["used"][name, path] = n["used"].get((name, path), 0) + 1
        return s.add(f"/api/dcim/{path}/", {"device": n["dev"][name], "name": f"{path[:2]}{i}", **more})

    def iface(name, kind="1000base-t"):
        return ("dcim.interface", port("interfaces", name, type=kind))

    def cable(a, b, colour=""):
        ends = lambda e: [{"object_type": e[0], "object_id": e[1]}]
        s.add("/api/dcim/cables/", {"a_terminations": ends(a), "b_terminations": ends(b), "color": colour})

    link = lambda a, b, colour="": cable(iface(a), iface(b), colour)
    for i in (1, 2):
        link(f"rt{i}", f"fw{i}", "f44336"), link(f"fw{i}", f"core{i}", "f44336")
    link("core1", "core2", "ff9800"), link("core1", "core2", "ff9800"), link("rt1", "rt2")
    for i in range(1, 9):
        link("core1", f"acc{i}", "2196f3"), link("core2", f"acc{i}", "2196f3")
    for i in range(1, 25):
        link(f"acc{(i - 1) % 8 + 1}", f"srv{i:02}")
    for i in range(1, 5):
        link(f"core{i % 2 + 1}", f"nas{i}", "9c27b0")
    for i in range(1, 7):
        link(f"acc{i}", f"ap{i}", "ffffff" if i % 2 else "111111")
    link("hh-rt", "hh-sw")
    for a, b in [(5, 7), (6, 8)]:
        s.add("/api/wireless/wireless-links/", {"interface_a": iface(f"ap{a}", "ieee802.11ac")[1], "interface_b": iface(f"ap{b}", "ieee802.11ac")[1], "ssid": "office"})

    for p, name in enumerate("AB"):
        panel = s.add("/api/dcim/power-panels/", {"site": berlin, "name": f"Panel {name}"})
        for f in (1, 2):
            feed = s.add("/api/dcim/power-feeds/", {"power_panel": panel, "name": f"Feed {name}{f}"})
            pdu = f"pdu{p * 2 + f}"
            cable(("dcim.powerfeed", feed), ("dcim.powerport", port("power-ports", pdu)))
            for server in (p * 4 + f, p * 4 + f + 2):
                cable(("dcim.poweroutlet", port("power-outlets", pdu)), ("dcim.powerport", port("power-ports", f"srv{server:02}")))

    provider = s.add("/api/circuits/providers/", {"name": "Fiber", "slug": "fiber"})
    ctype = s.add("/api/circuits/circuit-types/", {"name": "WAN", "slug": "wan"})

    def circuit(cid, a_site, device):
        c = s.add("/api/circuits/circuits/", {"cid": cid, "provider": provider, "type": ctype})
        term = s.add("/api/circuits/circuit-terminations/", {"circuit": c, "term_side": "A", "termination_type": "dcim.site", "termination_id": a_site})
        cable(("circuits.circuittermination", term), iface(device), "ffeb3b")

    circuit("WAN-1", berlin, "rt1"), circuit("WAN-2", berlin, "rt2"), circuit("LINE-3", hamburg, "hh-rt")
    return n


# Downloads are kept in the page instead of the downloads folder of whoever runs this.
CATCH = """() => { window.__got = []; const make = URL.createObjectURL; URL.createObjectURL = (b) => { window.__blob = b; return make(b); };
  HTMLAnchorElement.prototype.click = function () { if (this.download) __got.push([this.download, this.href]); }; }"""
SPOT = """(id) => { const net = document.getElementById('tv').network, at = net.canvasToDOM(net.getPositions([id])[id]);
  const r = document.getElementById('tv-map').getBoundingClientRect(); return [Math.round(r.left + at.x), Math.round(r.top + at.y)]; }"""
AT = "(id) => document.getElementById('tv').network.getPositions([id])[id]"
# Whether every node is inside the map.
INSIDE = """() => { const net = document.getElementById('tv').network, m = document.getElementById('tv-map'), all = Object.values(net.getPositions()).map((p) => net.canvasToDOM(p));
  return all.every((p) => p.x > 0 && p.y > 0 && p.x < m.clientWidth && p.y < m.clientHeight); }"""
# How far what is drawn in a PNG stays from its left and right edge.
MARGINS = """async (url) => { const i = new Image(); i.src = url; await i.decode(); const c = document.createElement('canvas'); c.width = i.width, c.height = i.height;
  const g = c.getContext('2d'); g.drawImage(i, 0, 0); const d = g.getImageData(0, 0, c.width, c.height).data; let left = c.width, right = 0;
  for (let k = 0; k < d.length; k += 4) if (Math.abs(d[k] - d[0]) + Math.abs(d[k + 1] - d[1]) + Math.abs(d[k + 2] - d[2]) > 90) { const x = (k / 4) % c.width; left = Math.min(left, x), right = Math.max(right, x); }
  return [left, c.width - 1 - right]; }"""
TICK = """(name, label) => { const boxes = [...document.querySelectorAll(`#tv-panel input[name=${name}]`)];
  const box = label ? boxes.find((b) => b.closest('label').textContent.trim() === label) : boxes[0]; if (!box.checked) box.click(); }"""


def move(b, p, x, y):
    b.ask('input.performActions', context=p.id, actions=[{'type': 'pointer', 'id': 'mouse', 'actions': [{'type': 'pointerMove', 'x': x, 'y': y}]}])


def search(p, text):
    p.js("(t) => { const f = document.getElementById('tv-search'); f.focus(); f.value = t; f.dispatchEvent(new Event('input')); }", text)


def panel(p, open):
    if p.js("() => document.getElementById('tv').classList.contains('open')") != open:
        p.click("#tv-panel-toggle")
        time.sleep(.4)


def ready(p):
    p.wait(READY, seconds=40)
    time.sleep(.6)


def still_clean(p, what):
    same(p.problems, [], f"{what}: nothing in the console")
    p.problems.clear()


def sixty(b):
    with web.Site(binary, conf=ON) as s:
        n = company(s)
        dev = n["dev"]
        same(len(dev), 60, "devices")
        p = b.page(f"http://127.0.0.1:{s.port}", size=(1400, 900))
        p.sign_in("admin", web.PASSWORD).theme(True)

        # the menu leads there; the panel picks what is drawn
        p.open("/")
        p.click("Topology Views")
        p.follow("Topology")
        yes(p.path.startswith(HOME + "topology/?"), f"the menu leads to the map: {p.path}")
        yes("Pick a filter" in p.text("#tv-state"), "nothing is drawn before a filter is picked")
        if not p.js("() => document.getElementById('tv').classList.contains('open')"):
            p.click("#tv-panel-toggle")
        for name in ["show_cables", "show_wireless", "show_circuit", "show_power", "show_unconnected", "save_coords"]:
            p.js(TICK, name, None)
        p.js(TICK, "site_id", "Berlin")
        p.follow("Draw")
        ready(p)
        yes("site_id=" in p.path and "show_power=True" in p.path, f"the panel's choices are in the address: {p.path}")
        everything = p.path
        status, data = s.api("GET", API + "topology/?" + everything.split("?", 1)[1])
        same(p.js(COUNT), f"{len(data['nodes'])} · {len(data['edges'])}", "all of the answer is drawn")
        same(len(data["nodes"]), 58 + 2 + 2 + 4, "58 devices, 2 circuits, 2 panels, 4 feeds")
        yes(not p.js("() => document.getElementById('tv').classList.contains('open')"), "the panel is out of the way of a drawn map")
        picture(b, p, "big-dark.png")
        panel(p, True)
        p.js("() => document.getElementById('tv-fit').click()")
        picture(b, p, "big-panel-dark.png")
        yes(p.js(INSIDE), "all of the map is in sight beside the panel")

        panel(p, False)
        p.js("() => document.getElementById('tv-fit').click()")
        time.sleep(.5)

        # search, hover, card
        core = dev["core1"]
        search(p, "core1")
        same(p.js(COUNT), "1 found", "search counts")
        p.keys("Enter")
        time.sleep(.8)
        yes("core1" in p.text("#tv-card"), "search shows the card of what it found")
        p.click("#tv-card .tv-close")
        search(p, "")
        time.sleep(.3)
        move(b, p, 5, 5)
        move(b, p, *p.js(SPOT, core))
        time.sleep(.8)
        yes("core1" in p.js("() => document.querySelector('.vis-tooltip')?.innerText ?? ''") and
            p.js("() => getComputedStyle(document.querySelector('.vis-tooltip')).visibility") == "visible", "hover names the node")
        picture(b, p, "big-hover-dark.png")
        p.press_at(*p.js(SPOT, core))
        time.sleep(.5)
        same(p.js("() => document.querySelector('#tv-card a')?.getAttribute('href')"), f"/dcim/devices/{core}/", "a click shows the card with its link")
        picture(b, p, "big-card-dark.png")
        p.click("#tv-card .tv-close")
        yes(p.js("() => document.getElementById('tv-card').hidden"), "the card closes")

        # dragging saves the place, and a reload keeps it
        before = p.js(AT, core)
        x, y = p.js(SPOT, core)
        drag(b, p, x, y, 150, 90)
        stored = []
        for _ in range(50):
            stored = s.api("GET", API + "coordinate/")[1].get("results", [])
            if stored: break
            time.sleep(.1)
        yes(len(stored) == 1 and stored[0]["device"]["id"] == core, f"the dragged node is saved: {stored}")
        if stored:
            at = (stored[0]["x"], stored[0]["y"])
            yes(abs(at[0] - before["x"]) + abs(at[1] - before["y"]) > 60, f"it moved: {before} -> {at}")
            p.reload()
            ready(p)
            again = p.js(AT, core)
            yes(abs(again["x"] - at[0]) < 2 and abs(again["y"] - at[1]) < 2, f"after a reload it is where it was put: {again} for {at}")

        # PNG and draw.io; the picture has no room left for the panel that is open meanwhile
        panel(p, True)
        p.js(CATCH)
        p.click("#tv-png")
        name, href = p.wait("() => __got[0]", seconds=10)
        yes(name == "topology.png" and href.startswith("data:image/png;base64,") and len(href) > 50000, f"PNG: {name} {len(href)}")
        (folder / "export.png").write_bytes(base64.b64decode(href.split(",", 1)[1]))
        left, right = p.js(MARGINS, href)
        yes(abs(left - right) < 60, f"the PNG is centred: {left} and {right} to the sides")
        p.click("#tv-xml")
        p.wait("() => !!(__got[1] && window.__blob)", seconds=15)
        text = p.js("async () => await __blob.text()")
        yes(p.js("() => __got[1][0]") == "topology.xml" and "core1" in text and len(xml.dom.minidom.parseString(text).getElementsByTagName("mxCell")) > 60, "draw.io: the drawing has the nodes")

        # full screen
        p.click("#tv-full")
        yes(p.wait("() => document.fullscreenElement?.id === 'tv'"), "full screen")
        time.sleep(.9)
        yes(p.js(INSIDE), "all of the map is in sight in full screen")
        picture(b, p, "big-full-dark.png")
        p.click("#tv-full")
        yes(p.wait("() => !document.fullscreenElement"), "and back")

        # filters: servers only
        panel(p, True)
        p.js(TICK, "role_id", "Server")
        p.follow("Draw")
        ready(p)
        status, data = s.api("GET", API + "topology/?" + p.path.split("?", 1)[1])
        same(sum(isinstance(x["id"], int) for x in data["nodes"]), 24, "the role filter: only the servers")
        same(p.js(COUNT), f"{len(data['nodes'])} · {len(data['edges'])}", "and they are drawn")

        # groups, as the panel would ask for them; without the place saved above, to see them as they come
        s.api("DELETE", f"{API}coordinate/{stored[0]['id']}/")
        p.open(everything + "&group_locations=True&group_racks=True&show_neighbors=True")
        ready(p)
        panel(p, False)
        p.js("() => document.getElementById('tv-fit').click()")
        picture(b, p, "big-groups-dark.png")
        p.theme(False)
        time.sleep(.3)
        picture(b, p, "big-groups-light.png")
        p.open(everything)
        ready(p)
        picture(b, p, "big-light.png")
        search(p, "acc3")
        p.keys("Enter")
        time.sleep(.8)
        picture(b, p, "big-card-light.png")
        still_clean(p, "the map")

        # options: saved on the page, and the menu then draws them; saved from the panel
        p.open(HOME + "individualoptions/")
        for label in ["Cables", "Power", "Draw at once", "Port names"]:
            p.fill(label, True)
        p.follow("Save", "form.tv-options")
        yes("Options have been saved" in p.text(), "the options page says so")
        p.open("/")
        p.open(HOME + "topology/")
        yes("show_cables=True" in p.path and "draw_init=True" in p.path, f"the menu address draws the saved options: {p.path}")
        ready(p)
        p.open(everything)
        ready(p)
        panel(p, True)
        p.click("#tv-keep")
        yes(p.wait("() => !document.getElementById('tv-toast').hidden && document.getElementById('tv-toast').textContent") == "Saved as your default", "saved from the panel")
        picture(b, p, "big-panel-light.png")
        p.open(HOME + "topology/")
        yes("show_wireless=True" in p.path and "show_circuit=True" in p.path, f"and the menu has it: {p.path}")
        still_clean(p, "options")

        # images: another picture for the storage
        p.open(HOME + "images/")
        server = n["roles"]["storage"]
        p.js("(id) => { const s = document.querySelector(`#tv-images select[name='${id}']`); s.value = 'img/storage.svg'; s.dispatchEvent(new Event('change', { bubbles: true })); }", str(server))
        p.click("#tv-images-save")
        yes(p.wait("() => document.getElementById('tv-images-said').textContent") == "Saved", "the picture is saved")
        status, data = s.api("GET", API + "topology/?" + everything.split("?", 1)[1])
        same({x["image"] for x in data["nodes"] if x["name"].startswith("nas")}, {HOME + "static/img/storage.svg"}, "the map uses it")
        p.open(HOME + "images/")
        same(p.js("(id) => document.querySelector(`#tv-images select[name='${id}']`).value", str(server)), "img/storage.svg", "and the page shows it")
        for dark in (True, False):
            mode = "dark" if dark else "light"
            p.theme(dark)
            for path, what in [("images/", "images"), ("individualoptions/", "options")]:
                p.open(HOME + path)
                p.shot(folder / f"big-{what}-{mode}.png", full=True)
        p.open(everything)
        ready(p)
        yes(p.js(COLOURED) > 2000, "drawn with the chosen picture")
        picture(b, p, "big-pictures-light.png")
        still_clean(p, "images")

        # a phone's width
        narrow = b.page(f"http://127.0.0.1:{s.port}", stranger=p.user, size=(400, 800))
        for dark in (True, False):
            mode = "dark" if dark else "light"
            narrow.open("/")
            narrow.theme(dark)
            narrow.open(everything)
            ready(narrow)
            same(narrow.js("() => document.documentElement.scrollWidth - innerWidth"), 0, f"400 px {mode}: nothing wider than the window")
            picture(b, narrow, f"narrow-{mode}.png")
            narrow.click("#tv-panel-toggle")
            time.sleep(.4)
            picture(b, narrow, f"narrow-panel-{mode}.png")
            narrow.click("#tv-panel-toggle")
            time.sleep(.3)
            search(narrow, "core2")
            narrow.keys("Enter")
            time.sleep(.8)
            picture(b, narrow, f"narrow-card-{mode}.png")
            for path, what in [("images/", "images"), ("individualoptions/", "options")]:
                narrow.open(HOME + path)
                same(narrow.js("() => document.documentElement.scrollWidth - innerWidth"), 0, f"400 px: {what} is not wider than the window")
                picture(b, narrow, f"narrow-{what}-{mode}.png")
        still_clean(narrow, "400 px")


with browser.Browser() as b, web.Site(binary, conf=ON) as s:
    n = network(s)
    address = f"{HOME}topology/?{query(n, 'show_cables', 'show_wireless', 'show_circuit', 'show_power', 'show_unconnected', 'save_coords', 'draw_cable_labels')}"
    p = b.page(f"http://127.0.0.1:{s.port}", size=(1280, 800))
    p.sign_in("admin", web.PASSWORD)
    for dark in (True, False):
        mode = "dark" if dark else "light"
        p.theme(dark)
        p.open(address)
        p.wait(READY, seconds=30)
        time.sleep(.5)
        same(p.js(COUNT), "15 · 13", f"{mode}: nodes and connections")
        yes(p.js(COLOURED) > 2000, f"{mode}: the map is drawn")
        same(p.js("() => document.documentElement.scrollWidth - innerWidth + document.documentElement.scrollHeight - innerHeight"), 0, f"{mode}: nothing scrolls")
        picture(b, p, f"topology-{mode}.png")

    # search, card, panel
    p.js("() => { const f = document.getElementById('tv-search'); f.focus(); f.value = 'r1'; f.dispatchEvent(new Event('input')); }")
    p.keys('Enter')
    time.sleep(.6)
    yes("r1" in p.js("() => document.getElementById('tv-card').innerText") and p.js("() => document.querySelector('#tv-card a').getAttribute('href')") == f"/dcim/devices/{n['r1']}/",
        "search finds the router and shows its card")
    picture(b, p, "topology-card.png")

    # the found node is in the middle of the map: dragging it saves its place
    x, y = p.js("() => { const r = document.getElementById('tv-map').getBoundingClientRect(); return [Math.round(r.left + r.width / 2), Math.round(r.top + r.height / 2)]; }")
    drag(b, p, x, y, 120, 60)
    stored = []
    for _ in range(50):
        stored = s.api("GET", API + "coordinate/")[1].get("results", [])
        if stored: break
        time.sleep(.1)
    yes(len(stored) == 1 and stored[0]["device"]["id"] == n["r1"], f"the dragged node is saved: {stored}")

    p.js("() => document.getElementById('tv-panel-toggle').click()")
    time.sleep(.4)
    yes(p.js("() => getComputedStyle(document.getElementById('tv-panel')).visibility") == "visible", "the panel opens")
    picture(b, p, "topology-panel.png")

    # the other pages and a narrow window
    for path, what in [("individualoptions/", "options"), ("images/", "images")]:
        p.open(HOME + path)
        same(p.js("() => document.documentElement.scrollWidth - innerWidth"), 0, f"{what}: nothing wider than the window")
        picture(b, p, f"topology-{what}.png")
    narrow = b.page(f"http://127.0.0.1:{s.port}", stranger=p.user, size=(400, 760))
    narrow.open(address)
    narrow.wait(READY, seconds=30)
    same(narrow.js("() => document.documentElement.scrollWidth - innerWidth"), 0, "400 px: nothing wider than the window")
    picture(b, narrow, "topology-narrow.png")

    same(p.problems + narrow.problems, [], "nothing in the console")

with browser.Browser() as b:
    sixty(b)
print("pictures in", folder)

web.done()
