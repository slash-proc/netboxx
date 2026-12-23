"""A script that holds the database for longer than others wait: a save over the API or a page is told that it is busy (503), and works afterwards.

Usage: script_busy_web.py BINARY (run by the test runner)"""
import sys, threading, time
import web
from web import same, yes

HOLD = b'''from extras.scripts import Script
from dcim.models import Site
import time


class Hold(Script):
    def run(self, data, commit):
        Site.objects.create(name="Held", slug="held")
        time.sleep(7)
'''

with web.Site(sys.argv[1], conf="scripts = on\n") as s:
    page = web.Client(s.port, "admin", web.PASSWORD)  # signed in before the wait
    site = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    body = b'--x\r\nContent-Disposition: form-data; name="csrf"\r\n\r\n' + s.csrf.encode() + b'\r\n--x\r\nContent-Disposition: form-data; name="file"; filename="hold.py"\r\n\r\n' + HOLD + b"\r\n--x--\r\n"
    same(s.ask("POST", "/extras/scripts/add/", body=body, headers={"Content-Type": "multipart/form-data; boundary=x"})[0], 303, "the script is uploaded")
    same(s.api("POST", "/api/extras/scripts/hold.Hold/", {"data": {}, "commit": True})[0], 200, "the run is queued")
    for _ in range(50):
        if s.api("GET", "/api/core/jobs/?name=Hold")[1]["results"][0]["status"]["value"] == "running": break
        time.sleep(0.05)
    time.sleep(0.6)  # its first change is made
    got = {}
    saves = {"api": lambda: s.api("PATCH", f"/api/dcim/sites/{site}/", {"description": "x"})[0], "page": lambda: page.post("/user/theme/", {"theme": "dark"})[0]}
    crowd = [threading.Thread(target=lambda k=k, f=f: got.update({k: f()})) for k, f in saves.items()]
    for t in crowd: t.start()
    same(s.api("GET", "/api/dcim/sites/")[1]["count"], 1, "reading goes on, without the site of the unfinished script")
    for t in crowd: t.join()
    same(got, {"api": 503, "page": 503}, "both saves are told that the database is busy")
    for _ in range(80):
        if s.api("GET", "/api/core/jobs/?name=Hold")[1]["results"][0]["status"]["value"] == "completed": break
        time.sleep(0.05)
    same(s.api("GET", "/api/dcim/sites/")[1]["count"], 2, "the script finished its work")
    same(s.post("/user/theme/", {"theme": "dark"})[0], 204, "and saving works again")
web.done()
