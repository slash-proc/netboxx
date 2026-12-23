"""Tabs of IP ranges, prefixes, aggregates, IP addresses, VLANs and VLAN groups; free rows; bars and maps; assigning."""
import re, sys, time, web
from web import same, yes

def link(text, path):
    """The first href of the page that starts with path, unescaped."""
    m = re.search(r'href="(' + re.escape(path) + r'[^"]*)"', text)
    return m.group(1).replace("&amp;", "&") if m else ""

def tab_counts(text):
    """Label -> count of each tab of an object page."""
    out = {}
    for href, label, count in re.findall(r'<a href="([^"]+)"[^>]*>([^<]+?)(?: ?<span class="count">(\d+)</span>)?</a>', text):
        if count:
            out[label.strip()] = int(count)
    return out

with web.Site(sys.argv[1]) as s:
    # Prefixes: a container with two children, and a /24 with holes for free rows
    box = s.add("/api/ipam/prefixes/", {"prefix": "10.0.0.0/24", "status": "container"})
    s.add("/api/ipam/prefixes/", {"prefix": "10.0.0.0/26", "status": "active"})
    s.add("/api/ipam/prefixes/", {"prefix": "10.0.0.128/25", "status": "active"})
    here = f"/ipam/prefixes/{box}/"
    status, text = s.page(here)
    yes(status == 200 and "75.00% used" in text, "the container is 75.00% used: 192 of 256")
    counts = tab_counts(text)
    same((counts.get("Child Prefixes"), counts.get("Child Ranges"), counts.get("IP Addresses")), (2, 0, 0), "tabs with counts (children, ranges, addresses)")
    yes("Child Ranges" in text and "Contacts" in text, "the tabs are there, in NetBox's order")
    status, text = s.page(here + "prefixes/")
    same(status, 200, "the child prefixes tab")
    yes("10.0.0.64/26 free" in text and "10.0.0.0/26" in text and "10.0.0.128/25" in text, "the free space between the rows shows as rows")
    yes("10.0.0.0/26" in text and "10.0.0.64/26 free" in text, "the free row sits between them")
    add = link(text, "/ipam/prefixes/add/?prefix=10.0.0.64")
    yes(add != "", "a free row links to the add form")
    status, form = s.page(add)
    same(status, 200, "the link opens")
    yes('value="10.0.0.64/26"' in form, "with the prefix filled in")
    yes("10.0.0.0/24" in s.page(here)[1], "the owner shows on its page")
    # rows are paged: one page of ten, the rest on the next
    for i in range(30):
        s.add("/api/ipam/prefixes/", {"prefix": f"10.1.{i}.0/28", "status": "active"})
    big = s.add("/api/ipam/prefixes/", {"prefix": "10.1.0.0/16", "status": "container"})
    status, one = s.page(f"/ipam/prefixes/{big}/prefixes/?per_page=10")
    status2, two = s.page(f"/ipam/prefixes/{big}/prefixes/?per_page=10&page=2")
    same(status, 200, "paged")
    yes(one != two and "Next" in one and "Previous" in two, "a second page differs and links back")
    yes(len(re.findall(r"<tr>", one)) <= 12, "one page of rows only")

    # A /8 with two children answers quickly, free rows only for the page shown
    eight = s.add("/api/ipam/prefixes/", {"prefix": "10.0.0.0/8", "status": "container"})
    s.add("/api/ipam/prefixes/", {"prefix": "10.3.0.0/16", "status": "active"})
    s.add("/api/ipam/prefixes/", {"prefix": "10.4.0.0/16", "status": "active"})
    start = time.time()
    status, text = s.page(f"/ipam/prefixes/{eight}/prefixes/?per_page=200")
    took = time.time() - start
    same(status, 200, "a /8 with two children")
    yes(took < 1, f"well under a second ({took:.2f}s)")
    yes("10.2.0.0/16 free" in text and "10.128.0.0/9 free" in text and "10.5.0.0/16 free" in text, "its free blocks are rows, aligned as prefixes")

    # IP addresses with free rows, IPv6 and a hidden address
    net = s.add("/api/ipam/prefixes/", {"prefix": "192.0.2.0/29", "status": "active"})
    s.add("/api/ipam/ip-addresses/", {"address": "192.0.2.2/29", "status": "active", "description": "secret"})
    status, text = s.page(f"/ipam/prefixes/{net}/ip-addresses/")
    same(status, 200, "the IP addresses tab of a prefix")
    yes("4 addresses free" in text, "free addresses counted: 192.0.2.3 to .6")
    yes("1 address free" in text, "and the address before the taken one")
    add = link(text, "/ipam/ip-addresses/add/?address=192.0.2.3")
    yes(add != "", "a free address links to the add form")
    yes('value="192.0.2.3/29"' in s.page(add)[1], "with the address filled in")
    v6 = s.add("/api/ipam/prefixes/", {"prefix": "2001:db8::/64", "status": "active"})
    s.add("/api/ipam/ip-addresses/", {"address": "2001:db8::1/64", "status": "active"})
    status, text = s.page(f"/ipam/prefixes/{v6}/ip-addresses/")
    same(status, 200, "IPv6")
    yes("18446744073709551614 addresses free" in text, "IPv6: everything after the one address is free")
    yes(link(text, "/ipam/ip-addresses/add/?address=2001%3Adb8%3A%3A2") != "", "and its first free address links to the add form")
    yes("% used" in s.page(f"/ipam/prefixes/{v6}/")[1], "IPv6 utilization shows")

    # A VLAN group: free VLAN IDs, and utilization by the number of VLANs
    group = s.add("/api/ipam/vlan-groups/", {"name": "Campus", "slug": "campus", "vid_ranges": [[1, 10]]})
    s.add("/api/ipam/vlans/", {"vid": 2, "name": "two", "group": group})
    s.add("/api/ipam/vlans/", {"vid": 3, "name": "three", "group": group})
    status, text = s.page(f"/ipam/vlan-groups/{group}/vlans/")
    same(status, 200, "the VLANs tab of a group")
    yes("4 free" in text and "1 free" in text and "10 free" in text, "free VLAN IDs are rows")
    add = link(text, "/ipam/vlans/add/?group=")
    yes(add != "", "a free VLAN ID links to the add form")
    yes('value="4"' in s.page(add)[1] or 'value="1"' in s.page(add)[1], "with the VID filled in")
    yes("20.00% used" in s.page(f"/ipam/vlan-groups/{group}/")[1], "two of ten VLAN IDs: 20.00% used")

    # Aggregates and IP ranges
    agg = s.add("/api/ipam/aggregates/", {"prefix": "172.16.0.0/12", "rir": s.add("/api/ipam/rirs/", {"name": "R", "slug": "r"})})
    s.add("/api/ipam/prefixes/", {"prefix": "172.16.0.0/16", "status": "active"})
    status, text = s.page(f"/ipam/aggregates/{agg}/prefixes/")
    same(status, 200, "the prefixes of an aggregate")
    yes("172.16.0.0/16" in text and "172.17.0.0/16 free" in text, "with the free space of the aggregate")
    yes("6.25% used" in s.page(f"/ipam/aggregates/{agg}/")[1], "the aggregate's use: 65536 of 1048576")
    rng = s.add("/api/ipam/ip-ranges/", {"start_address": "192.0.2.10/24", "end_address": "192.0.2.19/24", "status": "active"})
    s.add("/api/ipam/ip-addresses/", {"address": "192.0.2.10/24", "status": "active"})
    s.add("/api/ipam/ip-addresses/", {"address": "192.0.2.11/24", "status": "active"})
    status, text = s.page(f"/ipam/ip-ranges/{rng}/ip-addresses/")
    same(status, 200, "the IP addresses of a range")
    yes("192.0.2.10/24" in text and "192.0.2.11/24" in text and "Edit" in text, "the range lists its two addresses, with Edit")
    yes("20.00% used" in s.page(f"/ipam/ip-ranges/{rng}/")[1], "two of ten: 20.00% used")

    # The related IP addresses of an address, and the VLAN tabs
    a = s.add("/api/ipam/ip-addresses/", {"address": "192.0.2.40/26", "status": "active"})
    s.add("/api/ipam/ip-addresses/", {"address": "192.0.2.41/26", "status": "active"})
    status, text = s.page(f"/ipam/ip-addresses/{a}/related-ip-addresses/")
    same(status, 200, "related IP addresses")
    yes("192.0.2.41/26" in text, "the other address of the same network")
    vlan = s.add("/api/ipam/vlans/", {"vid": 100, "name": "users"})
    status, text = s.page(f"/ipam/vlans/{vlan}/interfaces/")
    same(status, 200, "the device interfaces of a VLAN")
    status, text = s.page(f"/ipam/vlans/{vlan}/vm-interfaces/")
    same(status, 200, "the VM interfaces of a VLAN")

    # Permissions: someone who sees only some addresses learns nothing about the others
    mine = s.user("ann", [("view", ["ipam.prefix"]), ("view", ["ipam.ipaddress"], {"description": "mine"})])
    ann = mine.page(f"/ipam/prefixes/{net}/ip-addresses/")
    same(ann[0], 200, "a viewer of some addresses")
    yes("secret" not in ann[1], "a hidden address is not named")
    yes("4 addresses free" in ann[1] and "1 address free" in ann[1], "the free space that is free is listed as before")
    yes("192.0.2.2" not in ann[1], "and the taken address is not named or claimed free")
    nobody = s.user("bob", [("view", ["ipam.prefix"])])
    same(nobody.page(f"/ipam/prefixes/{net}/ip-addresses/")[0], 403, "no right to see addresses: the tab is refused")
    yes("IP Addresses" not in nobody.page(f"/ipam/prefixes/{net}/")[1], "and no tab for it")

    # Assigning an address to an interface, and the FHRP groups of an interface
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    kind = s.add("/api/dcim/device-types/", {"model": "S1", "slug": "s1", "manufacturer": maker})
    site = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    sw = s.add("/api/dcim/devices/", {"name": "sw1", "site": site, "role": role, "device_type": kind})
    eth = s.add("/api/dcim/interfaces/", {"device": sw, "name": "eth0", "type": "1000base-t"})
    free_ip = s.add("/api/ipam/ip-addresses/", {"address": "192.0.2.77/26", "status": "active"})
    status, text = s.page(f"/dcim/interfaces/{eth}/")
    same(status, 200, "the interface page")
    yes(f"/ipam/ip-addresses/assign/?interface={eth}" in text and "Assign address" in text, "links to assign an address")
    yes("FHRP groups" in text and "None." in text, "with a card of FHRP groups")
    status, text = s.page(f"/ipam/ip-addresses/assign/?interface={eth}")
    same(status, 200, "the assign page")
    yes("192.0.2.77" not in text, "the search starts empty")
    status, text = s.page(f"/ipam/ip-addresses/assign/?interface={eth}&q=192.0.2.77")
    yes("192.0.2.77/26" in text and f'name="address" value="{free_ip}"' in text, "a search finds the address, with an Assign button")
    status, text = s.post("/ipam/ip-addresses/assign/", {"interface": eth, "address": free_ip})
    same(status, 303, "assigning goes back to the interface")
    same(s.api("GET", f"/api/ipam/ip-addresses/{free_ip}/")[1]["assigned_object_id"], eth, "the address is now the interface's")
    same(s.page(f"/ipam/ip-addresses/assign/?vminterface=999999")[0], 404, "an interface that does not exist")
    same(s.page(f"/ipam/ip-addresses/assign/")[0], 303, "without an interface: to add an address")
    nobody = s.user("cy", [("view", ["ipam.ipaddress"])])
    same(nobody.page(f"/ipam/ip-addresses/assign/?interface={eth}")[0], 403, "without the right to change interfaces")
    dee = s.user("dee", [("change", ["dcim.interface"]), ("view", ["ipam.ipaddress"])])
    same(dee.page(f"/ipam/ip-addresses/assign/?interface={eth}")[0], 200, "who may change the interface can search")
    same(dee.post("/ipam/ip-addresses/assign/", {"interface": eth, "address": free_ip})[0], 403, "but cannot assign without the right to change addresses")
    group = s.add("/api/ipam/fhrp-groups/", {"protocol": "vrrp2", "group_id": 10, "name": "Edge"})
    s.add("/api/ipam/fhrp-group-assignments/", {"group": group, "interface_type": "dcim.interface", "interface_id": eth, "priority": 150})
    text = s.page(f"/dcim/interfaces/{eth}/")[1]
    yes("Edge" in text and "priority 150" in text, "the FHRP group with its priority")
    yes(f"/ipam/fhrp-group-assignments/add/?interface_type=" in text and f"interface_id={eth}" in text, "and an Add that fills the interface in")
    eve = s.user("eve", [("view", ["dcim.interface"]), ("view", ["ipam.fhrpgroupassignment"])])
    text = eve.page(f"/dcim/interfaces/{eth}/")[1]
    yes("Edge" not in text and "priority 150" not in text, "a group the viewer may not see is not named")
    yes("Assign address" not in text, "and no link to assign, without the right")

    # Tick boxes and "select all": only where the list's filter gives exactly the rows of the tab
    text = s.page(here + "prefixes/")[1]
    same(text.count("data-pick="), 2, "a tick box per child, none for the free rows")
    yes("data-page-only" in text, "the prefix's tabs send only the page's ticks")
    vlan_group = s.page(f"/ipam/vlan-groups/{group}/vlans/")[1]
    yes('data-filter="group_id=' in vlan_group and "data-page-only" not in vlan_group, "a VLAN group's VLANs send its filter")
    yes("data-page-only" not in s.page("/ipam/prefixes/")[1], "a normal list has no such marker")

    # The assign page: what an address is assigned to now, a bad VRF, and a move
    text = s.page(f"/ipam/ip-addresses/assign/?interface={eth}&q=192.0.2.77")[1]
    yes("sw1 › eth0" in text, "the assignment is shown as device and interface")
    same(s.page(f"/ipam/ip-addresses/assign/?interface={eth}&vrf_id=abc&q=x")[0], 400, "a VRF that is not a number is a 400 page")
    eth2 = s.add("/api/dcim/interfaces/", {"device": sw, "name": "eth1", "type": "1000base-t"})
    text = s.page(f"/ipam/ip-addresses/assign/?interface={eth2}&q=192.0.2.77")[1]
    yes("Move here" in text and "sw1 › eth0" in text, "an address on another interface is offered as a move, and says where it is")
    yes("assigned" in dee.page(f"/ipam/ip-addresses/assign/?interface={eth}&q=192.0.2.77")[1].lower(), "what the viewer may not see is only 'assigned'")
    yes("sw1" not in dee.page(f"/ipam/ip-addresses/assign/?interface={eth}&q=192.0.2.77")[1], "and does not name it")

    # The FHRP card's Add opens a form with the interface filled in
    text = s.page(f"/dcim/interfaces/{eth}/")[1]
    add = link(text, "/ipam/fhrp-group-assignments/add/?interface_type=dcim.interface")
    yes(add != "" and f"interface_id={eth}" in add, "the Add link names the interface type and the interface")
    status, form = s.page(add)
    same(status, 200, "the Add link opens")
    yes(f'name="interface_id" value="{eth}"' in form and 'value="dcim.interface" selected' in form, "the interface type and the interface are filled in")
    web.done()
