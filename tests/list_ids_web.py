"""Every list of the REST API gives each result an id and a url, also the types without a table key of their own (object types)."""
import json, pathlib, re, sys, web
from web import same, yes

ROOT = pathlib.Path(__file__).resolve().parent.parent
urls = [u for u, _ in json.loads((ROOT / "reference/addresses/ref.json").read_text())["urls"]]
lists = sorted({f"/api/{m[1]}/{m[2]}/" for m in (re.fullmatch(r"api/([a-z-]+)/\^([a-z-]+)/\$", u) for u in urls) if m})
NO_ID = {"/api/core/background-queues/", "/api/core/background-workers/"}  # the original has no id there: the name is the key
NEEDS_FILTER = {"/api/dcim/connected-device/"}  # the original answers 400 without its two filters too

with web.Site(sys.argv[1]) as s:
    bad = []
    for path in lists:
        if path in NEEDS_FILTER: continue
        status, answer = s.api("GET", path)
        if status != 200:
            bad.append(f"{path} {status}")
            continue
        if isinstance(answer, dict) and "results" not in answer: continue  # a single settings object, not a list
        for row in answer["results"]:
            if (row.get("id") is None and path not in NO_ID) or not row.get("url"):
                bad.append(f"{path} {row.get('id')} {row.get('url')}")
                break
    yes(len(lists) > 100, f"{len(lists)} lists of the API were asked")
    same(bad, [], "every result of every list has an id and a url")
    yes(s.server.poll() is None, "the server is still up")
web.done()
