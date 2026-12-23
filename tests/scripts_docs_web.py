"""The two example scripts of the docs (customization/custom-scripts.md), unchanged in tests/scripts/."""
import json, os, subprocess, sys, web
from web import same, yes

HERE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "scripts")


def script(s, name, cls, data, commit=False):
    args = [sys.argv[1], "script", s.db, os.path.join(HERE, name), cls, "--user", "admin", "--data", json.dumps(data)] + (["--commit"] if commit else [])
    out = subprocess.run(args, capture_output=True, text=True, timeout=120)
    same(out.returncode, 0, f"script {cls}: {out.stderr}")
    return json.loads(out.stdout)

with web.Site(sys.argv[1]) as s:
    open(s.db + ".conf", "w").write("scripts = on\n")
    acme = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    model = s.add("/api/dcim/device-types/", {"manufacturer": acme, "model": "SW-24", "slug": "sw-24"})
    s.add("/api/dcim/device-roles/", {"name": "Access Switch", "slug": "access-switch"})
    changes = lambda: len(s.api("GET", "/api/core/object-changes/?limit=1000")[1]["results"])
    data = {"switch_count": 2, "manufacturer": acme, "switch_model": model}

    # NewBranchScript: a dry run shows its result and changes nothing, change log included.
    before = changes()
    dry = script(s, "new_branch.py", "NewBranchScript", dict(data, site_name="Branch One"))
    same(dry["status"], "completed", f"the dry run completes: {dry}")
    same(dry["result"], "name,make,model\nbranch-one-switch1,Acme,SW-24\nbranch-one-switch2,Acme,SW-24", "the CSV of the new switches")
    same(sum(1 for line in dry["log"] if line["level"] == "success"), 3, "one site and two switches reported")
    same(changes(), before, "a dry run leaves no change log entries")
    yes("Branch One" not in s.api("GET", "/api/dcim/sites/?limit=100")[1]["results"].__repr__(), "a dry run leaves no site")

    # With commit the site, its switches and their change log entries stay.
    kept = script(s, "new_branch.py", "NewBranchScript", dict(data, site_name="Branch Two"), commit=True)
    same(kept["status"], "completed", f"the run with commit completes: {kept}")
    names = [site["name"] for site in s.api("GET", "/api/dcim/sites/?limit=100")[1]["results"]]
    yes("Branch Two" in names, f"the site is kept: {names}")
    same(changes() - before >= 3, True, "the site and two switches are in the change log")

    # The report example has no run(): its test_ methods run in order and are in the job's data (no devices here, so no log).
    report = script(s, "device_connections.py", "DeviceConnectionsReport", {})
    same(report["status"], "completed", f"the report runs: {report}")
    same(sorted(report["tests"]), ["test_console_connection", "test_power_connections"], f"its tests are in the data: {report['tests']}")

web.done()
