"""Plugins: their pages, API, tabs, panels, files, hooks and the list for administrators, with a small plugin "shop"."""
import json, os, sys, threading, time
import web
from web import same, yes

MANIFEST = """name: shop
title: Shop
version: 1.2.0
author: Ada
author_email: ada@example.org
description: Keeps a shop
may:
  view: [dcim.site, dcim.manufacturer, wireless.wirelesslan]
  add: [dcim.manufacturer]
  change: [dcim.site, dcim.manufacturer, wireless.wirelesslan]
"""

MAIN = """
nbx.page("overview/", {title = "Overview", needs = {"dcim.view_site"}, scripts = {"shop.js"}, styles = {"shop.css"}}, function(req)
    return {template = "overview.html", data = {sites = nbx.count("dcim.site"), q = req.query.q and req.query.q[1] or "", who = req.user.name}}
end)
nbx.page("write/", {}, function(req)
    local id = nbx.create("dcim.manufacturer", {name = req.form.name and req.form.name[1] or "from a link", slug = req.form.slug and req.form.slug[1] or "from-a-link"})
    if req.form.stop then nbx.refuse("stopped after writing") end
    return {template = "overview.html", data = {sites = id, q = "", who = ""}}
end)
nbx.page("away/", {}, function() return {redirect = "//example.org/"} end)
nbx.page("home/", {}, function() return {redirect = "/plugins/shop/overview/"} end)
nbx.page("file/", {}, function() return {file = "<script>x</script>", type = "text/html", name = "a\\"b/c.html"} end)
nbx.page("broken/", {}, function() local x = nil; return x.field end)
nbx.page("endless/", {}, function() while true do end end)
nbx.page("outside/", {}, function() return {template = "../plugin.yaml"} end)
nbx.api("GET", "stock/", function(req) return {json = {sites = nbx.count("dcim.site"), q = req.query.q}} end)
nbx.api("POST", "stock/", function(req)
    local id = nbx.create("dcim.manufacturer", {name = req.body.name, slug = req.body.name})
    if req.body.stop then nbx.fail(409, "not this one") end
    return {status = 201, json = {id = id}}
end)
nbx.api("GET", "secret/", function() return {json = {}} end)
nbx.tab("dcim.site", {label = "Shop", path = "shop"}, function(req, site) return {template = "tab.html", data = {name = site.name}} end)
nbx.panel("dcim.site", {place = "bottom"}, function(req, site)
    if site.name == "quiet" then return nil end
    if site.name == "faulty" then error("panel is faulty") end
    return {template = "panel.html", data = {name = site.name}}
end)
nbx.before_save("dcim.site", function(new, old)
    if new.name == "forbidden" then nbx.refuse("Not that name", "name") end
    if new.name == "fault" then error("hook is faulty") end
    if new.name == "invalid" then new.status = "no-such-status" end
    if old == nil and new.description == "" then new.description = "made by shop" end
end)
nbx.before_save("dcim.site", function(new, old)
    if old == nil and new.description == "made by shop" then new.comments = "and seen by the second" end
end)
nbx.after_save("dcim.site", function(new, old)
    if new.name == "after" then nbx.create("dcim.manufacturer", {name = "after " .. new.id, slug = "after-" .. new.id}) end
    if new.name == "endless" then nbx.update("dcim.site", new.id, {description = new.description .. "."}) end
end)
nbx.before_save("users.user", function(new, old) error("never for accounts") end)
nbx.before_save("wireless.wirelesslan", function(new, old)
    if new.auth_psk ~= nil then error("a secret was given to a hook") end
    if new.ssid == "sneak" then new.auth_psk = "mine" end
    new.description = "seen by shop"
end)
nbx.before_save("dcim.site", function(new, old)
    if new.custom_field_data ~= nil or (old and old.custom_field_data ~= nil) then error("custom_field_data is not the name") end
    local fields = new.custom_fields
    if fields.code == "stop" then nbx.refuse("The code says stop") end
    if fields.code == "mark" then fields.stamp = "by shop" end
    if fields.code == "wipe" then fields.stamp = nil end
    if new.name == "compare" then nbx.refuse(json.encode({old, nbx.get("dcim.site", old.id)})) end
end)
nbx.before_save("dcim.site", function(new, old)
    if new.custom_fields.code == "mark" then new.custom_fields.note = "after " .. new.custom_fields.stamp end
end)
nbx.before_delete("dcim.site", function(old)
    if old.name == "keep" then nbx.refuse("This one stays") end
end)
"""

