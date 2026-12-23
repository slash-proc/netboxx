"""A person's first hour with an empty instance, in a real browser: LANE=browser tools/light.sh python3 tests/browser_walk.py build/bin/netbox-cxx [folder for pictures] [light]"""
import os, pathlib, sys, time
sys.path[:0] = [str(pathlib.Path(__file__).parent), str(pathlib.Path(__file__).parent.parent / "tools")]
import browser, web
from web import same, yes

shots = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else None
if shots:
    shots.mkdir(parents=True, exist_ok=True)
count = 0


def shot(p, name):
    global count
    count += 1
    if shots:
        p.shot(str(shots / f"{count:02} {name}.png"))


with web.Site(sys.argv[1]) as s, browser.Browser() as b:
    p = b.page(f"http://127.0.0.1:{s.port}", dark="light" not in sys.argv)

    def step(what, act):
        try:
            act()
        except Exception as why:
            yes(False, f"{what}: {type(why).__name__}: {str(why)[:300]}")
            shot(p, "TROUBLE " + what.replace("/", "-"))

    def add(path, save="Save", **fields):
        def act():
            p.open(path + "add/")
            for label, value in fields.items():
                label = label.replace("_", " ")
                p.pick(label, value[1:]) if isinstance(value, str) and value.startswith("@") else p.fill(label, value)
            p.save(save)
            yes(not p.errors() and "/add/" not in p.path, f"{path}: saved ({p.path}, {p.errors()}, {p.notice()})")
        step("add " + path, act)

    p.sign_in("admin", web.PASSWORD)
    shot(p, "empty")
    add("/dcim/sites/", Name="Rome", Status="Active")
    shot(p, "site")
    add("/dcim/locations/", Site="@Rome", Name="Hall 1")
    add("/dcim/racks/", Site="@Rome", Location="@Hall 1", Name="R1")
    add("/dcim/manufacturers/", Name="Acme")
    add("/dcim/device-types/", Manufacturer="@Acme", Model="Switch 48")

    def ports_of_type():
        p.click("Add")
        shot(p, "menu")
        p.follow("Interface", "details.menu")
        p.fill("Name", "eth[1-48]").fill("Type", "1000BASE-T (1GE)")
        shot(p, "interface form")
        p.save()
        shot(p, "interfaces of a type")
    step("interfaces for a type", ports_of_type)
    add("/dcim/device-roles/", Name="Core", Color="#7c5cff")
    for n in (1, 2):
        add("/dcim/devices/", Name=f"sw-{n}", Device_role="@Core", Device_type="@Switch 48", Site="@Rome", Rack="@R1", Position=str(n * 2), Face="Front")
    shot(p, "device")
    add("/ipam/prefixes/", Prefix="10.0.0.0/24")
    shot(p, "prefix")
    add("/ipam/ip-addresses/", Address="10.0.0.[1-20]/24")
    add("/ipam/vlans/", VLAN_ID="10", Name="Users")
    same(s.api("GET", "/api/dcim/interfaces/?limit=1")[1]["count"], 96, "each device has the 48 interfaces of its type")
    same(s.api("GET", "/api/ipam/ip-addresses/?limit=1")[1]["count"], 20, "20 addresses from one form")
    ports = [i["id"] for i in s.api("GET", "/api/dcim/interfaces/?name=eth1")[1]["results"]]

    def connect():
        p.open("/dcim/devices/1/interfaces/")
        p.follow("Connect")
        shot(p, "cable form")
        p.fill("B side", ("Interface", "sw-2 eth1"))
        shot(p, "cable form filled")
        p.save()
        shot(p, "after connecting")
        cable = s.api("GET", "/api/dcim/cables/1/")[1]
        same([[t["object_id"] for t in cable[side]] for side in ("a_terminations", "b_terminations")], [[ports[0]], [ports[1]]], "connected through the form")
        p.open("/dcim/devices/1/interfaces/")
        yes("sw-2 eth1" in p.js("document.body.innerText"), "the tab shows what the port leads to")
    step("connect", connect)

    def tick():
        p.open("/dcim/devices/")
        p.click("[data-select-page]")
        shot(p, "ticked")
        p.follow("Edit", "#bulk")
        shot(p, "bulk edit")
        p.fill("Description", "Core switch")
        p.save("Save 2")
        same([(d["description"], d["status"]["value"], d["position"]) for d in s.api("GET", "/api/dcim/devices/")[1]["results"]], [("Core switch", "active", 2.0), ("Core switch", "active", 4.0)], "two devices changed, the rest as it was")
    step("bulk edit", tick)

    def permission():
        p.open("/users/permissions/add/")
        p.fill("Name", "Racks")
        p.fill("[data-narrow]", "rack")
        p.click("[data-tick=all]")
        shot(p, "permission form")
        p.fill("Allowed to", ["View", "Change"])
        p.save()
        made = s.api("GET", "/api/users/permissions/")[1]["results"][0]
        yes("dcim.rack" in made["object_types"] and "dcim.site" not in made["object_types"] and len(made["object_types"]) >= 4, f"All ticks what the filter shows: {made['object_types']}")
        same(sorted(made["actions"]), ["change", "view"], "with its actions")
    step("permission", permission)

    def search():
        p.open("/")
        p.fill("[name=q]", "sw-1")
        p.wait("() => document.body.innerText.includes('sw-1')")
        shot(p, "search")
    step("search", search)

    pages = {"home": "/", "rack": "/dcim/racks/1/", "elevations": "/dcim/rack-elevations/", "interfaces of a device": "/dcim/devices/1/interfaces/", "interface": f"/dcim/interfaces/{ports[0]}/", "cable": "/dcim/cables/1/", "prefix used": "/ipam/prefixes/1/", "addresses": "/ipam/ip-addresses/",
             "change log": "/core/changelog/", "settings": "/core/config-revisions/", "system": "/core/system/", "columns": "/dcim/devices/columns/", "preferences": "/user/preferences/", "account": "/user/profile/"}
    for name, path in pages.items():
        def look():
            p.open(path)
            yes(p.title and "Not found" not in p.title, f"{path}: {p.title}")
            wide = p.js("document.documentElement.scrollWidth - innerWidth")
            yes(wide <= 0, f"{path} is {wide} px too wide")
            shot(p, name)
        step(name, look)
    same(p.problems, [], "no errors in the browser")
web.done()
