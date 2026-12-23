"""Bulk edit over HTTP, for every type that bulk edit offers with a nullable description: one object of each is made through the API
(its required objects too), then the description is set by bulk edit and emptied with its Clear box; the API shows both, and the change log has both edits.
usage: tests/bulk_fields_web.py BINARY [--only dcim.site]   (types that cannot be made are printed with the reason)"""
import json, pathlib, re, subprocess, sys
import web
from web import same, yes

ROOT = pathlib.Path(__file__).resolve().parent.parent
MODELS = json.loads((ROOT / "spec/connections.json").read_text())["models"]
BULK = json.loads((ROOT / "spec/bulk.json").read_text())
ENV = {"NBX_ROOT": str(ROOT)}
binary = sys.argv[1]
only = sys.argv[sys.argv.index("--only") + 1] if "--only" in sys.argv else None
FIXED = {"integer": 1, "decimal": "1.0", "boolean": False, "datetime": "2026-01-01T00:00:00Z", "date": "2026-01-01", "json": {}}
# Values for fields that are not relations: addresses, MAC addresses, URLs, lists and the filter of a saved filter.
FORMAT = {"address": "10.99.0.1/24", "prefix": "10.99.0.0/24", "start_address": "10.99.1.1/24", "end_address": "10.99.1.9/24", "mac_address": "00:00:5e:00:53:01",
          "source_url": "/cmp/source", "parameters": {"q": "cmp"}, "data": {"cmp": 1}, "columns": ["id"], "actions": ["view"], "object_types": ["dcim.site"],
          "event_types": ["object_created"], "extra_choices": [["cmp", "Cmp"]],
          "voltage": 120, "amperage": 16, "max_utilization": 80}  # a power feed sends its electrical values (none are defaulted, see the log)


class Skip(Exception):
    pass


def targets(key):
    """The relations of a model: field -> "app.model" of the target (our own model command)."""
    text = subprocess.run([binary, "model", key], capture_output=True, text=True, env=ENV).stdout
    return {m[1]: m[2] for m in (re.match(r"\s+(\S+)\s+\S+.*?->\s+(\S+)\s*$", line) for line in text.splitlines()) if m}


def make(s, key, made, busy, tag):
    """One object of the model (made once); returns its id."""
    if key in made:
        return made[key]
    if key in busy or key not in MODELS or not MODELS[key].get("api_path"):
        raise Skip(f"{key}: no API, or it refers to itself")
    path = MODELS[key]["api_path"]
    status, meta = s.api("OPTIONS", path)
    fields = meta.get("actions", {}).get("POST") if status == 200 else None
    if fields is None:
        raise Skip(f"{key}: no POST in the API")
    rel = targets(key)
    busy.add(key)
    body = {}
    for f, spec in fields.items():
        if spec.get("read_only") or not (spec.get("required") or f in ("name", "slug") or f in FORMAT):
            continue
        if f in ("name", "slug"):
            body[f] = f"cmp-{tag}" if f == "slug" else f"cmp {tag}"
        elif spec.get("choices"):
            body[f] = next(c["value"] for c in spec["choices"] if c["value"] not in (None, ""))
        elif f in FORMAT:
            body[f] = FORMAT[f]
        elif f in rel:
            body[f] = make(s, rel[f], made, busy, tag)
        elif spec["type"] in FIXED:
            body[f] = FIXED[spec["type"]]
        elif spec["type"] in ("string", "slug"):
            body[f] = f"cmp {f}"
        elif spec["type"] == "list" and f in rel:
            body[f] = [make(s, rel[f], made, busy, tag)]
        else:
            raise Skip(f"{key}: field {f} of type {spec['type']}")
    status, data = s.api("POST", path, body)
    busy.discard(key)
    if status != 201:
        raise Skip(f"{key}: POST {path} {status} {json.dumps(data)[:160]}")
    made[key] = data["id"]
    return made[key]


cases = [(k, m) for k, m in sorted(MODELS.items()) if k in BULK and m.get("list_path") and m.get("api_path")
         and "description" in BULK[k]["fields"] and "description" in BULK[k]["nullable"] and (only is None or k == only)]
tested, skipped = 0, []
with web.Site(binary) as s:
    for key, m in cases:
        path, api = m["list_path"], m["api_path"]
        try:
            obj = make(s, key, {}, set(), key.replace(".", "-"))
        except Skip as why:
            skipped.append(str(why))
            continue
        tested += 1
        same(s.post(path + "edit/", {"pk": [str(obj)], "apply": "1", "description": "Set by bulk"})[0], 303, f"{path} bulk edit sets description")
        same(s.api("GET", f"{api}{obj}/")[1]["description"], "Set by bulk", f"{path} description is set")
        same(s.post(path + "edit/", {"pk": [str(obj)], "apply": "1", "clear_description": "1"})[0], 303, f"{path} bulk edit empties description")
        same(s.api("GET", f"{api}{obj}/")[1]["description"], "", f"{path} description is empty")
        yes(s.api("GET", f"/api/core/object-changes/?changed_object_id={obj}")[1]["count"] >= 2, f"{path} two changes logged")
    for why in skipped:
        print("skipped:", why)
    print(f"{tested} types tested, {len(skipped)} skipped of {len(cases)}")
web.done()
