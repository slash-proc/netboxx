"""Script runs as jobs over the API: a commit run, a dry run, a scheduled run, an interval that makes the next row, no run right is 404,
an inactive user's run is errored, a run left running by a stopped server is errored at the start, and a database made before
the scripts table gets it when it opens."""
import datetime, os, shutil, sqlite3, sys, tempfile, time
import web
from web import same, yes, done

QUICK = '''from extras.scripts import Script


class Quick(Script):
    class Meta:
        name = "Quick"
        description = "Returns at once"

    def run(self, data, commit):
        return "done"
'''


VARS = '''from extras.scripts import Script, StringVar, IntegerVar


class Vars(Script):
    class Meta:
        name = "Vars"

    label = StringVar(max_length=5)
    count = IntegerVar(min_value=1)

    def run(self, data, commit):
        return "done"


class Failing(Script):
    class Meta:
        name = "Failing"

    def run(self, data, commit):
        self.log_failure("Bad input")
'''


def upload(s, name, content):
    boundary = "NBXBOUNDARY"
    head = f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="{name}"\r\nContent-Type: text/x-python\r\n\r\n'
    body = head.encode() + content.encode() + f"\r\n--{boundary}--\r\n".encode()
    return s.ask("POST", "/extras/scripts/add/", body=body, headers={"Content-Type": f"multipart/form-data; boundary={boundary}"})


def row(db, job):
    con = sqlite3.connect(db, timeout=5)
    try:
        return con.execute("SELECT status, error, interval, object_id FROM core_job WHERE id = ?", (job,)).fetchone()
    finally:
        con.close()


def wait_for(db, job, statuses, seconds=20):
    end = time.time() + seconds
    found = row(db, job)
    while time.time() < end and (found is None or found[0] not in statuses):
        time.sleep(0.2)
        found = row(db, job)
    return found


def later(seconds):
    return (datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(seconds=seconds)).strftime("%Y-%m-%dT%H:%M:%SZ")


def script_id(db):
    con = sqlite3.connect(db, timeout=5)
    try:
        return con.execute("SELECT id FROM extras_script WHERE name = 'Quick'").fetchone()[0]
    finally:
        con.close()


