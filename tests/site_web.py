"""Site and location pages over HTTP: the map link from MAPS_URL, the racks as small elevations, and who may see racks."""
import sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    rome = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome", "latitude": 41.9, "longitude": 12.5})
    bare = s.add("/api/dcim/sites/", {"name": "Nowhere", "slug": "nowhere"})
    loc = s.add("/api/dcim/locations/", {"name": "Hall A", "slug": "hall-a", "site": rome})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    kind = s.add("/api/dcim/device-types/", {"model": "SW", "slug": "sw", "manufacturer": maker, "u_height": 1})
    rack = s.add("/api/dcim/racks/", {"name": "R1", "site": rome, "location": loc, "u_height": 6})
    s.add("/api/dcim/devices/", {"name": "sw-1", "site": rome, "role": role, "device_type": kind, "rack": rack, "position": 2, "face": "front"})
    s.add("/api/dcim/devices/", {"name": "sw-2", "site": rome, "role": role, "device_type": kind, "rack": rack, "position": 3, "face": "rear"})

    status, text = s.page(f"/dcim/sites/{rome}/")
    same(status, 200, "the site page")
    yes('href="https://maps.google.com/?q=41.9,12.5"' in text and 'class="map"' in text, "the coordinates link to the map")
    yes("<h2>Racks" in text and "R1" in text and text.count("<svg") > 1, "the rack is drawn on the site page")
    yes("<!--slot" not in text, "every drawing is filled in")
    yes(s.page(f"/dcim/sites/{bare}/")[1].count('class="map"') == 0, "no coordinates, no map link")

    status, text = s.page(f"/dcim/locations/{loc}/")
    same(status, 200, "the location page")
    yes("R1" in text and text.count("<svg") > 1 and "<!--slot" not in text, "the location shows its racks drawn")
    yes('class="map"' not in s.page(f"/dcim/locations/{loc}/")[1], "a location has no coordinates, so no map link")

    seer = s.user("seer", [("view", ["dcim.site", "dcim.location"])])
    status, text = seer.page(f"/dcim/sites/{rome}/")
    same(status, 200, "a viewer of sites sees the site")
    yes("<h2>Racks" not in text and "R1" not in text, "but not the racks, which need their own view")

web.done()
