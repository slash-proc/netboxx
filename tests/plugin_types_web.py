"""Types described in a plugin.yaml: tables, pages, forms, API, filters, import, bulk edit, export, permissions, change log,
journal, tags, search, menu, what happens with deletions, and a restart with a changed description."""
import csv, io, os, re, socket, sqlite3, subprocess, sys
import web
from web import same, yes

MANIFEST = """name: shop
title: Shop
version: 1.0.0
may:
  view: [dcim.device]
models:
  item:
    label: item
    label_plural: items
    path: items
    order: [name]
    unique: [[device, code]]
    fields:
      name:   {type: text, max: 100, required: true, unique: true, label: "Name <b>\\"&'", help: "Help \\"&'"}
      code:   {type: slug}
      note:   {type: text}
      kind:   {type: choice, choices: {big: "Big <b>\\"&'", small: Small}, default: small}
      count:  {type: integer, min: 0, max: 100, help: How many there are}
      price:  {type: decimal, min: 0}
      open:   {type: boolean}
      day:    {type: date}
      at:     {type: datetime}
      data:   {type: json}
      device: {type: link, to: dcim.device, required: true, on_delete: cascade}
      area:   {type: link, to: dcim.region}
      maker:  {type: link, to: dcim.manufacturer, on_delete: protect}
      sites:  {type: links, to: dcim.site}
    columns: [name, kind, device, count]
    search: {name: 100, note: 500}
  shelf:
    label: shelf
    label_plural: shelves
    path: shelves
    api: racks
    display: "{name} ({item})"
    fields:
      name: {type: text, max: 50, required: true}
      item: {type: link, to: shop.item, on_delete: cascade}
      above: {type: link, to: shop.shelf}
      beside: {type: links, to: shop.shelf}
  secret:
    private: true
    fields:
      user: {type: link, to: users.user, required: true, unique: true, on_delete: cascade}
      roles: {type: links, to: dcim.devicerole}
      note: {type: text, max: 100}
menu:
  - label: Shop
    groups:
      - label: Goods
        items:
          - {label: Overview, page: overview/, needs: [dcim.view_device]}
          - {label: Items, model: item}
          - {label: Shelves, model: shelf}
          - {label: My options, page: options/, needs: [shop.change_secret]}
"""

binary = sys.argv[1]
popen = subprocess.Popen
folder = ""


def write(text):
    os.makedirs(folder, exist_ok=True)
    open(folder + "plugin.yaml", "w").write(text)
    open(folder + "main.luau", "w").write("-- nothing of its own\n")


def with_plugin(args, **how):  # the files have to be there before the server starts
    global folder
    folder = args[2] + ".plugins/shop/"
    write(MANIFEST)
    return popen(args, **how)


def stop(s):
    s.server.terminate()
    log = s.server.communicate()[1]
    same(log, "", "nothing in the server's log")