with web.Site(sys.argv[1], conf="scripts = on\n") as s:
    status, _ = upload(s, "quick.py", QUICK)
    same(status, 303, "the upload of quick.py redirects")
    status, listed = s.api("GET", "/api/extras/scripts/")
    same(status, 200, "the list answers")
    same(listed["count"], 1, "one script in the list")
    same(listed["results"][0]["name"], "Quick", "the class is listed by name")
    yes(listed["results"][0]["is_executable"] is True, "the script is executable")
    yes(listed["results"][0]["description"] == "Returns at once", "the description comes from Meta")
    sid = listed["results"][0]["id"]
    status, one = s.api("GET", f"/api/extras/scripts/{sid}/")
    same(status, 200, "the detail answers by id")
    status, by_name = s.api("GET", "/api/extras/scripts/quick.Quick/")
    same(by_name["id"], sid, "the detail answers by module.name")

    status, made = s.api("POST", "/api/extras/scripts/quick.Quick/", {"data": {}, "commit": True})
    same(status, 200, f"a run with commit is accepted: {made}")
    done_row = wait_for(s.db, made["result"]["id"], ("completed", "errored"))
    same(done_row[0], "completed", "the commit run completes")

    status, made = s.api("POST", f"/api/extras/scripts/{sid}/", {"data": {}, "commit": False})
    same(status, 200, "a dry run is accepted")
    same(wait_for(s.db, made["result"]["id"], ("completed", "errored"))[0], "completed", "the dry run completes")

    status, made = s.api("POST", f"/api/extras/scripts/{sid}/", {"data": {}, "commit": True, "schedule_at": later(2)})
    scheduled = made["result"]["id"]
    same(row(s.db, scheduled)[0], "scheduled", "a run at a later time is scheduled")
    same(wait_for(s.db, scheduled, ("completed", "errored"), 15)[0], "completed", "the scheduled run runs when its time comes")

    status, made = s.api("POST", f"/api/extras/scripts/{sid}/", {"data": {}, "commit": True, "schedule_at": later(1), "interval": 1})
    first = made["result"]["id"]
    wait_for(s.db, first, ("completed", "errored"), 15)
    con = sqlite3.connect(s.db, timeout=5)
    nxt = con.execute("SELECT id, status FROM core_job WHERE object_id = ? AND interval = 1 AND status = 'scheduled' AND id <> ?", (sid, first)).fetchall()
    con.close()
    yes(len(nxt) == 1, "an interval run makes one next row, scheduled")
    con = sqlite3.connect(s.db, timeout=5)
    times = [con.execute("SELECT scheduled FROM core_job WHERE id = ?", (i,)).fetchone()[0] for i in (first, nxt[0][0])]
    con.close()
    gap = datetime.datetime.fromisoformat(times[1]) - datetime.datetime.fromisoformat(times[0])
    yes(gap.total_seconds() >= 60, f"the next time is the planned time plus the interval: {times}")

    status, _ = s.api("POST", f"/api/extras/scripts/{sid}/", {"data": {}})
    same(status, 400, "a run without commit is refused")
    status, _ = s.api("POST", "/api/extras/scripts/9999/", {"data": {}, "commit": True})
    same(status, 404, "an unknown script is 404")

    viewer = s.user("viewer", [("view", ["extras.script"])])
    status, _ = viewer.api("POST", f"/api/extras/scripts/{sid}/", {"data": {}, "commit": True})
    same(status, 404, "without the run right a run is 404")
    status, _ = viewer.api("GET", f"/api/extras/scripts/{sid}/")
    same(status, 200, "with only the view right the detail answers")

    runner = s.user("runner", [("run", ["extras.script"])])
    status, made = runner.api("POST", f"/api/extras/scripts/{sid}/", {"data": {}, "commit": True, "schedule_at": later(3)})
    same(status, 200, "a user with the run right may run")
    con = sqlite3.connect(s.db, timeout=5)
    con.execute("UPDATE users_user SET is_active = 0 WHERE username = 'runner'")
    con.commit()
    con.close()
    got = wait_for(s.db, made["result"]["id"], ("completed", "errored"), 15)
    same(got[0], "errored", "a run of an inactive user is errored")
    yes("not active" in got[1], "the error says the user is not active")

    status, _ = upload(s, "vars.py", VARS)
    same(status, 303, "the upload of vars.py redirects")
    vid = s.api("GET", "/api/extras/scripts/vars.Vars/")[1]["id"]
    fid = s.api("GET", "/api/extras/scripts/vars.Failing/")[1]["id"]
    status, bad = s.api("POST", f"/api/extras/scripts/{vid}/", {"data": {"count": 0}, "commit": True})
    same(status, 400, "data that breaks the variables is refused")
    yes("label" in bad["data"] and "count" in bad["data"], f"each bad variable is named: {bad}")
    status, bad = s.api("POST", f"/api/extras/scripts/{vid}/", {"data": {"label": "too long", "count": 1}, "commit": True})
    same(status, 400, "a string over max_length is refused")
    yes("label" in bad["data"], "and the string is named")
    status, bad = s.api("POST", f"/api/extras/scripts/{sid}/", {"data": {}, "commit": True, "schedule_at": "soon"})
    same(status, 400, "a schedule_at that is no time is 400")
    status, bad = s.api("POST", f"/api/extras/scripts/{sid}/", {"data": {}, "commit": True, "schedule_at": "2001-01-01T00:00:00Z"})
    same(status, 400, "a schedule_at in the past is 400")
    status, made = s.api("POST", f"/api/extras/scripts/{vid}/", {"data": {"label": "ok", "count": 2}, "commit": True})
    same(status, 200, "data that fits the variables is accepted")
    same(wait_for(s.db, made["result"]["id"], ("completed", "errored"))[0], "completed", "and the run completes")
    status, made = s.api("POST", f"/api/extras/scripts/{fid}/", {"data": {}, "commit": True})
    same(wait_for(s.db, made["result"]["id"], ("failed", "completed", "errored"))[0], "failed", "a script that logged a failure is failed")

    lost = s.user("lost", [("run", ["extras.script"])])
    status, made = lost.api("POST", f"/api/extras/scripts/{sid}/", {"data": {}, "commit": True, "schedule_at": later(4), "interval": 1})
    same(status, 200, "a user with the run right queues a run")
    pid = [p["id"] for p in s.api("GET", "/api/users/permissions/")[1]["results"] if p["name"] == "lost 0"][0]
    status, _ = s.api("DELETE", f"/api/users/permissions/{pid}/")
    yes(status in (200, 204), "the run right is taken away")
    got = wait_for(s.db, made["result"]["id"], ("completed", "errored", "failed"), 15)
    same(got[0], "errored", "a run whose user lost the run right is errored")
    yes("no longer run" in got[1], f"the error says so: {got[1]}")
    con = sqlite3.connect(s.db, timeout=5)
    again = con.execute("SELECT count(*) FROM core_job WHERE object_id = ? AND id > ?", (sid, made["result"]["id"])).fetchone()[0]
    con.close()
    yes(again == 0, "and no next run is made for it")

    keep = tempfile.TemporaryDirectory()
    kept = os.path.join(keep.name, "kept.sqlite")
    src, dst = sqlite3.connect(s.db), sqlite3.connect(kept)
    src.backup(dst)
    src.close(), dst.close()

con = sqlite3.connect(kept, timeout=5)
con.execute("UPDATE users_user SET is_active = 1 WHERE username = 'runner'")
con.execute("INSERT INTO core_job (object_type_id, object_id, name, created, status, data, error, job_id, queue_name, notifications, log_entries) "
            "VALUES ((SELECT id FROM django_content_type WHERE app_label = 'extras' AND model = 'script'), ?, 'Quick', ?, 'running', '{}', '', 'leftover-run', 'default', 'never', '[]')",
            (sid, later(0)))
con.commit()
leftover = con.execute("SELECT id FROM core_job WHERE job_id = 'leftover-run'").fetchone()[0]
con.close()
with web.Site(sys.argv[1], database=kept, conf="scripts = on\n") as s2:
    status, _ = s2.api("GET", "/api/extras/scripts/")
    same(status, 200, "a database that was left running opens")
    same(wait_for(s2.db, leftover, ("errored", "completed"), 10)[0], "errored", "a run left running by a stopped server is errored at the start")

old = os.path.join(keep.name, "old.sqlite")
shutil.copy(kept, old)
con = sqlite3.connect(old, timeout=5)
con.execute("DROP TABLE extras_script")
con.commit()
con.close()
with web.Site(sys.argv[1], database=old, conf="scripts = on\n") as s3:
    status, listed = s3.api("GET", "/api/extras/scripts/")
    same(status, 200, "an old database without the scripts table answers")
    same(listed["count"], 0, "and its list is empty")
    con = sqlite3.connect(s3.db, timeout=5)
    yes(con.execute("SELECT count(*) FROM sqlite_master WHERE name = 'extras_script'").fetchone()[0] == 1, "the table is created when the database opens")
    con.close()
keep.cleanup()

done()
