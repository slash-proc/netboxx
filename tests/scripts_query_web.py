"""Custom scripts: the query answers match NetBox's (choices, lookups, Q, exclude, values, errors); expected answers are worked out from the data below."""
import json, subprocess, sys, time, web
from web import same, yes, done

# Sites made in this order: Lab (active), Old (planned), Core (active); Lab has the lowest id.
CHECKS = '''
from dcim.models import Site
from django.core.exceptions import MultipleObjectsReturned, ObjectDoesNotExist, ValidationError
from django.db.models import F, Q
from extras.scripts import Script


def tried(f):
    try:
        return f()
    except Exception as e:
        return type(e).__name__


class Checks(Script):
    def run(self, data, commit):
        lab = Site.objects.get(name="Lab")
        out = [lab.status, lab.get_status_display(), Site.objects.get(name="Old").get_status_display()]
        out.append(list(Site.objects.filter(status="active").order_by("name").values_list("name", flat=True)))
        out.append(Site.objects.filter(name="Lab", status="active").count())
        out.append(Site.objects.filter(status="active").filter(status="planned").count())
        out.append(Site.objects.filter(name="Lab").filter(name="Core").count())
        out.append(Site.objects.filter(name__icontains="LA").count())
        out.append(Site.objects.filter(name__contains="ab").count())
        out.append(Site.objects.filter(name__contains="AB").count())
        out.append(Site.objects.filter(name__startswith="Co").count())
        out.append(Site.objects.filter(name__endswith="ld").count())
        out.append(Site.objects.filter(name__iexact="OLD").count())
        out.append(Site.objects.filter(name__exact="old").count())
        out.append(Site.objects.filter(name__in=["Lab", "Core"]).count())
        out.append(Site.objects.filter(name__in=[]).count())
        out.append(Site.objects.filter(tenant__isnull=True).count())
        out.append(Site.objects.filter(tenant=None).count())
        out.append(Site.objects.filter(tenant__isnull=False).count())
        out.append(Site.objects.exclude(status="planned").count())
        out.append(Site.objects.exclude(name="Lab", status="planned").count())
        out.append(Site.objects.filter(Q(name="Lab") | Q(name="Old")).count())
        out.append(Site.objects.filter(Q(status="active") & ~Q(name="Lab")).count())
        out.append(Site.objects.filter(~Q(status="active")).count())
        out.append(Site.objects.filter(Q(name="Lab") | Q(name="Old")).filter(status="planned").count())
        out.append(list(Site.objects.filter(name="Lab").values("name", "status")))
        out.append(list(Site.objects.order_by("name").values("status").distinct()))
        out.append(Site.objects.in_bulk([lab.id]) == {lab.id: lab})
        out.append(Site.objects.order_by("name").last().name)
        out.append(Site.objects.order_by("name")[0].name)
        out.append(tried(lambda: Site.objects.order_by("name")[9]))
        out.append(Site.objects.first().name)
        out.append(tried(lambda: Site.objects.last()))
        out.append(tried(lambda: F("name")))
        try:
            Site.objects.get(name="Nowhere")
        except ObjectDoesNotExist:
            out.append(True)
        out.append(tried(lambda: Site.objects.get(status="active")))
        try:
            Site(name="", slug="blank", status="active").full_clean()
        except ValidationError as e:
            out.append("name" in e.message_dict)
        try:
            Site(name="Other", slug="lab", status="active").full_clean()
        except ValidationError as e:
            out.append("slug" in e.message_dict)
        Site(name="Dry", slug="dry", status="active").full_clean()
        out.append(Site.objects.filter(slug="dry").count())
        out.append(lab.custom_field_data)
        out.append(Site.objects.filter(status="planned").update(description="Old one"))
        out.append(Site.objects.get(name="Old").description)
        out.append(len(Site.objects.bulk_create([Site(name="Bulk", slug="bulk", status="planned")])))
        out.append(Site.objects.count())
        out.append(Site.objects.filter(name="Bulk").delete()[0])
        out.append(Site.objects.count())
        out.append(Site.objects.filter(name="Bulk").exists())
        return out
'''

