#!/usr/bin/env python3
"""Adding a tunnel with one end on a device and one on a virtual machine, the whole way in a browser: the choices follow the type.
Not part of the test run: LANE=browser tools/light.sh python3 tests/browser_tunnel.py build/bin/netbox-cxx"""
import os, sys

sys.path.insert(0, os.path.dirname(__file__) + "/../tools")
import browser, web
from web import same, yes

CHOOSE = "(name, value) => { const e = document.querySelector(`form.edit [name=${name}]`); e.value = value; e.dispatchEvent(new Event('change', {bubbles: true})); }"
CHOSEN = "(name) => document.querySelector(`form.edit [data-picker=${name}] .choice > span`)?.innerText ?? ''"

with web.Site(sys.argv[1]) as s, browser.Browser() as b:
    site = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    kind = s.add("/api/dcim/device-types/", {"model": "SW", "slug": "sw", "manufacturer": maker, "u_height": 1})
    device = s.add("/api/dcim/devices/", {"name": "sw-1", "device_type": kind, "role": role, "site": site})
    port = s.add("/api/dcim/interfaces/", {"device": device, "name": "eth0", "type": "1000base-t"})
    vm = s.add("/api/virtualization/virtual-machines/", {"name": "vm-1", "site": site})
    nic = s.add("/api/virtualization/interfaces/", {"virtual_machine": vm, "name": "ens3"})
    p = b.page(f"http://127.0.0.1:{s.port}")
    p.sign_in("admin", web.PASSWORD)
    p.open("/vpn/tunnels/add/")
    p.fill("Name", "Mixed")
    p.js(CHOOSE, "encapsulation", "gre")
    same(p.js("() => document.querySelector('[name=termination1_type]').value"), "dcim.device", "a device is the first choice")
    p.js(CHOOSE, "termination1_role", "peer")
    p.js(CHOOSE, "termination2_role", "peer")
    p.js(CHOOSE, "termination2_type", "virtualization.virtualmachine")
    p.wait("() => document.querySelector('#tunnel-end-2')?.innerText.includes('Virtual machine\\n') && !document.querySelector('.htmx-request')")
    same(p.js("() => document.querySelector('[name=termination2_type]').value"), "virtualization.virtualmachine", "the type stays chosen")
    same(p.js("() => document.querySelector('[name=termination2_role]').value"), "peer", "the role stays")
    same(p.js("() => document.querySelector('[name=name]').value"), "Mixed", "the rest of the form stays")
    same(p.js("() => [document.querySelectorAll('#tunnel-end-1').length, document.querySelectorAll('#tunnel-end-2').length]"), [1, 1], "each end is there once")
    if len(sys.argv) > 2:
        p.shot(sys.argv[2])
    for n, parent, end in ((1, "sw-1", "eth0"), (2, "vm-1", "ens3")):
        for part, text in (("parent", parent), ("termination", end)):
            p.js("(name) => document.querySelector(`[data-picker=${name}] input:not([type=hidden])`).focus()", f"termination{n}_{part}")
            p.write(text)
            p.wait("(name, t) => [...document.querySelectorAll(`[data-picker=${name}] [role=option]`)].some((o) => o.innerText.includes(t))", f"termination{n}_{part}", text)
            p.js("(name, t) => [...document.querySelectorAll(`[data-picker=${name}] [role=option]`)].find((o) => o.innerText.includes(t)).click()", f"termination{n}_{part}", text)
            p.wait("(name) => !!document.querySelector(`[data-picker=${name}] .choice`)", f"termination{n}_{part}")
    p.save()
    made = s.api("GET", "/api/vpn/tunnel-terminations/")[1]["results"]
    same(sorted((t["termination_type"], t["termination_id"]) for t in made), [("dcim.interface", port), ("virtualization.vminterface", nic)], "both ends are saved")
web.done()
