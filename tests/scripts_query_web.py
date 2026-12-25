"""Custom scripts: the query answers match NetBox's (choices, lookups, Q, exclude, values, errors); expected answers are worked out from the data below.
Values changed in place are saved or refused, never dropped."""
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

# Slices, over the sites in the order of their names: Core, Lab, Old. Run with --commit: a write that got through would stay.
SLICES = '''
from dcim.models import Site
from extras.scripts import Script


def tried(f):
    try:
        return f()
    except Exception as e:
        return f"{type(e).__name__}: {e}"


class Slices(Script):
    def run(self, data, commit):
        q = Site.objects.order_by("name")
        names = lambda rows: [x.name for x in rows]
        s = q[:2][1:]
        return {
            "bounds": [names(q[:2]), names(s), names(q[1:][1:5]), names(q[1:2][1:]), names(q[:2][5:]), names(q[1:][:1]), len(s)],
            "count": [q[:2].count(), q[1:].count(), s.count(), q[5:].count(), q[1:1].count()],
            "exists": [s.exists(), q[3:].exists(), bool(q[:2][2:])],
            "one": [q[1:].first().name, q[2:2].first(), Site.objects.all()[1:2].first().name, q[1:][0].name, s.get().name, tried(lambda: q[:2].get())],
            "values": [list(s.values("name")), q[1:].values_list("name", flat=True)],
            "outside": [tried(lambda: q[:2][2]), tried(lambda: s[1])],
            "negative": [tried(lambda: q[-1]), tried(lambda: q[-1:]), tried(lambda: q[:-1])],
            "refused": [tried(f) for f in (
                lambda: s.delete(), lambda: s.update(description="sliced"), lambda: s.filter(name="Lab"), lambda: s.exclude(name="Lab"),
                lambda: s.get(name="Lab"), lambda: s.get_or_create(name="Lab"), lambda: s.order_by("id"), lambda: s.distinct(),
                lambda: s.values("name").distinct(), lambda: s.last(), lambda: s.in_bulk())],
            "not ignored": [tried(lambda: q.distinct("name")), tried(lambda: q.values("name", "nope")), tried(lambda: q.update(descriptino="x")),
                            tried(lambda: q.values_list("name", "slug", flat=True)), tried(lambda: Site.objects.bulk_create([], ignore_conflicts=True))],
        }
'''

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

