"""`netbox-cxx script` saves under the same rules as the server: the hooks, types and protect links of the plugins that are on, the
settings' validation rules and the validator classes. A plugin that cannot be loaded stops the script; setting a password needs none of this."""
import json, os, sqlite3, subprocess, sys, tempfile
import web
from web import same, yes, done

binary = sys.argv[1]

MANIFEST = """name: guard
title: Guard
version: 1.0.0
may:
  view: [dcim.site, dcim.region]
models:
  item:
    label: item
    path: items
    fields:
      name: {type: text, max: 50, required: true}
      area: {type: link, to: dcim.region, on_delete: protect}
"""

HOOKS = """nbx.before_save("dcim.site", function(new, old)
    if new.name == "forbidden" then nbx.refuse("Not that name", "name") end
end)
nbx.before_delete("dcim.site", function(old)
    if old.name == "keep" then nbx.refuse("This one stays") end
end)
"""

VALIDATOR = """from extras.validators import CustomValidator


class Names(CustomValidator):
    def validate(self, instance, request):
        if instance.name == "bad":
            self.fail("The class says no.", field="name")
"""

SCRIPT = """from extras.scripts import Script
from dcim.models import Region, Site
from guard.models import Item


def tried(f):
    try:
        f()
        return "done"
    except Exception as e:
        return str(e)


class Try(Script):
    def run(self, data, commit):
        region = Region.objects.create(name="North", slug="north")
        out = [tried(lambda: Site.objects.create(name=n, slug=n, status="active")) for n in ("forbidden", "bad", "ruled", "keep")]
        Item.objects.create(name="pin", area=region)
        out.append(Item.objects.get(name="pin").area.name)
        out.append(tried(Site.objects.get(name="keep").delete))
        out.append(tried(region.delete))
        return out
"""

with tempfile.TemporaryDirectory() as folder:
    db = folder + "/test.sqlite"
    env = {**os.environ, "NBX_ADMIN_PASSWORD": web.PASSWORD}

    def run(*args):
        return subprocess.run([binary, *args], capture_output=True, text=True, timeout=120, env=env)

    def put(path, text):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)

    same(run("init", db).returncode, 0, "a new database")
    put(db + ".conf", "scripts = on\nplugins = guard\n")
    put(db + ".plugins/guard/plugin.yaml", MANIFEST)
    put(db + ".plugins/guard/main.luau", HOOKS)
    put(db + ".validators/shop.py", VALIDATOR)
    put(folder + "/try.py", SCRIPT)
    with sqlite3.connect(db) as con:
        con.execute("UPDATE core_configrevision SET active = 0")
        con.execute("INSERT INTO core_configrevision (created, comment, data, active) VALUES (datetime('now'), '', ?, 1)",
                    (json.dumps({"CUSTOM_VALIDATORS": {"dcim.site": ["shop.Names", {"name": {"neq": "ruled"}}]}}),))
    con.close()

    ran = run("script", db, folder + "/try.py", "Try", "--commit")
    made = json.loads(ran.stdout or "{}")
    same(made.get("status"), "completed", f"the script runs and knows the plugin's type: {made} {ran.stderr}")
    out = made.get("result") or [""] * 7
    yes("Not that name" in out[0], f"a plugin's before_save refuses: {out[0]}")
    yes("The class says no." in out[1], f"a validator class refuses: {out[1]}")
    yes("does not equal ruled" in out[2], f"a validation rule of the settings refuses: {out[2]}")
    same((out[3], out[4]), ("done", "North"), "what nothing refuses is saved, and the plugin's type is read")
    yes("This one stays" in out[5], f"a plugin's before_delete refuses: {out[5]}")
    yes("pin" in out[6], f"a protect link of the plugin's type holds: {out[6]}")
    with sqlite3.connect(db) as con:
        same([r[0] for r in con.execute("SELECT name FROM dcim_site ORDER BY name")], ["keep"], "only what was allowed is there")
    con.close()

    put(db + ".conf", "scripts = on\nplugins = missing\n")
    for args in (("script", db, folder + "/try.py", "Try", "--commit"), ("serve", db, "1")):
        stopped = run(*args)
        yes(stopped.returncode != 0 and "there is no missing" in stopped.stderr and not stopped.stdout, f"{args[0]} stops without the plugin: {stopped.returncode} {stopped.stderr}")
    same(run("password", db, "admin").returncode, 0, "a password can be set whatever the plugins")

done()
