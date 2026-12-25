"""Script pages in the browser: the form of a script with a missing required field shown beside it, a dry run and a run with commit,
the results page with a log whose text is escaped, and no run right: no Run button and a refused post, and the results page
needs the view right on the job."""
import sqlite3, sys, time
import web
from web import same, yes, done

LOUD = '''from extras.scripts import Script, StringVar, IntegerVar, BooleanVar


class Loud(Script):
    class Meta:
        name = "Loud"
        commit_default = False

    label = StringVar(max_length=5)
    count = IntegerVar(min_value=1, required=False)
    flag = BooleanVar(required=False)

    def run(self, data, commit):
        self.log_info("<script>alert(1)</script>")
        self.log_info(f"commit {commit}")
        return "done"
'''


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


PICK = '''from dcim.models import Site
from extras.scripts import Script, ObjectVar, ChoiceVar, IPAddressVar


class Pick(Script):
    class Meta:
        name = "Pick"

    site = ObjectVar(model=Site)
    status = ChoiceVar(choices=[("active", "Active"), ("planned", "Planned")], null_option="None", required=False)
    address = IPAddressVar(required=False)

    def run(self, data, commit):
        return "done"
'''


MULTI = '''from dcim.choices import SiteStatusChoices
from dcim.models import Site
from extras.scripts import Script, MultiObjectVar, MultiChoiceVar, ChoiceVar


class Multi(Script):
    class Meta:
        name = "Multi"

    sites = MultiObjectVar(model=Site, required=False)
    modes = MultiChoiceVar(choices=[("a", "A"), ("b", "B")], required=False)
    status = ChoiceVar(choices=SiteStatusChoices, required=False)

    def run(self, data, commit):
        self.log_info("**bold** <b>raw</b>")
        return "done"
'''


def post_pairs(client, path, pairs):
    boundary = "NBXBOUNDARY"
    body = "".join(f'--{boundary}\r\nContent-Disposition: form-data; name="{k}"\r\n\r\n{v}\r\n' for k, v in pairs) + f"--{boundary}--\r\n"
    return client.ask("POST", path, body=body.encode(), headers={"Content-Type": f"multipart/form-data; boundary={boundary}"})


PAGE = "/extras/scripts/loud.Loud/"

