"""Time zones: a zone or one of its aliases (Africa/Asmera) is accepted in the API and in filters; unknown names are refused."""
import sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    made = s.api("POST", "/api/dcim/sites/", {"name": "Asmara", "slug": "asmara", "time_zone": "Africa/Asmera"})
    same((made[0], made[1].get("time_zone")), (201, "Africa/Asmera"), "an alias is accepted")
    same(s.api("POST", "/api/dcim/sites/", {"name": "Rome", "slug": "rome", "time_zone": "Europe/Rome"})[0], 201, "a zone is accepted")
    bad = s.api("POST", "/api/dcim/sites/", {"name": "Mars", "slug": "mars", "time_zone": "Mars/Base"})
    same(bad[0], 400, "an unknown zone is refused")
    same(s.api("POST", "/api/dcim/sites/", {"name": "Dot", "slug": "dot", "time_zone": "../etc/passwd"})[0], 400, "a path is refused")
    same(s.api("GET", "/api/dcim/sites/?time_zone=Africa/Asmera")[1]["count"], 1, "filter by an alias")
    same(s.api("GET", "/api/dcim/sites/?time_zone=Mars/Base")[0], 400, "filter by an unknown zone is refused")
web.done()
