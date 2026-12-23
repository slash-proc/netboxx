#!/usr/bin/env python3
"""Every type the API creates is made with only its required fields (as in required_web.py) and read back. Each field is
compared with the original's default (spec/netbox.json: a model default; a nullable field without one is null; a text
field without one is empty; a many-to-many field is empty). Fields without any of these are counted as not checked.
usage: tests/defaults_web.py BINARY"""
import json, pathlib, re, subprocess, sys
import web
from web import same
from bodies import OVERRIDE, resolve

ROOT = pathlib.Path(__file__).resolve().parent.parent
MODELS = json.loads((ROOT / "spec/connections.json").read_text())["models"]
ORIGINAL = {f"{m['app']}.{m['name'].lower()}": m for m in json.loads((ROOT / "spec/netbox.json").read_text())["models"]}
ENV = {"NBX_ROOT": str(ROOT)}
binary = sys.argv[1]
FIXED = {"integer": 1, "decimal": "1.0", "boolean": False, "datetime": "2026-01-01T00:00:00Z", "date": "2026-01-01", "json": {}}
FORMAT = {"address": "10.99.0.1/24", "prefix": "10.99.0.0/24", "mac_address": "00:00:5e:00:53:01", "source_url": "/cmp/source",
          "parameters": {"q": "cmp"}, "data": {"cmp": 1}, "columns": ["id"], "actions": ["view"], "object_types": ["dcim.site"],
          "event_types": ["object_created"], "extra_choices": [["cmp", "Cmp"]], "payload_url": "https://cmp.example/hook",
          "start_address": "10.99.1.1/24", "end_address": "10.99.1.9/24", "units": [1], "color": "ff0000", "password": "Correct-Horse-1", "start": 64512, "end": 64513}
EXISTING = {"contenttypes.contenttype": "core.objecttype"}
TEXT = ("CharField", "TextField", "SlugField", "EmailField", "URLField", "ColorField")
SKIP_TYPES = ("DateTimeField", "AutoField", "BigAutoField")  # set by the server itself (created, last_updated, id)
checked, unchecked, differs, by_code = [], [], [], []
CONFIG = {"dcim.powerfeed.voltage": 120, "dcim.powerfeed.amperage": 15, "dcim.powerfeed.max_utilization": 80}  # ConfigItem defaults: netbox/config/parameters.py:99-118
ADMIN = lambda s: s.api("GET", "/api/users/users/?username=admin")[1]["results"][0]["id"]
SET_BY_CODE = {  # set by the original's code, not stored as a default: the field -> (test of the value, where the code is)
    "extras.configtemplate.environment_params": (lambda s, v: v == {}, "default=dict, a callable the spec omits: extras/models/mixins.py:100"),
    "extras.exporttemplate.environment_params": (lambda s, v: v == {}, "default=dict, a callable the spec omits: extras/models/mixins.py:100"),
    "extras.journalentry.created_by": (lambda s, v: v == ADMIN(s), "CurrentUserDefault, the requesting user: extras/api/serializers_/journaling.py:23"),
    "ipam.iprange.size": (lambda s, v: v == 9, "computed in save() from the addresses: ipam/models/ip.py:823; 9 for 10.99.1.1 to .9"),
    "ipam.vlangroup.vid_ranges": (lambda s, v: v == [[1, 4094]], "default_vid_ranges: ipam/models/vlans.py:33, VIDs 1 to 4094"),
    "extras.customfieldchoiceset.choice_colors": (lambda s, v: v == {}, "default=dict, a callable the spec omits: extras/models/customfields.py:1283"),
    "dcim.devicetype.front_image": (lambda s, v: v is None, "stored as an empty file; the API shows null for an empty file"),
    "dcim.devicetype.rear_image": (lambda s, v: v is None, "stored as an empty file; the API shows null for an empty file"),
    "users.token.key": (lambda s, v: isinstance(v, str) and len(v) == 12, "generated when the token is set: users/models/tokens.py:188"),
    "users.token.pepper_id": (lambda s, v: isinstance(v, int), "set by update_digest from the configured pepper: users/models/tokens.py:276"),
}


