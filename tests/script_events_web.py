"""Event rules that start scripts: a rule on creating a site starts a script that sets its description; conditions that do not
match start nothing; a script that changes its object on every update stops at five runs; with scripts off the change is saved
and its job says so; a user without the run right still gets the rule's run, but a form or API post with "rule" starts none;
an inactive user's run is refused."""
import json, sqlite3, subprocess, sys, time
import web
from web import same, yes, done

DESCRIBE = '''from extras.scripts import Script
from dcim.models import Site


class Describe(Script):
    class Meta:
        name = "Describe"

    def run(self, data, commit):
        site = Site.objects.get(pk=data["id"])
        site.description = "Set by a rule"
        site.save()
        return "done"


class Loop(Script):
    class Meta:
        name = "Loop"

    def run(self, data, commit):
        site = Site.objects.get(pk=data["id"])
        site.description = site.description + "."
        site.save()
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


def rows(db, sql, args=()):
    con = sqlite3.connect(db, timeout=5)
    try:
        return con.execute(sql, args).fetchall()
    finally:
        con.close()


def count(db, sql, args=()):
    return rows(db, sql, args)[0][0]


# Changes that are taken back again: only tried, or refused after the object was saved. Run from the command line, whose webhooks
# stay in the queue (the server is not woken), so that what the rules were told can be read.
UNDONE = '''from extras.scripts import Script
from dcim.models import Site
from extras.models import Tag


def refused(f):
    try:
        f()
    except Exception as e:
        return str(e)


class Undone(Script):
    def run(self, data, commit):
        alpha, beta, gamma, delta = (Site.objects.get(name=n) for n in ("Alpha", "Beta", "Gamma", "Delta"))
        wrong = Tag.objects.get(slug="devices")
        beta.description = "only checked"
        beta.full_clean()
        alpha.description = "kept"
        alpha.save()
        alpha.description, alpha.tags = "refused", [wrong]  # merged into the event of the change before, then refused
        out = [refused(alpha.save)]
        alpha = Site.objects.get(name="Alpha")
        out.append(alpha.description)
        alpha.tags = [Tag.objects.get(slug="sites")]
        alpha.save()
        delta.description, delta.tags = "refused", [wrong]
        out.append(refused(delta.save))
        out.append(refused(gamma.delete))  # a protection rule
        gamma.status = "retired"
        gamma.save()
        gamma.delete()
        out.append(Site.objects.filter(name="Gamma").count())
        return out
