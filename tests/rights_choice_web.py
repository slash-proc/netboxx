#!/usr/bin/env python3
"""A person picks only objects they may view when they choose a new one; what an object already holds stays."""
import sys

from web import Site, done, same

with Site(sys.argv[1]) as s:
    hidden = s.add("/api/extras/tags/", {"name": "Hidden tag", "slug": "hidden-tag"})
    site = s.add("/api/dcim/sites/", {"name": "Site a", "slug": "a", "status": "active"})
    other = s.add("/api/dcim/sites/", {"name": "Site b", "slug": "b", "status": "active"})
    mia = s.user("mia", [(["view", "change"], ["dcim.site"])])

    same(mia.api("PATCH", f"/api/dcim/sites/{site}/", {"tags": [hidden]})[0], 200, "API: a hidden tag by number")
    same(mia.api("PATCH", f"/api/dcim/sites/{other}/", {"tags": [{"name": "Hidden tag"}]})[0], 400, "API: a hidden tag by name")
    same(mia.post(f"/dcim/sites/{other}/edit/", {"name": "Site b", "slug": "b", "status": "active", "tags": str(hidden)})[0], 400, "form: a hidden tag is refused")
    same(s.api("GET", f"/api/dcim/sites/{other}/")[1]["tags"], [], "form: nothing changed")
    same(mia.post(f"/dcim/sites/{site}/edit/", {"name": "Site a renamed", "slug": "a", "status": "active", "tags": str(hidden)})[0] < 400, True, "form: a tag it already holds is kept")
    same([t["id"] for t in s.api("GET", f"/api/dcim/sites/{site}/")[1]["tags"]], [hidden], "form: the hidden tag stays")
    same(mia.post("/dcim/sites/edit/", {"pk": [str(site), str(other)], "apply": "1", "add_tags": str(hidden)})[0], 400, "bulk edit: a hidden tag is refused")
    same(s.api("GET", f"/api/dcim/sites/{other}/")[1]["tags"], [], "bulk edit: nothing changed")
    # Numbers too long for an id, and text that is not one: refused as a bad choice, never an error.
    for bad in ("99999999999999999999999", "abc"):
        same(s.post("/dcim/sites/add/", {"name": "Site c", "slug": "c", "status": "active", "tags": bad})[0], 400, f"form add: tags {bad} refused")
        same(mia.post(f"/dcim/sites/{site}/edit/", {"name": "Site a", "slug": "a", "status": "active", "tags": bad})[0], 400, f"form edit: tags {bad} refused")
        same(mia.post("/dcim/sites/edit/", {"pk": [str(site)], "apply": "1", "add_tags": bad})[0], 400, f"bulk edit: add_tags {bad} refused")

    # A tag chosen by slug is checked like one chosen by number; a visible tag whose slug is all digits is accepted.
    tag = s.add("/api/extras/tags/", {"name": "Tag visible", "slug": "visible-tag"})
    noa = s.user("noa", [(["view", "change"], ["dcim.site"]), (["view"], ["extras.tag"])])
    same(noa.post(f"/dcim/sites/{other}/edit/", {"name": "Site b", "slug": "b", "status": "active", "tags": str(tag)})[0] < 400, True, "form: a visible tag chosen by id is accepted")
    same([t["id"] for t in s.api("GET", f"/api/dcim/sites/{other}/")[1]["tags"]], [tag], "form: the tag chosen by slug is on the site")
    same(mia.post(f"/dcim/sites/{other}/edit/", {"name": "Site b", "slug": "b", "status": "active", "tags": "hidden-tag"})[0], 400, "form: a hidden tag chosen by slug is refused")
    same(mia.post("/dcim/sites/edit/", {"pk": [str(other)], "apply": "1", "add_tags": "hidden-tag"})[0], 400, "bulk edit: a hidden tag chosen by slug is refused")

    # Quick add: a hidden related object is refused.
    quin = s.user("quin", [(["view", "add"], ["dcim.site"])])
    same(quin.post("/dcim/sites/add/?quick=1", {"name": "Site q", "slug": "q", "status": "active", "tags": str(hidden)})[0], 400, "quick add: a hidden tag is refused")

    # Tagged VLANs on an interface: a VLAN the person may not view is refused; a visible one is accepted.
    maker = s.add("/api/dcim/manufacturers/", {"name": "Beta", "slug": "beta"})
    kind = s.add("/api/dcim/device-types/", {"model": "S2", "slug": "s2", "manufacturer": maker})
    role = s.add("/api/dcim/device-roles/", {"name": "Edge", "slug": "edge"})
    dev = s.add("/api/dcim/devices/", {"name": "sw2", "site": site, "role": role, "device_type": kind})
    eth = s.add("/api/dcim/interfaces/", {"device": dev, "name": "eth9", "type": "1000base-t", "mode": "tagged"})
    vlan = s.add("/api/ipam/vlans/", {"vid": 201, "name": "v201"})
    tia = s.user("tia", [(["view", "change"], ["dcim.interface"])])
    ola = s.user("ola", [(["view", "change"], ["dcim.interface"]), (["view"], ["ipam.vlan"])])
    same(tia.post("/dcim/interfaces/edit/", {"pk": [str(eth)], "apply": "1", "add_tagged_vlans": [str(vlan)]})[0], 400, "tagged VLAN: a VLAN not viewable is refused")
    same([t["id"] for t in s.api("GET", f"/api/dcim/interfaces/{eth}/")[1]["tagged_vlans"]], [], "tagged VLAN: nothing changed")
    same(ola.post("/dcim/interfaces/edit/", {"pk": [str(eth)], "apply": "1", "add_tagged_vlans": [str(vlan)]})[0], 303, "tagged VLAN: a viewable VLAN is accepted")
done()