FILES = {
    "plugin.yaml": MANIFEST,
    "main.luau": MAIN,
    "templates/overview.html": '<p id="o">{{ data.sites }} sites; {{ data.q }}; {{ data.who }}; {{ plugin.api }}</p>{% include "part.html" %}',
    "templates/part.html": '<p>included</p>',
    "templates/tab.html": '<p>tab of {{ data.name }}</p>',
    "templates/panel.html": '<p class="shop-panel">panel of {{ data.name }}</p>',
    "static/shop.js": "// shop\n",
    "static/shop.css": "#o { color: inherit }\n",
    "static/notes.txt": "not a type that is served\n",
}

folder = ""
popen = web.subprocess.Popen


def with_plugin(args, **how):  # the files have to be there before the server starts
    global folder
    folder = args[2] + ".plugins/shop/"
    for name, text in FILES.items():
        write(name, text)
    if not os.path.islink(folder + "static/out.json"):  # the program is started more than once
        os.symlink("/etc/hostname", folder + "static/out.json")
    return popen(args, **how)


def write(name, text):
    os.makedirs(os.path.dirname(folder + name), exist_ok=True)
    open(folder + name, "w").write(text)


web.subprocess.Popen = with_plugin
web.Site.expected_log = [r"^plugin shop: "]