'''


def wait_for(db, sql, args, ok, seconds=60):
    end = time.time() + seconds
    got = rows(db, sql, args)
    while not ok(got) and time.time() < end:
        time.sleep(0.2)
        got = rows(db, sql, args)
    return got


with web.Site(sys.argv[1], conf="scripts = on\n") as s:
    DB = s.db
    upload(s, "events.py", DESCRIBE)
    describe = s.api("GET", "/api/extras/scripts/events.Describe/")[1]["id"]
    loop = s.api("GET", "/api/extras/scripts/events.Loop/")[1]["id"]

    def rule(name, event, script, **extra):
        return s.add("/api/extras/event-rules/", {"name": name, "object_types": ["dcim.site"], "event_types": [event], "action_type": "script",
                                                  "action_object_type": "extras.script", "action_object_id": script, **extra})

    # a rule on creation starts its script, which changes the new site
    first = rule("Describe on create", "object_created", describe)
    lab = s.add("/api/dcim/sites/", {"name": "Lab", "slug": "lab"})
    wait_for(DB, "SELECT count(*) FROM core_job WHERE object_id = ? AND status = 'completed'", (describe,), lambda g: g[0][0] >= 1)
    same(s.api("GET", f"/api/dcim/sites/{lab}/")[1]["description"], "Set by a rule", "the rule's script sets the description of the site")

    # conditions that do not match start nothing: only the rule without conditions starts a run for Other
    rule("Only Nope", "object_created", describe, conditions={"attr": "name", "value": "Nope", "op": "eq"})
    before = count(DB, "SELECT count(*) FROM core_job WHERE object_id = ?", (describe,))
    s.add("/api/dcim/sites/", {"name": "Other", "slug": "other"})
    same(count(DB, "SELECT count(*) FROM core_job WHERE object_id = ?", (describe,)) - before, 1, "a rule whose conditions do not match starts no run")

    wait_for(DB, "SELECT count(*) FROM core_job WHERE object_id = ? AND status = 'completed'", (describe,), lambda g: g[0][0] >= 2)  # Other is named before the loop rule exists
    # a script that changes its object on every update stops at five runs and the sixth change says why
    rule("Loop on update", "object_updated", loop)
    s.api("PATCH", f"/api/dcim/sites/{lab}/", {"comments": "Start"})
    wait_for(DB, "SELECT count(*) FROM core_job WHERE object_id = ? AND status = 'completed'", (loop,), lambda g: g[0][0] >= 5)
    wait_for(DB, "SELECT count(*) FROM core_job WHERE error LIKE 'Stopped:%'", (), lambda g: g[0][0] >= 1)
    time.sleep(2)
    same(count(DB, "SELECT count(*) FROM core_job WHERE object_id = ?", (loop,)), 5, "a chain of script changes stops at five runs")
    same(count(DB, "SELECT count(*) FROM core_job WHERE error LIKE 'Stopped:%'"), 1, "the change at the limit says that no script is started")

    # a user without the run right: the rule's run still happens, but no post with "rule" starts one
    editor = s.user("editor", [("add", ["dcim.site"]), ("view", ["dcim.site"]), ("change", ["dcim.site"])])
    same(editor.api("POST", "/api/dcim/sites/", {"name": "Ed", "slug": "ed"})[0], 201, "the editor adds a site")
    editor_id = count(DB, "SELECT id FROM users_user WHERE username = 'editor'")
    wait_for(DB, "SELECT count(*) FROM core_job WHERE user_id = ? AND status = 'completed'", (editor_id,), lambda g: g[0][0] >= 1)
    same(count(DB, "SELECT count(*) FROM core_job WHERE user_id = ? AND object_id = ? AND status = 'completed'", (editor_id, describe)), 1,
         "the rule's run completes for a user without the run right")
    before = count(DB, "SELECT count(*) FROM core_job WHERE object_id = ?", (describe,))
    status, _ = editor.api("POST", "/api/extras/scripts/events.Describe/", {"data": {}, "commit": True, "rule": first})
    yes(status != 201, "a rule posted at the top level of the API starts no run")
    status, _ = editor.api("POST", "/api/extras/scripts/events.Describe/", {"data": {"rule": first}, "commit": True})
    yes(status != 201, "a rule posted inside data of the API starts no run")
    post(editor, "/extras/scripts/events.Describe/", {"rule": first, "commit": "on"})
    post(editor, "/extras/scripts/events.Describe/", {"data": first, "rule": first, "commit": "on"})
    same(count(DB, "SELECT count(*) FROM core_job WHERE object_id = ?", (describe,)), before, "neither the API nor the form starts a run with a rule")

    # an inactive user's run queued by a rule is refused
    s.user("gone", [("add", ["dcim.site"])])
    gone = count(DB, "SELECT id FROM users_user WHERE username = 'gone'")
    con = sqlite3.connect(DB, timeout=5)
    con.execute("UPDATE users_user SET is_active = 0 WHERE id = ?", (gone,))
    con.execute("INSERT INTO core_job (object_type_id, object_id, name, created, user_id, status, data, error, job_id, queue_name, notifications, log_entries) "
                "VALUES ((SELECT object_type_id FROM core_job WHERE object_id = ? LIMIT 1), ?, 'Describe', datetime('now'), ?, 'pending', ?, '', 'gone-run', 'default', 'never', '[]')",
                (describe, describe, gone, '{"data": {}, "commit": true, "rule": %d}' % first))
    con.commit()
    con.close()
    s.api("POST", "/api/extras/scripts/events.Describe/", {"data": {}, "commit": True})  # wakes the runner
    got = wait_for(DB, "SELECT status, error FROM core_job WHERE user_id = ?", (gone,), lambda g: g and g[0][0] != "pending")
    same(got[0][0], "errored", "an inactive user's run is errored")
    same(got[0][1], "The user who started this run is not active or does not exist.", "its job says why")

    con = sqlite3.connect(DB, timeout=5)
    con.execute("PRAGMA wal_checkpoint(TRUNCATE)")  # the copy takes the main file only
    con.close()
    with web.Site(sys.argv[1], database=DB) as off:  # a copy without scripts turned on
        made = off.add("/api/dcim/sites/", {"name": "Off", "slug": "off"})
        same(count(off.db, "SELECT count(*) FROM core_job WHERE error = 'Custom scripts are off: set scripts to on in the settings.'"), 1,
             "with scripts off the rule's job says so")
        same(off.api("GET", f"/api/dcim/sites/{made}/")[1]["name"], "Off", "the change itself is saved")

with web.Site(sys.argv[1], conf="scripts = on\n") as s:
    for name in ("Alpha", "Beta", "Gamma", "Delta"):
        s.add("/api/dcim/sites/", {"name": name, "slug": name.lower(), "status": "active"})
    s.add("/api/extras/tags/", {"name": "Devices", "slug": "devices", "object_types": ["dcim.device"]})
    s.add("/api/extras/tags/", {"name": "Sites", "slug": "sites"})
    hook = s.add("/api/extras/webhooks/", {"name": "hook", "payload_url": "http://127.0.0.1:9/"})
    s.add("/api/extras/event-rules/", {"name": "tell", "object_types": ["dcim.site"], "event_types": ["object_created", "object_updated", "object_deleted"],
                                       "action_type": "webhook", "action_object_type": "extras.webhook", "action_object_id": hook})
    con = sqlite3.connect(s.db, timeout=5)
    con.execute("UPDATE core_configrevision SET active = 0")
    con.execute("INSERT INTO core_configrevision (created, comment, data, active) VALUES (datetime('now'), '', ?, 1)",
                (json.dumps({"PROTECTION_RULES": {"dcim.site": [{"status": {"eq": "retired"}}]}}),))
    con.commit()
    con.close()
    path = s.folder.name + "/undone.py"
    open(path, "w").write(UNDONE)
    ran = subprocess.run([sys.argv[1], "script", s.db, path, "Undone", "--commit"], capture_output=True, text=True, timeout=120)
    made = json.loads(ran.stdout)
    same(made["status"], "completed", f"the script runs: {made} {ran.stderr}")
    out = made["result"]
    yes("cannot be assigned" in out[0] and "cannot be assigned" in out[2] and "protection rule" in out[3], f"the refusals: {out}")
    same((out[1], out[4]), ("kept", 0), "a refused change leaves the row as it was, and the deletion allowed later happens")

    told = [json.loads(r[0]) for r in rows(s.db, "SELECT context FROM nbx_webhook ORDER BY job_id")]
    same(sorted((c["data"]["name"], c["event"]) for c in told), [("Alpha", "updated"), ("Gamma", "deleted")], "rules hear of what happened, not of what was taken back")
    alpha = next((c for c in told if c["data"]["name"] == "Alpha"), None)
    if alpha:
        same((alpha["data"]["description"], alpha["snapshots"]["prechange"]["description"], alpha["snapshots"]["postchange"]["description"]), ("kept", "", "kept"), "as it ended up")
        ids = alpha.get("object_change_ids", [])
        same(rows(s.db, f"SELECT count(*) FROM core_objectchange WHERE id IN ({','.join('?' * len(ids))}) AND object_repr = 'Alpha'", ids)[0][0], len(ids), "with change records that exist")
    logged = [json.loads(r[0]) for r in rows(s.db, "SELECT postchange_data FROM core_objectchange WHERE object_repr = 'Alpha' AND action = 'update' ORDER BY id")]
    same([c["description"] for c in logged if c["description"] != "kept"], [], "no record of the refused change")
    same(logged[-1]["tags"] if logged else None, ["Sites"], "the later tags are in the log")

done()
