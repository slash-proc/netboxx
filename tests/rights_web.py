#!/usr/bin/env python3
"""Someone who manages users must not become administrator, and exports must not give away secrets or hidden rows."""
import sqlite3
import sys

from web import Site, done, same, yes

with Site(sys.argv[1]) as s:
    all_of = ["view", "add", "change", "delete"]
    mia = s.user("mia", [(all_of, ["users.user", "users.token"])])
    me = next(u for u in s.api("GET", "/api/users/users/")[1]["results"] if u["username"] == "mia")["id"]
    admin = next(u for u in s.api("GET", "/api/users/users/")[1]["results"] if u["username"] == "admin")["id"]

    def supers():
        with sqlite3.connect(f"file:{s.db}?mode=ro", uri=True) as db:
            return sorted(n for (n,) in db.execute("SELECT username FROM users_user WHERE is_superuser = 1"))

    def stored(name):
        with sqlite3.connect(f"file:{s.db}?mode=ro", uri=True) as db:
            return (db.execute("SELECT password FROM users_user WHERE username = ?", (name,)).fetchone() or [None])[0]

    before = stored("admin")
    tries = {
        "import, new": lambda: mia.post("/users/users/import/", {"data": "username,password,is_superuser\nroot2,Long-Enough-77,true\n"}),
        "import, update": lambda: mia.post("/users/users/import/", {"data": f"id,is_superuser\n{me},true\n"}),
        "bulk edit": lambda: mia.post("/users/users/edit/", {"pk": [str(me)], "apply": "1", "is_superuser": "true"}),
        "form": lambda: mia.post(f"/users/users/{me}/edit/", {"username": "mia", "is_active": "on", "_administrator": "on", "is_superuser": "on"}),
        "API, change": lambda: mia.api("PATCH", f"/api/users/users/{me}/", {"is_superuser": True}),
        "API, new": lambda: mia.api("POST", "/api/users/users/", {"username": "root3", "password": "Long-Enough-77", "is_superuser": True}),
    }
    for what, attempt in tries.items():
        got = attempt()
        same(supers(), ["admin"], f"nobody becomes administrator: {what} ({got[0]})")
    takeover = {
        "import": lambda: mia.post("/users/users/import/", {"data": f"id,password\n{admin},Taken-Over-1234\n"}),
        "API": lambda: mia.api("PATCH", f"/api/users/users/{admin}/", {"password": "Taken-Over-1234"}),
        "form": lambda: mia.post(f"/users/users/{admin}/edit/", {"username": "admin", "is_active": "on", "password": "Taken-Over-1234", "confirm_password": "Taken-Over-1234"}),
    }
    for what, attempt in takeover.items():
        got = attempt()
        same(stored("admin") == before, True, f"an administrator's password stays: {what} ({got[0]})")
    got = mia.api("DELETE", f"/api/users/users/{admin}/")
    same((got[0], stored("admin") == before), (403, True), "an administrator is not deleted")
    same(mia.api("PATCH", f"/api/users/users/{me}/", {"first_name": "Mia"})[0], 200, "everybody else can still be changed")
    same(mia.api("PATCH", f"/api/users/users/{admin}/", {"is_active": False})[0], 403, "nor shut out")
    got = mia.api("POST", "/api/users/tokens/", {"user": admin})
    yes(got[0] >= 400, f"no token in an administrator's name: API ({got[0]})")
    mia.post("/users/tokens/import/", {"data": "user,description\nadmin,mine\n"})
    same(s.api("GET", "/api/users/tokens/?user=admin&description=mine")[1]["count"], 0, "nor by import")

    # An administrator's import: a password is stored hashed
    s.post("/users/users/import/", {"data": "username,password\nnora,Quite-Long-4711\n"})
    yes((stored("nora") or "").startswith("pbkdf2_sha256$"), f"an imported password is hashed: {str(stored('nora'))[:14]}")

    text = s.page("/users/users/?export")[1]
    yes("admin" in text and "pbkdf2" not in text and "password" not in text.split("\n")[0], "no passwords in an export")
    yes("pbkdf2" not in s.post("/users/users/export/", {"_all": "1"})[1], "nor of ticked rows")

    for n in ("a", "b", "c"):
        s.add("/api/dcim/sites/", {"name": f"Site {n}", "slug": n, "status": "planned" if n == "c" else "active"})
    same(s.post("/dcim/sites/export/", {"_all": "1"})[1].count("Site "), 3, "everything that is selected")
    same(s.post("/dcim/sites/export/", {"_all": "1", "status": "active"})[1].count("Site "), 2, "as far as the filter goes")
    finn = s.user("finn", [("view", ["dcim.site"], {"name": "Site a"})])
    same(finn.post("/dcim/sites/export/", {"_all": "1"})[1].count("Site "), 1, "only rows the person may see, ticked")
    same(finn.page("/dcim/sites/?export")[1].count("Site "), 1, "only rows the person may see, listed")

    # the permission form offers the registered actions, and keeps one it does not know when saved
    status, perm = s.api("POST", "/api/users/permissions/", {"name": "odd", "object_types": ["dcim.site"], "actions": ["view", "custom_x"], "users": [me]})
    same(status, 201, "a permission with an unknown action is made")
    edit = s.page(f"/users/permissions/{perm['id']}/edit/")[1]
    yes('value="sync"' in edit and 'value="render_config"' in edit and 'value="run"' in edit, "registered actions are offered")
    yes('value="custom_x"' in edit, "an unknown action a permission has is offered")
    s.post(f"/users/permissions/{perm['id']}/edit/", {"name": "odd", "enabled": "on", "object_types": ["dcim.site"], "actions": ["view", "custom_x"], "users": [str(me)]})
    same(s.api("GET", f"/api/users/permissions/{perm['id']}/")[1]["actions"], ["view", "custom_x"], "saving the form drops no action")
    s.post(f"/users/permissions/{perm['id']}/edit/", {"name": "odd", "enabled": "on", "object_types": ["dcim.site"], "actions": ["view", "custom_x", "export, approve"], "users": [str(me)]})
    same(s.api("GET", f"/api/users/permissions/{perm['id']}/")[1]["actions"], ["view", "custom_x", "export", "approve"], "typed actions are added to the ticked ones")
    status = s.post(f"/users/permissions/{perm['id']}/edit/", {"name": "odd", "enabled": "on", "object_types": ["dcim.site"], "actions": ["view", "no good!"], "users": [str(me)]})[0]
    yes(status != 303, "an action with other characters is refused")
    same(len(s.api("GET", f"/api/users/permissions/{perm['id']}/")[1]["actions"]), 4, "and nothing is changed")
done()