class Skip(Exception):
    pass


COUNTS = {"dcim.device.console_port_count", "dcim.device.console_server_port_count", "dcim.device.cooling_intake_count", "dcim.device.cooling_outflow_count"}


def targets(key):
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
        if rel[f][0] == "contenttypes.contenttype":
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


def expected(model, f):
    """(True, value) when the original's default is known; (False, None) when it is not checked."""
    if f["name"] in model.get("many_to_many", []):
        return True, []
    if "default" in f:
        return True, f["default"]
    if f["null"]:
        return True, None
    if f["type"] in TEXT:
        return True, ""
    return False, None


def same_value(got, want):
    if got == want:
        return True
    if isinstance(want, (int, float)) and not isinstance(want, bool) and isinstance(got, (str, int, float)) and not isinstance(got, bool):
        try:
            return float(got) == float(want)
        except ValueError:
            return False
    return False


def check(s, key, oid, sent):
    """Compares each field the original has a default for with what the object holds; fields sent are not defaults."""
    model = ORIGINAL.get(key)
    status, data = s.api("GET", f"{MODELS[key]['api_path']}{oid}/")
    if status != 200 or model is None:
        differs.append(f"{key}: read back {status}, no model {model is None}")
        return
    for f in model["fields"]:
        name = f["name"]
        if name not in data or name in sent or f["type"] in SKIP_TYPES:
            continue
        if f"{key}.{name}" in COUNTS:  # a count of the components the device type has (made by this test), not a default
            unchecked.append(f"{key}.{name}")
            continue
        if isinstance(data[name], dict) and "value" in data[name]:  # a choice is shown as its value and label
            data[name] = data[name]["value"]
        if f"{key}.{name}" in SET_BY_CODE:
            test, where = SET_BY_CODE[f"{key}.{name}"]
            by_code.append(f"{key}.{name} = {str(data[name])[:20]} ({where})")
            same(test(s, data[name]), True, f"{key}.{name} as the original's code sets it")
            continue
        known, want = (True, CONFIG[f"{key}.{name}"]) if f"{key}.{name}" in CONFIG else expected(model, f)
        if not known:
            unchecked.append(f"{key}.{name}")
            continue
        checked.append(f"{key}.{name}")
        if not same_value(data[name], want):
            differs.append(f"{key}.{name}: got {str(data[name])[:40]!r} want {str(want)[:40]!r}")
            same(data[name], want, f"default of {key}.{name}")


def make(s, key, made, busy, tag):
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
    check(s, base, data["id"], body)
    return made[key]


def message(data):
    return str(data.get("detail", data) if isinstance(data, dict) else data)[:100]


refused, still, skipped, made = [], [], [], {}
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
        if status != 201:  # the type wants more than its required fields: every writable field that can be filled, and OVERRIDE
            refused.append(f"{key}: {status} {message(data)}")
            more = {}
            for f, spec in fields.items():
                if f not in body and f != "module_type" and not spec.get("read_only"):
                    try:
                        more[f] = value(s, key, f, spec, rel, made, {key}, tag)
                    except Skip:
                        pass
            body = {**body, **more, **resolve(OVERRIDE.get(key, {}), lambda k: make(s, k, made, {key}, tag))}
            status, data = s.api("POST", path, body)
            if status != 201:
                still.append(f"{key}: {status} {message(data)}")
                continue
        check(s, key, data["id"], body)
    for why in skipped:
        print("skipped:", why)
    for why in refused:
        print("refused with only the required fields:", why)
    for why in still:
        print("still refused with the writable fields:", why)
    for line in differs:
        print("differs:", line)
    for line in by_code:
        print("set by code, not a default:", line)
    for line in unchecked:
        print("not checked:", line)
    print(f"{len(checked)} defaults checked, {len(differs)} differ, {len(unchecked)} not checked (no default known), {len(refused)} refused, {len(skipped)} skipped of {len(models)} types")
    same(s.api("GET", "/api/")[0], 200, "the server is still alive")
web.done()
