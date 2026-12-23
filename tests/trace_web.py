"""Cable traces over HTTP: the Trace tab and page of an endpoint, its drawing, the REST ?render=svg, and who may see them."""
import sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    site = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    kind = s.add("/api/dcim/device-types/", {"model": "T1", "slug": "t1", "manufacturer": maker})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    dev = {n: s.add("/api/dcim/devices/", {"name": n, "site": site, "role": role, "device_type": kind}) for n in ("dev-a", "dev-b", "dev-c")}
    eth = {n: s.add("/api/dcim/interfaces/", {"device": d, "name": "eth0", "type": "1000base-t"}) for n, d in dev.items()}
    end = lambda i: [{"object_type": "dcim.interface", "object_id": i}]
    cable = s.add("/api/dcim/cables/", {"a_terminations": end(eth["dev-a"]), "b_terminations": end(eth["dev-b"]), "status": "planned"})
    a, b = f"/dcim/interfaces/{eth['dev-a']}/trace/", f"/dcim/interfaces/{eth['dev-b']}/trace/"

    status, svg = s.page(f"/api/dcim/interfaces/{eth['dev-a']}/trace/?render=svg")
    same(status, 200, "the SVG of a trace")
    yes(svg.startswith("<svg") and "dev-a" in svg and "dev-b" in svg and "eth0" in svg, "the drawing names both ends")
    yes("stroke-dasharray" in svg, "a planned cable is dashed")
    status, page = s.page(a)
    same(status, 200, "the trace page")
    yes("<svg" in page and "Complete, but a link is not connected" in page, "a planned cable is shown as not connected")
    yes(f'href="{a}"' in page and ">Trace<" in page.replace("\n", ""), "the Trace tab is there")

    status, form = s.page(f"/dcim/cables/add/?a_terminations=dcim.interface:{eth['dev-c']}")
    yes(status == 200 and "Planned" in form and "Connected" in form, "the connect page offers connected and planned")
    s.api("PATCH", f"/api/dcim/cables/{cable}/", {"status": "connected"})
    status, page = s.page(b)
    yes("Connected end to end" in page and "stroke-dasharray" not in page.split("<svg")[1].split("</svg>")[0], "connected: solid, end to end")
    status, svg = s.page(f"/api/dcim/interfaces/{eth['dev-b']}/trace/?render=svg")
    yes(svg.startswith("<svg") and "stroke-dasharray" not in svg, "the REST drawing is solid too")

    status, page = s.page(f"/dcim/interfaces/{eth['dev-c']}/trace/")
    same(status, 200, "an endpoint without cable")
    yes("No cable is attached to this port." in page, "it says so")
    same(s.page(f"/dcim/sites/{site}/trace/")[0], 404, "a site has no trace")
    same(s.page(f"/dcim/interfaces/999999/trace/")[0], 404, "an unknown endpoint")
    same(s.api("GET", f"/api/dcim/sites/{site}/trace/")[0], 404, "a site has no REST trace")

    seer = s.user("seer", [("view", ["dcim.interface"])])
    same(seer.page(a)[0], 403, "without the cable view there is no trace")
    same(seer.page(f"/dcim/interfaces/{eth['dev-c']}/")[0], 200, "the interface itself is still shown")
    same("/trace/" in seer.page(f"/dcim/interfaces/{eth['dev-c']}/")[1], False, "and has no Trace tab")

web.done()
