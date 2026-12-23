"""Many people reading and writing at the same time: nobody gets an error, and nothing is lost."""
import collections, sys, threading, time, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    status, slow, lock = collections.Counter(), [], threading.Lock()
    makers = [s.add("/api/dcim/manufacturers/", {"name": f"M{i}", "slug": f"m{i}"}) for i in range(3)]
    shared = s.add("/api/dcim/sites/", {"name": "Shared", "slug": "shared"})

    def person(n):
        c = web.Client(s.port, "admin", web.PASSWORD)
        for i in range(25):
            for method, path, data in (("POST", "/api/dcim/sites/", {"name": f"S{n}-{i}", "slug": f"s{n}-{i}"}), ("GET", "/api/dcim/sites/?limit=20", None), ("PATCH", f"/api/dcim/sites/{shared}/", {"description": f"{n} {i}"}),
                                       ("POST", "/api/dcim/device-types/", {"model": f"T{n}-{i}", "slug": f"t{n}-{i}", "manufacturer": makers[i % 3]}), ("GET", "/dcim/sites/", None)):
                start = time.monotonic()
                got = c.api(method, path, data)[0]
                with lock:
                    status[got] += 1
                    slow.append(time.monotonic() - start)

    crowd = [threading.Thread(target=person, args=(n,)) for n in range(8)]
    [t.start() for t in crowd], [t.join() for t in crowd]
    same(dict(status), {201: 400, 200: 600}, "every request succeeds")
    same(s.api("GET", "/api/dcim/sites/?limit=1")[1]["count"], 201, "every site is there")
    same(s.api("GET", "/api/dcim/device-types/?limit=1")[1]["count"], 200, "every type too")
    same(sum(s.api("GET", f"/api/dcim/manufacturers/{m}/")[1]["devicetype_count"] for m in makers), 200, "counted correctly")
    same(s.api("GET", f"/api/core/object-changes/?changed_object_id={shared}&action=update&limit=1")[1]["count"], 200, "every change is recorded")
    yes(max(slow) < 10, f"the slowest request took {max(slow):.1f} s")
web.done()
