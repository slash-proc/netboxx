"""Component tabs: what each port leads to, Connect, and tick boxes that never reach beyond the tab."""
import html as entities, re, sqlite3, sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    site = s.add("/api/dcim/sites/", {"name": "A", "slug": "a"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "M", "slug": "m"})
    kind = s.add("/api/dcim/device-types/", {"manufacturer": maker, "model": "T", "slug": "t"})
    role = s.add("/api/dcim/device-roles/", {"name": "R", "slug": "r"})
    one, two = (s.add("/api/dcim/devices/", {"name": n, "site": site, "role": role, "device_type": kind}) for n in ("one", "two"))
    a, b, c = (s.add("/api/dcim/interfaces/", {"device": d, "name": n, "type": "1000base-t"}) for d, n in ((one, "x1"), (two, "y1"), (one, "x2")))
    s.add("/api/dcim/cables/", {"a_terminations": [{"object_type": "dcim.interface", "object_id": a}], "b_terminations": [{"object_type": "dcim.interface", "object_id": b}]})
    tab = f"/dcim/devices/{one}/interfaces/"
    status, page = s.page(tab)
    heads = [re.sub("<[^>]*>", "", h) for h in re.findall(r"<th scope[^>]*>(.*?)</th>", page)]
    same((status, heads[:2], "Device" in heads), (200, ["Name", "Connected to"], False), "columns: what is connected, not the device again")
    yes("two y1" in page, "the far end by device and port")
    links = [entities.unescape(x) for x in re.findall(r'href="([^"]*a_terminations=[^"]*)"[^>]*>\s*Connect<', page)]
    same(links, [f"/dcim/cables/add/?a_terminations=dcim.interface:{c}&b_terminations.type=dcim.interface&return_url=" + tab.replace("/", "%2F")], "only the free port offers to connect")
    status, form = s.page(links[0])
    same(status, 200, "and leads to the form")
    for side in ("a", "b"):
        attributes = re.search(rf'<div class="picker" data-picker="{side}_terminations"([^>]*)>', form)[1].split()
        yes("data-many" in attributes and "data-typed" in attributes, f"side {side}: the picker knows it takes several, each with its type")
    yes('class="field wide bad"' in " ".join(s.post("/dcim/cables/add/", {"a_terminations": "", "b_terminations.type": "dcim.interface", "b_terminations": "x"})[1].split()), "a refused field keeps its width")

    # "All" on the tab is this device's ports, never those of others.
    filter = entities.unescape(re.search(r'id="bulk"[^>]*data-filter="([^"]*)"', page)[1])
    same(filter, f"device_id={one}", "the tab hands its own filter to the actions")
    status, page = s.post("/dcim/interfaces/delete/", {"_all": "1", "device_id": str(one)})
    yes("x1" in page and "x2" in page and "y1" not in page, "deleting all asks about this device's ports only")
    same(re.search(r'id="bulk"[^>]*data-filter="([^"]*)"', s.page("/dcim/interfaces/")[1])[1], "", "a list uses the filter in its address")
    yes("data-pick" in s.page(tab + "?page=1")[1], "tick boxes")

    seer = s.user("seer", [("view", ["dcim.device", "dcim.interface"])])
    page = seer.page(tab)[1]
    yes("data-pick" not in page and ">Connect<" not in page and "two y1" in page, "someone who may only look gets neither boxes nor Connect")

    # A rack's Reservations tab: its own reservations, a page of its own; the old address is no longer a redirect.
    rack = s.add("/api/dcim/racks/", {"name": "K", "site": site})
    s.add("/api/dcim/rack-reservations/", {"rack": rack, "units": [1], "user": 1, "description": "held"})
    status, page = s.page(f"/dcim/racks/{rack}/reservations/")
    yes(status == 200 and "held" in page, "the reservations tab lists the rack's reservations")
    yes(f'href="/dcim/racks/{rack}/reservations/"' in s.page(f"/dcim/racks/{rack}/")[1], "the rack page offers the tab")
    yes(s.page(f"/dcim/racks/{rack}/reservations/")[0] == 200 and "held" not in seer.page(f"/dcim/racks/{rack}/reservations/")[1], "without the right to view reservations the tab hides them")
    # A job's Log tab: its entries, a tab on the job page; a job nobody may view shows nothing.
    db = sqlite3.connect(s.db)
    db.execute("INSERT INTO core_job (name, created, status, error, job_id, queue_name, notifications, log_entries) VALUES ('Probe', '2026-01-01 00:00:00', 'completed', '', 'probe-1', 'default', 'never', ?)", ['[{"level": "info", "message": "hello probe", "timestamp": "2026-01-01 00:00:01"}]'])
    db.commit()
    job = db.execute("SELECT id FROM core_job WHERE job_id = 'probe-1'").fetchone()[0]
    db.close()
    status, page = s.page(f"/core/jobs/{job}/log/")
    yes(status == 200 and "hello probe" in page, "the Log tab lists the job's entries")
    yes(f'href="/core/jobs/{job}/log/"' in s.page(f"/core/jobs/{job}/")[1], "the job page offers the Log tab")
    yes("hello probe" not in seer.page(f"/core/jobs/{job}/log/")[1], "someone who may not view jobs sees no entries")

    # A cluster's Assign Device button: offered to whoever may change clusters, never to one who may only look.
    kind_cluster = s.add("/api/virtualization/cluster-types/", {"name": "C", "slug": "c"})
    cluster = s.add("/api/virtualization/clusters/", {"name": "CL", "type": kind_cluster})
    yes(f"/virtualization/clusters/{cluster}/devices/add/" in s.page(f"/virtualization/clusters/{cluster}/")[1], "the cluster page offers Assign Device")
    looker = s.user("looker", [("view", ["virtualization.cluster"])])
    looked = looker.page(f"/virtualization/clusters/{cluster}/")[1]
    yes("CL" in looked and "devices/add/" not in looked, "someone who may only look sees the cluster, but no Assign Device")


    # A device bay: populate installs a child device, depopulate takes it out; without the right to change bays neither works.
    def installed(bay):
        x = s.api("GET", f"/api/dcim/device-bays/{bay}/")[1]["installed_device"]
        return x["id"] if isinstance(x, dict) else x
    parent_kind = s.add("/api/dcim/device-types/", {"manufacturer": maker, "model": "P", "slug": "p", "subdevice_role": "parent"})
    child_kind = s.add("/api/dcim/device-types/", {"manufacturer": maker, "model": "B", "slug": "b", "u_height": 0, "subdevice_role": "child"})
    shelf = s.add("/api/dcim/devices/", {"name": "shelf", "site": site, "role": role, "device_type": parent_kind})
    blade = s.add("/api/dcim/devices/", {"name": "blade", "site": site, "role": role, "device_type": child_kind})
    bay = s.add("/api/dcim/device-bays/", {"device": shelf, "name": "B1"})
    installer = s.user("installer", [("view", ["dcim.device", "dcim.devicebay"])])
    yes(s.page(f"/dcim/device-bays/{bay}/populate/")[0] == 200, "the admin sees the populate form")
    status, _ = installer.post(f"/dcim/device-bays/{bay}/populate/", {"installed_device": str(blade)})
    same((status in (403, 404), installed(bay)), (True, None), "without the right to change bays, populate is refused and nothing changes")
    s.post(f"/dcim/device-bays/{bay}/populate/", {"installed_device": str(blade)})
    same(installed(bay), blade, "populate installs the child device")
    status, _ = installer.post(f"/dcim/device-bays/{bay}/depopulate/", {})
    same((status in (403, 404), installed(bay)), (True, blade), "without the right to change bays, depopulate is refused and nothing changes")
    s.post(f"/dcim/device-bays/{bay}/depopulate/", {})
    same(installed(bay), None, "depopulate takes the child device out")

    # Trace: offered and answered only for a port with a cable, and only to whoever may view cables.
    tracer = s.user("tracer", [("view", ["dcim.interface"])])
    yes(f"/dcim/interfaces/{a}/trace/" in s.page(f"/dcim/interfaces/{a}/")[1], "a port with a cable offers Trace")
    yes(f"/dcim/interfaces/{c}/trace/" not in s.page(f"/dcim/interfaces/{c}/")[1], "a port without a cable offers no Trace")
    yes(s.page(f"/dcim/interfaces/{a}/trace/")[0] == 200, "the trace of a port with a cable answers")
    yes(tracer.page(f"/dcim/interfaces/{a}/trace/")[0] in (403, 404), "without the right to view cables, the trace is refused")
    yes(f"/dcim/interfaces/{a}/trace/" not in tracer.page(f"/dcim/interfaces/{a}/")[1], "without that right, no Trace tab")

    # A job's delete: the admin may delete it; a viewer's direct POST deletes nothing.
    db = sqlite3.connect(s.db)
    db.execute("INSERT INTO core_job (name, created, status, error, job_id, queue_name, notifications, log_entries) VALUES ('Doomed', '2026-01-01 00:00:00', 'completed', '', 'probe-2', 'default', 'never', '[]')")
    db.commit()
    doomed = db.execute("SELECT id FROM core_job WHERE job_id = 'probe-2'").fetchone()[0]
    db.close()
    def jobs_left():
        conn = sqlite3.connect(s.db)
        n = conn.execute("SELECT count(*) FROM core_job WHERE job_id = 'probe-2'").fetchone()[0]
        conn.close()
        return n
    jobber = s.user("jobber", [("view", ["core.job"])])
    status, _ = jobber.post(f"/core/jobs/{doomed}/delete/", {})
    same((status in (403, 404), jobs_left()), (True, 1), "without the right to delete jobs, a direct POST deletes nothing")
    yes(f"/core/jobs/{doomed}/delete/" in s.page(f"/core/jobs/{doomed}/")[1], "the admin's job page offers Delete")
    yes(f"/core/jobs/{doomed}/delete/" not in jobber.page(f"/core/jobs/{doomed}/")[1], "without the right, the job page offers no Delete")
    s.post(f"/core/jobs/{doomed}/delete/", {})
    same(jobs_left(), 0, "the admin's delete removes the job")
web.done()
