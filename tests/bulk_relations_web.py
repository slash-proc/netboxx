"""Bulk edit of relations (tagged VLANs, groups, bay types) and of mask and prefix lengths, over HTTP: each change is read back
through the API; a row that fails leaves every row as it was (the failing row is the last one, so the earlier ones were changed).
usage: tests/bulk_relations_web.py BINARY"""
import sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    site = s.add("/api/dcim/sites/", {"name": "Oslo", "slug": "oslo"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    kind = s.add("/api/dcim/device-types/", {"model": "S1", "slug": "s1", "manufacturer": maker})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    dev = s.add("/api/dcim/devices/", {"name": "sw1", "site": site, "role": role, "device_type": kind})
    eth = [s.add("/api/dcim/interfaces/", {"device": dev, "name": f"eth{n}", "type": "1000base-t", "mode": "tagged"}) for n in (1, 2)]
    vlan = [s.add("/api/ipam/vlans/", {"vid": v, "name": f"v{v}"}) for v in (101, 102)]
    pk = [str(i) for i in eth]

    def tagged(i):
        return sorted(t["id"] for t in s.api("GET", f"/api/dcim/interfaces/{i}/")[1]["tagged_vlans"])

    # Tagged VLANs: added to every row, removed from every row, one refusal changes nothing.
    path = "/dcim/interfaces/edit/"
    same(s.post(path, {"pk": pk, "apply": "1", "add_tagged_vlans": [str(vlan[0])]})[0], 303, "tagged VLAN added to both")
    same((tagged(eth[0]), tagged(eth[1])), ([vlan[0]], [vlan[0]]), "both rows have it")
    same(s.post(path, {"pk": pk, "apply": "1", "add_tagged_vlans": [str(vlan[1])], "remove_tagged_vlans": [str(vlan[0])]})[0], 303, "one added, one removed")
    same((tagged(eth[0]), tagged(eth[1])), ([vlan[1]], [vlan[1]]), "the change is on both rows")
    same(s.post(path, {"pk": pk, "apply": "1", "add_tagged_vlans": ["999999"]})[0], 409, "an id that does not exist")
    same((tagged(eth[0]), tagged(eth[1])), ([vlan[1]], [vlan[1]]), "nothing changed by the refusal")
    yes(s.api("GET", f"/api/core/object-changes/?changed_object_id={eth[0]}")[1]["count"] >= 3, "each change is logged")

    # Mask length: the address keeps its host bits. IPv6 first (lower id), so it changes before IPv4 refuses.
    v6 = s.add("/api/ipam/ip-addresses/", {"address": "2001:db8::1/64"})
    v4 = s.add("/api/ipam/ip-addresses/", {"address": "10.1.0.1/24"})
    addr = lambda i: s.api("GET", f"/api/ipam/ip-addresses/{i}/")[1]["address"]
    same(s.post("/ipam/ip-addresses/edit/", {"pk": [str(v6), str(v4)], "apply": "1", "mask_length": "48"})[0], 409, "a mask not valid for IPv4")
    same((addr(v6), addr(v4)), ("2001:db8::1/64", "10.1.0.1/24"), "IPv6 is not changed either")
    same(s.post("/ipam/ip-addresses/edit/", {"pk": [str(v4)], "apply": "1", "mask_length": "16"})[0], 303, "mask length changed")
    same(addr(v4), "10.1.0.1/16", "the host bits are kept")

    # Prefix length: the prefix gets the new length; a length outside the family is refused and changes nothing.
    p4 = s.add("/api/ipam/prefixes/", {"prefix": "10.2.0.0/24"})
    same(s.post("/ipam/prefixes/edit/", {"pk": [str(p4)], "apply": "1", "prefix_length": "40"})[0], 409, "a length not valid for IPv4")
    same(s.api("GET", f"/api/ipam/prefixes/{p4}/")[1]["prefix"], "10.2.0.0/24", "not changed")
    same(s.post("/ipam/prefixes/edit/", {"pk": [str(p4)], "apply": "1", "prefix_length": "16"})[0], 303, "prefix length changed")
    same(s.api("GET", f"/api/ipam/prefixes/{p4}/")[1]["prefix"], "10.2.0.0/16", "the new length")

    # Groups (contacts) and bay types: add and remove, the same way as tags.
    grp = [s.add("/api/tenancy/contact-groups/", {"name": f"Team {n}", "slug": f"team-{n}"}) for n in (1, 2)]
    who = s.add("/api/tenancy/contacts/", {"name": "Ann"})
    same(s.post("/tenancy/contacts/edit/", {"pk": [str(who)], "apply": "1", "add_groups": [str(grp[0]), str(grp[1])]})[0], 303, "two groups added")
    groups = lambda: sorted(g["id"] for g in s.api("GET", f"/api/tenancy/contacts/{who}/")[1]["groups"])
    same(groups(), sorted(grp), "both groups are there")
    same(s.post("/tenancy/contacts/edit/", {"pk": [str(who)], "apply": "1", "remove_groups": [str(grp[0])]})[0], 303, "one group removed")
    same(groups(), [grp[1]], "one is left")

    # Bay types of module types: added, then one removed.
    bays = [s.add("/api/dcim/module-bay-types/", {"name": f"Bay {n}", "slug": f"bay-{n}"}) for n in (1, 2)]
    mtype = s.add("/api/dcim/module-types/", {"manufacturer": maker, "model": "M1", "slug": "m1"})
    bay_ids = lambda: sorted(b["id"] for b in s.api("GET", f"/api/dcim/module-types/{mtype}/")[1]["module_bay_types"])
    same(s.post("/dcim/module-types/edit/", {"pk": [str(mtype)], "apply": "1", "add_module_bay_types": [str(b) for b in bays]})[0], 303, "bay types added")
    same(bay_ids(), sorted(bays), "both bay types are there")
    same(s.post("/dcim/module-types/edit/", {"pk": [str(mtype)], "apply": "1", "remove_module_bay_types": [str(bays[0])]})[0], 303, "one bay type removed")
    same(bay_ids(), [bays[1]], "one is left")
    # the contacts' bulk edit offers the groups, and an address that can be emptied
    web.yes('name="add_groups"' in s.post("/tenancy/contacts/edit/", {"pk": [str(who)]})[1], "groups offered in bulk edit")
    same(s.post("/tenancy/contacts/edit/", {"pk": [str(who)], "apply": "1", "address": "1 Road"})[0], 303, "address set in bulk")
    same(s.api("GET", f"/api/tenancy/contacts/{who}/")[1]["address"], "1 Road", "address set")
    same(s.post("/tenancy/contacts/edit/", {"pk": [str(who)], "apply": "1", "clear_address": "on"})[0], 303, "address emptied in bulk")
    same(s.api("GET", f"/api/tenancy/contacts/{who}/")[1]["address"], "", "address empty")
web.done()