# Expected, in the same order as the checks above.
EXPECTED = ["active", "Active", "Planned", ["Core", "Lab"],
            1, 0, 0, 1, 1, 0, 1, 1, 1, 0, 2, 0, 3, 3, 0, 2, 3, 2, 1, 1, 1,
            [{"name": "Lab", "status": "active"}], [{"status": "active"}, {"status": "planned"}], True, "Old", "Core",
            "IndexError", "Lab", "NotImplementedError", "NotImplementedError", True, "MultipleObjectsReturned", True, True,
            0, {}, 1, "Old one", 1, 4, 1, 3, False]

# A write holds the database for 7 s; a save that starts 1 s later waits out the 5 s busy timeout and gets a busy answer.
HOLD = '''
import time
from dcim.models import Site
from extras.scripts import Script


class Hold(Script):
    def run(self, data, commit):
        lab = Site.objects.get(name="Lab")
        lab.description = "Held"
        lab.save()
        time.sleep(7)
        return "done"
'''

ABORT = '''
from extras.scripts import Script
from utilities.exceptions import AbortScript


class Abort(Script):
    def run(self, data, commit):
        self.log_info("before")
        raise AbortScript("Stop: nothing to do")
'''


def script(s, text, name, cls, commit=False):
    path = s.folder.name + "/" + name + ".py"
    open(path, "w").write(text)
    args = [sys.argv[1], "script", s.db, path, cls, "--user", "admin", "--data", "{}"] + (["--commit"] if commit else [])
    return subprocess.run(args, capture_output=True, text=True, timeout=120)


with web.Site(sys.argv[1]) as s:
    open(s.db + ".conf", "w").write("scripts = on\n")
    s.add("/api/dcim/sites/", {"name": "Lab", "slug": "lab", "status": "active"})
    s.add("/api/dcim/sites/", {"name": "Old", "slug": "old", "status": "planned"})
    s.add("/api/dcim/sites/", {"name": "Core", "slug": "core", "status": "active"})

    out = script(s, CHECKS, "checks", "Checks")
    same(out.returncode, 0, f"checks run: {out.stderr}")
    made = json.loads(out.stdout)
    same(made["status"], "completed", f"checks complete: {made}")
    got = made["result"]
    for i, (g, w) in enumerate(zip(got, EXPECTED)):
        same(g, w, f"check {i + 1}")
    same(len(got), len(EXPECTED), "every check ran")
    names = sorted(site["name"] for site in s.api("GET", "/api/dcim/sites/?limit=100")[1]["results"])
    same(names, ["Core", "Lab", "Old"], "a dry run leaves the sites as they were")

    aborted = json.loads(script(s, ABORT, "abort", "Abort").stdout)
    same(aborted["status"], "errored", f"AbortScript ends the run as failed: {aborted}")
    same(aborted["error"], "Stop: nothing to do", "only its message is the error")
    same([line["message"] for line in aborted["log"] if line["level"] == "info"], ["before"], "the log keeps what was written before")

    lab_id = s.api("GET", "/api/dcim/sites/?name=Lab")[1]["results"][0]["id"]
    open(s.folder.name + "/hold.py", "w").write(HOLD)
    holder = subprocess.Popen([sys.argv[1], "script", s.db, s.folder.name + "/hold.py", "Hold", "--user", "admin", "--data", "{}"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    time.sleep(1)
    status, body = s.api("PATCH", f"/api/dcim/sites/{lab_id}/", {"description": "Waiting"})
    same(status, 503, f"a save during a long script is busy, not a server error: {status} {body}")
    yes(isinstance(body, dict) and "busy" in body.get("detail", "").lower(), f"one sentence says so: {body}")
    holder.communicate()
    same(holder.returncode, 0, "the script itself still completes")
    done()
