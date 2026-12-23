"""Requests meant to do harm: each gets an answer, and the server goes on."""
import sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    json = {"Content-Type": "application/json"}
    token = s.api("POST", "/api/users/tokens/", {"user": 1})[1]
    json["Authorization"] = f"Bearer nbt_{token['key']}.{token['token']}" if token.get("token") else f"Token {token['key']}"
    for depth in (300, 200_000):
        deep = "[" * depth + "]" * depth
        for method, path, body in (("PATCH", "/api/users/config/", '{"a":' + deep + "}"), ("POST", "/api/extras/config-contexts/", '{"name":"x","data":{"a":' + deep + "}}"), ("POST", "/api/dcim/sites/", deep), ("POST", "/api/users/tokens/provision/", deep)):
            same(s.ask(method, path, body, headers=json)[0], 400, f"{path}, {depth} deep")
        status, text = s.post("/extras/config-contexts/add/", {"name": "x", "weight": "1", "is_active": "on", "data": '{"a":' + deep + "}"})
        yes(status in (200, 400, 422) and "Enter valid JSON" in text, f"a form, {depth} deep: {status}")
    same(s.ask("PATCH", "/api/users/config/", '{"a":' + "[" * 100 + "]" * 100 + "}", headers=json)[0], 200, "what is only somewhat deep is fine")
    same(s.api("POST", "/api/extras/config-contexts/", {"name": "brackets", "data": {"a": "[" * 1000}})[0], 201, "brackets in text do not count")
    for path in ("/media/../test.sqlite", "/media/%2e%2e/test.sqlite", "/media/image-attachments/..%2f..%2ftest.sqlite", "/static/../../CMakeLists.txt", "/static/%2e%2e/templates/layout.html"):
        yes(s.page(path)[0] in (303, 400, 403, 404), f"no way out of the folders: {path}")
    for path in ("/api/dcim/sites/?limit=99999999999999999999", "/api/dcim/sites/?offset=-1", "/api/dcim/sites/?start=99999999999999999999999", "/api/dcim/sites/?ordering=password", "/api/users/users/?password__ic=a", "/dcim/sites/?sort=;drop"):
        same(s.page(path)[0], 400, path)
    same(s.post("/dcim/sites/delete/", {"_all": "1", "nonsense": "x", "confirm": "1"})[0], 400, "an unknown filter does not mean everything")
    same(s.ask("POST", "/dcim/sites/add/", "name=a&slug=a", headers={"Content-Type": "application/x-www-form-urlencoded", "X-CSRFToken": "", "Origin": "http://elsewhere.example"})[0], 403, "forms from other sites")
    long = "a" * 1_000_000
    site = s.add("/api/dcim/sites/", {"name": "a" * 90, "slug": "s"})
    for path, field in (("/api/dcim/sites/", {"name": long, "slug": long}), ("/api/dcim/sites/", {"name": "n", "slug": "n", "latitude": "1" * 1_000_000}), ("/api/extras/webhooks/", {"name": "w", "payload_url": "http://" + long}), ("/api/users/users/", {"username": "u", "password": "Long-Password-1", "email": long + "@" + long}),
                        ("/api/circuits/providers/", {"name": long, "slug": "p"}), ("/api/tenancy/contacts/", {"name": "c", "email": long + "@example.com", "link": "https://" + long}), ("/api/core/data-sources/", {"name": "d", "type": "git", "source_url": "https://" + long}),
                        ("/api/circuits/circuits/", {"cid": "c", "install_date": "1" * 1_000_000}), ("/api/dcim/interfaces/", {"name": "1" * 1_000_000, "device": long})):
        same(s.api("POST", path, field)[0], 400, f"a value of a million letters: {path}")
    for pattern in ("(a+)+$", "(a|a)*b", "(a*)*c", "(" * 199, "[" * 199, "a{1000000}"):
        status, text = s.post("/dcim/sites/rename/", {"pk": site, "find": pattern, "replace": "b", "use_regex": "on"})
        yes(status in (200, 409), f"renaming with the pattern {pattern[:20]}: {status}")
    same(s.api("GET", "/api/status/")[0], 200, "still there")
web.done()
