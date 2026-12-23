"""Rack elevations over HTTP: the REST units and drawing, the rack page, the list of racks, and who may see what. A fresh database, one server."""
import http.client, json, re, os, socket, subprocess, sys, tempfile, time, urllib.parse

binary, failures, checks = sys.argv[1], 0, 0
with socket.socket() as s:
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
host, password = f"127.0.0.1:{port}", "Correct-Horse-1"


def same(got, want, what):
    global failures, checks
    checks += 1
    if got != want:
        failures += 1
        print(f"FAILED {what}\n  got  {got!r}\n  want {want!r}")


class Browser:
    def __init__(self):
        self.cookie = self.csrf = self.text = self.to = ""
        self.head = {}

    def ask(self, method, path, body=None, ctype=None, **headers):
        c = http.client.HTTPConnection("127.0.0.1", port, timeout=20)
        h = {"Host": host, **{k.replace("_", "-"): v for k, v in headers.items()}}
        if self.cookie:
            h["Cookie"] = self.cookie
        if ctype:
            h["Content-Type"] = ctype
        c.request(method, path, body, h)
        r = c.getresponse()
        self.text = r.read().decode(errors="replace")
        self.head = {k.lower(): v for k, v in r.getheaders()}
        self.to = r.getheader("Location") or ""
        if made := r.getheader("Set-Cookie"):
            self.cookie = made.split(";")[0]
        if found := re.search(r'name="csrf" value="([^"]+)', self.text):
            self.csrf = found[1]
        return r.status

    def json(self, method, path, data=None):
        body = json.dumps(data).encode() if data is not None else None
        return self.ask(method, path, body, "application/json", X_CSRFToken=self.csrf)

    def made(self, path, data):
        status = self.json("POST", path, data)
        same(status, 201, f"create {path} {'' if status == 201 else self.text[:300]}")
        return json.loads(self.text) if status == 201 else {"id": 0}

    def sign_in(self, name, secret):
        return self.ask("POST", "/login/", urllib.parse.urlencode({"username": name, "password": secret, "next": "/"}).encode(), "application/x-www-form-urlencoded")