def start(s):
    for _ in range(5):  # another test may have taken the port meanwhile; a server that cannot start fails every time
        s.server = popen([binary, "serve", s.db, str(s.port)], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        up = web.listening(s.server, s.port)
        if up: break
        s.server.kill(), s.server.wait()
        with socket.socket() as free:
            free.bind(("127.0.0.1", 0))
            s.port = free.getsockname()[1]
    yes(up, "the server starts again")


def refused(s, manifest, words, what):
    write(manifest)
    try:
        run = subprocess.run([binary, "serve", s.db, str(s.port)], capture_output=True, text=True, timeout=20)
        yes(run.returncode != 0 and words in run.stderr, f"{what}: {run.returncode} {run.stderr}")
    except subprocess.TimeoutExpired:
        same("it started", "a refusal", what)


def names(answer):
    return sorted(r["name"] for r in answer[1]["results"]) if answer[0] == 200 else answer


web.subprocess.Popen = with_plugin

with web.Site(binary, conf="plugins = shop\n") as s:
    web.subprocess.Popen = popen
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    other = s.add("/api/dcim/manufacturers/", {"name": "Other", "slug": "other"})
    kind = s.add("/api/dcim/device-types/", {"manufacturer": other, "model": "M1", "slug": "m1"})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    top = s.add("/api/dcim/regions/", {"name": "North", "slug": "north"})
    low = s.add("/api/dcim/regions/", {"name": "Coast", "slug": "coast", "parent": top})
    site = s.add("/api/dcim/sites/", {"name": "Lima", "slug": "lima"})
    far = s.add("/api/dcim/sites/", {"name": "Oslo", "slug": "oslo"})
    sw1, sw2 = [s.add("/api/dcim/devices/", {"name": n, "device_type": kind, "role": role, "site": site}) for n in ("sw1", "sw2")]

    status, root = s.api("GET", "/api/plugins/")
    yes(status == 200 and root.get("shop", "").endswith("/api/plugins/shop/"), f"named among the APIs: {root}")
    status, root = s.api("GET", "/api/plugins/shop/")
    yes(status == 200 and root.get("items", "").endswith("/api/plugins/shop/items/") and s.api("GET", "/api/plugins/shop/items/")[0] == 200, f"the root of the plugin's API: {root}")

    # --- pages ---
    status, text = s.page("/plugins/shop/items/")
    yes(status == 200 and "Items" in text, f"the list: {status}")
    status, text = s.page("/plugins/shop/items/add/")
    yes(status == 200 and all(f'name="{n}"' in text for n in ("name", "code", "note", "kind", "count", "price", "open", "day", "at", "data", "device", "area", "maker", "sites", "tags")), f"the add form: {status}")
    yes("Name &lt;b&gt;" in text and "Name <b>" not in text and "Big &lt;b&gt;" in text and "Big <b>" not in text, "labels of the plugin are escaped")
    status, text = s.post("/plugins/shop/items/add/", {"name": "apple <i>", "code": "a-1", "kind": "big", "count": "7", "price": "1.5", "open": "on", "day": "2026-01-02", "at": "2026-01-02T03:04",
                                                       "data": '{"a": [1]}', "note": "**bold** note", "device": str(sw1), "area": str(low), "sites": [str(site), str(far)]})
    same(status, 303, f"add by form: {text[-2000:] if status != 303 else ''}")
    apple = int(re.search(r"/(\d+)/$", s.headers.get("location", "/0/"))[1])
    status, text = s.page(f"/plugins/shop/items/{apple}/")
    yes(status == 200 and all(x in text for x in ("apple &lt;i&gt;", "sw1", "Coast", "Lima", "Oslo", "Big &lt;b&gt;", "bold", "1.5")) and "apple <i>" not in text, f"the page of an item: {status}")
    status, got = s.api("GET", f"/api/plugins/shop/items/{apple}/")
    same([got.get(k) for k in ("name", "code", "count", "price", "open", "day", "data")], ["apple <i>", "a-1", 7, 1.5, True, "2026-01-02", {"a": [1]}], f"what was stored: {got}")
    same((got.get("kind", {}).get("value"), got.get("device", {}).get("name"), sorted(x["name"] for x in got.get("sites", [])), got.get("display"), got.get("url", "").endswith(f"/api/plugins/shop/items/{apple}/")),
         ("big", "sw1", ["Lima", "Oslo"], "apple <i>", True), "as the API shows it")
    status, text = s.page(f"/plugins/shop/items/{apple}/edit/")
    yes(status == 200 and 'value="a-1"' in text, f"the edit form: {status}")
    status, text = s.post(f"/plugins/shop/items/{apple}/edit/", {"name": "apple", "code": "a-1", "kind": "small", "count": "8", "device": str(sw1), "sites": [str(far)],
                                                                        "open": "", "price": "", "day": "", "area": ""})  # what a browser sends for what was emptied
    same(status, 303, f"edit by form: {text[-2000:] if status != 303 else ''}")
    got = s.api("GET", f"/api/plugins/shop/items/{apple}/")[1]
    same((got["name"], got["count"], got["kind"]["value"], got["open"], got["price"], [x["name"] for x in got["sites"]]), ("apple", 8, "small", False, None, ["Oslo"]), "edited")
    status, text = s.post("/plugins/shop/items/add/", {"name": "apple", "device": str(sw1), "kind": "small"})
    yes(status in (200, 400) and "already exists" in text, f"a name that is taken: {status}")
    gone = s.add("/api/plugins/shop/items/", {"name": "gone", "device": sw1})
    same(s.post(f"/plugins/shop/items/{gone}/delete/", {"confirm": "1"})[0], 303, "delete by form")
    same(s.api("GET", f"/api/plugins/shop/items/{gone}/")[0], 404, "deleted")

    # --- API: refusals ---
    base = {"name": "x", "device": sw1}
    for change, field in (({"name": None}, "name"), ({"name": ""}, "name"), ({"name": "n" * 101}, "name"), ({"device": None}, "device"), ({"device": 9999}, "device"), ({"kind": "huge"}, "kind"),
                          ({"count": 101}, "count"), ({"count": -1}, "count"), ({"count": "many"}, "count"), ({"price": -1}, "price"), ({"code": "no slug"}, "code"), ({"day": "tomorrow"}, "day"),
                          ({"at": "noon"}, "at"), ({"open": "perhaps"}, "open"), ({"sites": [9999]}, "sites"), ({"sites": "Lima"}, "sites"), ({"name": "apple"}, "name")):
        status, got = s.api("POST", "/api/plugins/shop/items/", {**base, **change})
        yes(status == 400 and field in got, f"refused {change}: {status} {got}")
    status, got = s.api("POST", "/api/plugins/shop/items/", {"name": "x"})
    yes(status == 400 and "device" in got, f"a required link: {got}")
    status, got = s.api("POST", "/api/plugins/shop/items/", {"name": "twin", "code": "a-1", "device": sw1})
    yes(status == 400 and "already exists" in str(got), f"together unique: {got}")

    # --- API: create, change, filter ---
    pear = s.add("/api/plugins/shop/items/", {"name": "pear", "code": "p-1", "kind": "big", "count": 50, "device": {"name": "sw2"}, "area": top, "maker": maker, "sites": [site], "open": True, "day": "2026-03-01", "price": 10})
    plum = s.add("/api/plugins/shop/items/", {"name": "plum", "count": 1, "device": sw2, "note": "ripe fruit"})
    same(s.api("GET", f"/api/plugins/shop/items/{plum}/")[1]["kind"]["value"], "small", "the default")
    same(s.api("PATCH", f"/api/plugins/shop/items/{plum}/", {"count": 2})[0], 200, "patch")
    for query, want in (("", ["apple", "pear", "plum"]), ("name__ic=P", ["apple", "pear", "plum"]), ("name=pear", ["pear"]), ("kind=big", ["pear"]), ("kind__n=big", ["apple", "plum"]),
                        ("count__gte=8", ["apple", "pear"]), ("count__lt=8", ["plum"]), ("count=2&count=50", ["pear", "plum"]), ("open=true", ["pear"]), ("day__lt=2026-12-31", ["pear"]),
                        ("day__empty=true", ["apple", "plum"]), (f"device_id={sw2}", ["pear", "plum"]), ("device=sw1", ["apple"]), ("device__n=sw1", ["pear", "plum"]), (f"sites_id={site}", ["pear"]),
                        ("sites=oslo", ["apple"]), (f"area_id={top}", ["pear"]), ("area=north", ["pear"]), ("q=ripe", ["plum"]), ("q=pea", ["pear"]), (f"maker_id={maker}", ["pear"]), ("maker_id=null", ["apple", "plum"]),
                        (f"id={pear}", ["pear"]), ("price__gt=5", ["pear"]), ("note__ic=fruit", ["plum"])):
        same(names(s.api("GET", "/api/plugins/shop/items/?" + query)), want, "filter " + query)
    for query in ("colour=red", "count=many", "kind=huge", "device_id=9999", "day=soon"):
        same(s.api("GET", "/api/plugins/shop/items/?" + query)[0], 400, "refused filter " + query)
    same([r["name"] for r in s.api("GET", "/api/plugins/shop/items/?ordering=-count")[1]["results"]], ["pear", "apple", "plum"], "ordering")
    status, text = s.page("/plugins/shop/items/?kind=big&sort=-count")
    yes(status == 200 and "pear" in text and ">plum<" not in text, f"the list, filtered: {status}")
    status, text = s.page("/plugins/shop/items/?panel=filters")
    yes(status == 200 and 'name="kind"' in text and 'name="device_id"' in text, f"the filter panel: {status}")
    shelf = s.add("/api/plugins/shop/racks/", {"name": "top", "item": pear})
    lower = s.add("/api/plugins/shop/racks/", {"name": "low", "above": shelf})
    same(s.api("GET", f"/api/plugins/shop/racks/{shelf}/")[1].get("display"), "top (pear)", "display")
    same(s.page(f"/plugins/shop/shelves/{lower}/")[0], 200, "a link to its own type")
    same(s.api("PATCH", f"/api/plugins/shop/racks/{lower}/", {"beside": [shelf]})[0], 200, "links to its own type")
    same([x["name"] for x in s.api("GET", f"/api/plugins/shop/racks/{lower}/")[1].get("beside", [])], ["top"], "and reads them")
    db = sqlite3.connect(s.db)
    for table, want in (("shop_item_sites", ["id", "item_id", "site_id"]), ("shop_secret_roles", ["id", "secret_id", "devicerole_id"]), ("shop_shelf_beside", ["id", "from_shelf_id", "to_shelf_id"])):
        same([r[1] for r in db.execute(f"PRAGMA table_info({table})")], want, "columns of " + table)
    db.close()
    same(s.api("POST", "/api/plugins/shop/shelves/", {"name": "x"})[0], 404, "the API has its own word")

    # --- import, bulk edit, export ---
    status, text = s.post("/plugins/shop/items/import/", {"data": "name,kind,count,device,sites,open\nfig,big,3,sw1,\"Lima,Oslo\",true\nkiwi,small,4,sw2,,false\n"})
    same(status, 303, f"import: {text[-2000:] if status != 303 else ''}")
    got = {r["name"]: r for r in s.api("GET", "/api/plugins/shop/items/?limit=100")[1]["results"]}
    same((got.get("fig", {}).get("kind", {}).get("value"), len(got.get("fig", {}).get("sites", [])), got.get("fig", {}).get("open"), got.get("kiwi", {}).get("open")), ("big", 2, True, False), "imported")
    status, text = s.post("/plugins/shop/items/import/", {"data": "name,device\nlime,sw1\nlemon,nothing\n"})
    yes(status == 200 and "nothing" in text, f"a row that is wrong: {status}")
    same(names(s.api("GET", "/api/plugins/shop/items/?name__isw=l")), [], "all rows or none")
    fig, kiwi = got["fig"]["id"], got["kiwi"]["id"]
    status, text = s.post("/plugins/shop/items/edit/", {"pk": [str(fig), str(kiwi)]})
    yes(status == 200 and 'name="count"' in text and 'name="add_sites"' in text and 'name="name"' not in text, f"the bulk edit form: {status}")
    status, text = s.post("/plugins/shop/items/edit/", {"pk": [str(fig), str(kiwi)], "count": "9", "add_sites": str(site), "apply": "1"})
    same(status, 303, f"bulk edit: {text[-2000:] if status != 303 else ''}")
    got = {r["name"]: r for r in s.api("GET", "/api/plugins/shop/items/?limit=100")[1]["results"]}
    same((got["fig"]["count"], got["kiwi"]["count"], sorted(x["name"] for x in got["kiwi"]["sites"])), (9, 9, ["Lima"]), "bulk edited")
    status, text = s.page("/plugins/shop/items/?export")
    rows = {r["name"]: r for r in csv.DictReader(io.StringIO(text))}
    yes(status == 200 and len(rows) == 5, f"export: {status} {text[:500]}")
    same((rows.get("pear", {}).get("kind"), rows.get("pear", {}).get("device"), rows.get("pear", {}).get("sites")), ("big", "sw2", "Lima"), "the export's row")
    same(s.post("/plugins/shop/items/delete/", {"pk": [str(fig), str(kiwi)], "confirm": "1"})[0], 303, "bulk delete")

    # --- change log, journal, tags, search ---
    log = s.api("GET", f"/api/core/object-changes/?changed_object_type=shop.item&changed_object_id={apple}")[1]
    same(sorted({r["action"]["value"] for r in log.get("results", [])}), ["create", "update"], "the change log")
    same(s.page(f"/plugins/shop/items/{apple}/changelog/")[0], 200, "the change log of an item")
    s.add("/api/extras/journal-entries/", {"assigned_object_type": "shop.item", "assigned_object_id": apple, "comments": "looked at"})
    status, text = s.page(f"/plugins/shop/items/{apple}/")
    yes("Journal" in text, "the journal of an item")
    same(s.page("/extras/journal-entries/")[0], 200, "the list of journal entries")
    s.add("/api/extras/tags/", {"name": "Teal", "slug": "teal"})
    same(s.api("PATCH", f"/api/plugins/shop/items/{apple}/", {"tags": [{"slug": "teal"}]})[0], 200, "tag an item")
    same(names(s.api("GET", "/api/plugins/shop/items/?tag=teal")), ["apple"], "filter by tag")
    status, got = s.api("POST", "/api/extras/custom-fields/", {"name": "shade", "type": "text", "object_types": ["shop.item"]})
    same(status, 201, f"a custom field on a plugin's type: {got}")
    same(s.api("PATCH", f"/api/plugins/shop/items/{apple}/", {"custom_fields": {"shade": "dark"}})[0], 200, "set it")
    same(names(s.api("GET", "/api/plugins/shop/items/?cf_shade=dark")), ["apple"], "filter by it")
    status, text = s.page("/search/?q=ripe")
    yes(status == 200 and f"/plugins/shop/items/{plum}/" in text, f"search: {status}")

    # --- menu and permissions ---
    status, text = s.page("/")
    yes(all(x in text for x in ('href="/plugins/shop/items/"', 'href="/plugins/shop/shelves/"', 'href="/plugins/shop/overview/"')), "the menu")
    bob = s.user("bob", [("view", ["shop.item"], {"kind": "big"})])
    status, text = bob.page("/plugins/shop/items/")
    yes(status == 200 and "pear" in text and ">plum<" not in text and "sw2" in text, f"only what bob may see: {status}")
    yes('href="/plugins/shop/items/"' in text and 'href="/plugins/shop/shelves/"' not in text and 'href="/plugins/shop/overview/"' not in text and 'href="/plugins/shop/options/"' not in text, "bob's menu")
    same(names(bob.api("GET", "/api/plugins/shop/items/")), ["pear"], "bob's API")
    same(bob.page("/plugins/shop/shelves/")[0], 403, "another type")
    same(bob.page("/plugins/shop/items/add/")[0], 403, "no right to add")
    same(bob.api("POST", "/api/plugins/shop/items/", {"name": "no", "device": sw1})[0], 403, "nor by API")
    same(bob.api("DELETE", f"/api/plugins/shop/items/{pear}/")[0], 403, "nor to delete")
    eve = s.user("eve", [(["view", "change"], ["shop.secret"])])
    yes('href="/plugins/shop/options/"' in eve.page("/")[1], "a permission for a private type, followed by the menu")
    status, text = s.page("/users/permissions/add/")
    yes("Shop: Secret" in text and "Shop: Item" in text, "the choice of types names the plugin")

    # --- private ---
    same(s.page("/plugins/shop/secrets/")[0], 404, "no pages")
    same(s.api("GET", "/api/plugins/shop/secrets/")[0], 404, "no API")
    for kind_of_thing, body in (("custom-fields", {"name": "no", "type": "text"}), ("tags", {"name": "No", "slug": "no"}), ("event-rules", {"name": "no", "event_types": ["object_created"], "action_type": "notification"})):
        status, got = s.api("POST", f"/api/extras/{kind_of_thing}/", {**body, "object_types": ["shop.secret"]})
        yes(status == 400 and "object_types" in got, f"not offered for {kind_of_thing}: {status} {got}")

    # --- deleting what is linked ---
    status, got = s.api("DELETE", f"/api/dcim/manufacturers/{maker}/")
    yes(status == 409 and "pear" in str(got), f"protect: {status} {got}")
    same(s.api("DELETE", f"/api/dcim/regions/{low}/")[0], 204, "clear")
    same(s.api("DELETE", f"/api/dcim/regions/{top}/")[0], 204, "clear")
    same(s.api("GET", f"/api/plugins/shop/items/{pear}/")[1]["area"], None, "cleared")
    log = s.api("GET", f"/api/core/object-changes/?changed_object_type=shop.item&changed_object_id={pear}&action=update")[1]
    yes(log.get("count", 0) >= 1, "the change log says so")
    same(s.api("DELETE", f"/api/dcim/sites/{far}/")[0], 204, "a site named by links")
    same(s.api("GET", f"/api/plugins/shop/items/{apple}/")[1]["sites"], [], "its link rows are gone")
    same(s.api("DELETE", f"/api/dcim/devices/{sw2}/")[0], 204, "cascade")
    same(names(s.api("GET", "/api/plugins/shop/items/")), ["apple"], "the items of the device went with it")
    same(s.api("GET", "/api/plugins/shop/racks/")[1]["count"], 1, "and the shelf of one of them")
    log = s.api("GET", f"/api/core/object-changes/?changed_object_type=shop.item&changed_object_id={plum}&action=delete")[1]
    same(log.get("count"), 1, "with a record in the change log")

    rome = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    sw3 = s.add("/api/dcim/devices/", {"name": "sw3", "device_type": kind, "role": role, "site": rome})
    date = s.add("/api/plugins/shop/items/", {"name": "date", "device": sw3, "maker": maker})

    # --- restarts ---
    stop(s)
    newer = MANIFEST.replace("      day:    {type: date}\n", "      day:    {type: date}\n      shade:  {type: text, max: 10, required: true, default: red}\n      size:   {type: integer}\n      spare:  {type: links, to: dcim.site}\n")
    write(newer)
    start(s)
    got = s.api("GET", f"/api/plugins/shop/items/{apple}/")[1]
    same((got.get("shade"), got.get("size"), got.get("spare"), got.get("name")), ("red", None, [], "apple"), "new columns after a restart")
    same(s.api("PATCH", f"/api/plugins/shop/items/{apple}/", {"size": 3, "spare": [site]})[0], 200, "and they take values")
    stop(s)
    refused(s, newer.replace("      size:   {type: integer}\n", "      size:   {type: integer}\n      must:   {type: integer, required: true}\n"), "needs a default", "a required column without a default")
    refused(s, newer.replace("      size:   {type: integer}\n", ""), "size", "a column that is gone")
    refused(s, newer.replace("size:   {type: integer}", "size:   {type: text}"), "size", "a column of another kind")
    refused(s, newer.replace("to: dcim.region}", "to: dcim.nothing}"), "dcim.nothing", "a link to nothing")
    refused(s, newer.replace("      size:", '      id:'), "shop: item.id", "a name that is taken")
    refused(s, newer.replace("      size:", '      "a\\"b":'), "shop: item.", "a name with a quote")
    refused(s, newer.replace("model: shelf}", "model: secret}"), "secret", "a menu item of a private type")

    # --- switched off, the plugin blocks nothing ---
    write(newer)
    open(s.db + ".conf", "w").write("")
    start(s)
    same(s.api("GET", "/api/plugins/shop/items/")[0], 404, "off")
    for path in ("/extras/journal-entries/", "/core/changelog/", "/extras/tags/", "/users/permissions/"):
        same(s.page(path)[0], 200, "still works: " + path)
    same(s.api("DELETE", f"/api/dcim/devices/{sw1}/")[0], 204, "a device that had items")
    same(s.api("DELETE", f"/api/dcim/sites/{site}/")[0], 204, "a site that links named")
    same(s.api("DELETE", f"/api/dcim/manufacturers/{maker}/")[0], 204, "a manufacturer that an item protects while the plugin is on")
    stop(s)
    open(s.db + ".conf", "w").write("plugins = shop\n")
    start(s)
    same(names(s.api("GET", "/api/plugins/shop/items/")), ["date"], "its items went with the device, the other stays")
    got = s.api("GET", f"/api/plugins/shop/items/{date}/")[1]
    same((got.get("name"), got.get("maker"), (got.get("device") or {}).get("name")), ("date", None, "sw3"), f"the link to what is gone is empty: {got}")
    for path in ("", f"{date}/", f"{date}/edit/", "?export", f"{date}/changelog/"):
        same(s.page("/plugins/shop/items/" + path)[0], 200, "with a link to nothing: " + path)
    same(s.post(f"/plugins/shop/items/{date}/edit/", {"name": "date", "kind": "small", "device": str(sw3)})[0], 303, "and it can be saved")

web.done()