with web.Site(sys.argv[1], conf="scripts = on\n") as s:
    status, _ = upload(s, "loud.py", LOUD)
    same(status, 303, "the upload of loud.py redirects")
    sid = s.api("GET", "/api/extras/scripts/loud.Loud/")[1]["id"]

    status, text = s.ask("GET", PAGE)
    same(status, 200, "the form answers")
    yes('name="var_label"' in text and 'name="var_count"' in text and 'name="var_flag"' in text, "the form has the variables")
    yes('name="schedule_at"' in text and 'name="interval"' in text, "the form has a time and an interval under Schedule")

    status, text = post(s, PAGE, {"var_count": "2"})
    same(status, 200, "a form with a missing required field answers with the form")
    yes("This field is required." in text, "the missing field is shown beside it")

    status, _ = post(s, PAGE, {"var_label": "ok", "var_count": "2"})
    same(status, 303, "a dry run goes on to its results")
    dry = newest(s.db, sid)
    same(wait_for(s.db, dry, ("completed", "errored"))[0], "completed", "the dry run completes")
    yes("commit False" in s.ask("GET", f"/extras/scripts/results/{dry}/")[1], "without commit ticked the run is a dry run")

    status, _ = post(s, PAGE, {"var_label": "ok", "var_count": "2", "commit": "1"})
    same(status, 303, "a run with commit goes on to its results")
    ran = newest(s.db, sid)
    same(wait_for(s.db, ran, ("completed", "errored"))[0], "completed", "the run with commit completes")
    yes("commit True" in s.ask("GET", f"/extras/scripts/results/{ran}/")[1], "with commit ticked the run commits")

    status, text = s.ask("GET", f"/extras/scripts/results/{ran}/")
    same(status, 200, "the results page answers")
    yes("completed" in text, "the state is shown")
    yes("&lt;script&gt;alert(1)&lt;/script&gt;" in text and "<script>alert" not in text, "the log text is escaped")

    viewer = s.user("viewer", [("view", ["extras.script"])])
    status, text = viewer.ask("GET", PAGE)
    same(status, 200, "a viewer sees the form")
    yes('name="run"' not in text, "without the run right there is no Run button")
    status, _ = post(viewer, PAGE, {"var_label": "ok", "var_count": "2", "commit": "1"})
    same(status, 403, "a post without the run right is refused")
    status, _ = viewer.ask("GET", f"/extras/scripts/results/{ran}/")
    same(status, 404, "a viewer without the right on jobs gets no results page")

    status, _ = upload(s, "pick.py", PICK)
    same(status, 303, "the upload of pick.py redirects")
    seen = s.api("POST", "/api/dcim/sites/", {"name": "Open", "slug": "open", "status": "active"})[1]["id"]
    status, text = s.ask("GET", "/extras/scripts/pick.Pick/")
    yes('data-picker="var_site"' in text and 'data-to="dcim.site"' in text, "an object variable shows the object picker")
    yes('<option value="planned">Planned</option>' in text and '<option value="" selected>None</option>' in text, "a choice variable shows a select with its null option")

    status, text = post(s, "/extras/scripts/pick.Pick/", {"var_site": "999999"})
    yes("Select a valid choice." in text, "an object that does not exist is refused in the form")
    status, text = post(s, "/extras/scripts/pick.Pick/", {"var_site": str(seen), "var_status": "bogus"})
    yes("Select a valid choice." in text, "a choice not offered is refused in the form")
    status, text = post(s, "/extras/scripts/pick.Pick/", {"var_site": str(seen), "var_address": "nope"})
    yes("Enter a valid IP address." in text, "an IP address that does not parse is refused in the form")

    blind = s.user("blind", [("view", ["extras.script"]), ("run", ["extras.script"])])
    status, text = post(blind, "/extras/scripts/pick.Pick/", {"var_site": str(seen)})
    yes("Select a valid choice." in text, "an object the user may not see is refused in the form")

    status, body = s.api("POST", "/api/extras/scripts/pick.Pick/", {"commit": False, "data": {"site": 999999, "status": "bogus"}})
    same(status, 400, "the API refuses an object that does not exist and a choice not offered")
    yes("site" in body["data"] and "status" in body["data"], "the API names both fields")
    status, body = blind.api("POST", "/api/extras/scripts/pick.Pick/", {"commit": False, "data": {"site": seen}})
    same(status, 400, "the API refuses an object the user may not see")

    status, _ = post(s, "/extras/scripts/pick.Pick/", {"var_site": str(seen), "var_status": "active", "schedule_at": "2099-01-01T00:00:00Z"})
    same(status, 303, "a run scheduled for later goes on to its results")
    later = newest(s.db, s.api("GET", "/api/extras/scripts/pick.Pick/")[1]["id"])
    yes('hx-trigger="every 1s"' in s.ask("GET", f"/extras/scripts/results/{later}/")[1], "a run not yet finished refreshes its results part every second")
    yes('hx-trigger="every 1s"' not in s.ask("GET", f"/extras/scripts/results/{ran}/")[1], "a finished run does not refresh")

    status, _ = upload(s, "multi.py", MULTI)
    same(status, 303, "the upload of multi.py redirects")
    other = s.api("POST", "/api/dcim/sites/", {"name": "Second", "slug": "second", "status": "active"})[1]["id"]
    status, text = s.ask("GET", "/extras/scripts/multi.Multi/")
    yes('name="var_sites"' in text and "data-many" in text, "a multi object variable shows the picker in many mode")
    yes('<select name="var_modes" multiple' in text, "a multi choice variable shows a multiple select")
    yes('<option value="active">Active</option>' in text and "are not read" not in text, "an imported choice class shows a select with its choices")

    status, text = post_pairs(blind, "/extras/scripts/multi.Multi/", [("var_sites", str(seen)), ("var_sites", str(other)), ("var_modes", "a")])
    yes("Select valid choices." in text, "two objects chosen and the user may not see them: refused in the form")
    status, body = blind.api("POST", "/api/extras/scripts/multi.Multi/", {"commit": False, "data": {"sites": [seen, other]}})
    same(status, 400, "the API refuses a list of objects the user may not see")
    status, body = s.api("POST", "/api/extras/scripts/multi.Multi/", {"commit": False, "data": {"sites": [seen, 999999]}})
    same(status, 400, "the API refuses a list with an object that does not exist")
    status, body = blind.api("POST", "/api/extras/scripts/multi.Multi/", {"commit": False, "data": {"sites": seen}})
    same(status, 400, "a single object given to the API is checked as a list of one")

    status, _ = post_pairs(s, "/extras/scripts/multi.Multi/", [("var_sites", str(seen)), ("var_sites", str(other)), ("var_modes", "a"), ("var_modes", "b")])
    same(status, 303, "two objects and two choices chosen are accepted")
    multi_run = newest(s.db, s.api("GET", "/api/extras/scripts/multi.Multi/")[1]["id"])
    same(wait_for(s.db, multi_run, ("completed", "errored"))[0], "completed", "the run with a list completes")
    status, text = s.ask("GET", f"/extras/scripts/results/{multi_run}/")
    yes("<strong>bold</strong>" in text, "a log message is Markdown")
    yes("<b>raw</b>" not in text and "&lt;b&gt;raw&lt;/b&gt;" in text, "raw HTML in a log message is text")
    status, text = s.ask("GET", f"/extras/scripts/results/{multi_run}/output/")
    same(status, 200, "the output of a run is a download")

    status, text = s.ask("GET", "/extras/scripts/multi.Multi/source/")
    same(status, 200, "the source tab answers")
    yes("class Multi(Script)" in text, "the source tab shows the file")
    nobody = s.user("nobody", [])
    status, _ = nobody.ask("GET", "/extras/scripts/multi.Multi/source/")
    same(status, 404, "the source is refused without the view right on scripts")
    status, text = s.ask("GET", "/extras/scripts/multi.Multi/jobs/")
    yes(f"/extras/scripts/results/{multi_run}/" in text, "the jobs tab links each run to its result")
    status, text = viewer.ask("GET", "/extras/scripts/multi.Multi/jobs/")
    yes(f"/extras/scripts/results/{multi_run}/" not in text, "the jobs tab lists only the runs the user may see")
    status, text = s.ask("GET", "/extras/scripts/")
    yes(f"/extras/scripts/results/{multi_run}/" in text, "the list shows the last run of each script")

done()
