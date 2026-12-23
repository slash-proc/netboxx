"""A filter uses its value: a negated or empty filter counts the rows without a related object, and a value of its own
(a start on ASN ranges) is not taken for the ID paging."""
import sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    vlan = s.add("/api/ipam/vlans/", {"vid": 10, "name": "ten"})
    with_vlan = s.add("/api/ipam/prefixes/", {"prefix": "10.1.0.0/24", "vlan": vlan})
    without = s.add("/api/ipam/prefixes/", {"prefix": "10.2.0.0/24"})
    status, empty = s.api("GET", "/api/ipam/prefixes/?vlan_vid__empty=true")
    same(status, 200, "vlan_vid__empty=true answers")
    same([r["id"] for r in empty["results"]], [without], "vlan_vid__empty=true has the prefix without a VLAN")
    status, filled = s.api("GET", "/api/ipam/prefixes/?vlan_vid__empty=false")
    same([r["id"] for r in filled["results"]], [with_vlan], "vlan_vid__empty=false has the prefix with a VLAN")
    status, text = s.ask("GET", "/api/ipam/asn-ranges/?start=zzqq")
    same(status, 400, "start on ASN ranges is a filter: a value that is no number is refused")
    status, none = s.api("GET", "/api/ipam/asn-ranges/?start=999999999")
    same((status, none["count"]), (200, 0), "start=999999999 on ASN ranges gives nothing")
    yes(s.server.poll() is None, "the server is still up")
    # A plain range of time is no filter (the original ignores time=zzqq); its _after and _before take month/day/year too.
    status, every = s.api("GET", "/api/core/object-changes/")
    status, timed = s.api("GET", "/api/core/object-changes/?time=zzqq")
    same((status, timed["count"]), (200, every["count"]), "time=zzqq on object changes is no filter")
    status, since = s.api("GET", "/api/core/object-changes/?time_after=01/01/2000")
    same((status, since["count"]), (200, every["count"]), "time_after=01/01/2000 takes every object change")
    status, until = s.ask("GET", "/api/core/object-changes/?time_before=zzqq")
    same(status, 400, "time_before=zzqq on object changes is refused")
    status, journal = s.api("GET", "/api/extras/journal-entries/?created=zzqq")
    status, all_entries = s.api("GET", "/api/extras/journal-entries/")
    same((status, journal["count"]), (200, all_entries["count"]), "created=zzqq on journal entries is no filter")
    status, late = s.api("GET", "/api/extras/journal-entries/?created_after=2000-01-01")
    same(late["count"], all_entries["count"], "created_after=2000-01-01 takes every journal entry")
    status, early = s.api("GET", "/api/extras/journal-entries/?created_before=01/01/2000")
    same(early["count"], 0, "created_before=01/01/2000 takes none")
    yes(s.server.poll() is None, "the server is still up after the times")
web.done()
