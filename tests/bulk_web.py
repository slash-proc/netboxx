"""Ticking rows on lists and bulk delete, over HTTP."""
import re, sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    empty = s.add("/api/dcim/sites/", {"name": "Oslo", "slug": "oslo"})
    busy = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    kind = s.add("/api/dcim/device-types/", {"model": "S1", "slug": "s1", "manufacturer": maker})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    s.add("/api/dcim/devices/", {"name": "sw1", "site": busy, "role": role, "device_type": kind})

    status, text = s.page("/dcim/sites/")
    yes(status == 200 and f'data-pick="{empty}"' in text and 'data-select-page' in text and 'data-total="2"' in text, "rows can be ticked")
    yes('id="bulk"' in text and 'data-clear' in text, "with the bar")
    yes('data-pick' not in s.page("/dcim/sites/?embed=1")[1], "not in embedded tables")

    status, text = s.post("/dcim/sites/delete/", {"pk": [str(empty)]})
    yes(status == 200 and "Delete 1 Sites?" in text, "a page to confirm")
    status, text = s.post("/dcim/sites/delete/", {"pk": [str(busy), str(empty)], "confirm": "1"})
    yes(status == 409 and "Nothing was deleted" in text, "a refusal deletes nothing")
    same(s.page(f"/dcim/sites/{empty}/")[0], 200, "the empty site is still there")
    same(s.post("/dcim/sites/delete/", {"pk": [str(empty)], "confirm": "1"})[0], 303, "deleted")
    same(s.page(f"/dcim/sites/{empty}/")[0], 404, "gone")
    same(s.post("/dcim/sites/delete/", {"pk": ["x"]})[0], 400, "a bad id")
    same(s.post("/dcim/sites/delete/", {"pk": ["999999"], "confirm": "1"})[0], 409, "an id that does not exist")

    status, text = s.page("/dcim/sites/?export=table")
    same(text.split("\r\n")[0], "Name,Status,Facility,Region,Group,Tenant,Description", "csv header")
    yes(text.split("\r\n")[1].startswith("Rome,Active,"), "csv row")
    same((status, s.headers["content-type"]), (200, "text/csv; charset=utf-8"), "csv as a file")
    same(s.page("/dcim/sites/?export=table&q=zzzz")[1], "Name,Status,Facility,Region,Group,Tenant,Description\r\n", "only the header when nothing matches")

    # The confirmation names the objects it showed; an object added since then is not deleted.
    lima = s.add("/api/dcim/sites/", {"name": "Lima", "slug": "lima"})
    status, text = s.post("/dcim/sites/delete/", {"_all": "1", "q": "Lima"})
    pairs = re.findall(r'name="(\w+)" value="([^"]*)"', text.split('<form class="edit"', 1)[1])
    yes(not any(k in ("_all", "q") for k, _ in pairs) and ("pk", str(lima)) in pairs, "the confirmation carries ids, not the filter")
    later = s.add("/api/dcim/sites/", {"name": "Lima two", "slug": "lima-two"})
    form = {"pk": [x for k, x in pairs if k == "pk"]}
    same(s.post("/dcim/sites/delete/", {**form, "confirm": "1"})[0], 303, "confirmed")
    same(s.page(f"/dcim/sites/{lima}/")[0], 404, "the shown one is gone")
    same(s.page(f"/dcim/sites/{later}/")[0], 200, "one added after the page was shown is still there")

    # A parent with its child, in either order: the child is taken along and not an error.
    for order in ([0, 1], [1, 0]):
        parent = s.add("/api/dcim/regions/", {"name": f"Parent{order[0]}", "slug": f"parent{order[0]}"})
        child = s.add("/api/dcim/regions/", {"name": f"Child{order[0]}", "slug": f"child{order[0]}", "parent": parent})
        ids = [parent, child] if order == [0, 1] else [child, parent]
        same(s.post("/dcim/regions/delete/", {"pk": [str(i) for i in ids], "confirm": "1"})[0], 303, f"parent and child in order {order}")
        same((s.page(f"/dcim/regions/{parent}/")[0], s.page(f"/dcim/regions/{child}/")[0]), (404, 404), "both gone")
    same(s.post("/dcim/sites/delete/", {"confirm": "1"})[0], 303, "no selection goes back to the list")

    # Rename: a preview first, then the change for all of them, or none.
    tokyo = s.add("/api/dcim/sites/", {"name": "Tokyo", "slug": "tokyo"})
    kyoto = s.add("/api/dcim/sites/", {"name": "Kyoto", "slug": "kyoto"})
    status, text = s.post("/dcim/sites/rename/", {"pk": [str(tokyo), str(kyoto)], "find": "o", "replace": "0"})
    yes(status == 200 and "T0ky0" in text and "Ky0t0" in text and "Rename 2" in text, "a preview of the new names")
    same(s.api("GET", f"/api/dcim/sites/{tokyo}/")[1]["name"], "Tokyo", "not changed by the preview")
    same(s.post("/dcim/sites/rename/", {"pk": [str(tokyo), str(kyoto)], "find": "(", "use_regex": "1", "replace": "", "apply": "1"})[0], 409, "an invalid pattern")
    same(s.post("/dcim/sites/rename/", {"pk": [str(tokyo), str(kyoto)], "find": "(o)", "use_regex": "1", "replace": "\\1\\1", "apply": "1"})[0], 303, "applied")
    same(s.api("GET", f"/api/dcim/sites/{tokyo}/")[1]["name"], "Tookyoo", "by a regular expression with a group")
    same(s.api("GET", f"/api/dcim/sites/{kyoto}/")[1]["name"], "Kyootoo", "to the other one too")

    # Disconnect: the cables of the selected ports go, the ports stay.
    sw = s.add("/api/dcim/devices/", {"name": "sw2", "site": busy, "role": role, "device_type": kind})
    eth = [s.add("/api/dcim/interfaces/", {"device": sw, "name": f"eth{i}", "type": "1000base-t"}) for i in range(3)]
    end = lambda i: [{"object_type": "dcim.interface", "object_id": i}]
    cable = s.add("/api/dcim/cables/", {"a_terminations": end(eth[0]), "b_terminations": end(eth[1])})
    same(s.api("GET", f"/api/dcim/interfaces/{eth[0]}/")[1]["cable"]["id"], cable, "cabled")
    same(s.post("/dcim/interfaces/disconnect/", {"pk": [str(eth[0]), str(eth[2])], "confirm": "1"})[0], 303, "disconnected")
    same(s.api("GET", f"/api/dcim/cables/{cable}/")[0], 404, "its cable is gone")
    same(s.api("GET", f"/api/dcim/interfaces/{eth[0]}/")[0], 200, "the port stays")
    yes(f'data-pick="{eth[0]}"' in s.page(f"/dcim/interfaces/?device_id={sw}")[1], "ports are listed with tick boxes")

    # Bulk edit: blank keeps a field, Clear empties it, one bad value changes nothing and names its object.
    madrid = s.add("/api/dcim/sites/", {"name": "Madrid", "slug": "madrid", "description": "old", "facility": "F1"})
    porto = s.add("/api/dcim/sites/", {"name": "Porto", "slug": "porto", "description": "old", "facility": "F2"})
    status, text = s.post("/dcim/sites/edit/", {"pk": [str(madrid), str(porto)]})
    yes(status == 200 and "Edit 2 Sites" and 'name="facility"' in text and 'name="clear_description"' in text, "the edit form offers the bulk fields")
    same(s.post("/dcim/sites/edit/", {"pk": [str(madrid), str(porto)], "apply": "1", "description": "Bulk"})[0], 303, "applied")
    same([s.api("GET", f"/api/dcim/sites/{i}/")[1]["description"] for i in (madrid, porto)], ["Bulk", "Bulk"], "both changed")
    same(s.api("GET", f"/api/dcim/sites/{madrid}/")[1]["facility"], "F1", "blank keeps the rest")
    same(s.post("/dcim/sites/edit/", {"pk": [str(madrid)], "apply": "1", "clear_description": "1", "description": "x"})[0], 303, "cleared")
    yes(s.api("GET", f"/api/dcim/sites/{madrid}/")[1]["description"] in ("", None), "cleared")
    status, text = s.post("/dcim/sites/edit/", {"pk": [str(madrid), str(porto)], "apply": "1", "status": "bogus", "description": "nope"})
    yes(status == 409 and "Madrid" in text or "Porto" in text, "a bad value names its object")
    same(s.api("GET", f"/api/dcim/sites/{porto}/")[1]["description"], "Bulk", "and nothing changed")

    viewer = s.user("viewer", [["view", ["dcim.site"]]])
    same(viewer.post("/dcim/sites/delete/", {"pk": [str(busy)], "confirm": "1"})[0], 403, "without permission")
    same(s.page(f"/dcim/sites/{busy}/")[0], 200, "still there")
    same(s.page("/dcim/sites/delete/")[0], 303, "by GET it goes back to the list")
web.done()
