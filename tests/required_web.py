#!/usr/bin/env python3
"""Every type the API creates, on a copy of the demo database (its parents are made first): with only its required fields;
then each writable field null and set to a value of the wrong kind, by POST and by PATCH. No answer is a 500 and the server
is still alive. Types that cannot be made are printed with the reason.
usage: tests/required_web.py BINARY"""
import json, pathlib, re, subprocess, sys
import web
from web import same
from bodies import OVERRIDE, resolve

ROOT = pathlib.Path(__file__).resolve().parent.parent
MODELS = json.loads((ROOT / "spec/connections.json").read_text())["models"]
ENV = {"NBX_ROOT": str(ROOT)}
binary = sys.argv[1]
FIXED = {"integer": 1, "decimal": "1.0", "boolean": False, "datetime": "2026-01-01T00:00:00Z", "date": "2026-01-01", "json": {}}
FORMAT = {"address": "10.99.0.1/24", "prefix": "10.99.0.0/24", "mac_address": "00:00:5e:00:53:01", "source_url": "/cmp/source",
          "parameters": {"q": "cmp"}, "data": {"cmp": 1}, "columns": ["id"], "actions": ["view"], "object_types": ["dcim.site"],
          "event_types": ["object_created"], "extra_choices": [["cmp", "Cmp"]], "payload_url": "https://cmp.example/hook",
          "start_address": "10.99.1.1/24", "end_address": "10.99.1.9/24", "units": [1], "prefix": "240.0.0.0/24", "color": "ff0000", "password": "Correct-Horse-1", "start": 64512, "end": 64513}
EXISTING = {"contenttypes.contenttype": "core.objecttype"}  # a relation that needs an object of the API, not one made here
WRONG = ["text", 12345678901234567890, [1], {"a": 1}]  # a value of the wrong kind, or out of range


class Skip(Exception):
    pass


def targets(key):
    """The relations of a model: field -> ("app.model" of the target, many); our own model command."""
    text = subprocess.run([binary, "model", key], capture_output=True, text=True, env=ENV).stdout
    return {m[1]: (m[3], m[2] == "many-to-many") for m in (re.match(r"\s+(\S+)\s+(\S+)\s+.*?->\s+(\S+)\s*$", line) for line in text.splitlines()) if m}


def post_fields(s, key):
    status, meta = s.api("OPTIONS", MODELS[key]["api_path"])
    fields = meta.get("actions", {}).get("POST") if status == 200 and isinstance(meta, dict) else None
    if fields is None:
        raise Skip(f"{key}: no POST in the API")
    return fields


def value(s, key, f, spec, rel, made, busy, tag):
    if f in rel:
        if rel[f][0] == "contenttypes.contenttype":  # a content type is named "app.model"
            return ["dcim.site"] if rel[f][1] else "dcim.site"
        target = make(s, rel[f][0], made, busy, tag)
        return [target] if rel[f][1] else target
    if spec.get("choices"):
        first = next(c["value"] for c in spec["choices"] if c["value"] not in (None, ""))
        return [first] if spec["type"] == "list" else first
    if f == "name":
        return "cmp_" + tag.replace("-", "_")
    if f == "slug":
        return f"cmp-{tag}"
    if f in FORMAT:
        return FORMAT[f]
    if spec["type"] in FIXED:
        return FIXED[spec["type"]]
    if spec["type"] in ("string", "slug"):
        return f"cmp-{tag}-{f}"[:30]
    raise Skip(f"{key}: field {f} of type {spec['type']}")


def make(s, key, made, busy, tag):
    """One object of a parent model, made once; returns its id."""
    key = EXISTING.get(key, key)
    if key in made:
        return made[key]
    if key == "core.objecttype":
        status, data = s.api("GET", MODELS[key]["api_path"] + "?limit=1")
        made[key] = data["results"][0]["id"]
        return made[key]
    base = key.split("#")[0]
    if key in busy or base not in MODELS or not MODELS[base].get("api_path"):
        raise Skip(f"{key}: no API, or it refers to itself")
    busy.add(key)
    tag += key[len(base):].replace("#", "-")
    fields = post_fields(s, base)
    rel = targets(base)
    body = {f: value(s, base, f, spec, rel, made, busy, tag) for f, spec in fields.items() if spec.get("required") and not spec.get("read_only")}
    body.update(resolve(OVERRIDE.get(key, {}), lambda k: make(s, k, made, busy, tag)))
    status, data = s.api("POST", MODELS[base]["api_path"], body)
    busy.discard(key)
    if status != 201:
        raise Skip(f"{key}: parent POST {status} {message(data)}")
    made[key] = data["id"]
    return made[key]


def message(data):
    return str(data.get("detail", data) if isinstance(data, dict) else data)[:100]


made_types, refused, skipped, errors, extra, made = [], [], [], [], [], {}
with web.Site(binary, database=str(ROOT / "reference/demo.sqlite")) as s:
    models = [(k, m) for k, m in sorted(MODELS.items()) if m.get("api_path")]
    for key, m in models:
        path, tag = m["api_path"], key.replace(".", "-")
        try:
            fields = post_fields(s, key)
            rel = targets(key)
            body = {f: value(s, key, f, spec, rel, made, {key}, tag) for f, spec in fields.items() if spec.get("required") and not spec.get("read_only")}
        except Skip as why:
            skipped.append(str(why))
            continue
        status, data = s.api("POST", path, body)
        if status == 400:  # the model wants more than its required fields: one more try with every writable field that can be filled
            more = {}
            for f, spec in fields.items():
                if f not in body and f != "module_type" and not spec.get("read_only"):  # a template has a device type or a module type
                    try:
                        more[f] = value(s, key, f, spec, rel, made, {key}, tag)
                    except Skip:
                        pass
            body = {**body, **more, **resolve(OVERRIDE.get(key, {}), lambda k: make(s, k, made, {key}, tag))}
            status, data = s.api("POST", path, body)
            if status == 201:
                extra.append(key)
        if status >= 500:
            errors.append(f"{key} POST {status} {message(data)}")
        if status != 201:
            refused.append(f"{key}: {status} {message(data)}")
            continue
        made_types.append(key)
        oid = data["id"]
        for f, spec in fields.items():
            if spec.get("read_only"):
                continue
            for v in [None, *WRONG]:
                for method, where, sent in (("POST", path, {**body, f: v}), ("PATCH", f"{path}{oid}/", {f: v})):
                    status, data = s.api(method, where, sent)
                    if status >= 500:
                        errors.append(f"{key} {method} {f}={str(v)[:20]} {status} {message(data)}")
    for why in skipped:
        print("skipped:", why)
    for why in refused:
        print("refused:", why)
    print("made with more than the required fields:", " ".join(extra))
    print(f"{len(made_types)} types made, {len(refused)} refused with 400 or similar, {len(skipped)} skipped of {len(models)}")
    same(errors[:5], [], f"no answer is a 500 ({len(errors)} of them)")
    same(s.api("GET", "/api/")[0], 200, "the server is still alive")
web.done()
