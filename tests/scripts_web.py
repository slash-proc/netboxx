"""Custom scripts: a script reads and writes objects through the server with its user's rights; log and result come back as JSON."""
import json, subprocess, sys, web
from web import same, yes

READ = '''
from dcim.models import Site
from extras.scripts import Script


class ActiveSites(Script):
    def run(self, data, commit):
        names = []
        for site in Site.objects.filter(status="active").order_by("name"):
            self.log_success(f"Active: {site.name}", site)
            names.append(site.name)
        self.log_info(f"{Site.objects.count()} sites in all")
        return ", ".join(names)
'''

BROKEN = '''
from dcim.models import Site
from extras.scripts import Script


class Broken(Script):
    def run(self, data, commit):
        Site.objects.filter(status="active").get(name="Nowhere")
'''

WRITE = '''
from dcim.models import Site
from extras.scripts import Script


class Write(Script):
    def run(self, data, commit):
        site = Site(name="Made", slug="made", status="planned")
        site.save()
        self.log_success(f"Made {site}", site)
        lab = Site.objects.get(name="Lab")
        lab.description = "Changed"
        lab.save()
        return "done"
'''

DUPLICATE = WRITE.replace('        return "done"', '        Site(name="Made", slug="made").save()  # a duplicate slug is refused\n        return "done"')

FOREVER = "class Forever:\n    def run(self, data, commit):\n        while True:\n            pass\n"
PRINTS = "class Prints:\n    def run(self, data, commit):\n        while True:\n            print('x' * 100)\n"
# Someone else saves while the script waits, then the script changes: the change must go through.
SLOW = '''
import time
from dcim.models import Site
from extras.scripts import Script


class Slow(Script):
    def run(self, data, commit):
        lab = Site.objects.get(name="Lab")
        time.sleep(2)
        lab.description = "Changed"
        lab.save()
        return "done"
'''
# Requests written to the socket that nobody reads: the server must give up at the time limit, not hang.
FLOOD = "import os\n\n\nclass Flood:\n    def run(self, data, commit):\n        for _ in range(5000):\n            os.write(3, b'{\"id\": 1, \"op\": \"list\", \"model\": \"dcim.site\", \"limit\": 1000}\\n')\n        return 'done'\n"
CHOICES = """
from dcim.choices import DeviceStatusChoices
from dcim.choices import SiteStatusChoices
from extras.scripts import Script


class Choices(Script):
    def run(self, data, commit):
        return [DeviceStatusChoices.STATUS_ACTIVE, SiteStatusChoices.STATUS_PLANNED, len(DeviceStatusChoices.CHOICES)]
"""
# A script that changes something, then computes for 5 seconds: how long someone else's save waits.
LONG = """
import time
from dcim.models import Site
from extras.scripts import Script


class Long(Script):
    def run(self, data, commit):
        lab = Site.objects.get(name="Lab")
        lab.description = "Long"
        lab.save()
        time.sleep(5)
        return "done"
"""
MEMORY = "class Memory:\n    def run(self, data, commit):\n        bytearray(2 << 30)\n        return 'kept'\n"
WRITES = "import os\n\n\nclass Writes:\n    def run(self, data, commit):\n        for _ in range(100):\n            os.write(1, b'x' * (1 << 20))\n        return 'done'\n"


def script(s, text, name, cls, user="admin", data="{}", commit=False, limit=None):
    path = s.folder.name + "/" + name + ".py"
    open(path, "w").write(text)
    args = [sys.argv[1], "script", s.db, path, cls, "--user", user, "--data", data] + (["--commit"] if commit else []) + (["--time-limit", str(limit)] if limit else [])
    out = subprocess.run(args, capture_output=True, text=True, timeout=120)
    same(out.returncode, 0, f"script {cls}: {out.stderr}")
    return json.loads(out.stdout)

def sites(s):
    return {site["name"]: site for site in s.api("GET", "/api/dcim/sites/?limit=100")[1]["results"]}

