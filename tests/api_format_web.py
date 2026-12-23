"""The REST framework's format suffix: .json answers as the same path without it; other suffixes are not ours."""
import json, sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    site = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    status, want = s.api("GET", "/api/dcim/sites/")
    status_json, text = s.ask("GET", "/api/dcim/sites.json")
    same(status_json, 200, "list with .json")
    same(json.loads(text), want, "list with .json has the same answer")
    status_json, text = s.ask("GET", f"/api/dcim/sites/{site}.json")
    same(status_json, 200, "object with .json")
    same(json.loads(text)["name"], "Rome", "object with .json has the same name")
    status_json, text = s.ask("GET", f"/api/dcim/sites/{site}/paths.json")
    same(status_json, 404, "a path that does not exist with .json stays 404")
    status_xml, _ = s.ask("GET", "/api/dcim/sites.xml")
    same(status_xml, 404, "an unknown suffix stays 404")
    status_root, _ = s.ask("GET", "/api/dcim/.json")
    same(status_root, 200, "the root of an app with .json")
    status_json, _ = s.ask("GET", "/api/dcim/nothing.json")
    same(status_json, 404, "an unknown list with .json stays 404")
    status_provision, _ = s.ask("GET", "/api/users/tokens/provision/")
    same(status_provision, 405, "the token provision is POST only")
    yes(s.server.poll() is None, "the server is still up")
web.done()
