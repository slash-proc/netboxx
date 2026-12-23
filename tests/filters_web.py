"""The filter panel of the lists, over HTTP: every field of NetBox's filter form is one the list takes, the panel's values
filter as the API does, custom fields, saved filters, what a person without rights sees, and escaping."""
import json, pathlib, re, sys, urllib.parse, web
from web import same, yes, done

root = pathlib.Path(__file__).resolve().parent.parent
forms = json.loads((root / "spec/filter_forms.json").read_text())["models"]
connections = json.loads((root / "spec/connections.json").read_text())["models"]
lists = {k: v["list_path"] for k, v in json.loads((root / "spec/connections.json").read_text())["models"].items() if v.get("list_path")}
SAMPLE = {"number": "1", "date": "2020-01-01", "datetime": "2020-01-01T10:00", "object": "1", "tag": "x", "yesno": "True", "text": "x"}


def sample(field):
    if field["kind"] == "choice":
        return field["choices"][0][0] if field.get("choices") else "x"
    return SAMPLE[field["kind"]]


def names(s, path, rows):
    """The names of the rows the page shows, of those we made."""
    text = s.page(path)[1]
    return {n for n in rows if f">{n}<" in text or f">{n} <" in text}


with web.Site(sys.argv[1]) as s:
    # Every list of the panel answers, and every field takes a value of its kind.
    fields, left_out = 0, []
    for key, form in forms.items():
        if key not in lists or key == "core.configrevision":  # its list is its own page: NetBox's form there is only q and a saved filter
            continue
        status, text = s.page(lists[key] + "?panel=filters")
        same(status, 200, f"the panel of {key}")
        yes("fp-form" in text and "<html" not in text, f"the panel of {key} is a piece of a page")
        takes = {f[0] for f in connections[key].get("filters", [])}
        for name, field in form["fields"].items():
            if name == "q":
                continue
            if name not in takes and name != "filter_id":  # NetBox's form offers it, its filter set does not take it: the panel leaves it out
                left_out.append(f"{key}.{name}")
                continue
            fields += 1
            status, text = s.page(lists[key] + "?" + urllib.parse.urlencode({name: sample(field)}))
            # A value of the wrong kind or a row that does not exist is refused as NetBox refuses it; a name is never refused.
            if status != 200 and not (status == 400 and re.search(r"valid|Enter|Invalid|not one of", text[text.find("<main"):])):
                same((key, name, status, " ".join(re.sub(r"<[^>]+>", " ", text[text.find("<main"):]).split())[:160]), (key, name, 200, ""), "a field of the panel the list takes")
    yes(fields > 1000, f"{fields} fields of the panels")
    print(f"left out, as NetBox's filter set does not take them: {len(left_out)} {' '.join(left_out)}")

    # One real filter per kind gives the same rows as the API.
    eu = s.add("/api/dcim/regions/", {"name": "Europe <i>EU</i>", "slug": "eu"})
    rome = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome", "status": "active", "region": eu, "facility": "<b>x</b>"})
    oslo = s.add("/api/dcim/sites/", {"name": "Oslo", "slug": "oslo", "status": "planned"})
    core = s.add("/api/extras/tags/", {"name": "core", "slug": "core"})
    s.api("PATCH", f"/api/dcim/sites/{rome}/", {"tags": [core]})
    s.add("/api/extras/custom-fields/", {"name": "floor", "type": "text", "object_types": ["dcim.site"], "filter_logic": "exact"})
    s.api("PATCH", f"/api/dcim/sites/{rome}/", {"custom_fields": {"floor": "3"}})
    s.api("PATCH", f"/api/dcim/sites/{oslo}/", {"custom_fields": {"floor": "4"}})
    saved = s.add("/api/extras/saved-filters/", {"name": "Active", "slug": "active", "object_types": ["dcim.site"], "parameters": {"status": ["active"]}})
    everything = ["Rome", "Oslo"]
    for path, want in [
        ("/dcim/sites/?status=active", ["Rome"]),                      # choice
        (f"/dcim/sites/?region_id={eu}", ["Rome"]),                    # object
        ("/dcim/sites/?tag=core", ["Rome"]),                           # tag
        ("/dcim/sites/?facility=%3Cb%3Ex%3C%2Fb%3E", ["Rome"]),        # text
        ("/dcim/sites/?cf_floor=3", ["Rome"]),                         # custom field
        (f"/dcim/sites/?filter_id={saved}", ["Rome"]),                 # saved filter
    ]:
        rows = {n for n in everything if n in names(s, path, everything)}
        same(rows, set(want), f"the rows of {path}")
    api = {r["name"] for r in s.api("GET", "/api/dcim/sites/?status=active")[1]["results"]}
    same(api, {"Rome"}, "the API agrees on the choice")
    yes("<i>EU</i>" not in s.page(f"/dcim/sites/?region_id={eu}&panel=filters")[1], "the name of a region is escaped")
    yes("&lt;i&gt;EU&lt;/i&gt;" in s.page(f"/dcim/sites/?region_id={eu}&panel=filters")[1], "the panel shows the name, escaped")
    yes("&lt;b&gt;x&lt;/b&gt;" in s.page("/dcim/devices/?asset_tag=%3Cb%3Ex%3C%2Fb%3E&panel=filters")[1], "a text value is escaped")

    # Saved filter and the save link, with the address as its parameters.
    text = s.page("/dcim/sites/?status=active&panel=filters")[1]
    yes("/extras/saved-filters/add/?object_types=" in text and "&amp;parameters=" in text, "the save link is there")
    yes("/extras/saved-filters/add/" not in s.page(f"/dcim/sites/?filter_id={saved}&panel=filters")[1], "no save link for a saved filter")

    # Values that are not valid say so beside their field; the page keeps its layout.
    key, number = next((k, n) for k, v in forms.items() for n, f in v["fields"].items() if f["kind"] == "number" and k in lists)
    status, text = s.page(f"{lists[key]}?{number}=abc&panel=filters")
    yes("Enter a number." in text and 'fp-field bad"' in text, "a wrong number says so beside its field")
    text = s.page(f"{lists[key]}?{number}=abc")[1]
    yes("fp-body" in text and "Enter a number." in text, "the panel opens with the message")

    # Clear all keeps the search and the sort.
    text = s.page("/dcim/sites/?status=active&q=ro&sort=name&panel=filters")[1]
    clear = re.search(r'href="([^"]+)"[^>]*>Clear all', text)[1]
    yes("status=" not in clear and "q=ro" in clear and "sort=name" in clear, "clear all keeps q and sort")

    # A person who may see sites but not regions sees no name of a region.
    tina = s.user("tina", [("view", ["dcim.site"])])
    text = tina.page(f"/dcim/sites/?region_id={eu}&panel=filters")[1]
    yes("EU" not in text and "Europe" not in text and f"#{eu}" in text, "no name of a region they may not see")
    yes("fp-form" in text, "the panel still opens for them")
    done()
