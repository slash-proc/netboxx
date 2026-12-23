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
    bob = s.user("bob", [("view", ["core.job"])])
    same([bob.page(p)[0] for p in ("/core/system/", "/core/background-queues/")] + [bob.api("GET", "/api/core/background-tasks/")[0], bob.post("/core/system/housekeeping/")[0]], [403] * 4, "for administrators only")
    yes("/core/system/" not in bob.page("/")[1], "and not in others' navigation")
web.done()
