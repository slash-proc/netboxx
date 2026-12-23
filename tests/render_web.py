"""Config templates, config contexts, export templates and custom links, over HTTP."""
import sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    site = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    kind = s.add("/api/dcim/device-types/", {"model": "S1", "slug": "s1", "manufacturer": maker})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    sw = s.add("/api/dcim/devices/", {"name": "sw1", "site": site, "role": role, "device_type": kind})
    s.add("/api/dcim/interfaces/", {"device": sw, "name": "eth0", "type": "1000base-t"})
    here, api = f"/dcim/devices/{sw}/", f"/api/dcim/devices/{sw}/render-config/"

    same(s.api("POST", api, {}), (400, {"error": "No config template found for this device."}), "no template")
    status, text = s.page(here + "render-config/")
    yes(status == 200 and "No template is assigned" in text and "<h1" in text, "the page says so")
    context = s.add("/api/extras/config-contexts/", {"name": "base", "data": {"ntp": "10.0.0.1", "x": "<b>"}})
    tpl = s.add("/api/extras/config-templates/", {"name": "basic", "template_code": "hostname {{ device.name }}\nntp {{ ntp }}\n{% for i in device.interfaces.all() %}interface {{ i.name }}\n{% endfor %}<script>", "environment_params": {"trim_blocks": True}})
    s.api("PATCH", f"/api/dcim/device-roles/{role}/", {"config_template": tpl})
    want = "hostname sw1\nntp 10.0.0.1\ninterface eth0\n<script>"
    status, made = s.api("POST", api, {})
    same((status, made.get("content"), made.get("configtemplate", {}).get("name")), (200, want, "basic"), "rendered by the API")
    same(s.api("POST", api, {"ntp": "x"})[1]["content"].split("\n")[1], "ntp x", "with other data")
    same(s.api("POST", api, {}, {"Accept": "text/plain"}), (200, want), "as text")
    same(s.api("POST", f"/api/extras/config-templates/{tpl}/render/", {"device": {"name": "y"}, "ntp": 1})[0], 500, "a template that fails")
    other = s.add("/api/extras/config-templates/", {"name": "other", "template_code": "{{ a }}-{{ dcim.Site.objects.count() }}"})
    same(s.api("POST", f"/api/extras/config-templates/{other}/render/", {"a": 5})[1]["content"], "5-1", "a template by itself")
    same(s.api("POST", api, {"config_template_id": other})[1]["content"], "-1", "another template")
    same(s.api("POST", api, {"config_template_id": 999}), (400, {"error": "Config template with ID 999 not found."}), "one that does not exist")
    same(s.api("GET", api)[0], 405, "only by POST")
    same(s.api("POST", "/api/extras/config-templates/", {"name": "bad", "template_code": "x", "environment_params": {"loader": "os.system"}})[0], 400, "forbidden parameters")
    status, text = s.page(here + "render-config/")
    yes("hostname sw1" in text and "&lt;script&gt;" in text and "<script>\n" not in text and "interface eth0" in text, "on the page, escaped")
    same(s.page(here + "render-config/?export=1"), (200, want), "to download")
    same(s.headers["content-disposition"], 'attachment; filename="sw1.txt"', "under its name")
    status, text = s.page(here + "config-context/")
    yes(status == 200 and "10.0.0.1" in text and "&lt;b&gt;" in text and ">base</a>" in text, "the contexts")
    yes(here + "config-context/" in s.page(here)[1] and here + "render-config/" in s.page(here)[1], "tabs")

    # Export templates
    s.add("/api/dcim/sites/", {"name": "Oslo", "slug": "oslo"})
    s.add("/api/extras/export-templates/", {"name": "names & more", "object_types": ["dcim.site"], "template_code": "{% for x in queryset %}{{ x.name }};{% endfor %}", "file_extension": "csv", "mime_type": "text/csv"})
    s.add("/api/extras/export-templates/", {"name": "page", "object_types": ["dcim.site"], "template_code": "<script>alert(1)</script>{{ queryset.filter(slug='rome').count() }}", "as_attachment": False, "mime_type": "text/html"})
    s.add("/api/extras/export-templates/", {"name": "broken", "object_types": ["dcim.site"], "template_code": "{{ a.b.c }}"})
    url = "?export=names+%26+more"
    same(s.page("/dcim/sites/" + url), (200, "Oslo;Rome;"), "exported")
    same((s.headers["content-disposition"], s.headers["content-type"]), ('attachment; filename="netbox_sites.csv"', "text/csv; charset=utf-8"), "as a file")
    same(s.page("/dcim/sites/" + url + "&q=osl")[1], "Oslo;", "only what the list shows")
    same(s.ask("GET", "/api/dcim/sites/" + url + "&name=Rome"), (200, "Rome;"), "by the API")
    same(s.api("GET", "/api/dcim/sites/?export=nothing")[0], 404, "an unknown one")
    same(s.page("/dcim/sites/?export=page")[1], "<script>alert(1)</script>1", "shown in the browser")
    same(s.headers.get("content-security-policy"), "sandbox", "without rights")
    same(s.page("/dcim/sites/?export=broken")[0], 400, "a broken one")
    text = s.page("/dcim/sites/")[1]
    yes("Export with" in text and "names &amp; more" in text, "offered on the list")
    yes("Export with" not in s.page("/dcim/racks/")[1], "but not elsewhere")

    # Custom links
    link = lambda **more: s.add("/api/extras/custom-links/", {"object_types": ["dcim.site"], "link_text": "L", "link_url": "https://example.com/", **more})
    link(name="a", link_text="Map of {{ object.name }}", link_url="https://example.com/?q={{ object.name }} x\"", new_window=True)
    link(name="b", link_text="{% if object.slug == 'oslo' %}Only Oslo{% endif %}")
    link(name="c", link_text="Evil", link_url="java\tscript:alert(1)")
    link(name="d", link_text="Evil too", link_url="{{ 'JavaScript:alert(1)' }}")
    link(name="e", link_text="Grouped", group_name="More")
    link(name="f", link_text="{{ a.b.c }}")
    text = s.page(f"/dcim/sites/{site}/")[1]
    yes("Map of Rome</a>" in text and 'https:&#x2F;&#x2F;example.com' in text or "https://example.com/?q=Rome%20x%22" in text, "a link")
    yes("Only Oslo" not in text and "Grouped" in text and "More</summary>" in text and "f (error)" in text, "links by condition, in groups, with mistakes")
    yes("script:alert" not in text.lower(), "no scripts in links")

    # Permissions
    bob = s.user("bob", [("view", ["dcim.device", "dcim.site"], {"name": "Rome"})])
    s.api("PATCH", "/api/users/permissions/1/", {"constraints": None})
    same(bob.api("POST", api, {})[0], 403, "may not render")
    same((bob.page(here + "render-config/")[0], bob.page(here + "config-context/")[0]), (403, 403), "nor on pages")
    yes("render-config" not in bob.page(here)[1], "nor see the tab")
    same(bob.page("/dcim/sites/" + url)[1].find("Oslo;"), -1, "nor use an export template he may not see")
    same(bob.api("GET", "/api/dcim/sites/" + url)[0], 404, "nor by the API")
    eve = s.user("eve", [("view", ["dcim.site"], {"name": "Rome"}), ("view", ["extras.exporttemplate"])])
    same(eve.page("/dcim/sites/" + url), (200, "Rome;"), "exports hold only what one may see")
web.done()
