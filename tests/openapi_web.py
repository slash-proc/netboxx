"""The description of the API: complete, consistent, and true for what the API answers."""
import json, sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    status, d = s.api("GET", "/api/schema/?format=json")
    same((status, d["openapi"]), (200, "3.0.3"), "as JSON")
    status, text = s.ask("GET", "/api/schema/")
    yes(status == 200 and text.startswith("openapi:") and "/api/dcim/sites/{id}/:" in text, "as YAML")
    schemas, missing, ids = d["components"]["schemas"], set(), []

    def refs(x):
        if isinstance(x, dict):
            if "$ref" in x and x["$ref"].split("/")[-1] not in schemas:
                missing.add(x["$ref"])
            list(map(refs, x.values()))
        elif isinstance(x, list):
            list(map(refs, x))
    refs(d)
    same(missing, set(), "every reference leads somewhere")
    for path, item in d["paths"].items():
        ids += [op["operationId"] for op in item.values() if isinstance(op, dict)]
    same(len(ids), len(set(ids)), "operations have names of their own")
    lists = [p for p, item in d["paths"].items() if "{" not in p and "get" in item]
    same([p for p in lists if s.ask("GET", p + "?limit=1")[0] != 200], [], "every list described exists")
    apps = [a for a in s.api("GET", "/api/")[1] if a not in ("status", "plugins")]
    known = {"/api/dcim/connected-device/", "/api/core/background-queues/", "/api/core/background-tasks/", "/api/core/background-workers/"}
    same([f"/api/{a}/{n}/" for a in apps for n in s.api("GET", f"/api/{a}/")[1] if f"/api/{a}/{n}/" not in lists and f"/api/{a}/{n}/" not in known], [], "every list that exists is described")

    site = s.add("/api/dcim/sites/", {"name": "A", "slug": "a", "tags": []})
    maker = s.add("/api/dcim/manufacturers/", {"name": "M", "slug": "m"})
    kind = s.add("/api/dcim/device-types/", {"manufacturer": maker, "model": "T", "slug": "t"})
    role = s.add("/api/dcim/device-roles/", {"name": "R", "slug": "r"})
    device = s.add("/api/dcim/devices/", {"name": "d", "site": site, "role": role, "device_type": kind})
    for path, name, id in (("/api/dcim/sites/", "Site", site), ("/api/dcim/devices/", "Device", device), ("/api/dcim/device-types/", "DeviceType", kind), ("/api/users/users/", "User", 1)):
        same(sorted(s.api("GET", f"{path}{id}/")[1]), sorted(schemas[name]["properties"]), f"{name}: the fields described are those answered")
    same(sorted(schemas["SiteRequest"]["required"]), ["name", "slug"], "what a site needs")
    yes("password" in schemas["UserRequest"]["properties"] and "password" not in schemas["User"]["properties"], "passwords only go in")
    same((s.page("/api/docs/")[0], s.headers["location"]), (302, "/core/api/"), "the usual address leads to the page")
    status, html = s.page("/core/api/")
    yes(status == 200 and "/api/ipam/prefixes/" in html, "the page")
    status, html = s.page("/core/api/?type=dcim.site")
    yes(status == 200 and "time_zone" in html and "decommissioning" in html, "one type")
    same(s.page("/core/api/?type=nothing")[0], 404, "an unknown one")

    # Routes with a handler of their own: the description names the methods that are answered, and no others
    methods = ["get", "post", "put", "patch", "delete"]
    special = {p: item for p, item in d["paths"].items() if p.startswith(("/api/extras/scripts/", "/api/extras/script-modules/"))}
    same(sorted(special), ["/api/extras/scripts/", "/api/extras/scripts/upload/", "/api/extras/scripts/upload/{id}/", "/api/extras/scripts/{id}/"], "the routes of scripts and their modules")
    same(s.api("GET", "/api/extras/script-modules/")[0], 404, "there is no other route for modules")
    for path, item in special.items():
        real, said = path.replace("{id}", "1"), [m for m in methods if m in item]
        answered, allow = [], None
        for m in methods:
            status = s.ask(m.upper(), real, body=None if m == "get" else "{}", headers={"Content-Type": "application/json"})[0]
            if status != 405:
                answered.append(m)
            else:
                allow = s.headers.get("allow")
        same(answered, said, f"{path}: the methods described are those answered")
        status = s.ask("OPTIONS", real)[0]
        want = ", ".join(x for m in said for x in ([m.upper(), "HEAD"] if m == "get" else [m.upper()])) + ", OPTIONS"
        same((status, s.headers.get("allow"), allow), (200, want, want), f"{path}: OPTIONS and a refusal say the same")

    # OPTIONS: what a client may write, and which values it may choose
    status, d = s.api("OPTIONS", "/api/dcim/sites/")
    same((status, sorted(d["actions"])), (200, ["POST", "PUT"]), "an administrator may add and change")
    yes({"value": "active", "display_name": "Active"} in d["actions"]["POST"]["status"]["choices"], "the values of a status")
    same((d["actions"]["POST"]["name"]["required"], d["actions"]["POST"]["name"]["max_length"], d["actions"]["POST"]["id"]["read_only"]), (True, 100, True), "limits of fields")
    yes("dcim.interface" in [x["value"] for x in s.api("OPTIONS", "/api/ipam/fhrp-group-assignments/")[1]["actions"]["POST"]["interface_type"].get("choices", [])], "types of objects")
    same(sorted(s.api("OPTIONS", f"/api/dcim/sites/{site}/")[1]["actions"]), ["PUT"], "one object can only be changed")
    seer = s.user("seer", [("view", ["dcim.site"])])
    status, d = seer.api("OPTIONS", "/api/dcim/sites/")
    same((status, "actions" in d), (200, False), "someone who may only look is offered nothing to write")
    same(s.api("OPTIONS", "/api/dcim/nothing/")[0] in (404, 405), True, "an unknown path")
    s.cookie = ""
    same([s.ask(m, p)[0] for m, p in (("OPTIONS", "/api/dcim/sites/"), ("GET", "/api/schema/"))], [403, 403], "nothing for people who are not signed in")
web.done()
