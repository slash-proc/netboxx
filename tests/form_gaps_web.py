"""Forms: content written here or taken from a data file, bay types in bulk edit, filter fields of journal entries, notification groups
and VPN policies, and the right to run scripts given with the permission form.

Usage: form_gaps_web.py BINARY (run by the test runner)"""
import pathlib, sys, tempfile, time
import web
from web import same, yes

SCRIPT = b"""from extras.scripts import Script


class Hello(Script):
    def run(self, data, commit):
        return "hello"
"""

with web.Site(sys.argv[1], conf="scripts = on\n") as s, tempfile.TemporaryDirectory() as folder:
    # Own content or a data file: one of them is needed.
    (pathlib.Path(folder) / "a.txt").write_text("ntp: one\n")
    source = s.add("/api/core/data-sources/", {"name": "src", "type": "local", "source_url": "file://" + folder})
    s.api("POST", f"/api/core/data-sources/{source}/sync/")
    for _ in range(150):
        if s.api("GET", f"/api/core/data-sources/{source}/")[1]["status"]["value"] not in ("queued", "syncing"): break
        time.sleep(0.1)
    file = s.api("GET", f"/api/core/data-files/?source_id={source}")[1]["results"][0]["id"]
    for path, field, extra, want in (("config-contexts", "data", {"weight": "1000", "is_active": "on"}, {"ntp": "one"}), ("config-templates", "template_code", {}, "ntp: one\n"),
                                     ("export-templates", "template_code", {"object_types": ["dcim.site"]}, "ntp: one\n")):
        page = s.post(f"/extras/{path}/add/", {"name": "none", field: "", **extra})
        yes(page[0] != 303 and s.api("GET", f"/api/extras/{path}/")[1]["count"] == 0, f"{path}: neither content nor file is refused")
        same(s.post(f"/extras/{path}/add/", {"name": "file", field: "", "data_source": str(source), "data_file": str(file), **extra})[0], 303, f"{path}: a data file is enough")
        same(s.api("GET", f"/api/extras/{path}/")[1]["results"][0][field], want, f"{path}: its content is there")

    # Bay types added and removed for many module types.
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    bay = [s.add("/api/dcim/module-bay-types/", {"name": n, "slug": n}) for n in ("small", "large")]
    kinds = [str(s.add("/api/dcim/module-types/", {"manufacturer": maker, "model": m})) for m in ("m1", "m2")]
    types = lambda: [sorted(b["id"] for b in s.api("GET", f"/api/dcim/module-types/{k}/")[1]["module_bay_types"]) for k in kinds]
    same(s.post("/dcim/module-types/edit/", {"pk": kinds, "apply": "1", "add_module_bay_types": [str(b) for b in bay]})[0], 303, "bay types are added")
    same(types(), [bay, bay], "to both")
    same(s.post("/dcim/module-types/edit/", {"pk": kinds, "apply": "1", "remove_module_bay_types": [str(bay[0])]})[0], 303, "one is removed")
    same(types(), [bay[1:], bay[1:]], "from both")

    # The filter panels.
    for path, names in (("/extras/journal-entries/", ["created_after", "created_before"]), ("/extras/notification-groups/", ["user_id", "group_id"]),
                        ("/vpn/ike-policies/", ["ike_proposal_id"]), ("/vpn/ipsec-policies/", ["ipsec_proposal_id"])):
        page = s.page(path + "?panel=filters")[1]
        for name in names: yes(f'name="{name}"' in page or f'data-picker="{name}"' in page, f"{path} offers {name}")
    proposal = s.add("/api/vpn/ike-proposals/", {"name": "p", "authentication_method": "preshared-keys", "encryption_algorithm": "aes-128-cbc", "group": 14})
    s.add("/api/vpn/ike-policies/", {"name": "with", "version": 2, "proposals": [proposal]}), s.add("/api/vpn/ike-policies/", {"name": "without", "version": 2})
    page = s.page(f"/vpn/ike-policies/?ike_proposal_id={proposal}")[1]
    yes(">with<" in page and ">without<" not in page, "the proposal filter filters")

    # Someone who gets "run" with the form may run a script; before, not.
    body = b'--x\r\nContent-Disposition: form-data; name="csrf"\r\n\r\n' + s.csrf.encode() + b'\r\n--x\r\nContent-Disposition: form-data; name="file"; filename="hello.py"\r\n\r\n' + SCRIPT + b"\r\n--x--\r\n"
    same(s.ask("POST", "/extras/scripts/add/", body=body, headers={"Content-Type": "multipart/form-data; boundary=x"})[0], 303, "a script is uploaded")
    script = s.api("GET", "/api/extras/scripts/")[1]["results"][0]["id"]
    ann = s.user("ann", [("view", ["extras.script", "core.job"])])
    me = [u["id"] for u in s.api("GET", "/api/users/users/")[1]["results"] if u["username"] == "ann"][0]
    yes(ann.post(f"/extras/scripts/{script}/", {"commit": "on"})[0] in (403, 404), "without the right the script does not run")
    same(s.post("/users/permissions/add/", {"name": "run", "enabled": "on", "object_types": ["extras.script"], "actions": ["run"], "users": [str(me)]})[0], 303, "the form gives the right to run")
    same(ann.post(f"/extras/scripts/{script}/", {"commit": "on"})[0], 303, "now it runs")
web.done()
