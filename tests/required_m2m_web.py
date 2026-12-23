"""The add forms' required fields: many-to-many fields are required unless blank=True in the original; tags never are."""
import sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    same(s.post("/extras/tags/add/", {"name": "plain-tag", "slug": "plain-tag"})[0], 303, "a tag without object types is saved")
    rejected = s.post("/extras/custom-fields/add/", {"name": "cf_req", "label": "Req", "type": "text"})
    yes(rejected[0] == 400 and "This field is required." in rejected[1], "a custom field without object types is refused")
    yes(s.api("GET", "/api/extras/custom-fields/?name=cf_req")[1]["count"] == 0, "and nothing is saved")
web.done()