with tempfile.TemporaryDirectory() as folder:
    db = folder + "/test.sqlite"
    subprocess.run([binary, "init", db], check=True, stdout=subprocess.DEVNULL, env={**os.environ, "NBX_ADMIN_PASSWORD": password})
    server = subprocess.Popen([binary, "serve", db, str(port)], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    try:
        for _ in range(200):
            try:
                socket.create_connection(("127.0.0.1", port), 0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        b = Browser()
        same(b.sign_in("admin", password), 303, "sign in")
        b.ask("GET", "/dcim/sites/")
        site = b.made("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})["id"]
        maker = b.made("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})["id"]
        role = b.made("/api/dcim/device-roles/", {"name": "Core", "slug": "core", "color": "2563eb"})["id"]
        half2 = b.made("/api/dcim/device-types/", {"manufacturer": maker, "model": "Half2", "slug": "half2", "u_height": 2, "is_full_depth": False})["id"]
        half1 = b.made("/api/dcim/device-types/", {"manufacturer": maker, "model": "Half1", "slug": "half1", "u_height": 1, "is_full_depth": False})["id"]
        full1 = b.made("/api/dcim/device-types/", {"manufacturer": maker, "model": "Full1", "slug": "full1", "u_height": 1, "is_full_depth": True})["id"]
        r1 = b.made("/api/dcim/racks/", {"name": "R1", "site": site, "u_height": 6})["id"]
        r2 = b.made("/api/dcim/racks/", {"name": "R2", "site": site, "u_height": 4, "desc_units": True})["id"]
        core = b.made("/api/dcim/devices/", {"name": "core", "device_type": half2, "role": role, "site": site, "rack": r1, "position": 2, "face": "front"})["id"]
        half = b.made("/api/dcim/devices/", {"name": "rear-half", "device_type": half1, "role": role, "site": site, "rack": r1, "position": 4, "face": "rear"})["id"]
        full = b.made("/api/dcim/devices/", {"name": "rear-full", "device_type": full1, "role": role, "site": site, "rack": r1, "position": 5, "face": "rear"})["id"]
        b.made("/api/dcim/devices/", {"name": "loose", "device_type": half1, "role": role, "site": site, "rack": r1})
        users = json.loads(b.ask("GET", "/api/users/users/") and b.text)["results"]
        admin = next(u["id"] for u in users if u["username"] == "admin")
        b.made("/api/dcim/rack-reservations/", {"rack": r1, "units": [6], "user": admin, "description": "Lab"})

        # REST: units from the top down, devices in their units, faces, expansion, filters and paging.
        base = f"/api/dcim/racks/{r1}/elevation/"
        same(b.ask("GET", base), 200, "the elevation of a rack")
        same(b.head.get("content-type", "").startswith("application/json"), True, "as JSON")
        data = json.loads(b.text)
        same((data["count"], data["results"][0]["name"], data["results"][-1]["name"]), (12, "U6.5", "U1"), "units in halves, top first")
        by_name = {u["name"]: u for u in data["results"]}
        same((by_name["U2"]["device"]["id"], by_name["U3"]["device"]["id"]), (core, core), "a two-unit device fills both units")
        same((by_name["U2"]["occupied"], by_name["U1"]["occupied"], by_name["U1"]["device"]), (True, False, None), "empty units are not occupied")
        same(by_name["U2"]["face"], {"value": "front", "label": "Front"}, "the face as NetBox names it")
        same(by_name["U2"]["description"], "core", "described by the device's name")
        same(by_name["U5"]["device"]["id"], full, "a full-depth rear device is on the front face too")
        same(by_name["U4"]["device"], None, "a half-depth rear device is not on the front face")
        same(b.ask("GET", base + "?face=rear") and json.loads(b.text)["results"][0]["name"], "U6.5", "the rear face")
        rear = {u["name"]: u for u in json.loads(b.text)["results"]}
        same((rear["U4"]["device"]["id"], rear["U5"]["device"]["id"], rear["U2"]["device"]), (half, full, None), "rear: half and full depth devices, not the front one")
        collapsed = {u["name"]: u for u in json.loads(b.ask("GET", base + "?expand_devices=false") and b.text)["results"]}
        same((collapsed["U2"]["device"]["id"], collapsed["U3"]["device"]), (core, None), "unexpanded: only the lowest unit names the device")
        same({u["name"]: u for u in json.loads(b.ask("GET", base + f"?exclude={core}") and b.text)["results"]}["U3"]["occupied"], False, "exclude leaves the device out")
        same([u["name"] for u in json.loads(b.ask("GET", base + "?q=u3") and b.text)["results"]], ["U3.5", "U3"], "q finds units by name, halves too")
        page = json.loads(b.ask("GET", base + "?limit=2&offset=1") and b.text)
        same((page["count"], [u["name"] for u in page["results"]]), (12, ["U6", "U5.5"]), "paged")
        same(b.ask("GET", base + "?face=up"), 400, "a face that does not exist")
        same("face" in json.loads(b.text), True, "is named in the error")
        same(b.ask("GET", base + "?unit_height=abc"), 400, "a number that is not one")
        same(b.ask("GET", f"/api/dcim/racks/{r2}/elevation/") and json.loads(b.text)["results"][0]["name"], "U1", "descending racks start at the first unit")
        same(b.ask("GET", base + "?render=svg") and (b.head["content-type"], "<svg" in b.text, "rear-half" in b.text or "core" in b.text), ("image/svg+xml", True, True), "as an SVG drawing")
        same("Reserved: Lab" in b.text, True, "reservations are in the drawing")
        same(b.ask("GET", base + "?render=svg&face=rear") and "rear-half" in b.text, True, "the rear face drawing")
        same(b.ask("GET", base + "?render=nope"), 400, "an unknown renderer")
        same(b.ask("POST", base, {}, X_CSRFToken=b.csrf), 405, "only reading")

        # The rack page: both faces, the reservation, the empty units that add a device, the devices without a position.
        same(b.ask("GET", f"/dcim/racks/{r1}/"), 200, "the rack page")
        same(b.text.count('class="rack"') >= 2 and "Front" in b.text and "Rear" in b.text, True, "front and rear drawings")
        same(f"/dcim/devices/add/?site={site}&amp;location=&amp;rack={r1}&amp;face=front&amp;position=1" in b.text or f"/dcim/devices/add/?site={site}&location=&rack={r1}&face=front&position=1" in b.text, True, "an empty unit adds a device there")
        same(any(f"rack={r1}&amp;face={f}&amp;position={u}" in b.text for f, u in (("front", 2), ("front", 3), ("front", 5), ("rear", 4), ("rear", 5))), False, "a unit a device takes has no add link")
        same("loose" in b.text, True, "devices without a position are listed")
        same(b.ask("GET", "/dcim/rack-elevations/"), 200, "the list of rack elevations")
        same("R1" in b.text and "R2" in b.text, True, "every rack")
        same('href="/dcim/rack-elevations/"' in b.text, True, "linked from the navigation")
        same(b.ask("GET", "/dcim/rack-elevations/?face=rear"), 200, "the rear of all racks")
        same(b.ask("GET", "/dcim/rack-elevations/?face=both"), 200, "both faces")
        same(b.ask("GET", "/dcim/rack-elevations/?sort=-name"), 200, "sorted")
        plain = b.text.replace(b.csrf, "")  # which may contain "R1"
        same(plain.index("R2") < plain.index("R1"), True, "sorted by name, descending")
        same(b.ask("GET", f"/dcim/rack-elevations/?site_id={site}"), 200, "filter by site")
        same("R1" in b.text, True, "the site's racks are listed")
        empty = b.made("/api/dcim/sites/", {"name": "Empty", "slug": "empty"})["id"]
        same(b.ask("GET", f"/dcim/rack-elevations/?site_id={empty}"), 200, "a site with no racks")
        same("R1" in b.text.replace(b.csrf, ""), False, "lists none of them")

        # Who may see: a user without rack permission sees no elevation.
        dana = b.made("/api/users/users/", {"username": "dana", "password": "Correct-Horse-2"})["id"]
        nobody = Browser()
        nobody.sign_in("dana", "Correct-Horse-2")
        same(nobody.ask("GET", base), 403, "REST: no permission to see racks")
        same(nobody.ask("GET", f"/dcim/racks/{r1}/"), 404, "page: a rack one may not see is not found")
        same(nobody.ask("GET", "/dcim/rack-elevations/"), 403, "list: no permission to see racks")
        b.made("/api/users/permissions/", {"name": "racks", "object_types": ["dcim.rack"], "actions": ["view"], "users": [dana], "constraints": {"name": "R2"}})
        nobody.ask("GET", "/")
        same(nobody.ask("GET", f"/api/dcim/racks/{r1}/elevation/"), 404, "a rack that is not visible is not found")
        same(nobody.ask("GET", f"/api/dcim/racks/{r2}/elevation/"), 200, "a visible one is shown")
        same("R1" in nobody.text, False, "the list shows only what is visible")
        same((nobody.ask("GET", "/dcim/rack-elevations/"), "R1" in nobody.text.replace(nobody.csrf, "")), (200, False), "the list is filtered")
        same(server.poll(), None, "the server is still running")
    finally:
        server.terminate()
        log = server.communicate()[1]
    same(log, "", "nothing in the server's log")
print(f"{checks} checks, {failures} failed")
sys.exit(failures > 0)