with web.Site(sys.argv[1]) as s:
    # Scripts are off by default: the command says so in one sentence, and runs nothing.
    off = subprocess.run([sys.argv[1], "script", s.db, "/dev/null", "Nothing"], capture_output=True, text=True)
    same(off.returncode, 1, "scripts are off by default")
    yes("Custom scripts are off" in off.stderr, f"one sentence says so: {off.stderr}")
    open(s.db + ".conf", "w").write("scripts = on\n")
    s.add("/api/dcim/sites/", {"name": "Lab", "slug": "lab", "status": "active"})
    s.add("/api/dcim/sites/", {"name": "Old", "slug": "old", "status": "planned"})
    s.add("/api/dcim/sites/", {"name": "Core", "slug": "core", "status": "active"})

    made = script(s, READ, "read", "ActiveSites")
    same(made["status"], "completed", f"read: {made}")
    same(made["result"], "Core, Lab", "the result is what run returned")
    texts = [line["message"] for line in made["log"]]
    yes("Active: Core" in texts and "Active: Lab" in texts, f"success lines with the names: {texts}")
    yes("3 sites in all" in texts, f"count of all sites: {texts}")
    same(made["log"][0]["object"]["model"], "dcim.site", "a log line names the object's model")
    same(made["error"], "", "no error")

    failed = script(s, BROKEN, "broken", "Broken")
    same(failed["status"], "errored", f"a missing object ends the script with an error: {failed}")
    yes("does not exist" in failed["error"], f"the error names it: {failed['error']}")
    yes(any("Traceback" in line["message"] for line in failed["log"] if line["level"] == "failure"), "the traceback is in the log")

    # Writes: a dry run leaves nothing behind; with commit the changes stay; a refused change ends the run and nothing is kept.
    before = sites(s)
    dry = script(s, WRITE, "dry", "Write")
    same(dry["status"], "completed", f"the dry run completes: {dry}")
    same(sites(s), before, "a dry run leaves nothing behind")

    refused = script(s, DUPLICATE, "refused", "Write", commit=True)
    same(refused["status"], "errored", f"a duplicate slug is refused: {refused}")
    same(sites(s), before, "a run that errs is not committed even with commit")

    kept = script(s, WRITE, "kept", "Write", commit=True)
    same(kept["status"], "completed", f"the changes are kept with commit: {kept}")
    now = sites(s)
    same(now["Made"]["status"]["value"], "planned", "the new site is there")
    same(now["Lab"]["description"], "Changed", "the update is there")

    # Rights: a user who may only view gets an error, not an empty answer.
    s.user("viewer", [("view", ["dcim.site"])])
    denied = script(s, WRITE, "denied", "Write", user="viewer", commit=True)
    same(denied["status"], "errored", f"a user without the right gets an error: {denied}")
    yes("permission" in denied["error"], f"the error says so: {denied['error']}")
    s.user("nobody", [])
    nobody = script(s, READ, "nobody", "ActiveSites", user="nobody")
    yes("permission" in nobody["error"], f"no rights to view either: {nobody['error']}")

    # Limits: a script that never ends is stopped; one that prints without end cannot fill the log.
    forever = script(s, FOREVER, "forever", "Forever", limit=2)
    same(forever["status"], "errored", "a script that never ends is stopped")
    yes("longer than 2 seconds" in forever["error"], f"the error says why: {forever['error']}")
    prints = script(s, PRINTS, "prints", "Prints", limit=2)
    same(prints["status"], "errored", "printing without end is stopped too")
    output = [line["message"] for line in prints["log"] if line["level"] == "output"]
    yes(sum(len(m) for m in output) <= 70 * 1024, f"the output stays within the limit: {sum(len(m) for m in output)}")

    # Another save during a read-only wait does not block the script or make its later change fail.
    import threading, time
    timer = threading.Timer(0.5, lambda: s.add("/api/dcim/sites/", {"name": "Other", "slug": "other", "status": "active"}))
    timer.start()
    slow = script(s, SLOW, "slow", "Slow", commit=True)
    timer.join()
    same(slow["status"], "completed", f"a change after someone else's save goes through: {slow}")
    yes("Other" in sites(s), "the other save is there")
    same(sites(s)["Lab"]["description"], "Changed", "the script's change is kept")

    waited = []
    def other_save():
        began = time.time()
        s.add("/api/dcim/sites/", {"name": "Waiter", "slug": "waiter", "status": "active"})
        waited.append(round(time.time() - began, 2))
    timer = threading.Timer(1.0, other_save)
    timer.start()
    long_run = script(s, LONG, "long", "Long", commit=True)
    timer.join()
    print(f"MEASURE other save waited {waited} s while a 5 s script with a change ran ({long_run['status']})")
    yes(len(waited) == 1 and "Waiter" in sites(s), f"the other save went through: {waited}")

    # A script that writes requests and never reads the answers is stopped at the time limit.
    started = time.time()
    flood = script(s, FLOOD, "flood", "Flood", limit=2)
    same(flood["status"], "errored", f"unread answers do not hang the server: {flood}")
    yes("longer than 2 seconds" in flood["error"], f"the error says why: {flood['error']}")
    yes(time.time() - started < 60, "the server came back in time")

    # Memory (1 GB) and the output file (1 MB) are limited by the runner, whatever the script does.
    memory = script(s, MEMORY, "memory", "Memory")
    same(memory["status"], "errored", f"a script with too much memory is stopped: {memory}")
    yes("MemoryError" in memory["error"], f"the error names it: {memory['error']}")
    writes = script(s, WRITES, "writes", "Writes")
    same(writes["status"], "errored", f"writing past the file limit is an error: {writes}")
    output = [line["message"] for line in writes["log"] if line["level"] == "output"]
    yes(sum(len(m) for m in output) <= 70 * 1024, f"the output stays within the limit: {sum(len(m) for m in output)}")

    # The choices of NetBox's own sets are there under their names; a set that is not read raises by name.
    chosen = script(s, CHOICES, "choices", "Choices")
    same(chosen["result"], ["active", "planned", 7], f"choice constants and their count: {chosen}")

    missing = script(s, READ, "missing", "NoSuchClass")
    same(missing["status"], "errored", "a missing class is an error")

web.done()
