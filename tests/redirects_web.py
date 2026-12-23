"""Pages of the original that have another address here answer 303 to it; a GET of a bulk page answers 303 to its list."""
import sys, web
from web import same, yes

moves = [
    "/dcim/devices/interfaces/add/",
    "/dcim/devices/console-ports/add/",
    "/dcim/devices/inventory-items/add/",
    "/virtualization/virtual-machines/disks/add/",
    "/dcim/inventory-items/1/children/",
    "/dcim/devices/27/virtual-machines/",
    "/ipam/asn-ranges/1/asns/",
    "/core/data-sources/1/jobs/",
    "/extras/bookmarks/add/",
    "/extras/bookmarks/delete/",
    "/extras/subscriptions/add/",
    "/extras/notifications/delete/",
    "/circuits/circuits/rename/",
    "/dcim/module-bay-types/bulk_import/",
    "/dcim/console-server-port-templates/bulk_rename/",
]

with web.Site(sys.argv[1]) as s:
    for path in moves:
        status, _ = s.ask("GET", path)
        same(status, 303, f"GET {path} answers 303")
    status, _ = s.ask("GET", "/core/jobs/1/log")
    same(status, 303, "a path without the last slash still goes to the slash form")
    status, _ = s.ask("GET", "/dcim/devices/interfaces/nothing/")
    same(status, 404, "an address that is not one of the original's stays 404")
    status, _ = s.ask("GET", "/dcim/racks/x/reservations/")
    same(status, 404, "a text in place of the number stays 404")
    yes(s.server.poll() is None, "the server is still up")
web.done()
