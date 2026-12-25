#!/usr/bin/env python3
"""The plugin netbox_topology_views on a small network with every kind of connection: the map's nodes and edges as the
original counts them, rights of a person who may see little, saved positions, the draw.io export, pictures, options."""
import base64, json, sys, urllib.parse, xml.dom.minidom

import web
from web import same, yes

HOME = "/plugins/netbox_topology_views/"
API = "/api/plugins/netbox_topology_views/"
STATIC = HOME + "static/"
ON = "plugins = netbox_topology_views\nplugin_netbox_topology_views_allow_coordinates_saving = on\n"


def network(s):
    """Two sites, devices with every kind of port, a panel with two feeds, three circuits, one wireless link."""
    n = {}
    n["s1"] = s.add("/api/dcim/sites/", {"name": "Berlin", "slug": "berlin"})
    n["s2"] = s.add("/api/dcim/sites/", {"name": "Hamburg", "slug": "hamburg"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    kind = s.add("/api/dcim/device-types/", {"manufacturer": maker, "model": "Box", "slug": "box"})
    n["router"] = s.add("/api/dcim/device-roles/", {"name": "Router", "slug": "router", "color": "e91e63"})
    n["other"] = s.add("/api/dcim/device-roles/", {"name": "Other", "slug": "other", "color": "607d8b"})
    for name in ["r1", "sw1", "srv1", "pp1", "pp2", "ap1", "ap2", "pdu1", "lone", "far"]:
        n[name] = s.add("/api/dcim/devices/", {"name": name, "device_type": kind, "role": n["router" if name == "r1" else "other"],
                                              "site": n["s2" if name == "far" else "s1"]})

    def port(path, device, name, **more):
        return s.add(f"/api/dcim/{path}/", {"device": n[device], "name": name, **more})

    def cable(a, b, **more):
        ends = lambda e: [{"object_type": e[0], "object_id": e[1]}]
        return s.add("/api/dcim/cables/", {"a_terminations": ends(a), "b_terminations": ends(b), **more})

    iface = lambda device, name, kind="1000base-t": ("dcim.interface", port("interfaces", device, name, type=kind))
    r1e0, r1e1 = iface("r1", "e0"), iface("r1", "e1")
    sw = [iface("sw1", f"e{i}") for i in range(4)]
    srv, ap1e, far = iface("srv1", "e0"), iface("ap1", "e0"), iface("far", "e0")
    n["wl"] = [iface("ap1", "wl0", "ieee802.11ac")[1], iface("ap2", "wl0", "ieee802.11ac")[1]]
    rear = [port("rear-ports", p, "rear", type="8p8c") for p in ("pp1", "pp2")]
    front = []
    for i, p in enumerate(("pp1", "pp2")):
        front.append(("dcim.frontport", port("front-ports", p, "front", type="8p8c", rear_ports=[{"position": 1, "rear_port": rear[i], "rear_port_position": 1}])))
    cs = ("dcim.consoleserverport", port("console-server-ports", "sw1", "cs1"))
    co = ("dcim.consoleport", port("console-ports", "srv1", "con"))
    outlet = ("dcim.poweroutlet", port("power-outlets", "pdu1", "o1"))
    psu = ("dcim.powerport", port("power-ports", "srv1", "psu"))
    inlet = ("dcim.powerport", port("power-ports", "pdu1", "in"))

    panel = s.add("/api/dcim/power-panels/", {"site": n["s1"], "name": "Panel A"})
    n["panel"] = panel
    n["feed1"] = s.add("/api/dcim/power-feeds/", {"power_panel": panel, "name": "Feed 1"})
    n["feed2"] = s.add("/api/dcim/power-feeds/", {"power_panel": panel, "name": "Feed 2"})

    provider = s.add("/api/circuits/providers/", {"name": "Fiber", "slug": "fiber"})
    ctype = s.add("/api/circuits/circuit-types/", {"name": "WAN", "slug": "wan"})
    terms = {}
    for cid, sides in [("C-1", "AZ"), ("C-2", "A"), ("C-3", "A")]:
        n[cid] = s.add("/api/circuits/circuits/", {"cid": cid, "provider": provider, "type": ctype})
        for side in sides:
            site = n["s2" if side == "Z" else "s1"]
            terms[cid + side] = ("circuits.circuittermination", s.add("/api/circuits/circuit-terminations/", {
                "circuit": n[cid], "term_side": side, "termination_type": "dcim.site", "termination_id": site}))

    n["c1"] = cable(r1e0, sw[0], color="f44336", label="<b>uplink</b>")
    cable(sw[1], front[0])
    cable(("dcim.rearport", rear[0]), ("dcim.rearport", rear[1]))
    cable(front[1], srv)
    cable(cs, co)
    cable(outlet, psu)
    cable(("dcim.powerfeed", n["feed1"]), inlet)
    cable(sw[2], ap1e)
    cable(sw[3], far)
    cable(terms["C-1A"], r1e1)
    cable(terms["C-1Z"], terms["C-2A"])
    s.add("/api/wireless/wireless-links/", {"interface_a": n["wl"][0], "interface_b": n["wl"][1], "ssid": "office"})
    return n


def query(n, *options, **more):
    q = [("site_id", n["s1"])] + [(o, "True") for o in options] + [("node_label_items", "devicename")]
    for k, v in more.items():
        q += [(k, x) for x in (v if isinstance(v, list) else [v])]
    return urllib.parse.urlencode(q)


def mapped(client, n, *options, **more):
    status, data = client.api("GET", f"{API}topology/?{query(n, *options, **more)}")
    same(status, 200, f"topology {options} {more}: {str(data)[:300]}")
    return data if status == 200 else {"nodes": [], "edges": []}


def size(data):
    return len(data["nodes"]), len(data["edges"])


def names(data):
    return sorted(x["name"] for x in data["nodes"])


def counts(s, n):
    same(size(mapped(s, n, "show_cables")), (7, 7), "cables")
    same(size(mapped(s, n, "show_cables", "show_unconnected")), (9, 7), "cables and unconnected")
    same(size(mapped(s, n, "show_cables", "show_neighbors")), (8, 8), "neighbors")
    same(size(mapped(s, n, "show_cables", "show_logical_connections")), (8, 9), "logical, the wireless path too")
    same(size(mapped(s, n, "show_cables", "show_logical_connections", "show_wireless")), (8, 9), "logical and wireless")
    same(size(mapped(s, n, "show_cables", "show_logical_connections", "show_single_cable_logical_conns")), (8, 11), "redundant logical")
    same(size(mapped(s, n, "show_wireless")), (2, 1), "wireless alone")
    same(size(mapped(s, n, "show_cables", "show_circuit")), (8, 8), "circuits")
    same(size(mapped(s, n, "show_cables", "show_circuit", "show_unconnected")), (12, 9), "circuits and unconnected")
    same(size(mapped(s, n, "show_cables", "show_power")), (9, 9), "power")
    same(size(mapped(s, n, "show_cables", ignore_cable_type="interface")), (5, 3), "interfaces ignored")
    same(size(mapped(s, n)), (0, 0), "no option draws nothing")
    all_on = mapped(s, n, "show_cables", "show_logical_connections", "show_wireless", "show_circuit", "show_power", "show_neighbors", "show_unconnected")
    same(size(all_on), (16, 15), "everything")
    ids = {x["id"] for x in all_on["nodes"]}
    yes({f"p{n['panel']}", f"f{n['feed1']}", f"f{n['feed2']}", f"c{n['C-1']}", f"c{n['C-3']}", n["far"]} <= ids, "node ids with their prefixes")
    yes(all(e["from"] in ids and e["to"] in ids for e in all_on["edges"]), "every edge ends on a node")

    data = mapped(s, n, "show_cables", "draw_cable_labels", "draw_termination_labels", "group_sites", grid_size=20)
    cable = [e for e in data["edges"] if e.get("label")]
    same([(e["label"], e["color"], e["title"]["a"], e["title"]["b"]) for e in cable],
         [("<b>uplink</b>", "#f44336", ["r1", "e0"], ["sw1", "e0"])], "label, colour and ends of a cable, as text")
    same((data["options"], data["group"]), ({"grid_size": 20, "group_sites": "on"}, "default"), "options")
    r1 = next(x for x in data["nodes"] if x["name"] == "r1")
    same((r1["label"], r1["color.border"], r1["site"], r1["href"], r1["physics"]), ("r1", "#e91e63", "Berlin", f"/dcim/devices/{n['r1']}/", True), "a device node")
    yes(["Role", "Router"] in r1["title"] and ["Type", "Box"] in r1["title"], f"facts of a node: {r1['title']}")
    same(r1["image"], STATIC + "icons/router.svg", "icon by the role")

    status, data = s.api("GET", f"{API}topology/?site_id={n['s1']}&name=nobody&show_cables=True")
    yes(status == 200 and data["nodes"] == [] and data.get("empty") == "no_devices", f"no device, no map: {status} {data}")
    status, data = s.api("GET", f"{API}topology/?nonsense=1")
    same(status, 400, f"an unknown filter is refused: {data}")
    status, data = s.api("GET", f"{API}topology/?{query(n, group=999999)}")
    same(status, 404, f"an unknown coordinate group: {data}")


def rights(s, n):
    seen = ["dcim.site", "dcim.cable", "dcim.interface", "dcim.frontport", "dcim.rearport", "dcim.devicerole", "dcim.devicetype"]
    bob = s.user("bob", [("view", seen), ("view", ["dcim.device"], {"name__in": ["r1", "sw1", "pp1"]})])
    data = mapped(bob, n, "show_cables", "show_logical_connections", "show_circuit", "show_power", "show_wireless", "show_neighbors", "show_unconnected")
    same(names(data), ["pp1", "r1", "sw1"], "only devices bob may see, no circuits, feeds or panels")
    same(len(data["edges"]), 2, f"only cables between them: {data['edges']}")
    text = json.dumps(data)
    for hidden in ["srv1", "pp2", "ap1", "far", "Panel A", "Feed 1", "C-1", "Fiber", "office"]:
        yes(hidden not in text, f"nothing names {hidden}")
    nobody = s.user("nobody", [("view", ["dcim.site"])])
    same(nobody.api("GET", f"{API}topology/?show_cables=True")[0], 403, "no map without the right to see devices")
    same(nobody.page(f"{HOME}topology/?draw_init=false")[0], 403, "no page either")
    return bob


def positions(s, n, bob):
    save = lambda who, **body: who.api("PATCH", API + "save-coords/save_coords/", body)
    eve = s.user("eve", [("view", ["dcim.site", "dcim.device"]), (["view", "add", "change"], ["netbox_topology_views.coordinate"]),
                         ("view", ["netbox_topology_views.coordinategroup"])])
    same(save(eve, node_id=str(n["r1"]), x=1, y=1), (403, {"status": "the group default does not exist yet; someone who may add coordinate groups must create it"}),
         "eve may not make the group default")
    same(s.api("GET", API + "coordinate-groups/")[1].get("count"), 0, "no group was made")
    yes("note" not in mapped(eve, n, "show_cables") and "note" not in mapped(s, n, "show_cables"), "who sees positions is told nothing")
    same(mapped(bob, n, "show_cables").get("note"), "Saved positions are not visible to you", "who does not is told once")
    same(save(s, node_id=str(n["r1"]), x=12.7, y=-30, group="default"), (200, {"status": "saved coords"}), "a position is saved")
    status, groups = s.api("GET", API + "coordinate-groups/")
    same([g["name"] for g in groups.get("results", [])], ["default"], "the group default was made")
    r1 = next(x for x in mapped(s, n, "show_cables")["nodes"] if x["name"] == "r1")
    same((r1["x"], r1["y"], r1["physics"]), (12, -30, False), "the saved position fixes the node")
    r1 = next(x for x in mapped(bob, n, "show_cables")["nodes"] if x["name"] == "r1")
    same((r1["x"], r1["y"], r1["physics"]), (0, 0, True), "bob's map lays itself out")
    same(save(eve, node_id=str(n["sw1"]), x=3, y=4)[0], 200, "eve saves once the group is there")
    s.api("DELETE", f"{API}coordinate/{s.api('GET', API + 'coordinate/?device_id=' + str(n['sw1']))[1]['results'][0]['id']}/")
    same(save(s, node_id=str(n["r1"]), x=40, y=50)[0], 200, "saved again")
    status, stored = s.api("GET", API + "coordinate/")
    same((stored.get("count"), stored.get("results", [{}])[0].get("x")), (1, 40), "the same entry was changed")
    for node in [f"c{n['C-1']}", f"p{n['panel']}", f"f{n['feed1']}"]:
        same(save(s, node_id=node, x=1, y=2)[0], 200, f"a position of {node}")
    data = mapped(s, n, "show_cables", "show_circuit", "show_power")
    same(sorted(str(x["id"]) for x in data["nodes"] if not x["physics"]), sorted([str(n["r1"]), f"c{n['C-1']}", f"p{n['panel']}", f"f{n['feed1']}"]), "fixed nodes of every kind")

    for body, what in [({"node_id": "x9", "x": 1, "y": 1}, "invalid node_id in body"), ({"node_id": "99999", "x": 1, "y": 1}, "invalid node_id in body"),
                       ({"node_id": str(n["r1"]), "x": 1, "y": 1, "group": "99999"}, "invalid group in body"),
                       ({"node_id": str(n["r1"]), "x": "left", "y": 1}, "Coordinates could not be saved.")]:
        same(save(s, **body), (400, {"status": what}), f"refused: {body}")
    same(save(bob, node_id=str(n["r1"]), x=1, y=1)[0], 403, "without add or change on coordinates")
    same(save(bob, node_id=str(n["srv1"]), x=1, y=1), (400, {"status": "invalid node_id in body"}), "a device bob may not see")
    status, stored = s.api("GET", API + "coordinate/")
    same((stored.get("count"), stored.get("results", [{}])[0].get("x")), (1, 40), "bob changed nothing")

    # A group of one's own, and the older custom field "coordinates".
    mine = s.add(API + "coordinate-groups/", {"name": "floor"})
    r1 = next(x for x in mapped(s, n, "show_cables", group=mine)["nodes"] if x["name"] == "r1")
    same((r1["physics"], r1["x"]), (True, 0), "another group has its own positions")
    s.add("/api/extras/custom-fields/", {"object_types": ["dcim.device"], "name": "coordinates", "type": "text"})
    s.api("PATCH", f"/api/dcim/devices/{n['sw1']}/", {"custom_fields": {"coordinates": "7;-8"}})
    sw1 = next(x for x in mapped(s, n, "show_cables", group=mine)["nodes"] if x["name"] == "sw1")
    same((sw1["x"], sw1["y"], sw1["physics"]), (7, -8, False), "the custom field places a node")


def export(s, n):
    status, text = s.ask("GET", f"{API}xml-export/?{query(n, 'show_cables', 'show_wireless')}")
    same(status, 200, f"export: {text[:200]}")
    yes("topology.xml" in s.headers.get("content-disposition", ""), "a download")
    try:
        cells = xml.dom.minidom.parseString(text).getElementsByTagName("mxCell")
    except Exception as why:
        yes(False, f"the export is XML: {why}")
        return
    ids = [c.getAttribute("id") for c in cells]
    same((sum(c.getAttribute("edge") == "1" for c in cells), sum(i.startswith("node_") for i in ids)), (8, 8), "edges and nodes of the drawing")
    yes("noPositionWarning" in ids, "it says that some have no position")
    yes("<b>" not in text, "no unescaped text")
    same(s.api("GET", API + "xml-export/"), (400, {"status": "Missing or malformed request parameters"}), "export without parameters")


def pictures(s, n, bob):
    save = lambda who, body: who.api("POST", API + "images/save/", body)
    status, text = s.page(HOME + "images/")
    yes(status == 200 and "core-router" in text and "Power Feed" in text, f"the pictures page: {status}")
    same(save(s, {str(n["router"]): STATIC + "img/core-router.svg", "ctdcim.powerpanel": STATIC + "icons/ups.svg"}), (200, {"status": "Ok"}), "pictures given")
    data = mapped(bob, n, "show_cables")
    r1 = next(x for x in data["nodes"] if x["name"] == "r1")
    same((r1["image"], r1["glyph"]), (STATIC + "img/core-router.svg", False), "everyone who sees the map sees the role's picture")
    status, text = s.ask("GET", f"{API}xml-export/?{query(n, 'show_cables')}")
    picture = s.ask("GET", STATIC + "img/core-router.svg")[1]
    yes(status == 200 and "data:image/svg+xml," + base64.b64encode(picture.encode()).decode() in text, "the drawing carries the role's picture")
    data = mapped(s, n, "show_cables", "show_power")
    same(next(x for x in data["nodes"] if x["id"] == f"p{n['panel']}")["image"], STATIC + "icons/ups.svg", "the panels' picture")
    for bad in ["https://example.org/x.svg", STATIC + "img/../../plugin.yaml", STATIC + "img/LICENSE", "/static/icon.svg"]:
        same(save(s, {str(n["router"]): bad}), (400, {"status": "Invalid image path"}), f"refused: {bad}")
    same(save(s, {"999999": STATIC + "img/router.svg"})[0], 400, "an unknown role")
    same(save(bob, {str(n["router"]): STATIC + "img/router.svg"})[0], 403, "without the right to change roles")
    same(bob.page(HOME + "images/")[0], 403, "no page for bob")
    one = s.user("carl", [("view", ["dcim.site"]), (["view", "add"], ["dcim.devicerole"]), ("change", ["dcim.devicerole"], {"slug": "other"})])
    same(save(one, {str(n["router"]): STATIC + "img/router.svg"})[0], 400, "a role carl may not change")
    same(save(one, {str(n["other"]): STATIC + "img/server.svg"})[0], 200, "a role carl may change")
    same(next(x for x in mapped(s, n, "show_cables")["nodes"] if x["name"] == "r1")["image"], STATIC + "img/core-router.svg", "the refused one stayed")


def options(s, n, bob):
    status, text = s.page(HOME + "topology/")
    same(status, 303, "the menu address leads on")
    where = s.headers.get("location", "")
    yes("draw_init=False" in where and "show_cables=True" in where, f"the defaults: {where}")
    status, text = s.page(where)
    yes(status == 200 and 'id="tv-map"' in text and "Save as default" in text and "data-draw" not in text, f"the page without a drawing: {status}")
    status, text = s.page(f"{HOME}topology/?{query(n, 'show_cables')}&has_primary_ip=false")
    yes(status == 200 and "data-draw" in text and 'name="has_primary_ip" value="false"' in text, "other filters stay in the panel")

    same(s.page(HOME + "individualoptions/")[0], 200, "the options page")
    status, text = s.post(HOME + "individualoptions/", {"show_cables": "True", "show_power": "True", "grid_size": "25", "draw_default_layout": "True",
                                                        "preselected_device_roles": str(n["router"]), "node_label_items": ["devicename", "role"], "ignore_cable_type": "rearport"})
    same(status, 303, f"options saved: {text[:200]}")
    s.page(HOME + "topology/")
    where = s.headers.get("location", "")
    for part in [f"role_id={n['router']}", "show_cables=True", "show_power=True", "grid_size=25", "draw_init=True", "node_label_items=role", "ignore_cable_type=rearport"]:
        yes(part in where, f"the saved options lead the menu: {part} in {where}")
    same(s.post(HOME + "individualoptions/", {"grid_size": "-1"})[0], 400, "a grid below nothing")
    same(s.post(HOME + "individualoptions/", {"ignore_cable_type": "nonsense", "grid_size": "0"})[0], 400, "an unknown type")
    same(s.post(HOME + "individualoptions/", {"from": "map", "show_cables": "True", "site_id": str(n["s1"]), "role_id": str(n["other"]), "grid_size": "0"})[0], 303, "saved from the map")
    s.page(HOME + "topology/")
    where = s.headers.get("location", "")
    yes(f"role_id={n['other']}" in where and "draw_init=True" in where and "show_power" not in where, f"the map's default: {where}")

    # bob may not keep options; dora may, and hers are her own.
    same(bob.page(HOME + "individualoptions/")[0], 403, "no options page without the permission")
    same(bob.post(HOME + "individualoptions/", {"grid_size": "0"})[0], 403, "no saving either")
    bob.page(HOME + "topology/")
    where = bob.headers.get("location", "")
    yes("draw_init=False" in where and "role_id" not in where, f"bob gets the defaults: {where}")
    status, text = bob.page(where)
    yes(status == 200 and "Save as default" not in text, f"bob's panel does not offer to save: {status}")
    dora = s.user("dora", [("view", ["dcim.site", "dcim.device"]), (["view", "change"], ["netbox_topology_views.individualoptions"])])
    dora.page(HOME + "topology/")
    where = dora.headers.get("location", "")
    yes("role_id" not in where, f"dora does not get the admin's options: {where}")
    same(dora.post(HOME + "individualoptions/", {"show_wireless": "True", "grid_size": "0", "user": "1", "id": "1"})[0], 303, "dora saves")
    s.page(HOME + "topology/")
    yes(f"role_id={n['other']}" in s.headers.get("location", ""), "the admin's options are untouched")
    same(s.page(API + "individualoptions/")[0], 404, "a private type has no API")
    same(s.page(HOME + "individualoptions/1/")[0], 404, "and no page")


def types(s):
    for path in ["coordinate-groups/", "coordinate/", "circuitcoordinate/", "powerpanelcoordinate/", "powerfeedcoordinate/"]:
        same(s.page(HOME + path)[0], 200, f"list page {path}")
        same(s.api("GET", API + path)[0], 200, f"API {path}")
        same(s.page(HOME + path + "add/")[0], 200, f"add form {path}")
    status, text = s.page("/")
    yes("Topology Views" in text, "the menu")


if __name__ == "__main__":
    with web.Site(sys.argv[1], conf=ON) as s:
        n = network(s)
        types(s)
        counts(s, n)
        bob = rights(s, n)
        positions(s, n, bob)
        export(s, n)
        pictures(s, n, bob)
        options(s, n, bob)

    # Saving positions is off unless the settings say otherwise.
    with web.Site(sys.argv[1], conf="plugins = netbox_topology_views\n") as s:
        same(s.api("PATCH", API + "save-coords/save_coords/", {"node_id": "1", "x": 1, "y": 1}), (403, {"status": "not allowed to save coords"}), "saving is off")
        status, text = s.page(HOME + "topology/?save_coords=True")
        yes(status == 200 and "Coordinate saving not allowed" in text and 'name="save_coords"' not in text, f"the page says so: {status}")

    web.done()
