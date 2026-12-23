"""Pages of the original that were missing: connection lists, bulk add, cluster and rack hosts, quick add, and sync."""
import sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    site = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    kind = s.add("/api/dcim/device-types/", {"model": "S1", "slug": "s1", "manufacturer": maker})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    sw = s.add("/api/dcim/devices/", {"name": "sw1", "site": site, "role": role, "device_type": kind})
    srv = s.add("/api/dcim/devices/", {"name": "srv1", "site": site, "role": role, "device_type": kind})
    end = lambda kind_, i: [{"object_type": kind_, "object_id": i}]

    # Connections: a console port and an interface with a complete path, one unconnected port of each
    cport = s.add("/api/dcim/console-ports/", {"device": sw, "name": "con-cabled"})
    csport = s.add("/api/dcim/console-server-ports/", {"device": srv, "name": "cs-cabled"})
    s.add("/api/dcim/console-ports/", {"device": sw, "name": "con-free"})
    s.add("/api/dcim/cables/", {"a_terminations": end("dcim.consoleport", cport), "b_terminations": end("dcim.consoleserverport", csport)})
    eth = [s.add("/api/dcim/interfaces/", {"device": d, "name": n, "type": "1000base-t"}) for d, n in ((sw, "eth0"), (srv, "eth0"), (sw, "eth9"))]
    s.add("/api/dcim/cables/", {"a_terminations": end("dcim.interface", eth[0]), "b_terminations": end("dcim.interface", eth[1])})
    pport = s.add("/api/dcim/power-ports/", {"device": sw, "name": "psu-free"})
    outlet = s.add("/api/dcim/power-outlets/", {"device": srv, "name": "out-cabled"})
    pcabled = s.add("/api/dcim/power-ports/", {"device": sw, "name": "psu-cabled"})
    s.add("/api/dcim/cables/", {"a_terminations": end("dcim.powerport", pcabled), "b_terminations": end("dcim.poweroutlet", outlet)})

    status, text = s.page("/dcim/console-connections/")
    yes(status == 200 and "con-cabled" in text and "con-free" not in text, "console connections list only the complete paths")
    yes("cs-cabled" in text and "Reachable" in text and "<h1" in text, "it shows the far end and the reachable column")
    yes("Console Connections" in text and 'href="/dcim/console-connections/"' in text, "the menu leads there")
    status, text = s.page("/dcim/power-connections/")
    yes(status == 200 and "psu-cabled" in text and "psu-free" not in text, "power connections")
    status, text = s.page("/dcim/interface-connections/")
    yes(status == 200 and "eth0" in text and "eth9" not in text, "interface connections")
    same(s.page("/dcim/interface-connections/?device=sw1")[0], 200, "filtered by device")
    yes("eth0" in s.page("/dcim/interface-connections/?device=sw1")[1] and "eth0" not in s.page("/dcim/interface-connections/?device=nobody")[1], "device filter narrows")
    body = s.page("/dcim/interface-connections/?q=SRV1&export")[1].splitlines()
    yes(body[1:] == ['srv1,eth0,sw1 > eth0,True'], "search by device name, any case; device > port as NetBox writes it")
    same(s.page("/dcim/interface-connections/?sort=nonsense")[0], 400, "a bad sort is refused")
    status, body = s.page("/dcim/interface-connections/?export")
    lines = body.splitlines()
    same(lines[0], "Device,Interface,Connection,Reachable", "the export has the table's columns")
    same(len(lines), 3, "a row for each end of the connected pair")
    same(s.headers["content-disposition"], 'attachment; filename="netbox_interface_connections.csv"', "named as a file")
    yes(any(x.startswith("sw1,eth0,") and x.endswith(",True") for x in lines), "a reachable row")
    same(s.page("/dcim/console-connections/?export")[0], 200, "console export")
    same(s.page("/dcim/console-connections/?export=1")[0], 200, "export with a value too")
    status, text = s.page("/dcim/console-connections/?embed=1")
    yes(status == 200 and "con-cabled" in text, "the list can be embedded")
    yes("Export" in s.page("/dcim/console-connections/")[1], "offers its export")
    # Bulk create: a pattern makes one object per value, all or none
    status, text = s.page("/ipam/prefixes/bulk-add/")
    yes(status == 200 and 'name="pattern"' in text and 'name="prefix"' not in text, "prefixes bulk create shows the pattern in place of the prefix")
    yes('href="/ipam/prefixes/bulk-add/"' in s.page("/ipam/prefixes/")[1], "the list offers bulk create")
    same(s.page("/ipam/prefixes/bulk-add/?pattern=")[0], 200, "an empty pattern is a form error, not a failure")
    same(s.post("/ipam/prefixes/bulk-add/", {"pattern": "10.1.[1-3].0/24"})[0], 303, "three prefixes from a pattern")
    same(len([x for x in s.api("GET", "/api/ipam/prefixes/")[1]["results"] if x["prefix"].startswith("10.1.")]), 3, "the three prefixes exist")
    status, text = s.post("/ipam/prefixes/bulk-add/", {"pattern": "10.2.[1-2].0/24", "status": "bogus"})
    same(status, 400, "a refused value refuses the pattern")
    yes("10.2.1.0/24: Status:" in text, "the message names the value and its field")
    same(len([x for x in s.api("GET", "/api/ipam/prefixes/")[1]["results"] if x["prefix"].startswith("10.2.")]), 0, "none of them is made")
    same(s.post("/ipam/prefixes/bulk-add/", {"pattern": "10.9.[5-1].0/24"})[0], 400, "a range that goes down is refused")
    same(s.post("/ipam/prefixes/bulk-add/", {"pattern": "10.9.1.0/33"})[0], 400, "a bad mask is refused")
    same(len([x for x in s.api("GET", "/api/ipam/prefixes/")[1]["results"] if x["prefix"].startswith("10.9.")]), 0, "a refused pattern makes nothing")
    same(s.post("/ipam/ip-addresses/bulk-add/", {"pattern": "192.0.2.[1-4]/24", "status": "active"})[0], 303, "addresses from a pattern")
    same(len([x for x in s.api("GET", "/api/ipam/ip-addresses/")[1]["results"] if x["address"].startswith("192.0.2.")]), 4, "four addresses exist")
    same(s.post("/ipam/ip-addresses/bulk-add/", {"pattern": "2001:db8:[a-b]::1/64"})[0], 303, "IPv6 addresses from a hexadecimal pattern")
    yes(any(x["address"] == "2001:db8:b::1/64" for x in s.api("GET", "/api/ipam/ip-addresses/")[1]["results"]), "the IPv6 pattern is read in hexadecimal")
    same(s.post("/ipam/vlans/bulk-add/", {"pattern": "100,200-202", "name": "vlan-{vid}"})[0], 303, "VLANs from a list")
    names = sorted(x["name"] for x in s.api("GET", "/api/ipam/vlans/")[1]["results"] if x["vid"] in (100, 200, 201, 202))
    same(names, ["vlan-100", "vlan-200", "vlan-201", "vlan-202"], "the name carries each VID")
    same(s.post("/ipam/vlans/bulk-add/", {"pattern": "300,5000"})[0], 400, "a VLAN ID above 4094 is refused")
    same(len([x for x in s.api("GET", "/api/ipam/vlans/")[1]["results"] if x["vid"] in (300, 5000)]), 0, "and the others are not made")
    reader = s.user("reader", [["view", ["ipam.vlan"]]])
    same(reader.page("/ipam/vlans/bulk-add/")[0], 403, "without the add permission it is refused")
    # Rack: devices without a position, and not installed in a device bay
    rack = s.add("/api/dcim/racks/", {"name": "R1", "site": site})
    rk1 = s.add("/api/dcim/devices/", {"name": "rk1", "site": site, "role": role, "device_type": kind, "rack": rack})
    s.add("/api/dcim/devices/", {"name": "rk2", "site": site, "role": role, "device_type": kind, "rack": rack, "position": 2, "face": "front"})
    chassis = s.add("/api/dcim/device-types/", {"model": "CH1", "slug": "ch1", "manufacturer": maker, "u_height": 1, "subdevice_role": "parent"})
    parent = s.add("/api/dcim/devices/", {"name": "chassis1", "site": site, "role": role, "device_type": chassis, "rack": rack, "position": 10, "face": "front"})
    bay = s.add("/api/dcim/device-bays/", {"device": parent, "name": "bay1"})
    rk3 = s.add("/api/dcim/devices/", {"name": "rk3", "site": site, "role": role, "device_type": kind, "rack": rack})
    same(s.api("PATCH", f"/api/dcim/device-bays/{bay}/", {"installed_device": rk3})[0], 200, "a device goes into a bay")
    status, text = s.page(f"/dcim/racks/{rack}/nonracked-devices/")
    yes(status == 200 and "rk1" in text and "rk2" not in text and "rk3" not in text, "the rack's non-racked devices, not those in a position or a bay")
    yes("Non-Racked Devices" in s.page(f"/dcim/racks/{rack}/")[1], "the rack page has the tab")
    yes(f"/dcim/racks/{rack}/nonracked-devices/" in s.page(f"/dcim/racks/{rack}/")[1], "the tab links there")
    same(s.page(f"/dcim/racks/{rack + 99}/nonracked-devices/")[0], 404, "an unknown rack is not found")

    # Cluster: its devices page adds devices that have no cluster yet, all at once
    ctype = s.add("/api/virtualization/cluster-types/", {"name": "Hyper", "slug": "hyper"})
    cluster = s.add("/api/virtualization/clusters/", {"name": "C1", "type": ctype})
    status, text = s.page(f"/virtualization/clusters/{cluster}/devices/add/")
    yes(status == 200 and 'name="devices"' in text and f'value="{sw}"' in text, "the add page lists devices without a cluster")
    same(s.post(f"/virtualization/clusters/{cluster}/devices/add/", {"devices": [sw, srv]})[0], 303, "devices join the cluster")
    same(s.api("GET", f"/api/dcim/devices/{sw}/")[1]["cluster"]["id"], cluster, "the device has the cluster")
    yes("sw1" in s.page(f"/virtualization/clusters/{cluster}/devices/")[1], "the cluster's devices list them")
    yes(f"/virtualization/clusters/{cluster}/devices/add/" in s.page(f"/virtualization/clusters/{cluster}/devices/")[1], "the tab offers to add")
    same(s.post(f"/virtualization/clusters/{cluster}/devices/add/", {"devices": [sw, rk1, 99999]})[0], 400, "an unknown device refuses the whole list")
    same(s.api("GET", f"/api/dcim/devices/{rk1}/")[1]["cluster"], None, "and nothing is changed")
    viewer = s.user("cluster-reader", [["view", ["virtualization.cluster"]]])
    same(viewer.page(f"/virtualization/clusters/{cluster}/devices/add/")[0], 403, "without change permission it is refused")

    # Selected rows: bookmarks and subscriptions of one's own, revisions except the one in use, and sync of synced objects
    kind = __import__("re").search(r"/extras/bookmarks/add/\?object_type=(\d+)", s.page(f"/dcim/sites/{site}/")[1])[1]
    s.post(f"/extras/bookmarks/add/?object_type={kind}&object_id={site}")
    bookmark = int(__import__("re").search(r'data-pick="(\d+)"', s.page("/user/bookmarks/")[1])[1])
    yes(f'data-pick="{bookmark}"' in s.page("/user/bookmarks/")[1], "a bookmark row can be ticked")
    yes('formaction="/extras/bookmarks/delete/"' in s.page("/user/bookmarks/")[1], "the bookmarks offer to delete the ticked ones")
    same(s.post("/extras/bookmarks/delete/", {"pk": [bookmark]})[0], 303, "ticked bookmarks are deleted")
    same(len([x for x in s.api("GET", "/api/extras/bookmarks/")[1]["results"] if x["id"] == bookmark]), 0, "and are gone")
    viewer_b = s.user("bookmark-reader", [["view", ["dcim.site"]]])
    import re
    def settings(extra):  # the form as the page has it, with one value changed
        page = s.page("/core/config-revisions/add/")[1]
        form = {m[0]: m[1] for m in re.findall(r'<(?:input|select)[^>]*?name="([A-Z_0-9]+)"[^>]*?value="([^"]*)"', page)}
        form.pop("MAINTENANCE_MODE", None)  # a checkbox: left out unless ticked
        return {**form, **extra}
    rev_add = s.post("/core/config-revisions/add/", settings({"PAGINATE_COUNT": 2, "comment": "first"}))[0]
    same(rev_add, 303, "a settings revision is saved")
    s.post("/core/config-revisions/add/", settings({"PAGINATE_COUNT": 3, "comment": "second"}))
    revs = [int(x) for x in __import__("re").findall(r'data-pick="(\d+)"', s.page("/core/config-revisions/")[1])]
    yes(len(revs) >= 1, "revisions not in use can be ticked")
    active = [int(x) for x in __import__("re").findall(r'href="/core/config-revisions/(\d+)/"', s.page("/core/config-revisions/")[1])]
    in_use = [x for x in active if x not in revs]
    yes(len(in_use) == 1, "the one in use cannot be ticked")
    same(s.post("/core/config-revisions/delete/", {"pk": revs + in_use})[0], 303, "ticked revisions are deleted")
    same(s.page(f"/core/config-revisions/{in_use[0]}/")[0], 200, "the one in use is kept")
    same(s.page(f"/core/config-revisions/{revs[0]}/")[0], 404, "the ticked one is gone")
    template = s.add("/api/extras/config-templates/", {"name": "tpl", "template_code": "x"})
    yes('formaction="/extras/config-templates/sync/"' in s.page("/extras/config-templates/")[1], "config templates offer sync")
    same(s.post("/extras/config-templates/sync/", {"pk": [template]})[0], 303, "selected config templates sync (none has a file: nothing changes)")
    same(s.api("GET", f"/api/extras/config-templates/{template}/")[1]["name"], "tpl", "and the template is still there")
web.done()
