"""Custom validator classes in Python (CUSTOM_VALIDATORS and PROTECTION_RULES name module.ClassName in <database>.validators): refusal by
field and as a whole, validation_rules in a class, a related object (instance.site.name), a loop cut at 2 seconds with the next save
working, an exception, a missing class, names outside the folder, a write from a validator, a deletion guarded by PROTECTION_RULES,
scripts off, and the time of a bulk create of 100 sites."""
import json, os, re, shutil, sys, time
import web
from web import same, yes, done

SHOP = '''from extras.validators import CustomValidator
from nbx import ValidationError, call


class Names(CustomValidator):
    def validate(self, instance, request):
        if instance.name == "bad":
            self.fail("Name is not allowed.", field="name")
        if instance.name == "number":
            self.fail(5)
        if instance.name == "whole":
            self.fail("Refused as a whole.")


class Rules(CustomValidator):
    def __init__(self):
        super().__init__({"name": {"min_length": 5}})


class Places(CustomValidator):
    def validate(self, instance, request):
        if instance.site.name == "Closed":
            raise ValidationError("The site is closed.")


class Children(CustomValidator):
    def validate(self, instance, request):
        if instance.parent is not None and instance.parent.name == "Closed":
            self.fail("The parent is closed.", field="parent")


class Spin(CustomValidator):
    def validate(self, instance, request):
        if instance.name == "spin":
            while True:
                pass
        if instance.name == "boom":
            raise RuntimeError("boom")
        if instance.name == "write":
            call("create", model="dcim.site", data={"name": "Made", "slug": "made"})


class Guard(CustomValidator):
    def validate(self, instance, request):
        if instance.name == "keep":
            self.fail("Keep this site.")
'''

web.Site.expected_log += [r"^Custom validator ", r"^Traceback \(most recent call last\)", r"^ {2,}", r"^\w+(\.\w+)*(Error|Exception): "]  # the refusals log their tracebacks

