"""Creating several at once, changing many without touching the rest, and choosing columns."""
import re, sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    def sent_by(html):
        """What a browser sends for the page's (last) edit form when nobody touches it."""
        form, out = html[html.rindex('<form class="edit"'):], []
        for name, value in re.findall(r'<input type="hidden" name="([^"]+)" value="([^"]*)"', form):
            out.append((name, value))
        for name, body in re.findall(r'<select[^>]*name="([^"]+)"[^>]*>(.*?)</select>', form, re.S):
            on = re.search(r'value="([^"]*)" selected', body)
            out.append((name, on[1] if on else re.search(r'value="([^"]*)"', body)[1]))
        out += [(n, v) for n, v in re.findall(r'<input type="(?:text|date)" (?:inputmode="\w+" )?(?:id="[^"]*" )?name="([^"]+)" value="([^"]*)"', form)]
        out += [(re.search(r'name="([^"]+)"', tag)[1], "on") for tag in re.findall(r'<input type="checkbox"[^>]*checked>', form)]
        both = {}
        for name, value in out:
            both.setdefault(name, []).append(value)
        return both

    tags = [s.add("/api/extras/tags/", {"name": n, "slug": n}) for n in ("one", "two", "three")]
    s.add("/api/extras/custom-fields/", {"name": "floor", "type": "integer", "object_types": ["dcim.site"], "default": 7})
    site = s.add("/api/dcim/sites/", {"name": "A", "slug": "a", "status": "planned", "facility": "F", "tags": [tags[0]], "custom_fields": {"floor": 3}})
    b = s.add("/api/dcim/sites/", {"name": "B", "slug": "b", "status": "retired", "tags": [tags[1]], "custom_fields": {"floor": None}})
    maker = s.add("/api/dcim/manufacturers/", {"name": "M", "slug": "m"})
    kind = s.add("/api/dcim/device-types/", {"manufacturer": maker, "model": "T", "slug": "t", "u_height": 4, "is_full_depth": False, "exclude_from_utilization": True, "airflow": "rear-to-front"})
    role = s.add("/api/dcim/device-roles/", {"name": "R", "slug": "r", "color": "ff0000", "vm_role": False})
    devices = [s.add("/api/dcim/devices/", {"name": f"d{i}", "site": site, "role": role, "device_type": kind, "status": "staged"}) for i in range(3)]
    port = s.add("/api/dcim/interfaces/", {"device": devices[0], "name": "keep", "type": "virtual", "enabled": False, "mgmt_only": True, "mode": "access"})

    # A form nobody touched changes nothing, for any type
    for path, ids in (("sites", [site, b]), ("device-types", [kind]), ("device-roles", [role]), ("devices", devices), ("interfaces", [port])):
        before = [s.api("GET", f"/api/dcim/{path}/{i}/")[1] for i in ids]
        status, html = s.post(f"/dcim/{path}/edit/", {"pk": ids})
        same((status, s.post(f"/dcim/{path}/edit/", sent_by(html))[0]), (200, 303), f"{path}: saved untouched")
        same([s.api("GET", f"/api/dcim/{path}/{i}/")[1] for i in ids], before, f"{path}: nothing changed")
    form = sent_by(s.post("/dcim/sites/edit/", {"pk": [site, b]})[1])
    form.update(description=["new"], add_tags=[str(tags[2])], remove_tags=[str(tags[0])], cf_floor=["9"])
    same(s.post("/dcim/sites/edit/", form)[0], 303, "change two sites")
    got = [s.api("GET", f"/api/dcim/sites/{i}/")[1] for i in (site, b)]
    same([(g["description"], g["status"]["value"], sorted(t["name"] for t in g["tags"]), g["custom_fields"]["floor"]) for g in got], [("new", "planned", ["three"], 9), ("new", "retired", ["three", "two"], 9)], "only what was given")
    same(got[0]["facility"], "F", "the rest stays")
    form = sent_by(s.post("/dcim/interfaces/edit/", {"pk": [port]})[1])
    form.update(enabled=["on"], mgmt_only=["off"])
    s.post("/dcim/interfaces/edit/", form)
    got = s.api("GET", f"/api/dcim/interfaces/{port}/")[1]
    same((got["enabled"], got["mgmt_only"], got["mode"]["value"]), (True, False, "access"), "yes and no")

    # Several at once
    add = lambda path, **d: s.post(path, {"type": "1000base-t", "enabled": "on", **d})
    names = lambda d: [i["name"] for i in s.api("GET", f"/api/dcim/interfaces/?device_id={d}&limit=0")[1]["results"]]
    same(add("/dcim/interfaces/add/", device=devices[1], name="Gi1/0/[1-3,10]", label="p[a-d]")[0], 303, "four interfaces")
    same(names(devices[1]), ["Gi1/0/1", "Gi1/0/2", "Gi1/0/3", "Gi1/0/10"], "their names")
    same([i["label"] for i in s.api("GET", f"/api/dcim/interfaces/?device_id={devices[1]}")[1]["results"]], ["pa", "pb", "pc", "pd"], "and labels")
    for name, label, why in (("x[1-3]", "[1-2]", "2 values, but 3 are expected"), ("x[3-1]", "", "must be greater"), ("x[1-100000]", "", "At most 1000"), ("[1-99][1-99]", "", "At most 1000"), ("x[a-Z]", "", "is invalid"), ("Gi1/0/[9-11]", "", "")):
        status, html = add("/dcim/interfaces/add/", device=devices[1], name=name, label=label)
        yes(status == 400 and why in html.replace("&#39;", "'"), f"{name}: {status}")
    same(len(names(devices[1])), 4, "all or none")
    same(s.post("/dcim/interfaces/add/", {"device": devices[1], "name": "odd[name]", "type": "virtual"})[0], 303, "other brackets are part of a name")
    rear = s.add("/api/dcim/rear-ports/", {"device": devices[1], "name": "R", "type": "mpo", "positions": 6})
    same(s.post("/dcim/front-ports/add/", {"device": devices[1], "name": "F[1-6]", "type": "lc", "positions": "1", "rear_ports.position": "1", "rear_ports.rear_port": rear, "rear_ports.rear_port_position": "1"})[0], 303, "six front ports")
    same([p["rear_ports"][0]["rear_port_position"] for p in s.api("GET", "/api/dcim/front-ports/")[1]["results"]], [1, 2, 3, 4, 5, 6], "each with its own rear position")
    same(s.post("/ipam/ip-addresses/add/", {"address": "192.0.2.[1-3,10]/24", "status": "active"})[0], 303, "addresses")
    same(s.post("/ipam/ip-addresses/add/", {"address": "2001:db8::[e-11]/64", "status": "active"})[0], 303, "of both kinds")
    same([a["address"] for a in s.api("GET", "/api/ipam/ip-addresses/")[1]["results"]], ["192.0.2.1/24", "192.0.2.2/24", "192.0.2.3/24", "192.0.2.10/24", "2001:db8::e/64", "2001:db8::f/64", "2001:db8::10/64", "2001:db8::11/64"], "all of them")

    # A type's parts, from its own page
    status, html = s.page(f"/dcim/device-types/{kind}/")
    links = dict((t, h.replace("&amp;", "&")) for h, t in re.findall(r'<a href="([^"]+/add/[^"]+)"[^>]*>([^<]+)</a>', html))
    yes({"Interface", "Console port", "Power outlet", "Front port", "Device bay"} <= set(links), f"a menu to add parts: {sorted(links)}")
    for name, link in links.items():
        same(s.page(link)[0], 200, f"the form for a {name}")
    back = f"/dcim/device-types/{kind}/interfaces/"
    same(s.post("/dcim/interface-templates/add/", {"device_type": kind, "name": "eth[1-48]", "type": "1000base-t", "enabled": "on", "return_url": back})[0], 303, "48 interfaces for the type")
    same(s.headers.get("location"), back, "back to the type")
    one = s.api("GET", f"/api/dcim/interface-templates/?device_type_id={kind}&limit=1")[1]["results"][0]["id"]
    same([s.page(f"/dcim/interface-templates/{one}/{p}")[0] for p in ("", "edit/", "delete/", "changelog/")] + [s.page("/dcim/interface-templates/")[0]], [200] * 5, "pages of a template")
    fresh = s.add("/api/dcim/devices/", {"name": "fresh", "site": site, "role": role, "device_type": kind})
    same(len(names(fresh)), 48, "a new device gets them")
    for link in re.findall(r'<a href="(/dcim/[^"]+/add/\?device=[^"]+)"', s.page(f"/dcim/devices/{fresh}/")[1]):
        same(s.page(link.replace("&amp;", "&"))[0], 200, link)
        tab = web.urllib.parse.unquote(re.search(r"return_url=([^&]+)", link)[1])
        same(s.page(tab)[0], 200, f"the page it returns to: {tab}")

    # The same parts for many devices
    status, html = s.post("/dcim/devices/add-components/", {"pk": devices})
    yes(status == 200 and "Interfaces" in html and "Front ports" not in html, "a page for parts")
    same(s.post("/dcim/devices/add-components/", {"pk": devices, "kind": "dcim.interface", "apply": "1", "name": "up[1-2]", "type": "virtual", "enabled": "on"})[0], 303, "add")
    yes(all({"up1", "up2"} <= set(names(d)) for d in devices), "each device has them")
    same(s.post("/dcim/devices/add-components/", {"pk": devices, "kind": "dcim.interface", "apply": "1", "name": "up[2-3]", "type": "virtual"})[0], 400, "a name that is taken")
    yes(not any("up3" in names(d) for d in devices), "adds none")
    bob = s.user("bob", [("view", ["dcim.device"])])
    same(bob.post("/dcim/devices/add-components/", {"pk": devices, "apply": "1", "name": "no", "type": "virtual"})[0], 403, "not without permission")

    # Columns
    heads = lambda c, q="": re.findall(r'<th scope="col"[^>]*>(?:<a [^>]*>)?([^<]*)', c.page("/dcim/sites/" + q)[1])
    usual = heads(s)
    status, html = s.page("/dcim/sites/columns/")
    offered = re.findall(r'name="column" value="([^"]+)"', html)
    yes(status == 200 and offered[0] == "name" and "cf_floor" in offered and "latitude" in offered, f"offered: {offered}")
    same(s.post("/dcim/sites/columns/", {"column": ["cf_floor", "name", "nonsense", "tags"]})[0], 303, "choose")
    same(heads(s), ["Floor", "Name", "Tags"], "in this order")
    same(heads(bob), [], "others keep theirs (and may see nothing here)")
    layout = s.add("/api/extras/table-configs/", {"object_type": "dcim.site", "table": "SiteTable", "name": "mine", "columns": ["name", "facility"], "ordering": ["-name"]})
    same(heads(s, f"?tableconfig_id={layout}"), ["Name", "Facility"], "a saved layout")
    s.post("/dcim/sites/columns/", {"reset": "1"})
    same(heads(s), usual, "back to standard")
web.done()