with web.Site(sys.argv[1], conf="plugins = shop\n") as s:
    web.subprocess.Popen = popen
    site = s.add("/api/dcim/sites/", {"name": "<Rome>", "slug": "rome"})

    # pages
    status, text = s.page("/plugins/shop/overview/?q=%3Cb%3E")
    same(status, 200, "a page: " + text[-400:])
    yes("1 sites; &lt;b&gt;; admin; /api/plugins/shop/" in text and "<p>included</p>" in text, "data, escaped, and an include")
    yes('src="/plugins/shop/static/shop.js?v=' in text and 'href="/plugins/shop/static/shop.css?v=' in text and '<meta name="csrf"' in text, "scripts, styles, token")
    same(s.page("/plugins/shop/nothing/")[0], 404, "a path nobody registered")
    same(s.page("/plugins/other/overview/")[0], 404, "a plugin that is off")
    status, text = s.page("/plugins/shop/write/")
    yes(status == 500 and "may not change anything" in text, "a GET writes nothing: " + str(status))
    same(s.api("GET", "/api/dcim/manufacturers/")[1]["count"], 0, "nothing was written")
    same(s.post("/plugins/shop/write/", {"name": "a", "slug": "a", "stop": "1"})[0], 400, "a refusal")
    same(s.api("GET", "/api/dcim/manufacturers/")[1]["count"], 0, "all or nothing")
    same(s.post("/plugins/shop/write/", {"name": "b", "slug": "b"})[0], 200, "a POST writes")
    same(s.api("GET", "/api/dcim/manufacturers/")[1]["count"], 1, "written")
    same(s.ask("POST", "/plugins/shop/write/", "name=c&slug=c", headers={"Content-Type": "application/x-www-form-urlencoded", "X-CSRFToken": "wrong"})[0], 403, "without the token")
    same(s.page("/plugins/shop/away/")[0], 500, "no redirect to another site")
    same((s.page("/plugins/shop/home/")[0], s.headers.get("location")), (303, "/plugins/shop/overview/"), "a redirect")
    s.page("/plugins/shop/file/")
    same((s.headers.get("content-disposition"), s.headers.get("x-content-type-options")), ('attachment; filename="a_b_c.html"', "nosniff"), "a download")
    same(s.page("/plugins/shop/outside/")[0], 500, "a template outside")

    # what NetBox says about plugins, and the menu
    base = f"http://127.0.0.1:{s.port}/api/plugins/"
    same(s.api("GET", "/api/plugins/installed-plugins/"), (200, [{"name": "Shop", "package": "shop", "author": "Ada", "author_email": "ada@example.org",
                                                                   "description": "Keeps a shop", "version": "1.2.0", "release_track": ""}]), "the installed plugins")
    same(s.api("GET", "/api/plugins/"), (200, {"installed-plugins": base + "installed-plugins/", "shop": base + "shop/"}), "the APIs of plugins")
    same(s.api("GET", "/api/plugins/shop/"), (200, {"stock": base + "shop/stock/", "secret": base + "shop/secret/"}), "the root of one")
    same(s.api("POST", "/api/plugins/shop/", {})[0], 405, "a root only answers GET")
    same(s.api("GET", "/api/status/")[1]["plugins"], {"shop": "1.2.0"}, "the status names them")
    yes('href="/plugins/"' in s.page("/")[1], "in the menu")
    yes('href="/plugins/" aria-current="page"' in s.page("/plugins/")[1], "the menu marks the list")
    yes('href="/plugins/" aria-current' not in s.page("/plugins/shop/overview/")[1], "not on a plugin's own page")

    # files
    status, text = s.page("/plugins/shop/static/shop.js")
    same((status, text, s.headers["content-type"]), (200, "// shop\n", "text/javascript; charset=utf-8"), "a script")
    for path in ("notes.txt", "out.json", "../main.luau", "%2e%2e/main.luau", "%2e%2e%2fplugin.yaml", "missing.js"):
        same(s.page("/plugins/shop/static/" + path)[0], 404, "not served: " + path)

    # API
    same(s.api("GET", "/api/plugins/shop/stock/?q=1"), (200, {"sites": 1, "q": ["1"]}), "an API call")
    same(s.api("POST", "/api/plugins/shop/stock/", {"name": "d", "stop": True}), (409, {"detail": "not this one"}), "nbx.fail")
    same(s.api("POST", "/api/plugins/shop/stock/", {"name": "e"})[0], 201, "a change by API")
    same(s.api("GET", "/api/dcim/manufacturers/")[1]["count"], 2, "only that one")
    same(s.api("DELETE", "/api/plugins/shop/stock/")[0], 405, "a method nobody registered")

    # rights
    bob = s.user("bob", [("view", ["dcim.manufacturer"])])
    same(bob.page("/plugins/shop/overview/")[0], 403, "needs")
    same(bob.api("POST", "/api/plugins/shop/stock/", {"name": "f"})[0], 403, "no right to add")
    same(bob.page("/plugins/")[0], 403, "the list is for administrators")
    yes('href="/plugins/"' not in bob.page("/")[1], "and not in others' menu")
    same(bob.api("GET", "/api/plugins/installed-plugins/")[0], 403, "nor in the API")
    token = s.api("POST", "/api/users/tokens/", {"user": 1, "write_enabled": False, "version": 1})[1]
    status, answer = s.ask("POST", "/api/plugins/shop/stock/", '{"name": "g"}', headers={"Content-Type": "application/json", "Authorization": "Token " + token.get("token", "?"), "Cookie": ""})
    same(status, 403, "a token that may not write: " + answer[:200])

    # tabs and panels
    text = s.page(f"/dcim/sites/{site}/")[1]
    yes(f'href="/dcim/sites/{site}/shop/"' in text and "panel of &lt;Rome&gt;" in text, "tab and panel")
    status, text = s.page(f"/dcim/sites/{site}/shop/")
    yes(status == 200 and "tab of &lt;Rome&gt;" in text and "panel of" not in text, "the tab's page")
    same(s.page("/dcim/sites/999/shop/")[0], 404, "no such object")
    same(bob.page(f"/dcim/sites/{site}/shop/")[0], 404, "an object bob may not see")
    faulty = s.add("/api/dcim/sites/", {"name": "faulty", "slug": "faulty"})
    status, text = s.page(f"/dcim/sites/{faulty}/")
    yes(status == 200 and "panel is faulty" in text, "a faulty panel leaves the page standing")

    # hooks
    same(s.api("GET", f"/api/dcim/sites/{site}/")[1]["description"], "made by shop", "before_save changes a field")
    same(s.api("GET", f"/api/dcim/sites/{site}/")[1]["comments"], "and seen by the second", "a second function sees what the first changed")
    status, answer = s.api("POST", "/api/dcim/sites/", {"name": "forbidden", "slug": "x"})
    same((status, answer), (400, {"name": ["Not that name"]}), "a refusal from a hook")
    status, answer = s.api("POST", "/api/dcim/sites/", {"name": "invalid", "slug": "x"})
    yes(status == 400 and "status" in answer, f"what a hook changed is checked: {answer}")
    status, answer = s.api("POST", "/api/dcim/sites/", {"name": "fault", "slug": "x"})
    yes(status == 400 and "main.luau" in str(answer), f"a mistake stops the change: {answer}")
    status, text = s.post("/dcim/sites/add/", {"name": "forbidden", "slug": "x", "status": "active"})
    yes("Not that name" in text, "the form shows it")
    same(s.api("GET", "/api/dcim/sites/")[1]["count"], 2, "none of those was made")
    after = s.add("/api/dcim/sites/", {"name": "after", "slug": "after"})
    same(s.api("GET", f"/api/dcim/manufacturers/?slug=after-{after}")[1]["count"], 1, "after_save")
    status, answer = s.api("POST", "/api/dcim/sites/", {"name": "endless", "slug": "endless"})
    yes(status == 400 and "without end" in str(answer), f"a hook that calls itself: {status} {answer}")
    keep = s.add("/api/dcim/sites/", {"name": "keep", "slug": "keep"})
    same(s.api("DELETE", f"/api/dcim/sites/{keep}/"), (400, {"detail": "This one stays"}), "before_delete")
    same(s.api("GET", f"/api/dcim/sites/{keep}/")[0], 200, "it stays")

    # custom fields: one name for rules, pages and nbx.get
    for name in ("code", "stamp", "note", "other"):
        s.add("/api/extras/custom-fields/", {"name": name, "type": "text", "object_types": ["dcim.site"]})
    status, answer = s.api("POST", "/api/dcim/sites/", {"name": "cf", "slug": "cf", "custom_fields": {"code": "stop"}})
    yes(status == 400 and "The code says stop" in str(answer), f"a rule reads a custom field: {status} {answer}")
    status, made = s.api("POST", "/api/dcim/sites/", {"name": "cf", "slug": "cf", "custom_fields": {"code": "mark", "other": "kept"}})
    same((status, made.get("custom_fields")), (201, {"code": "mark", "stamp": "by shop", "note": "after by shop", "other": "kept"}), "a rule changes a custom field of a new object")
    cf = made.get("id")
    same(s.api("PATCH", f"/api/dcim/sites/{cf}/", {"custom_fields": {"code": "wipe"}})[1].get("custom_fields"), {"code": "wipe", "stamp": None, "note": "after by shop", "other": "kept"}, "and takes one away")
    same(s.api("PATCH", f"/api/dcim/sites/{cf}/", {"custom_fields": {"code": "mark"}})[1].get("custom_fields"), {"code": "mark", "stamp": "by shop", "note": "after by shop", "other": "kept"}, "and sets one of a saved object")
    status, answer = s.api("PATCH", f"/api/dcim/sites/{cf}/", {"name": "compare"})
    old, got = json.loads(answer["__all__"][0]) if "__all__" in answer else (None, str(answer))
    same(old, got, "a rule sees an object as nbx.get gives it")
    same(s.api("DELETE", f"/api/dcim/sites/{cf}/")[0], 204, "gone again")

    # secrets
    s.user("carol", [])
    lan = s.add("/api/wireless/wireless-lans/", {"ssid": "home", "auth_psk": "Old-Key-12345"})
    same(s.api("PATCH", f"/api/wireless/wireless-lans/{lan}/", {"status": "active"})[0], 200, "a change the hook sees")
    got = s.api("GET", f"/api/wireless/wireless-lans/{lan}/")[1]
    same((got["auth_psk"], got["description"]), ("Old-Key-12345", "seen by shop"), "the key stays")
    same(s.api("PATCH", f"/api/wireless/wireless-lans/{lan}/", {"ssid": "sneak"})[0], 400, "a hook cannot set a secret")

    # mistakes, limits, live changes
    status, text = s.page("/plugins/shop/broken/")
    yes(status == 500 and "main.luau:" in text, "file and line for administrators")
    status, text = s.ask("GET", "/plugins/shop/broken/", headers={"Cookie": bob.cookie})
    yes(status == 500 and "main.luau" not in text and "shop" in text, "only the plugin for others")
    answers = []
    slow = threading.Thread(target=lambda: answers.append(web.Client.ask(s, "GET", "/plugins/shop/endless/")[0]))
    begin = time.time()
    slow.start()
    time.sleep(0.5)
    same(bob.page("/")[0], 200, "others are answered meanwhile")
    yes(time.time() - begin < 4, "at once")
    slow.join()
    same(answers, [500], "an endless loop ends")
    status, text = s.page("/plugins/")
    yes(status == 200 and "1.2.0" in text and "dcim.manufacturer" in text and "Last mistake" in text, "the list")
    write("templates/part.html", "<p>changed template</p>")
    write("main.luau", MAIN + '\nnbx.page("new/", {}, function() return {template = "part.html"} end)\n')
    status, text = s.page("/plugins/shop/new/")
    yes(status == 200 and "changed template" in text, "live changes")
web.done()