with web.Site(sys.argv[1], conf="scripts = on\n") as s:
    os.makedirs(s.db + ".validators")
    open(s.db + ".validators/shop.py", "w").write(SHOP)

    def settings(value, comment, client=None):
        c = client or s
        page = c.page("/core/config-revisions/add/")[1]
        form = {m[0]: m[1] for m in re.findall(r'<(?:input|select)[^>]*?name="([A-Z_0-9]+)"[^>]*?value="([^"]*)"', page)}
        form.pop("MAINTENANCE_MODE", None)  # a checkbox: left out unless ticked
        form.update({k: json.dumps(v) for k, v in value.items()}, comment=comment)
        same(c.post("/core/config-revisions/add/", form)[0], 303, "settings are saved")

    def make(path, data):
        return s.api("POST", path, data)

    settings({"CUSTOM_VALIDATORS": {"dcim.site": ["shop.Names"]}}, "names")
    status, body = make("/api/dcim/sites/", {"name": "bad", "slug": "bad"})
    same(status, 400, "a refusal by field is a bad request")
    yes("name" in body and "Name is not allowed." in json.dumps(body), "the refusal names the field")
    status, body = make("/api/dcim/sites/", {"name": "whole", "slug": "whole"})
    same(status, 400, "a refusal as a whole is a bad request")
    yes("Refused as a whole." in json.dumps(body), "the whole-object refusal is said")
    status, body = make("/api/dcim/sites/", {"name": "Good", "slug": "good"})
    same(status, 201, "a change the class lets through is saved")
    status, body = make("/api/dcim/sites/", {"name": "number", "slug": "number"})
    same((status, body.get("__all__")), (400, ["5"]), "a message that is no text is said as text")

    # One request renames the parent and then saves the child: the child's validator already sees the new name, and nothing stays.
    parent = s.add("/api/dcim/regions/", {"name": "Open", "slug": "open"})
    child = s.add("/api/dcim/regions/", {"name": "Child", "slug": "child", "parent": parent})
    settings({"CUSTOM_VALIDATORS": {"dcim.region": ["shop.Children"]}}, "children")
    status, body = s.api("PATCH", "/api/dcim/regions/", [{"id": parent, "name": "Closed"}, {"id": child, "description": "x"}])
    same(status, 400, "a related object changed by the same request is seen as it is now")
    yes("The parent is closed." in json.dumps(body), f"with the validator's message: {body}")
    same(s.api("GET", f"/api/dcim/regions/{parent}/")[1]["name"], "Open", "and the first change is undone")
    settings({"CUSTOM_VALIDATORS": {"dcim.site": ["shop.Names"]}}, "names again")

    settings({"CUSTOM_VALIDATORS": {"dcim.region": ["shop.Rules"]}}, "rules")
    status, body = make("/api/dcim/regions/", {"name": "abc", "slug": "abc"})
    same(status, 400, "validation_rules of the class refuse a short name")
    yes("at least 5" in json.dumps(body), "the rule's message is said")
    status, _ = make("/api/dcim/regions/", {"name": "abcdef", "slug": "abcdef"})
    same(status, 201, "a name that meets the rules is saved")

    settings({"CUSTOM_VALIDATORS": {"dcim.location": ["shop.Places"]}}, "related")
    closed = make("/api/dcim/sites/", {"name": "Closed", "slug": "closed"})[1]["id"]
    opened = make("/api/dcim/sites/", {"name": "Open", "slug": "open"})[1]["id"]
    status, body = make("/api/dcim/locations/", {"name": "Hall", "slug": "hall", "site": closed})
    same(status, 400, "a validator reads instance.site.name and refuses")
    yes("The site is closed." in json.dumps(body), "the refusal of the related object is said")
    status, _ = make("/api/dcim/locations/", {"name": "Hall", "slug": "hall", "site": opened})
    same(status, 201, "the same validator lets a location of an open site through")

    settings({"CUSTOM_VALIDATORS": {"dcim.region": ["shop.Spin"]}}, "spin")
    start = time.time()
    status, body = make("/api/dcim/regions/", {"name": "spin", "slug": "spin"})
    took = time.time() - start
    same(status, 400, "a validator that never ends is refused")
    yes(took < 5, f"the loop is cut at 2 seconds (took {took:.1f} s)")
    yes("could not run" in json.dumps(body), "the refusal says the validator could not run")
    status, _ = make("/api/dcim/regions/", {"name": "fine", "slug": "fine"})
    same(status, 201, "the next save works with a new process")
    status, body = make("/api/dcim/regions/", {"name": "boom", "slug": "boom"})
    same(status, 400, "an exception refuses the change")
    yes("could not run" in json.dumps(body), "an exception is a plain refusal")
    status, body = make("/api/dcim/regions/", {"name": "write", "slug": "write"})
    same(status, 400, "a validator that writes is refused")
    same(s.api("GET", "/api/dcim/sites/?name=Made")[1]["count"], 0, "the write did not happen")

    settings({"CUSTOM_VALIDATORS": {"dcim.manufacturer": ["shop.Missing"]}}, "missing")
    same(make("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})[0], 400, "a missing class refuses")
    settings({"CUSTOM_VALIDATORS": {"dcim.manufacturer": ["../x.Y"]}}, "outside")
    same(make("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})[0], 400, "a name outside the folder refuses")
    settings({"CUSTOM_VALIDATORS": {"dcim.manufacturer": ["os.system"]}}, "os")
    same(make("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})[0], 400, "os.system refuses")

    settings({"PROTECTION_RULES": {"dcim.site": ["shop.Guard"]}}, "protect")
    keep = make("/api/dcim/sites/", {"name": "keep", "slug": "keep"})[1]["id"]
    status, body = s.api("DELETE", f"/api/dcim/sites/{keep}/")
    same(status, 400, "a protection rule refuses the deletion")
    yes("protection rule" in json.dumps(body), "the deletion says it is protected")
    yes(s.api("GET", "/api/dcim/sites/?name=keep")[1]["count"] == 1, "the protected site is still there")

    settings({"CUSTOM_VALIDATORS": {"dcim.site": ["shop.Names"]}}, "bulk")
    rows = lambda n, tag: [{"name": f"{tag} {i}", "slug": f"{tag}-{i}"} for i in range(n)]
    settings({"CUSTOM_VALIDATORS": {}}, "bulk without")
    start = time.time()
    same(make("/api/dcim/sites/", rows(100, "plain"))[0], 201, "100 sites are created without a validator")
    plain = time.time() - start
    settings({"CUSTOM_VALIDATORS": {"dcim.site": ["shop.Names"]}}, "bulk with")
    start = time.time()
    same(make("/api/dcim/sites/", rows(100, "checked"))[0], 201, "100 sites are created with a validator")
    checked = time.time() - start
    print(f"bulk 100 sites: {plain * 1000:.0f} ms without, {checked * 1000:.0f} ms with the validator: {(checked - plain) * 10:.2f} ms per object extra")

    with web.Site(sys.argv[1], database=s.db) as off:  # the same database and its settings, with scripts off
        shutil.copytree(s.db + ".validators", off.db + ".validators")
        settings({"CUSTOM_VALIDATORS": {"dcim.site": ["shop.Names"]}}, "off", off)
        status, body = off.api("POST", "/api/dcim/sites/", {"name": "Good", "slug": "good-off"})
        same(status, 400, "with scripts off a change naming a Python validator is refused")
        yes("Custom validators in Python need scripts to be on in the settings." in json.dumps(body), "the refusal says why")
done()
