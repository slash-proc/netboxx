"""Lists offer every column of their type: for each type with a list, its columns page offers all of them, and with all of
them switched on the list answers 200 with no empty heading. Five sites show values that the API gives too.

Usage: columns_web.py BINARY (run by the test runner)"""
import json, os, re, sys
import web
from web import same, yes

spec = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "spec", "connections.json")
# Config revisions: a settings page of ours (server.cpp), not a table with a columns page.
paths = sorted({m["list_path"] for m in json.load(open(spec))["models"].values() if m.get("list_path") and m.get("table")} - {"/core/config-revisions/"})

# Columns still without logic: each one is work left (count and list are printed). Shrinks as logic is built.
NAMED = set()

demo = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "reference", "demo.sqlite")  # rows of every type: a cell is only made per row

with web.Site(sys.argv[1], database=demo) as s:
    made = [s.api("POST", "/api/dcim/sites/", {"name": f"Col {i}", "slug": f"col-{i}", "description": f"Described {i}"}) for i in range(5)]
    same([m[0] for m in made], [201] * 5, "five sites are made")
    empty, nologic = [], set()
    for path in paths:
        status, page = s.page(path + "columns/")
        same(status, 200, f"columns page of {path}")
        names = [re.search(r'value="([^"]+)"', tag)[1] for tag in re.findall(r'<input[^>]*name="column"[^>]*>', page)]
        if not names:
            empty.append(path)
            continue
        status, _ = s.post(path + "columns/", {"column": names})
        same(status in (200, 302, 303), True, f"columns chosen for {path}")
        status, text = s.page(path + "?per_page=50")
        same(status, 200, f"list of {path} with all its columns")
        same(re.findall(r'<th[^>]*>\s*</th>', text), [], f"no empty heading in {path}")
        nologic.update(f"{path.strip('/')}.{c}" for c in re.findall(r'data-col="([^"]+)"', text))
    same(empty, [], "every type with a list offers columns")
    print("without logic:", len(nologic), " ".join(sorted(nologic)))
    same(sorted(nologic - NAMED), [], "every column without logic is a named exception")
    text = s.page("/dcim/sites/?per_page=50")[1]
    for r in s.api("GET", "/api/dcim/sites/?limit=5")[1]["results"]:
        yes(r["name"] in text and r["description"] in text, f"site {r['name']} shows its name and description")
    # kind b: the reverse of the generic relations, made through the API (the demo has no VPN objects)
    iface = s.api("GET", "/api/dcim/interfaces/?limit=1")[1]["results"][0]["id"]
    l2 = s.api("POST", "/api/vpn/l2vpns/", {"name": "Col L2", "slug": "col-l2", "type": "vxlan", "identifier": 900})
    same(l2[0], 201, "an L2VPN is made")
    same(s.api("POST", "/api/vpn/l2vpn-terminations/", {"l2vpn": l2[1]["id"], "assigned_object_type": "dcim.interface", "assigned_object_id": iface})[0], 201, "its termination on an interface is made")
    tun = s.api("POST", "/api/vpn/tunnels/", {"name": "Col tunnel", "status": "active", "encapsulation": "gre"})
    same(tun[0], 201, "a tunnel is made")
    same(s.api("POST", "/api/vpn/tunnel-terminations/", {"tunnel": tun[1]["id"], "role": "peer", "termination_type": "dcim.interface", "termination_id": iface})[0], 201, "its termination on the interface is made")
    offered = [re.search(r'value="([^"]+)"', tag)[1] for tag in re.findall(r'<input[^>]*name="column"[^>]*>', s.page("/dcim/interfaces/columns/")[1])]
    same(s.post("/dcim/interfaces/columns/", {"column": ["name"] + [n for n in offered if n == "l2vpn"]})[0] in (200, 302, 303), True, "the interface columns are chosen")
    yes("Col L2" in s.page(f"/dcim/interfaces/?id={iface}")[1], "the interface list shows the L2VPN of its termination")
    yes("Col tunnel" in s.page("/vpn/tunnel-terminations/?per_page=50")[1], "the tunnel termination list shows its tunnel")
    same(s.post("/dcim/interfaces/columns/", {"column": ["name"] + [n for n in offered if n == "tunnel"]})[0] in (200, 302, 303), True, "the tunnel column is chosen")
    yes("Col tunnel" in s.page(f"/dcim/interfaces/?id={iface}")[1], "the interface list shows its tunnel")
web.done()
