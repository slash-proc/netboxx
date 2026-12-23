"""Attacks by the review helper, over HTTP: bulk create under a constraint, then the other areas."""
import http.client, json, re, sys, urllib.parse, web
from web import same, yes


def _post_no_csrf(client, path, body, port=None):
    """A POST without the token; signed in as the client's cookie, or signed out."""
    c = http.client.HTTPConnection("127.0.0.1", client.port if client else port, timeout=30)
    c.request("POST", path, body, {"Content-Type": "application/x-www-form-urlencoded", "Cookie": client.cookie if client else ""})
    return c.getresponse().status
from web import same, yes

with web.Site(sys.argv[1]) as s:
    # bob may add VLANs only when their name starts with "ok"
    bob = s.user("bob", [("view", ["ipam.vlan"]), ("add", ["ipam.vlan"], {"name__startswith": "ok"})])

    status, text = bob.post("/ipam/vlans/bulk-add/", {"pattern": "300-301", "name": "bad{vid}"})
    yes(status != 303, f"a bulk create outside the constraint is refused ({status})")
    yes(not [x for x in s.api("GET", "/api/ipam/vlans/?vid=300")[1]["results"]], "no VLAN 300 was left behind")

    same(bob.post("/ipam/vlans/bulk-add/", {"pattern": "310-311", "name": "ok{vid}"})[0], 303, "a bulk create inside the constraint")
    names = sorted(x["name"] for x in s.api("GET", "/api/ipam/vlans/")[1]["results"] if x["vid"] in (310, 311))
    same(names, ["ok310", "ok311"], "both VLANs made")

    # all-or-none: the last value is refused, so the first is not kept
    status, text = s.post("/ipam/vlans/bulk-add/", {"pattern": "320,321,5000", "name": "x{vid}"})
    yes(status != 303, "a pattern with a bad value is refused")
    yes(not s.api("GET", "/api/ipam/vlans/?vid=320")[1]["results"], "a refused bulk create keeps nothing")

    # clusters: a user may add only the devices they can change, and bad input is a refusal, not a failure
    rome = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    oslo = s.add("/api/dcim/sites/", {"name": "Oslo", "slug": "oslo"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    kind = s.add("/api/dcim/device-types/", {"model": "T1", "slug": "t1", "manufacturer": maker})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    ctype = s.add("/api/virtualization/cluster-types/", {"name": "VM", "slug": "vm"})
    cluster = s.add("/api/virtualization/clusters/", {"name": "Hub", "type": ctype})
    near = s.add("/api/dcim/devices/", {"name": "near", "site": rome, "role": role, "device_type": kind})
    far = s.add("/api/dcim/devices/", {"name": "far", "site": oslo, "role": role, "device_type": kind})
    carl = s.user("carl", [("view", ["dcim.device", "virtualization.cluster"]), ("change", ["dcim.device"], {"site__slug": "rome"}), ("change", ["virtualization.cluster"])])
    yes(near in [x["id"] for x in s.api("GET", "/api/dcim/devices/")[1]["results"]], "admin sees the devices")
    yes(carl.post(f"/virtualization/clusters/{cluster}/devices/add/", {"devices": str(far)})[0] != 303, "a device the user may not change is refused")
    same(s.api("GET", f"/api/dcim/devices/{far}/")[1].get("cluster"), None, "and it is not in the cluster")
    same(carl.post(f"/virtualization/clusters/{cluster}/devices/add/", {"devices": "abc"})[0], 400, "a text id is a refusal, not a failure")
    same(carl.post(f"/virtualization/clusters/{cluster}/devices/add/", {"devices": str(near)})[0], 303, "a device the user may change is added")

    # ids too long for a number: a refusal, not a server error (the same in every list of selected rows)
    big = "99999999999999999999999"
    yes(s.post("/dcim/sites/delete/", {"pk": [big], "confirm": "1"})[0] in (400, 409), "a huge id in a delete of sites")
    same(s.post("/extras/bookmarks/delete/", {"pk": [big]})[0], 303, "a huge id in the bookmarks of the user")
    yes(s.post("/core/config-revisions/delete/", {"pk": [big]})[0] == 303, "a huge id in the config revisions")
    # connections: the far end of a cable is a hidden device and port for bob, so its names must not show anywhere
    end = lambda kind_, i: [{"object_type": kind_, "object_id": i}]
    sw = s.add("/api/dcim/devices/", {"name": "sw1", "site": rome, "role": role, "device_type": kind})
    far = s.add("/api/dcim/devices/", {"name": "faroslo", "site": oslo, "role": role, "device_type": kind})
    fport = s.add("/api/dcim/interfaces/", {"device": far, "name": "oslo-port", "type": "1000base-t"})
    lport = s.add("/api/dcim/interfaces/", {"device": sw, "name": "lan-port", "type": "1000base-t"})
    s.add("/api/dcim/cables/", {"a_terminations": end("dcim.interface", lport), "b_terminations": end("dcim.interface", fport)})
    bea = s.user("bea", [("view", ["dcim.interface"], {"device__site__slug": "rome"}), ("view", ["dcim.device"], {"site__slug": "rome"})])
    yes("oslo-port" in s.page("/dcim/interface-connections/")[1], "admin sees the far end")
    text = bea.page("/dcim/interface-connections/")[1]
    yes("lan-port" in text, "bea sees her own end")
    yes("oslo-port" not in text and "faroslo" not in text, "a far end bea may not see is shown as #id")
    yes("oslo-port" not in bea.page("/dcim/interface-connections/?export")[1] and "faroslo" not in bea.page("/dcim/interface-connections/?export")[1], "not in the CSV")
    yes("lan-port" not in bea.page("/dcim/interface-connections/?q=faroslo")[1], "search does not find by a hidden device name")
    yes("lan-port" not in bea.page("/dcim/interface-connections/?q=oslo-port")[1], "search does not find by a hidden port name")
    yes("faroslo" not in bea.page(f"/dcim/interface-connections/?device={far}")[1], "a filter by a hidden device does not show its name")
    yes("faroslo" not in bea.page("/dcim/interface-connections/?panel=filters")[1], "the filter panel does not show it")
    # the non-racked devices of a rack, and the site names in the candidates of a cluster
    rk = s.add("/api/dcim/racks/", {"name": "rk-rome", "site": rome})
    same(s.api("PATCH", f"/api/dcim/devices/{sw}/", {"rack": rk})[0], 200, "the switch goes into a rack, without a position")
    bo = s.user("bo", [("view", ["dcim.device", "dcim.rack"], {"site__slug": "rome"}), ("view", ["dcim.interface"], {"device__site__slug": "rome"})])
    text = bo.page(f"/dcim/racks/{rk}/nonracked-devices/")[1]
    yes("sw1" in text, "bo sees the switch")
    yes("faroslo" not in text and "oslo-port" not in text, "the far end of its cable is not named in Connected to")
    yes("(Rome)" in s.page(f"/virtualization/clusters/{cluster}/devices/add/")[1], "admin sees the site of a candidate")
    yes("(Rome)" not in carl.page(f"/virtualization/clusters/{cluster}/devices/add/")[1], "carl, who may not see the site, does not see its name")
    # the Markdown preview: escaped, the same for a signed-out person, and refused without the token
    hostile = "<script>alert(1)</script> [x](javascript:alert(1)) <img src=x onerror=alert(1)>"
    anon = http.client.HTTPConnection("127.0.0.1", s.port, timeout=30)
    anon.request("POST", "/render/markdown/", urllib.parse.urlencode({"text": hostile}), {"Content-Type": "application/x-www-form-urlencoded"})
    r = anon.getresponse()
    yes(r.status in (302, 303, 401, 403) and b"alert" not in r.read(), f"a signed-out person gets no preview ({r.status})")
    body = s.post("/render/markdown/", {"text": hostile})[1]
    yes("<script" not in body and "<img" not in body and "javascript:" not in body, "the preview escapes the markup and drops the javascript link")
    noauth = http.client.HTTPConnection("127.0.0.1", s.port, timeout=30)
    noauth.request("POST", "/render/markdown/", urllib.parse.urlencode({"text": hostile}), {"Content-Type": "application/x-www-form-urlencoded", "Cookie": s.cookie})
    yes(noauth.getresponse().status in (400, 403), "a preview without the token is refused")

    # 2. Sync of selected config templates, export templates, config contexts and profiles: only rows the person may sync, and only with the right
    import pathlib, tempfile, time
    with tempfile.TemporaryDirectory() as folder:
        top = pathlib.Path(folder)
        (top / "ok.txt").write_text("ok: one\n"), (top / "no.txt").write_text("no: one\n")
        source = s.add("/api/core/data-sources/", {"name": "src", "type": "local", "source_url": "file://" + folder})
        s.api("POST", f"/api/core/data-sources/{source}/sync/")
        for _ in range(150):
            if s.api("GET", f"/api/core/data-sources/{source}/")[1]["status"]["value"] not in ("queued", "syncing"): break
            time.sleep(0.1)
        files = {f["path"]: f["id"] for f in s.api("GET", f"/api/core/data-files/?source_id={source}")[1]["results"]}
        kinds = [("extras.configtemplate", "config-templates", {}), ("extras.exporttemplate", "export-templates", {"object_types": ["dcim.site"]}), ("extras.configcontext", "config-contexts", {"data": {}}), ("extras.configcontextprofile", "config-context-profiles", {"schema": {}})]
        objects = {}
        for key, path, extra in kinds:
            for name, file in (("ok-a", "ok.txt"), ("no-a", "no.txt")):
                objects[(key, name)] = s.add(f"/api/extras/{path}/", {"name": name, "data_file": files[file], **extra})
        (top / "ok.txt").write_text("ok: two\n"), (top / "no.txt").write_text("no: two\n")
        s.api("POST", f"/api/core/data-sources/{source}/sync/")
        for _ in range(150):
            if s.api("GET", f"/api/core/data-sources/{source}/")[1]["status"]["value"] not in ("queued", "syncing"): break
            time.sleep(0.1)
        keys = [k for k, _, _ in kinds]
        ann = s.user("ann", [("view", keys, {"name__startswith": "ok"}), ("sync", keys, {"name__startswith": "ok"})])
        for key, path, extra in kinds:
            list_path = f"/extras/{path}/"
            ok, no = objects[(key, "ok-a")], objects[(key, "no-a")]
            status = ann.post(list_path + "sync/", {"pk": [str(ok), str(no)]})[0]
            text = lambda i: str(s.api("GET", f"/api/extras/{path}/{i}/")[1])
            yes("two" in text(ok), f"{key}: a row the person may sync takes the new content")
            yes("one" in text(no) and "two" not in text(no), f"{key}: a row outside the constraint is left as it was")
            yes(ann.post(list_path + "sync/", {"pk": [str(no)]})[0] != 500, f"{key}: a single outside row is no server error")
        yes("one" in str(s.api("GET", "/api/extras/config-templates/" + str(objects[("extras.configtemplate", "no-a")]) + "/")[1]), "the outside template keeps its content")
        viewer = s.user("eve", [("view", keys, {"name__startswith": "ok"})])
        same(viewer.post("/extras/config-templates/sync/", {"pk": [str(objects[("extras.configtemplate", "ok-a")])]})[0], 403, "without the sync right it is refused")
        dana = s.user("dana", [("view", keys, {"name__startswith": "ok"}), ("delete", keys, {"name__startswith": "ok"})])
        for key, path, extra in kinds:
            ok, no = objects[(key, "ok-a")], objects[(key, "no-a")]
            dana.post(f"/extras/{path}/delete/", {"pk": [str(ok), str(no)], "confirm": "1"})
            yes(s.api("GET", f"/api/extras/{path}/{no}/")[0] == 200, f"{key}: a delete with a row outside the constraint removes nothing")
            yes(s.api("GET", f"/api/extras/{path}/{ok}/")[0] == 200, f"{key}: and the row inside is kept with it")
            dana.post(f"/extras/{path}/delete/", {"pk": [str(ok)], "confirm": "1"})
            same(s.api("GET", f"/api/extras/{path}/{ok}/")[0], 404, f"{key}: a row inside the constraint is deleted")
        same(viewer.post("/extras/config-templates/delete/", {"pk": [str(objects[("extras.configtemplate", "no-a")])], "confirm": "1"})[0], 403, "without the delete right it is refused")
        ok_row = str(objects[("extras.configtemplate", "ok-a")])
        same(_post_no_csrf(ann, "/extras/config-templates/sync/", "pk=" + ok_row), 403, "without the csrf token it is refused")
        same(_post_no_csrf(None, "/extras/config-templates/sync/", "pk=" + ok_row, s.port), 303, "signed out, it goes to the sign-in")

    # 3. Quick add: a right with a constraint, names with HTML (dialog and JSON answer), signed out, no csrf token
    cy = s.user("cy", [("add", ["dcim.region"], {"name__startswith": "ok"}), ("view", ["dcim.region"])])
    quick = {"quick": "1", "slug": "x-slug"}
    same(cy.ask("POST", "/dcim/regions/add/", form={**quick, "name": "Nord"}, headers={"Accept": "application/json"})[0] in (400, 403), True, "a name outside the constraint is refused")
    same(s.api("GET", "/api/dcim/regions/?slug=x-slug")[1]["count"], 0, "and nothing is saved")
    status, text = cy.ask("POST", "/dcim/regions/add/", form={**quick, "name": "ok-<b>north</b>", "slug": "ok-north"}, headers={"Accept": "application/json"})
    same((status, json.loads(text).get("text") if status == 200 else None), (200, "ok-<b>north</b>"), "a name inside the constraint is saved, and the answer carries it as text")
    status, text = s.ask("POST", "/dcim/regions/add/", form={"quick": "1", "name": "<img src=x onerror=alert(1)>", "slug": ""}, headers={"Accept": "application/json"})
    yes(status == 400 and "<img" not in text and "&lt;img" in text, "a name with HTML is not shown raw in the dialog's messages")
    yes(text.count("<img") == 0, "and not in the form again")
    def post_raw(cookie, body):
        c = http.client.HTTPConnection("127.0.0.1", s.port, timeout=30)
        c.request("POST", "/dcim/regions/add/", urllib.parse.urlencode(body), {"Content-Type": "application/x-www-form-urlencoded", "Cookie": cookie, "Accept": "application/json"})
        r = c.getresponse()
        return r.status, r.read().decode("utf-8", "replace")
    same(post_raw(s.cookie, {**quick, "name": "ok-nocsrf", "slug": "ok-nocsrf"})[0], 403, "quick add without a csrf token is refused")
    status, text = post_raw("", {**quick, "name": "ok-out", "slug": "ok-out", "csrf": ""})
    yes(status in (303, 401, 403) and "ok-out" not in text, "signed out, nothing is saved")
    same(s.api("GET", "/api/dcim/regions/?slug=ok-out")[1]["count"], 0, "and no region is there")
    same(s.api("GET", "/api/dcim/regions/?slug=ok-nocsrf")[1]["count"], 0, "and none without the token")
    # counts: a child count is a filter on the list, so a person with a constraint sees only the children he may see
    rir = s.add("/api/ipam/rirs/", {"name": "Count RIR", "slug": "count-rir"})
    s.add("/api/ipam/aggregates/", {"prefix": "10.20.0.0/16", "rir": rir})
    s.add("/api/ipam/prefixes/", {"prefix": "10.20.1.0/24", "status": "active"})
    s.add("/api/ipam/prefixes/", {"prefix": "10.20.2.0/24", "status": "reserved"})
    cnt = s.user("cnt", [("view", ["ipam.aggregate"]), ("view", ["ipam.prefix"], {"status": "active"})])
    for who, c, want in (("admin", s, "2"), ("cnt", cnt, "1")):
        c.post("/ipam/aggregates/columns/", {"column": ["prefix", "child_count"]})
        m = re.search(r"10\.20\.0\.0/16.*?</td>\s*<td[^>]*>(.*?)</td>", c.page("/ipam/aggregates/?per_page=50")[1], re.S)
        same(re.sub(r"<[^>]+>", "", m[1]).strip() if m else None, want, f"{who}: the child count of 10.20.0.0/16 counts what the person may see")
web.done()
