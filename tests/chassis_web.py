"""Virtual chassis members and device bays, set on their pages over HTTP: the choices, the rules, who may, and the CSRF check."""
import sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    site = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    other = s.add("/api/dcim/sites/", {"name": "Milan", "slug": "milan"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    switch = s.add("/api/dcim/device-types/", {"model": "SW", "slug": "sw", "manufacturer": maker, "u_height": 1})
    frame = s.add("/api/dcim/device-types/", {"model": "FR", "slug": "fr", "manufacturer": maker, "u_height": 4, "subdevice_role": "parent"})
    s.add("/api/dcim/device-bay-templates/", {"device_type": frame, "name": "Bay 1"})
    blade = s.add("/api/dcim/device-types/", {"model": "BL", "slug": "bl", "manufacturer": maker, "u_height": 0, "subdevice_role": "child"})
    dev = lambda n, t, site_id=site: s.add("/api/dcim/devices/", {"name": n, "site": site_id, "role": role, "device_type": t})
    d1, d2, d3 = dev("sw-1", switch), dev("sw-2", switch), dev("sw-3", switch)
    vc = s.add("/api/dcim/virtual-chassis/", {"name": "stack-1"})
    add = f"/dcim/virtual-chassis/{vc}/add-member/"

    same(s.page(f"/dcim/virtual-chassis/{vc}/")[0], 200, "the virtual chassis page")
    yes(f'href="{add}"' not in s.page(f"/dcim/virtual-chassis/{vc}/")[1], "the chassis page has no Add member link, as NetBox")
    status, text = s.page(add)
    yes(status == 200 and "sw-1" in text and "sw-3" in text, "the add page lists the devices not in a chassis")
    status, _ = s.post(add, {"device": d1, "vc_position": "1", "vc_priority": "10"})
    yes(status in (301, 302, 303), "adding redirects back to the chassis")
    same(s.api("GET", f"/api/dcim/devices/{d1}/")[1]["virtual_chassis"]["id"], vc, "the device joined")
    status, text = s.post(add, {"device": d2, "vc_position": "1", "vc_priority": "5"})
    same(status, 409, "two members at one position are refused")
    same(s.api("GET", f"/api/dcim/devices/{d2}/")[1]["virtual_chassis"], None, "and the second did not join")
    same(s.post(add, {"device": d2, "vc_position": "x", "vc_priority": ""})[0], 409, "a position must be a number")
    same(s.post(add, {"device": d2, "vc_position": "2", "vc_priority": ""})[0] in (301, 302, 303), True, "a free position joins")
    members = s.page(f"/dcim/virtual-chassis/{vc}/members/")
    yes(members[0] == 200 and "sw-1" in members[1] and "sw-2" in members[1], "the members tab lists both")
    yes("/dcim/devices/add/" not in members[1], "the members tab has no Add of its own")
    device = s.page(f"/dcim/devices/{d1}/")[1]
    yes(f'href="/dcim/virtual-chassis-members/{d1}/delete/"' in device, "a member's device offers to remove it")

    yes("Remove sw-2 from its virtual chassis" in s.page(f"/dcim/virtual-chassis-members/{d2}/delete/")[1], "the remove page names the device")
    same(s.post(f"/dcim/virtual-chassis-members/{d2}/delete/", {})[0] in (301, 302, 303), True, "removing redirects")
    same(s.api("GET", f"/api/dcim/devices/{d2}/")[1]["virtual_chassis"], None, "the device left the chassis")
    same(s.api("GET", f"/api/dcim/devices/{d2}/")[1]["vc_position"], None, "and lost its position")

    seer = s.user("seer", [("view", ["dcim.virtualchassis", "dcim.device"])])
    same(seer.page(add)[0], 403, "without change there is no add page")
    same(seer.post(add, {"device": d3, "vc_position": "3", "vc_priority": ""})[0], 403, "and no adding")
    same(s.ask("POST", add, body=f"device={d3}&vc_position=3&vc_priority=", headers={"Content-Type": "application/x-www-form-urlencoded", "X-CSRFToken": ""})[0], 403, "a post without a token is refused")
    same(s.api("GET", f"/api/dcim/devices/{d3}/")[1]["virtual_chassis"], None, "and nothing joined")

    frame_dev = dev("frame-1", frame)
    bay = s.api("GET", f"/api/dcim/device-bays/?device_id={frame_dev}")[1]["results"][0]["id"]
    kid = dev("blade-1", blade)
    far = dev("blade-far", blade, other)
    populate = f"/dcim/device-bays/{bay}/populate/"
    tab = s.page(f"/dcim/devices/{frame_dev}/device-bays/")[1]
    yes(f'href="{populate}"' in tab and populate not in s.page(f"/dcim/device-bays/{bay}/")[1], "an empty bay offers to populate on its device's tab, not its page")
    status, text = s.page(populate)
    yes(status == 200 and "blade-1" in text and "blade-far" not in text, "only children of the bay's site and rack are offered")
    same(s.post(populate, {"installed_device": far})[0], 409, "a device from another site is refused")
    same(s.post(populate, {"installed_device": kid})[0] in (301, 302, 303), True, "populating redirects")
    same(s.api("GET", f"/api/dcim/device-bays/{bay}/")[1]["installed_device"]["id"], kid, "the child is in the bay")
    depop = f"/dcim/device-bays/{bay}/depopulate/"
    tab = s.page(f"/dcim/devices/{frame_dev}/device-bays/")[1]
    yes(f'href="{depop}"' in tab and populate not in tab, "a filled bay offers to depopulate instead")
    yes("Remove blade-1 from" in s.page(depop)[1], "the depopulate page names the child")
    same(s.post(depop, {})[0] in (301, 302, 303), True, "depopulating redirects")
    same(s.api("GET", f"/api/dcim/device-bays/{bay}/")[1]["installed_device"], None, "the bay is empty again")
    same(seer.page(populate)[0], 403, "without change a bay cannot be populated")

    # More than a thousand candidates: the right ones are still offered, the last one too.
    same(s.post(populate, {"installed_device": kid})[0] in (301, 302, 303), True, "the first child is back in its bay")
    frame2 = dev("frame-2", frame)
    bay2 = s.api("GET", f"/api/dcim/device-bays/?device_id={frame2}")[1]["results"][0]["id"]
    made = s.api("POST", "/api/dcim/devices/", [{"name": f"blade-bulk-{n}", "site": site, "role": role, "device_type": blade} for n in range(1100)])
    same(made[0], 201, "a thousand blades in one list")
    yes("blade-bulk-1099" in s.page(f"/dcim/device-bays/{bay2}/populate/")[1], "the last blade is offered")
    same(s.post(f"/dcim/device-bays/{bay2}/populate/", {"installed_device": kid})[0], 409, "a child already in a bay is refused")
    last = s.api("GET", "/api/dcim/devices/?name=blade-bulk-1099")[1]["results"][0]["id"]
    same(s.post(f"/dcim/device-bays/{bay2}/populate/", {"installed_device": last})[0] in (301, 302, 303), True, "and the last blade goes in")
    made = s.api("POST", "/api/dcim/devices/", [{"name": f"sw-bulk-{n}", "site": site, "role": role, "device_type": switch} for n in range(1100)])
    same(made[0], 201, "a thousand switches in one list")
    yes("sw-bulk-1099" in s.page(add)[1], "the last switch is offered to join a chassis")
    last_sw = s.api("GET", "/api/dcim/devices/?name=sw-bulk-1099")[1]["results"][0]["id"]
    same(s.post(add, {"device": last_sw, "vc_position": "3", "vc_priority": ""})[0] in (301, 302, 303), True, "and it joins")
    same(s.api("GET", f"/api/dcim/devices/{last_sw}/")[1]["virtual_chassis"]["id"], vc, "the last switch is in the chassis")

    # A viewer who may change the bay but not see the child: the child is not named.
    fixer = s.user("fixer", [("view", ["dcim.devicebay"]), ("change", ["dcim.devicebay"]), ("view", ["dcim.device"], {"name": "nobody-here"})])
    same(fixer.page(depop)[0], 200, "the depopulate page opens for the bay's changer")
    yes("the installed device" in fixer.page(depop)[1] and "blade-1" not in fixer.page(depop)[1], "the child is not named to someone who may not see it")

web.done()