# Values read from an object and changed in place, then saved: stored, or refused with a reason. Run with --commit.
INPLACE = '''
from dcim.models import Site
from extras.models import Tag
from extras.scripts import Script
from tenancy.models import Tenant
from virtualization.models import VirtualMachine


def tried(f):
    try:
        f()
        return "saved"
    except Exception as e:
        return f"{type(e).__name__}: {e}"


class InPlace(Script):
    def run(self, data, commit):
        get = lambda name="Lab": Site.objects.get(name=name)
        out = {}

        # custom fields, under both names; only the changed names are sent
        lab, other = get(), get()
        other.custom_field_data["num"] = 7
        other.save()
        lab.custom_field_data["note"] = "first"
        lab.custom_fields["doc"]["list"].append(2)
        lab.custom_fields["many"].append("c")
        lab.save()
        lab.custom_field_data["note"] += " and second"  # still the same object after a save
        held = lab.custom_field_data
        lab.save()
        held["doc"]["more"] = True
        lab.save()
        out["fields"] = get().custom_field_data

        lab = get()
        lab.custom_fields["owners"].append(Tenant.objects.get(name="Beta"))
        lab.custom_fields["owner"] = Tenant.objects.get(name="Beta")
        del lab.custom_fields["note"]
        lab.save()
        f = get().custom_fields
        out["objects"] = [f["owner"]["name"], [o["name"] for o in f["owners"]], f["note"], f["num"]]

        lab, other = get(), get()
        other.custom_fields = {"num": 9}
        other.save()
        lab.custom_fields = {"note": "partial", "num": 7}  # set is sent, also where this object still has the old value
        lab.save()
        out["partial"] = [get().custom_fields["note"], get().custom_fields["num"]]
        lab = get()
        lab.custom_field_data = {"note": "whole", "doc": {"a": 1}}
        lab.save()
        out["whole"] = get().custom_fields

        # a new object, and one that is built with the fields
        new = Site(name="New", slug="new", status="active")
        kept = new.custom_field_data
        kept["note"] = "new"
        new.custom_fields["num"] = 1
        new.save()
        kept["num"] += 1
        new.save()
        Site(name="Built", slug="built", status="active", custom_field_data={"note": "built"}).save()
        out["new"] = [get("New").custom_fields["note"], get("New").custom_fields["num"], get("Built").custom_fields["note"]]

        # lists and other JSON
        lab, other = get(), get()
        lab.tags  # read and left alone: not sent
        other.tags.append(Tag.objects.get(slug="one"))
        other.save()
        lab.description = "beside"
        lab.save()
        out["tags kept"] = [t.name for t in get().tags]
        lab = get()
        lab.tags.append(Tag.objects.get(slug="two"))
        lab.save()
        out["tags added"] = [t.name for t in get().tags]
        lab.tags.pop(0)
        lab.save()
        lab.tags += [Tag.objects.get(slug="three")]
        lab.save()
        out["tags"] = [t.name for t in get().tags]
        vm = VirtualMachine.objects.get(name="vm")
        vm.local_context_data["servers"].append("b")
        vm.save()
        out["context"] = VirtualMachine.objects.get(name="vm").local_context_data

        # a dry save sees them too
        lab = get()
        lab.custom_fields["num"] = "many"
        out["clean"] = tried(lab.full_clean)

        # what save() cannot store is refused
        def related():
            x = get()
            x.tenant.description = "lost?"
            x.save()

        def through():
            t = get().tenant
            t.description = "lost?"
            t.save()

        def tag():
            x = get()
            x.tags[0].color = "ff0000"
            x.save()

        def inside():
            x = get()
            x.custom_fields["owner"] = Tenant.objects.get(name="Alpha")
            x.save()
            x = get()
            x.custom_fields["owner"]["name"] = "lost?"
            x.save()

        def computed():
            x = VirtualMachine.objects.get(name="vm")
            x.config_context["servers"].append("lost?")
            x.save()

        def unsaved():
            x = get()
            x.tenant = Tenant(name="Ghost", slug="ghost")
            x.save()

        out["refused"] = [tried(f) for f in (related, through, tag, inside, computed, unsaved)]
        out["tenant"] = [get().tenant.name, Tenant.objects.get(name="Alpha").description]
        return out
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

    out = script(s, SLICES, "slices", "Slices", commit=True)
    made = json.loads(out.stdout)
    same(made["status"], "completed", f"the slices run: {made} {out.stderr}")
    got = made["result"]
    same(got["bounds"], [["Core", "Lab"], ["Lab"], ["Old"], [], [], ["Lab"], 1], "a slice of a slice stays inside both")
    same(got["count"], [2, 2, 1, 0, 0], "count follows the slice")
    same(got["exists"], [True, False, False], "exists follows the slice")
    same(got["one"][:5], ["Lab", None, "Lab", "Lab", "Lab"], "first, [i] and get follow the slice")
    yes(got["one"][5].startswith("MultipleObjectsReturned"), f"get on a slice of two: {got['one'][5]}")
    same(got["values"], [[{"name": "Lab"}], ["Lab", "Old"]], "values follow the slice")
    same(got["outside"], ["IndexError: list index out of range"] * 2, "an index beyond the slice")
    same(got["negative"], ["ValueError: Negative indexing is not supported."] * 3, "no negative bounds")
    once = "once a slice has been taken."
    same(got["refused"], [f"TypeError: {m}" for m in (
        "Cannot use 'limit' or 'offset' with delete().", f"Cannot update a query {once}", f"Cannot filter a query {once}", f"Cannot filter a query {once}",
        f"Cannot filter a query {once}", f"Cannot filter a query {once}", f"Cannot reorder a query {once}", f"Cannot create distinct fields {once}",
        f"Cannot create distinct fields {once}", f"Cannot reverse a query {once}", "Cannot use 'limit' or 'offset' with in_bulk().")], "what a slice refuses")
    same([text.split(":")[0] for text in got["not ignored"]], ["NotImplementedError", "NotImplementedError", "NotImplementedError", "TypeError", "NotImplementedError"], f"nothing is ignored: {got['not ignored']}")
    after = s.api("GET", "/api/dcim/sites/?limit=100")[1]["results"]
    same(sorted((site["name"], site["description"]) for site in after), [("Core", ""), ("Lab", ""), ("Old", "")], "and no refused write reached a row")

    lab_id = s.api("GET", "/api/dcim/sites/?name=Lab")[1]["results"][0]["id"]
    alpha = s.add("/api/tenancy/tenants/", {"name": "Alpha", "slug": "alpha"})
    s.add("/api/tenancy/tenants/", {"name": "Beta", "slug": "beta"})
    for tag in ("one", "two", "three"):
        s.add("/api/extras/tags/", {"name": tag, "slug": tag})
    choices = s.add("/api/extras/custom-field-choice-sets/", {"name": "letters", "extra_choices": [["a", "A"], ["b", "B"], ["c", "C"]]})
    for name, more in (("note", {"type": "text"}), ("num", {"type": "integer"}), ("doc", {"type": "json"}), ("many", {"type": "multiselect", "choice_set": choices}),
                       ("owner", {"type": "object", "related_object_type": "tenancy.tenant"}), ("owners", {"type": "multiobject", "related_object_type": "tenancy.tenant"})):
        s.add("/api/extras/custom-fields/", {"name": name, "object_types": ["dcim.site"], **more})
    status, body = s.api("PATCH", f"/api/dcim/sites/{lab_id}/", {"tenant": alpha, "custom_fields": {"doc": {"list": [1]}, "many": ["a"], "owner": alpha, "owners": [alpha]}})
    same(status, 200, f"the site gets its values: {body}")
    s.add("/api/virtualization/virtual-machines/", {"name": "vm", "site": lab_id, "local_context_data": {"servers": ["a"]}})

    out = script(s, INPLACE, "inplace", "InPlace", commit=True)
    made = json.loads(out.stdout or "{}")
    same(made.get("status"), "completed", f"values changed in place: {made} {out.stderr}")
    got = made.get("result") or {}
    fields = got.get("fields") or {}
    same([fields.get("note"), fields.get("num"), fields.get("doc"), [x["value"] for x in fields.get("many") or []], (fields.get("owner") or {}).get("name")],
         ["first and second", 7, {"list": [1, 2], "more": True}, ["a", "c"], "Alpha"], "changed custom fields are stored, the others are left")
    same(got.get("objects"), ["Beta", ["Alpha", "Beta"], None, 7], "object fields, and a name taken out")
    same(got.get("partial"), ["partial", 7], "custom_fields = {...} sets the names it has")
    same({k: v for k, v in (got.get("whole") or {}).items() if v is not None}, {"note": "whole", "doc": {"a": 1}}, "custom_field_data = {...} is the whole of it")
    same(got.get("new"), ["new", 2, "built"], "custom fields of new objects")
    same([got.get("tags kept"), got.get("tags added"), got.get("tags")], [["one"], ["one", "two"], ["three", "two"]], "lists changed in place are stored, lists only read are not sent")
    same(got.get("context"), {"servers": ["a", "b"]}, "local_context_data changed in place")
    yes(str(got.get("clean")).startswith("ValidationError") and "num" in str(got.get("clean")), f"full_clean sees a value changed in place: {got.get('clean')}")
    refused = got.get("refused") or []
    same([text.split(":")[0] for text in refused], ["NotImplementedError"] * 5 + ["ValueError"], f"what cannot be stored is refused: {refused}")
    same(got.get("tenant"), ["Alpha", ""], "and nothing of it was")

    aborted = json.loads(script(s, ABORT, "abort", "Abort").stdout)
    same(aborted["status"], "errored", f"AbortScript ends the run as failed: {aborted}")
    same(aborted["error"], "Stop: nothing to do", "only its message is the error")
    same([line["message"] for line in aborted["log"] if line["level"] == "info"], ["before"], "the log keeps what was written before")

    open(s.folder.name + "/hold.py", "w").write(HOLD)
    holder = subprocess.Popen([sys.argv[1], "script", s.db, s.folder.name + "/hold.py", "Hold", "--user", "admin", "--data", "{}"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    time.sleep(1)
    status, body = s.api("PATCH", f"/api/dcim/sites/{lab_id}/", {"description": "Waiting"})
    same(status, 503, f"a save during a long script is busy, not a server error: {status} {body}")
    yes(isinstance(body, dict) and "busy" in body.get("detail", "").lower(), f"one sentence says so: {body}")
    holder.communicate()
    same(holder.returncode, 0, "the script itself still completes")
    done()
