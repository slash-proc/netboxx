#!/usr/bin/env python3
"""The map of the plugin netbox_topology_views against the original netbox-topology-views on the same data: the sets of
nodes (id, name) and edges (both ends, kind, colour, dashes) for several device filters and every mix of the options.

    python3 tests/compare_topology.py BINARY [DATABASE] [--upstream DIR]

Needs the reference NetBox with NetBox's demo data (dev/netbox-ref/ref.sh up; ref.sh demo) and DATABASE, the same data
for our program (default reference/demo.sqlite; a copy is used). The original plugin is put into the reference
container, and the few objects the demo data lacks are added to both sides; ref.sh down removes all of it."""
import argparse, html, http.client, itertools, json, os, subprocess, sys, urllib.parse

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.environ["NBX_ROOT"] = ROOT  # the binary may be a copy elsewhere
sys.path.insert(0, ROOT + "/tests")
import web

REF = ROOT + "/dev/netbox-ref"
PORT = 18000
TOGGLES = ["show_cables", "show_circuit", "show_power", "show_wireless", "show_logical_connections",
           "show_single_cable_logical_conns", "show_neighbors", "show_unconnected"]


def compose(*args, stdin=None):
    r = subprocess.run(["docker", "compose", "exec", "-T", *args], cwd=REF, input=stdin, capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(f"{args[:3]}: {r.stderr[-3000:]}")
    return r.stdout


def install(upstream):
    """The original plugin inside the running reference container."""
    def sh(script):
        return compose("-u", "root", "netbox", "sh", "-c", script)
    subprocess.run(["docker", "compose", "cp", upstream + "/netbox_topology_views", "netbox:/opt/netbox/netbox/"],
                   cwd=REF, check=True, capture_output=True)
    sh("printf 'PLUGINS = [\"netbox_topology_views\"]\\n' > /etc/netbox/config/plugins.py")
    compose("netbox", "/opt/netbox/venv/bin/python", "/opt/netbox/netbox/manage.py", "migrate", "netbox_topology_views")


class Reference:
    """REST of the reference, signed in with a token of its own. The password stays in .env and is not printed."""
    def __init__(self):
        env = dict(line.split("=", 1) for line in open(REF + "/.env").read().splitlines() if "=" in line)
        self.auth = None
        status, made = self.api("POST", "/api/users/tokens/provision/",
                                {"username": "admin", "password": env["ADMIN_PASSWORD"].strip("\"'")})
        if status != 201:
            raise RuntimeError(f"no token from the reference: {status}")
        self.auth = f"Bearer nbt_{made['key']}.{made['token']}" if made.get("version") == 2 else f"Token {made['token']}"

    def api(self, method, path, data=None):
        c = http.client.HTTPConnection("127.0.0.1", PORT, timeout=60)
        headers = {"Content-Type": "application/json", "Accept": "application/json", "Host": "localhost"}
        if self.auth:
            headers["Authorization"] = self.auth
        c.request(method, path, None if data is None else json.dumps(data), headers)
        r = c.getresponse()
        text = r.read().decode()
        try:
            return r.status, json.loads(text)
        except ValueError:
            return r.status, text[:500]


def every(side, path):
    status, data = side.api("GET", path + ("&" if "?" in path else "?") + "limit=1000")
    if status != 200:
        raise RuntimeError(f"{path}: {status} {data}")
    return data["results"]


def add(side, path, data, found):
    """The object with these fields, made when it is not there yet."""
    there = every(side, path + "?" + urllib.parse.urlencode(found))
    if there:
        return there[0]["id"]
    status, made = side.api("POST", path, data)
    if status != 201:
        raise RuntimeError(f"add {path} {data}: {status} {made}")
    return made["id"]


def additions(side):
    """What the demo data lacks or has too little of for a comparison, the same on both sides. Returns what was made."""
    kinds = {}
    for c in every(side, "/api/dcim/cables/"):
        ends = sorted(t["object_type"].split(".")[1] for t in c["a_terminations"] + c["b_terminations"])
        kinds[" - ".join(ends)] = kinds.get(" - ".join(ends), 0) + 1
    devices = every(side, "/api/dcim/devices/")
    cabled = {t["object"]["device"]["id"] for c in every(side, "/api/dcim/cables/")
              for t in c["a_terminations"] + c["b_terminations"] if "device" in t["object"]}
    site = {}
    for d in sorted(devices, key=lambda d: d["id"]):
        if d["id"] in cabled:
            site.setdefault(d["site"]["id"], []).append(d["id"])
    (s1, a), (_, b) = sorted(site.items(), key=lambda x: (-len(x[1]), x[0]))[:2]

    def iface(device, name, kind="ieee802.11ac"):
        return add(side, "/api/dcim/interfaces/", {"device": device, "name": name, "type": kind},
                   {"device_id": device, "name": name})

    def wireless(x, y, ssid):
        add(side, "/api/wireless/wireless-links/", {"interface_a": x, "interface_b": y, "ssid": ssid}, {"ssid": ssid})

    def cable(label, x, y, **more):
        end = lambda e: [{"object_type": e[0], "object_id": e[1]}]
        add(side, "/api/dcim/cables/", {"label": label, "a_terminations": end(x), "b_terminations": end(y), **more},
            {"label": label})

    wireless(iface(a[0], "cmp-wl0"), iface(a[1], "cmp-wl0"), "cmp-inside")
    wireless(iface(a[2], "cmp-wl1"), iface(b[0], "cmp-wl1"), "cmp-between-sites")
    cable("cmp-colour", ("dcim.interface", iface(a[0], "cmp-e0", "1000base-t")),
          ("dcim.interface", iface(a[3], "cmp-e0", "1000base-t")), color="ff0000")
    # a power feed cabled to a device, and a circuit cabled to a device and one to another circuit
    panel = add(side, "/api/dcim/power-panels/", {"site": s1, "name": "cmp-panel"}, {"name": "cmp-panel"})
    feed = add(side, "/api/dcim/power-feeds/", {"power_panel": panel, "name": "cmp-feed"}, {"name": "cmp-feed"})
    add(side, "/api/dcim/power-feeds/", {"power_panel": panel, "name": "cmp-idle"}, {"name": "cmp-idle"})
    inlet = add(side, "/api/dcim/power-ports/", {"device": a[0], "name": "cmp-psu"}, {"device_id": a[0], "name": "cmp-psu"})
    cable("cmp-power", ("dcim.powerfeed", feed), ("dcim.powerport", inlet))
    provider = every(side, "/api/circuits/providers/")[0]["id"]
    ctype = every(side, "/api/circuits/circuit-types/")[0]["id"]
    ends = {}
    for cid, sides in (("cmp-1", "AZ"), ("cmp-2", "A"), ("cmp-3", "A")):
        circuit = add(side, "/api/circuits/circuits/", {"cid": cid, "provider": provider, "type": ctype}, {"cid": cid})
        for x in sides:
            ends[cid + x] = ("circuits.circuittermination", add(
                side, "/api/circuits/circuit-terminations/",
                {"circuit": circuit, "term_side": x, "termination_type": "dcim.site", "termination_id": s1},
                {"circuit_id": circuit, "term_side": x}))
    cable("cmp-wan", ends["cmp-1A"], ("dcim.interface", iface(a[1], "cmp-e1", "1000base-t")))
    cable("cmp-circuits", ends["cmp-1Z"], ends["cmp-2A"])
    return kinds


def filters(side):
    """Name -> the device filter as query pairs; chosen from the data."""
    devices = every(side, "/api/dcim/devices/")
    count = {}
    for d in devices:
        count[d["site"]["id"]] = count.get(d["site"]["id"], 0) + 1
    big = sorted(count, key=lambda s: (-count[s], s))
    feeds = {p["site"]["id"] for p in every(side, "/api/dcim/power-panels/")}
    powered = [s for s in big if s in feeds] or big
    roles = {}
    for d in devices:
        roles[d["role"]["id"]] = roles.get(d["role"]["id"], 0) + 1
    role = sorted(roles, key=lambda r: (-roles[r], r))[0]
    return {
        "biggest site": [("site_id", big[0])],
        "one small site": [("site_id", big[-1])],
        "powered site": [("site_id", powered[0])],
        "some sites": [("site_id", s) for s in sorted({big[0], big[1], powered[0], powered[-1]})],
        "one role": [("role_id", role)],
        "all devices": [("status", "active")],
    }


# Run in the reference's Django shell: the original's own function with the settings its view would read.
SHELL = r'''
import json, sys
from django.http import QueryDict
from dcim.models import Device
from users.models import User
from netbox_topology_views.filters import DeviceFilterSet
from netbox_topology_views.utils import get_query_settings
from netbox_topology_views.views import get_topology_data
user = User.objects.get(username="admin")
for query in json.load(sys.stdin):
    params = QueryDict(query)
    found = DeviceFilterSet(params, Device.objects.restrict(user, "view"))
    assert found.is_valid(), found.errors
    data = get_topology_data(found.qs, user, **get_query_settings(None, found.data)) or {"nodes": [], "edges": []}
    print("MAP " + json.dumps({"nodes": data["nodes"], "edges": data["edges"]}, default=str))
'''


def original(queries):
    out = compose("netbox", "/opt/netbox/venv/bin/python", "/opt/netbox/netbox/manage.py", "shell", "-c", SHELL,
                  stdin=json.dumps(queries))
    maps = [json.loads(line[4:]) for line in out.splitlines() if line.startswith("MAP ")]
    if len(maps) != len(queries):
        raise RuntimeError(f"{len(maps)} maps for {len(queries)} queries")
    return maps


def title(t):
    """(kind, end a, end b) of an edge; an end is (device name, port name)."""
    if isinstance(t, dict):
        return t["kind"], tuple(t["a"]), tuple(t["b"])
    parts = t.split("<br>")
    at = next(i for i, part in enumerate(parts) if part.endswith("between"))
    kind = "Circuit" if t.startswith("Circuit provider:") else parts[at].removesuffix(" between")
    a, b = parts[at + 1], parts[at + 2].rstrip()

    def end(text):
        device, port = text.rsplit(" [", 1)
        return html.unescape(device), html.unescape(port[:-1])
    return kind, end(a), end(b)


def sets(data):
    nodes = {(str(n["id"]), n["name"]) for n in data["nodes"]}
    edges = {}
    for e in data["edges"]:
        kind, a, b = title(e["title"])
        ends = tuple(sorted([(str(e["from"]), *a), (str(e["to"]), *b)]))
        key = (ends, kind, e.get("color"), str(e.get("dashes")))
        edges[key] = edges.get(key, 0) + 1
    # an edge drawn twice is a difference too
    return nodes, {(*k, n) for k, n in edges.items()}


def main():
    p = argparse.ArgumentParser()
    p.add_argument("binary")
    p.add_argument("database", nargs="?", default=ROOT + "/reference/demo.sqlite")
    p.add_argument("--upstream", default=os.path.normpath(ROOT + "/../../upstream/topology-views"))
    args = p.parse_args()
    install(args.upstream)
    reference = Reference()
    with web.Site(args.binary, database=args.database, conf="plugins = netbox_topology_views\n") as ours:
        print("cable ends in the demo data:", additions(reference))
        additions(ours)
        chosen = filters(reference)
        web.same(chosen, filters(ours), "both sides choose the same filters")
        cases = []
        for name, pairs in chosen.items():
            for bits in itertools.product([False, True], repeat=len(TOGGLES)):
                on = [t for t, bit in zip(TOGGLES, bits) if bit]
                query = urllib.parse.urlencode(pairs + [(t, "True") for t in on] + [("node_label_items", "devicename")])
                cases.append((name, on, query))
        theirs = original([c[2] for c in cases])
        found = {}  # (filter, side, "node"/"edge", item) -> the fewest options that show it
        differing = 0
        largest = {}
        for (name, on, query), data in zip(cases, theirs):
            status, mine = ours.api("GET", "/api/plugins/netbox_topology_views/topology/?" + query)
            if status != 200:
                web.same(status, 200, f"{query}: {str(mine)[:300]}")
                continue
            before = len(found)
            same = True
            for what, x, y in zip(("node", "edge"), sets(mine), sets(data)):
                for side, items in (("only ours", x - y), ("only original", y - x)):
                    for item in items:
                        same = False
                        key = (what, side, item)
                        if key not in found or len(on) < len(found[key][1]):
                            found[key] = (name, on, query)
            differing += not same
            size = (len(data["nodes"]), len(data["edges"]))
            largest[name] = max(largest.get(name, (0, 0)), size)
        print(f"{len(cases)} maps compared, {differing} differ; the largest of the original per filter: {largest}")
        for (what, side, item), (name, on, query) in sorted(found.items(), key=lambda x: (len(x[1][1]), str(x[0]))):
            print(f"{what} {side}: {item}\n    {name}: ?{query}")
        web.same(differing, 0, "maps that differ")
    web.done()


if __name__ == "__main__":
    main()
