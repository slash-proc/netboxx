"""System and background pages and their API."""
import sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    status, text = s.page("/core/system/")
    yes(status == 200 and "<h1>System</h1>" in text and "SQLite" in text and "Users" in text, "the system page")
    yes('href="/core/system/"' in text and 'href="/core/background-queues/"' in text, "in the navigation")
    status, data = s.api("GET", "/core/system/?export=1")
    yes(status == 200 and data["objects"]["users.user"] == 1 and "PAGINATE_COUNT" in data["config"], "exported")
    same(s.post("/core/system/housekeeping/")[0], 303, "clean up")
    status, text = s.page("/core/background-queues/")
    yes(status == 200 and "System Housekeeping" in text, "shown as a job")
    queues = s.api("GET", "/api/core/background-queues/")[1]
    same((queues["count"], [q["name"] for q in queues["results"]]), (3, ["high", "default", "low"]), "queues")
    same(s.api("GET", "/api/core/background-queues/default/")[1]["finished_jobs"], 1, "one of them")
    tasks = s.api("GET", "/api/core/background-tasks/")[1]
    same((tasks["count"], tasks["results"][0]["status"]), (1, "finished"), "tasks")
    same(s.api("GET", "/api/core/background-tasks/" + tasks["results"][0]["id"] + "/")[0], 200, "one task")
    same(s.api("GET", "/api/core/background-tasks/nothing/")[0], 404, "an unknown one")
    same(s.api("GET", "/api/core/background-workers/")[1]["results"][0]["state"], "idle", "workers")
    same((s.api("GET", "/api/extras/scripts/")[1]["count"], s.api("GET", "/api/plugins/installed-plugins/")[1]), (0, []), "no scripts, no plugins")
    same(list(s.api("GET", "/api/plugins/")[1]), ["installed-plugins"], "no plugin APIs")
    same(s.api("GET", "/api/status/")[1]["plugins"], {}, "and none in the status")
    status, text = s.page("/plugins/")
    yes(status == 200 and "No plugin is on." in text and 'href="/plugins/" aria-current="page"' in text, "the list of plugins says that none is on")
    bob = s.user("bob", [("view", ["core.job"])])
    same([bob.page(p)[0] for p in ("/core/system/", "/core/background-queues/")] + [bob.api("GET", "/api/core/background-tasks/")[0], bob.post("/core/system/housekeeping/")[0]], [403] * 4, "for administrators only")
    yes("/core/system/" not in bob.page("/")[1] and 'href="/plugins/"' not in bob.page("/")[1], "and not in others' navigation")
    same(bob.page("/plugins/")[0], 403, "the plugins too")

# The time limit of a task: the setting for scripts, five minutes for everything else.
SCRIPT = """from extras.scripts import Script


class Later(Script):
    def run(self, data, commit):
        return "done"
"""

with web.Site(sys.argv[1], conf="scripts = on\nscript_time_limit = 77\n") as s:
    body = ('--B\r\nContent-Disposition: form-data; name="file"; filename="later.py"\r\nContent-Type: text/x-python\r\n\r\n' + SCRIPT + "\r\n--B--\r\n").encode()
    same(s.ask("POST", "/extras/scripts/add/", body=body, headers={"Content-Type": "multipart/form-data; boundary=B"})[0], 303, "a script")
    same(s.api("POST", "/api/extras/scripts/later.Later/", {"data": {}, "commit": True, "schedule_at": "2099-01-01T00:00:00Z"})[0], 200, "a run planned")
    same(s.post("/core/system/housekeeping/")[0], 303, "and another job")
    tasks = s.api("GET", "/api/core/background-tasks/")[1]["results"]
    same(sorted(t["timeout"] for t in tasks), [77, 300], "their time limits")
    same([s.api("GET", f"/api/core/background-tasks/{t['id']}/")[1]["timeout"] for t in tasks if t["status"] == "scheduled"], [77], "one task, too")
web.done()
