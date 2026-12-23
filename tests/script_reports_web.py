"""Reports in the browser: a class with test_ methods and no run() runs them in order; each test has its counts and its log
above the run's log; an object in a test's log links to its page; a logged failure makes the run failed."""
import json, sqlite3, sys, time
import web
from web import same, yes, done


def upload(s, name, content):
    boundary = "NBXBOUNDARY"
    head = f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="{name}"\r\nContent-Type: text/x-python\r\n\r\n'
    body = head.encode() + content.encode() + f"\r\n--{boundary}--\r\n".encode()
    return s.ask("POST", "/extras/scripts/add/", body=body, headers={"Content-Type": f"multipart/form-data; boundary={boundary}"})


def post(client, path, fields):
    boundary = "NBXBOUNDARY"
    body = "".join(f'--{boundary}\r\nContent-Disposition: form-data; name="{k}"\r\n\r\n{v}\r\n' for k, v in fields.items()) + f"--{boundary}--\r\n"
    return client.ask("POST", path, body=body.encode(), headers={"Content-Type": f"multipart/form-data; boundary={boundary}"})


def newest(db, sid):
    con = sqlite3.connect(db, timeout=5)
    try:
        return con.execute("SELECT max(id) FROM core_job WHERE object_id = ?", (sid,)).fetchone()[0]
    finally:
        con.close()


def job(db, job_id):
    con = sqlite3.connect(db, timeout=5)
    try:
        return con.execute("SELECT status, data FROM core_job WHERE id = ?", (job_id,)).fetchone()
    finally:
        con.close()


def wait_for(db, job_id, statuses, seconds=20):
    end = time.time() + seconds
    found = job(db, job_id)
    while time.time() < end and (found is None or found[0] not in statuses):
        time.sleep(0.2)
        found = job(db, job_id)
    return found

REPORT = '''from dcim.models import Site
from extras.reports import Report


class Counts(Report):
    class Meta:
        name = "Counts"

    def pre_run(self):
        self.log_info(None, "starting")

    def test_a(self):
        self.log_success(None, "ok one")
        self.log_info(None, "info one")
        self.log_warning(None, "warn one")
        self.log_failure(None, "bad one")
        self.log_failure(None, "bad two")

    def test_b(self):
        for site in Site.objects.all():
            self.log_success(site, f"site {site.name}")
'''

with web.Site(sys.argv[1], conf="scripts = on\n") as s:
    status, _ = upload(s, "counts.py", REPORT)
    same(status, 303, "the upload of counts.py redirects")
    status, site = s.api("POST", "/api/dcim/sites/", {"name": "Report Site", "slug": "report-site"})
    same(status, 201, "a site for the report to log")
    sid = s.api("GET", "/api/extras/scripts/counts.Counts/")[1]["id"]

    status, _ = post(s, "/extras/scripts/counts.Counts/", {"commit": "1"})
    same(status, 303, "the report starts")
    run = newest(s.db, sid)
    same(wait_for(s.db, run, ("completed", "errored", "failed"))[0], "failed", "a logged failure makes the run failed")

    data = json.loads(job(s.db, run)[1])
    tests = data["tests"]
    same(sorted(tests), ["test_a", "test_b"], "both test methods are in the job's data")
    same({k: tests["test_a"][k] for k in ("success", "info", "warning", "failure")}, {"success": 1, "info": 1, "warning": 1, "failure": 2}, "test_a counts its messages by level")
    same(tests["test_b"]["success"], 1, "test_b counts the one site")
    same(tests["test_b"]["log"][0]["object"]["url"], f"/dcim/sites/{site['id']}/", "an object in a test's log has its url")
    same([m["message"] for m in data["log"]], ["starting"], "the messages of a test are not in the run's log")

    text = s.ask("GET", f"/extras/scripts/results/{run}/")[1]
    yes("success 1, info 1, warning 1, failure 2" in text, "the result shows the counts of a test")
    yes(f'href="/dcim/sites/{site["id"]}/"' in text, "the result links the object")
    yes(text.index("test_a") < text.index("<h2>Log</h2>"), "the tests are shown above the log")

done()
