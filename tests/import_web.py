"""Importing and updating objects from text, over HTTP."""
import csv, html, io, json, os, re, sys, web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    page = "/dcim/sites/import/"
    status, text = s.page(page)
    yes(status == 200 and 'name="data"' in text and "Import Sites" in text, "the form")
    yes('<td><code>slug</code></td><td class="changed">yes</td>' in text, "required columns marked")
    yes(f'href="{page}"' in s.page("/dcim/sites/")[1] and f'href="{page}"' not in s.page("/dcim/sites/?embed=1")[1], "the button in the list")

    oslo = s.add("/api/dcim/sites/", {"name": "Oslo", "slug": "oslo"})
    same(s.post(page, {"data": "name,slug,status\nRoma,roma,active\n\"Villa, Lima\",villa-lima,planned\n"})[0], 303, "imported")
    same(s.api("GET", "/api/dcim/sites/?slug=roma")[1]["results"][0]["status"]["value"], "active", "a row with a choice")
    lima = s.api("GET", "/api/dcim/sites/?slug=villa-lima")[1]["results"][0]
    same((lima["name"], lima["status"]["value"]), ("Villa, Lima", "planned"), "a quoted comma")
    same(s.post(page, {"data": "name,slug,status,description\nLaos,laos,active,\"one\ntwo, \"\"three\"\"\"\n"})[0], 303, "quotes and a line break")
    same(s.api("GET", "/api/dcim/sites/?slug=laos")[1]["results"][0]["description"], 'one\ntwo, "three"', "read back as written")
    same(s.post(page, {"data": "\ufeffname,slug,status\r\nBonn,bonn,active\r\n"})[0], 303, "a byte order mark and CRLF")

    # JSON and YAML: a list of objects, or documents separated by ---; a row's keys are its columns.
    same(s.post(page, {"data": json.dumps([{"name": "Jay", "slug": "jay", "status": "active", "facility": "F1"}, {"name": "Kay", "slug": "kay", "status": "planned"}])})[0], 303, "JSON rows")
    same(s.api("GET", "/api/dcim/sites/?slug=jay")[1]["results"][0]["facility"], "F1", "a JSON value")
    s.add("/api/extras/tags/", {"name": "Gray", "slug": "gray"})
    yaml = "---\nname: Yan\nslug: yan\nstatus: active\ntags: [gray]\n---\nname: Yen\nslug: yen\nstatus: planned\n"
    same(s.post(page, {"data": yaml, "format": "yaml"})[0], 303, "YAML documents")
    same([t["slug"] for t in s.api("GET", "/api/dcim/sites/?slug=yan")[1]["results"][0]["tags"]], ["gray"], "a YAML list is a list of tags")
    yes("This is not JSON." in html.unescape(s.post(page, {"data": '[{"name": "x"', "format": "json"})[1]), "broken JSON")
    yes("This is not JSON." in html.unescape(s.post(page, {"data": "[" * 100000})[1]), "JSON nested too deeply is refused")
    yes("Each row needs to be an object" in html.unescape(s.post(page, {"data": "[1]", "format": "json"})[1]), "a JSON row that is not an object")
    yes("This is not YAML" in html.unescape(s.post(page, {"data": "a: [", "format": "yaml"})[1]), "broken YAML")
    same(s.api("GET", "/api/dcim/sites/?slug=kay")[1]["count"], 1, "rows of a failed file are not imported")

    # One wrong row: nothing of the file is imported.
    status, text = s.post(page, {"data": "name,slug,status\nA1,a1,active\nB1,b1,nope\nC1,c1,active\n"})
    yes(status == 200 and "Row 2 status" in text and "A1" in text, "the row and the field are named, the text stays")
    same(s.api("GET", "/api/dcim/sites/?slug=a1")[1]["count"], 0, "nothing of it stays")
    status, text = s.post(page, {"data": "name,slug,status\nOslo,oslo-2,active\n"})
    yes(status == 200 and "Row 1 name" in text and "already exists" in text, "a name in use")
    status, text = s.post(page, {"data": "name,slug,colour\nX,x,active\n"})
    yes(status == 200 and 'Unexpected column header "colour" found.' in html.unescape(text), "an unknown column")
    status, text = s.post(page, {"data": "name,status\nX,active\n"})
    yes(status == 200 and 'Required column header "slug" not found.' in html.unescape(text), "a missing required column")
    status, text = s.post(page, {"data": "name,slug,status\nX,x\n"})
    yes(status == 200 and "Row 1: Expected 3 columns but found 2" in text, "a short row")
    status, text = s.post(page, {"data": " \n\n"})
    yes(status == 200 and "There is no row to import." in text, "nothing to import")
    status, text = s.post(page, {"data": "name,slug,status\n\"open,x,active\n"})
    yes(status == 200 and "A quoted value is not closed." in text, "an unclosed quote")

    # A column id updates the object of its row, and only the columns given change.
    same(s.post(page, {"data": f"id,name\n{oslo},Oslo two\n"})[0], 303, "updated by id")
    same(s.api("GET", f"/api/dcim/sites/{oslo}/")[1]["name"], "Oslo two", "renamed")
    same(s.api("GET", f"/api/dcim/sites/{oslo}/")[1]["slug"], "oslo", "the rest kept")
    status, text = s.post(page, {"data": "id,name\n999999,Nobody\n"})
    yes(status == 200 and "Object not found: 999999" in text, "an id that does not exist")

    # References: by name, also to an object an earlier row of the same file creates; tags by slug; custom fields.
    same(s.post("/dcim/regions/import/", {"data": "name,slug,parent\nEurope,europe,\nFrance,france,Europe\n"})[0], 303, "a parent named in an earlier row")
    same(s.api("GET", "/api/dcim/regions/?slug=france")[1]["results"][0]["parent"]["slug"], "europe", "its parent")
    s.add("/api/extras/tags/", {"name": "Blue", "slug": "blue"})
    status, text = s.post(page, {"data": "name,slug,status,tags\nBlu,blu,active,\"blue,red\"\n"})
    yes(status == 200 and "Object not found: red" in text, "a tag that does not exist")
    s.add("/api/extras/tags/", {"name": "Red", "slug": "red"})
    same(s.post(page, {"data": "name,slug,status,tags\nBlu,blu,active,\"blue,red\"\n"})[0], 303, "tags by slug")
    same(sorted(t["slug"] for t in s.api("GET", "/api/dcim/sites/?slug=blu")[1]["results"][0]["tags"]), ["blue", "red"], "both tags")
    # Config templates list tags in Meta only (no declared column): the column must still be taken.
    s.add("/api/extras/tags/", {"name": "Teal", "slug": "teal"})
    same(s.post("/extras/config-templates/import/", {"data": "name,template_code,tags\nCfg,x,\"teal,blue\"\n"})[0], 303, "config template tags")
    same(sorted(t["slug"] for t in s.api("GET", "/api/extras/config-templates/?name=Cfg")[1]["results"][0]["tags"]), ["blue", "teal"], "its tags by slug")
    s.add("/api/extras/custom-fields/", {"name": "rack_code", "type": "text", "object_types": ["dcim.site"]})
    same(s.post(page, {"data": "name,slug,status,cf_rack_code\nCF,cf,active,ABC\n"})[0], 303, "a custom field column")
    same(s.api("GET", "/api/dcim/sites/?slug=cf")[1]["results"][0]["custom_fields"]["rack_code"], "ABC", "its value")
    yes('Unexpected column header "cf_nope" found.' in html.unescape(s.post(page, {"data": "name,slug,status,cf_nope\nX,x,active,1\n"})[1]), "an unknown custom field")
    carl = s.user("carl", [("add", ["dcim.site"]), ("view", ["dcim.region"], {"name": "Europe"})])
    yes('Object not found: Asia' in carl.post(page, {"data": "name,slug,status,region\nAs,as,active,Asia\n"})[1], "a region the person may not see")
    same(carl.post(page, {"data": "name,slug,status,region\nEu,eu,active,Europe\n"})[0], 303, "a region the person may see")

    # Cables: the sides name devices (or power panels) and their components, as NetBox's cable import does.
    cable_site = s.add("/api/dcim/sites/", {"name": "Cable Site", "slug": "cable-site"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    kind = s.add("/api/dcim/device-types/", {"model": "S1", "slug": "s1", "manufacturer": maker})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    sw1 = s.add("/api/dcim/devices/", {"name": "sw1", "site": cable_site, "role": role, "device_type": kind})
    sw2 = s.add("/api/dcim/devices/", {"name": "sw2", "site": cable_site, "role": role, "device_type": kind})
    i1 = s.add("/api/dcim/interfaces/", {"device": sw1, "name": "eth0", "type": "1000base-t"})
    i2 = s.add("/api/dcim/interfaces/", {"device": sw2, "name": "eth0", "type": "1000base-t"})
    s.add("/api/dcim/interfaces/", {"device": sw2, "name": "eth1", "type": "1000base-t"})
    head = "side_a_site,side_a_device,side_a_type,side_a_name,side_b_site,side_b_device,side_b_type,side_b_name,status\n"
    yes("Object not found: eth9" in html.unescape(s.post("/dcim/cables/import/", {"data": head + "Cable Site,sw1,dcim.interface,eth9,Cable Site,sw2,dcim.interface,eth0,connected\n"})[1]), "a component that does not exist")
    yes("Object not found: nope" in html.unescape(s.post("/dcim/cables/import/", {"data": head + "Cable Site,nope,dcim.interface,eth0,Cable Site,sw2,dcim.interface,eth0,connected\n"})[1]), "a device that does not exist")
    yes("Components of devices or power panels only." in html.unescape(s.post("/dcim/cables/import/", {"data": head + ",,dcim.site,x,,,dcim.interface,eth0,connected\n"})[1]), "a type that is no component")
    same(s.post("/dcim/cables/import/", {"data": head + "Cable Site,sw1,dcim.interface,eth0,Cable Site,sw2,dcim.interface,eth0,connected\n"})[0], 303, "a cable")
    cable = s.api("GET", f"/api/dcim/interfaces/{i1}/")[1]["cable"]
    yes(cable is not None and s.api("GET", f"/api/dcim/interfaces/{i2}/")[1]["cable"]["id"] == cable["id"], "both ends")
    same(s.api("GET", f"/api/dcim/cables/{cable['id']}/")[1]["status"]["value"], "connected", "its status")
    same(s.post("/dcim/cables/import/", {"data": head + "Cable Site,sw1,dcim.interface,eth0,Cable Site,sw2,dcim.interface,eth1,connected\n"})[0], 200, "an end that is cabled already is refused")

    # Devices, their interfaces, IP addresses on those interfaces, VLANs, and prefixes whose VLAN is narrowed by site.
    s.add("/api/dcim/sites/", {"name": "Site B", "slug": "site-b"})
    same(s.post("/dcim/devices/import/", {"data": "name,role,manufacturer,device_type,site,status\nimp1,Core,Acme,S1,Cable Site,active\n"})[0], 303, "devices")
    same(s.api("GET", "/api/dcim/devices/?name=imp1")[1]["results"][0]["site"]["name"], "Cable Site", "a device with its site")
    same(s.post("/dcim/interfaces/import/", {"data": "device,name,type\nimp1,xe0,1000base-t\n"})[0], 303, "interfaces")
    xe0 = s.api("GET", "/api/dcim/interfaces/?device=imp1&name=xe0")[1]["results"][0]["id"]
    same(s.post("/ipam/ip-addresses/import/", {"data": "address,status,device,interface\n10.1.1.5/24,active,imp1,xe0\n"})[0], 303, "an address on an interface")
    yes("Row 1 interface: Object not found: xe9" in html.unescape(s.post("/ipam/ip-addresses/import/", {"data": "address,status,device,interface\n10.1.1.6/24,active,imp1,xe9\n"})[1]), "an interface that does not exist")
    yes("Row 1 device: Object not found: nodev" in html.unescape(s.post("/ipam/ip-addresses/import/", {"data": "address,status,device,interface\n10.1.1.7/24,active,nodev,xe0\n"})[1]), "a device that does not exist for an address")
    same(s.api("GET", "/api/ipam/ip-addresses/?address=10.1.1.5/24")[1]["results"][0]["assigned_object_id"], xe0, "assigned to it")
    same(s.post("/ipam/vlans/import/", {"data": "site,vid,name,status\nCable Site,100,users,active\nSite B,100,users-b,active\n"})[0], 303, "vlans")
    same(s.post("/ipam/prefixes/import/", {"data": "prefix,vlan_site,vlan,status\n10.2.0.0/24,Site B,100,active\n"})[0], 303, "a prefix with a vlan of its site")
    b_vlan = s.api("GET", "/api/ipam/vlans/?name=users-b")[1]["results"][0]["id"]
    same(s.api("GET", "/api/ipam/prefixes/?prefix=10.2.0.0/24")[1]["results"][0]["vlan"]["id"], b_vlan, "that vlan")
    yes("not a unique value" in html.unescape(s.post("/ipam/prefixes/import/", {"data": "prefix,vlan,status\n10.3.0.0/24,100,active\n"})[1]), "a vlan id is ambiguous without a site")

    # Device, module and rack types from documents, with their component templates in NetBox's order.
    lib = """---
manufacturer: Acme
model: Lib-1
slug: lib-1
u_height: 1
subdevice_role: parent
interfaces:
  - name: eth0
    type: 1000base-t
  - name: eth1
    type: 1000base-t
console-ports:
  - name: console
    type: rj-45
rear-ports:
  - name: rear1
    type: 8p8c
    positions: 2
front-ports:
  - name: front1
    type: 8p8c
    rear_port: rear1
    rear_port_position: 1
port-mappings:
  - front_port: front1
    front_port_position: 1
    rear_port: rear1
    rear_port_position: 1
device-bays:
  - name: bay1
---
manufacturer: Acme
model: Lib-2
slug: lib-2
u_height: 1
subdevice_role: parent
"""
    same(s.post("/dcim/device-types/import/", {"data": lib, "format": "yaml"})[0], 303, "device types from a document")
    lib1 = s.api("GET", "/api/dcim/device-types/?slug=lib-1")[1]["results"][0]["id"]
    same(len(s.api("GET", f"/api/dcim/interface-templates/?device_type_id={lib1}")[1]["results"]), 2, "two interface templates")
    same(s.api("GET", "/api/dcim/device-types/?slug=lib-2")[1]["count"], 1, "the second document")
    bad = lib.replace("model: Lib-1", "model: Lib-y").replace("slug: lib-1", "slug: lib-y").replace("  - front_port: front1", "  - front_port: nope")
    bad = bad.replace("slug: lib-2", "slug: lib-x")
    yes("Row 1 port-mappings: Object not found: nope" in html.unescape(s.post("/dcim/device-types/import/", {"data": bad, "format": "yaml"})[1]), "a port that does not exist")
    same(s.api("GET", "/api/dcim/device-types/?slug=lib-y")[1]["count"] + s.api("GET", "/api/dcim/device-types/?slug=lib-x")[1]["count"], 0, "nothing of the document stays")
    yes("Must be a list." in html.unescape(s.post("/dcim/device-types/import/", {"data": "manufacturer: Acme\nmodel: L4\nslug: l4\nu_height: 1\nsubdevice_role: parent\ninterfaces: 5\n", "format": "yaml"})[1]), "components must be a list")
    yes("Key parent must be a name." in html.unescape(s.post("/dcim/device-types/import/", {"data": "manufacturer: Acme\nmodel: L5\nslug: l5\nu_height: 1\nsubdevice_role: parent\ninventory-items:\n  - name: x\n    parent: 5\n", "format": "yaml"})[1]), "a parent that is a number, not a name")
    same(s.post("/dcim/device-types/import/", {"data": f"id: {lib1}\ninterfaces:\n  - name: eth2\n    type: 1000base-t\n", "format": "yaml"})[0], 303, "an id alone updates that type and adds its components")
    same(s.post("/dcim/device-types/import/", {"data": f"id: {lib1}\nmanufacturer: Acme\nmodel: Lib-1\nslug: lib-1\nu_height: 1\nsubdevice_role: parent\ninterfaces:\n  - name: eth3\n    type: 1000base-t\n", "format": "yaml"})[0], 303, "a document with an id updates that type")
    same(s.api("GET", "/api/dcim/device-types/?slug=lib-1")[1]["count"], 1, "still one type")
    same(len(s.api("GET", f"/api/dcim/interface-templates/?device_type_id={lib1}")[1]["results"]), 4, "its components are added, as NetBox does")

    same(s.post("/dcim/module-types/import/", {"data": "manufacturer: Acme\nmodel: Mod-1\ninterfaces:\n  - name: p1\n    type: 1000base-t\n", "format": "yaml"})[0], 303, "module types")
    s.add("/api/dcim/module-bay-types/", {"name": "Slot", "slug": "slot", "manufacturer": maker})
    bays = "manufacturer: Acme\nmodel: Bay-{}\nslug: bay-{}\nu_height: 1\nsubdevice_role: parent\nmodule-bays:\n  - name: b1\n    module_bay_types: [{}]\n"
    yes("Object not found: Nope" in html.unescape(s.post("/dcim/device-types/import/", {"data": bays.format(1, 1, "Nope"), "format": "yaml"})[1]), "a module bay type that does not exist")
    same(s.post("/dcim/device-types/import/", {"data": bays.format(2, 2, "Slot"), "format": "yaml"})[0], 303, "a module bay with a module bay type by name")
    bay2 = s.api("GET", "/api/dcim/device-types/?slug=bay-2")[1]["results"][0]["id"]
    same(s.api("GET", f"/api/dcim/module-bay-templates/?device_type_id={bay2}")[1]["results"][0]["name"], "b1", "the bay")
    same(s.post("/dcim/rack-types/import/", {"data": "manufacturer: Acme\nmodel: Rack-1\nslug: rack-1\nform_factor: 4-post-cabinet\nwidth: 19\nu_height: 42\n", "format": "yaml"})[0], 303, "rack types")
    same(s.api("GET", "/api/dcim/rack-types/?slug=rack-1")[1]["results"][0]["u_height"], 42, "a rack type")

    # Export: device types as YAML, every other type as CSV with the columns of the import; a round trip gives the same text.
    status, text = s.page("/dcim/device-types/?export&slug=lib-1")
    yes(status == 200 and "manufacturer: Acme" in text and "- name: eth0" in text and "port-mappings:" in text, "a device type as YAML")
    same(s.post("/dcim/device-types/delete/", {"pk": [str(lib1)], "confirm": "1"})[0], 303, "deleted for the round trip")
    same(s.post("/dcim/device-types/import/", {"data": text, "format": "yaml"})[0], 303, "imported again")
    same(s.page("/dcim/device-types/?export&slug=lib-1")[1], text, "the same YAML after the round trip")
    for path in ["/dcim/sites/", "/dcim/regions/", "/dcim/manufacturers/", "/dcim/device-roles/", "/extras/tags/", "/ipam/vlans/", "/ipam/prefixes/", "/ipam/ip-addresses/", "/dcim/interfaces/", "/dcim/devices/"]:
        status, text = s.page(path + "?export")
        yes(status == 200 and text.startswith("id,"), f"{path} as CSV with its id")
        status, out = s.post(path + "import/", {"data": text})
        same(status, 303, f"{path} imported with its ids: " + " ".join(html.unescape(x) for x in re.findall(r'<p class="notice">(.*?)</p>', out, re.S)))
        same(s.page(path + "?export")[1], text, f"{path} the same after the round trip")

        # Columns the import takes by hand: a child device in a bay, primary and out-of-band IPs and MACs, a scope by name,
    # a component by name, a rear port, an action object, an L2VPN termination.
    xe0 = s.api("GET", "/api/dcim/interfaces/?device=imp1&name=xe0")[1]["results"][0]["id"]
    lib1 = s.api("GET", "/api/dcim/device-types/?slug=lib-1")[1]["results"][0]["id"]  # imported again by the round trip
    host = s.add("/api/dcim/devices/", {"name": "host1", "site": cable_site, "role": role, "device_type": lib1})
    status, out = s.post("/dcim/devices/import/", {"data": "name,role,manufacturer,device_type,site,status,parent,device_bay\nchild1,Core,Acme,S1,Cable Site,active,host1,bay1\n"})
    same(status, 303, "a child device in a bay of its parent: " + " ".join(html.unescape(x) for x in re.findall(r'<p class="notice">(.*?)</p>', out, re.S)) + " " + html.unescape(out)[html.unescape(out).find("Row"):][:200])
    child = s.api("GET", "/api/dcim/devices/?name=child1")[1]["results"][0]
    same((child["site"]["name"], child["rack"]), ("Cable Site", None), "the child takes the site of its parent")
    bay1 = s.api("GET", f"/api/dcim/device-bays/?device_id={host}&name=bay1")[1]["results"][0]
    same(bay1["installed_device"]["name"], "child1", "the bay holds the child")
    yes("Row 1 parent: Object not found: nohost" in html.unescape(s.post("/dcim/devices/import/", {"data": "name,role,manufacturer,device_type,site,status,parent\nchild2,Core,Acme,S1,Cable Site,active,nohost\n"})[1]), "a parent that does not exist")
    yes("Row 1 is_primary: No interface specified" in html.unescape(s.post("/ipam/ip-addresses/import/", {"data": "address,status,device,is_primary\n10.1.1.10/24,active,imp1,true\n"})[1]), "a primary IP needs an interface")
    same(s.post("/ipam/ip-addresses/import/", {"data": "address,status,device,interface,is_primary,is_oob\n10.1.1.9/24,active,imp1,xe0,true,true\n"})[0], 303, "a primary and out-of-band IP")
    imp1 = s.api("GET", "/api/dcim/devices/?name=imp1")[1]["results"][0]
    same((imp1["primary_ip4"]["address"], imp1["oob_ip"]["address"]), ("10.1.1.9/24", "10.1.1.9/24"), "both set on the device")
    ip9 = s.api("GET", "/api/ipam/ip-addresses/?address=10.1.1.9/24")[1]["results"][0]["id"]
    same(s.post("/ipam/ip-addresses/import/", {"data": f"id,address,status,device,interface,is_primary,is_oob\n{ip9},10.1.1.9/24,active,imp1,xe0,false,false\n"})[0], 303, "the same address said no")
    imp1 = s.api("GET", "/api/dcim/devices/?name=imp1")[1]["results"][0]
    same((imp1["primary_ip4"], imp1["oob_ip"]), (None, None), "and cleared again")
    same(s.post("/dcim/mac-addresses/import/", {"data": "mac_address,device,interface,is_primary\n00:aa:bb:cc:dd:01,imp1,xe0,true\n"})[0], 303, "a MAC address on an interface, primary")
    yes("00:aa:bb:cc:dd:01" in json.dumps(s.api("GET", f"/api/dcim/interfaces/{xe0}/")[1]["primary_mac_address"]).lower(), "it is the interface's primary MAC")
    status, out = s.post("/ipam/prefixes/import/", {"data": "prefix,status,scope_type,scope_name\n10.7.0.0/24,active,dcim.site,Cable Site\n"})
    same(status, 303, "a prefix scoped by name: " + " ".join(re.findall(r'class="[^"]*(?:error|notice|alert)[^"]*"[^>]*>([^<]*)', html.unescape(out))))
    same(s.api("GET", "/api/ipam/prefixes/?prefix=10.7.0.0/24")[1]["results"][0]["scope_id"], cable_site, "its scope")
    yes("scope_type must be specified when using scope_name" in html.unescape(s.post("/ipam/prefixes/import/", {"data": "prefix,status,scope_name\n10.8.0.0/24,active,Cable Site\n"})[1]), "a scope name without a type")
    same(s.post("/dcim/inventory-items/import/", {"data": "device,name,status,component_type,component_name\nsw1,inv-a,active,dcim.interface,eth0\n"})[0], 303, "an inventory item of a component")
    same(s.api("GET", "/api/dcim/inventory-items/?name=inv-a")[1]["results"][0]["component_id"], i1, "the component by name")
    rp = s.add("/api/dcim/rear-ports/", {"device": sw1, "name": "rp-a", "type": "8p8c", "positions": 2})
    status, out = s.post("/dcim/front-ports/import/", {"data": "device,name,type,positions,rear_port,rear_port_position\nsw1,fp-a,8p8c,1,rp-a,2\n"})
    same(status, 303, "a front port on a rear port: " + " ".join(re.findall(r'class="[^"]*(?:error|notice|alert)[^"]*"[^>]*>([^<]*)', html.unescape(out))))
    same(s.api("GET", "/api/dcim/front-ports/?name=fp-a")[1]["results"][0]["rear_ports"], [{"position": 1, "rear_port": rp, "rear_port_position": 2}], "mapped to the first position")
    yes("Row 1 rear_port: Object not found: nope" in html.unescape(s.post("/dcim/front-ports/import/", {"data": "device,name,type,positions,rear_port\nsw1,fp-b,8p8c,1,nope\n"})[1]), "a rear port that does not exist")
    hook = s.add("/api/extras/webhooks/", {"name": "Hook One", "payload_url": "http://localhost:9/hook"})
    status, out = s.post("/extras/event-rules/import/", {"data": "name,object_types,event_types,action_type,action_object\nRule A,dcim.site,object_created,webhook,Hook One\n"})
    same(status, 303, "an event rule with its webhook by name: " + " ".join(re.findall(r'class="[^"]*(?:error|notice|alert)[^"]*"[^>]*>([^<]*)', html.unescape(out))))
    same(s.api("GET", "/api/extras/event-rules/?name=Rule%20A")[1]["results"][0]["action_object_id"], hook, "its webhook")
    yes("Hook Two not found" in html.unescape(s.post("/extras/event-rules/import/", {"data": "name,object_types,event_types,action_type,action_object\nRule B,dcim.site,object_created,webhook,Hook Two\n"})[1]), "a webhook that does not exist")
    s.add("/api/vpn/l2vpns/", {"name": "L2 One", "slug": "l2-one", "type": "vxlan", "identifier": 100})
    same(s.post("/vpn/l2vpn-terminations/import/", {"data": "l2vpn,device,interface\nL2 One,sw1,eth0\n"})[0], 303, "an L2VPN termination on an interface")
    same(s.api("GET", "/api/vpn/l2vpn-terminations/?l2vpn_id=1")[1]["results"][0]["assigned_object_id"], i1, "its interface")
    yes("Cannot assign both an interface and a VLAN." in html.unescape(s.post("/vpn/l2vpn-terminations/import/", {"data": "l2vpn,device,interface,vlan\nL2 One,sw1,eth0,users\n"})[1]), "an interface and a VLAN together")

    # Every column of every import form is taken: the header of each type lists all its columns, and none is refused.
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    spec = json.load(open(root + "/spec/import.json"))
    models = json.load(open(root + "/spec/connections.json"))["models"]
    refused = {}
    for key, form in sorted(spec.items()):
        lp = models.get(key, {}).get("list_path", "")
        header = ",".join(form["fields"])
        status, text = s.post(lp + "import/", {"data": header + "\n" + ",".join("x" for _ in form["fields"]) + "\n"}) if lp else (0, "")
        text = html.unescape(text)
        bad = [m for m in re.findall(r'(Unexpected column header "[^"]*" found\.|is not a related object|Duplicate or conflicting column header[^<]*)', text)]
        if not lp or bad or status != 200:
            refused[key] = bad or [status]
    same(refused, {}, f"every column of {len(spec)} import forms is accepted")

    # Limits: more than 10000 rows, or more than 16 MB in all, are refused with a message.
    rows = "name,slug,status\n" + "".join(f"Lim {i},lim-{i},active\n" for i in range(10001))
    yes("Import at most 10000 rows at a time." in html.unescape(s.post(page, {"data": rows})[1]), "more than 10000 rows: a message")
    status, text = s.post(page, {"data": "name,slug,status\n" + "x" * (17 << 20)})
    same(status, 413, "more than 16 MB: refused")
    yes("larger than 16 MB" in text, "more than 16 MB: a message")

    # Device type YAML: a module bay template lists the module bay types it takes, by name.
    man = s.add("/api/dcim/manufacturers/", {"name": "Bay Maker", "slug": "bay-maker"})
    slot_a = s.add("/api/dcim/module-bay-types/", {"name": "Slot A", "slug": "slot-a"})
    slot_b = s.add("/api/dcim/module-bay-types/", {"name": "Slot B", "slug": "slot-b"})
    chassis = s.add("/api/dcim/device-types/", {"manufacturer": man, "model": "Chassis", "slug": "chassis"})
    bay = s.add("/api/dcim/module-bay-templates/", {"device_type": chassis, "name": "Bay 1", "position": "1"})
    s.api("PATCH", f"/api/dcim/module-bay-templates/{bay}/", {"module_bay_types": [slot_a, slot_b]})
    yes("  module_bay_types:\n  - Slot A\n  - Slot B\n" in s.page("/dcim/device-types/?export")[1], "the module bay types of a module bay in device type YAML")

    # Export writes yes and no as true and false, a false value stays false through export and import, and reservation units as 1,2,3.
    def exported(path, key, value):
        return next((r for r in csv.DictReader(io.StringIO(s.page(path + "?export")[1])) if r.get(key) == str(value)), {})
    same((exported("/ipam/ip-addresses/", "id", ip9).get("is_primary"), exported("/ipam/ip-addresses/", "id", ip9).get("is_oob")), ("false", "false"), "yes and no are exported as false")
    lines = s.page("/ipam/ip-addresses/?export")[1].splitlines()
    back = [lines[0], next(l for l in lines[1:] if l.startswith(f"{ip9},"))]
    same(s.post("/ipam/ip-addresses/import/", {"data": "\n".join(back) + "\n"})[0], 303, "the exported row imported again")
    same((exported("/ipam/ip-addresses/", "id", ip9).get("is_primary"), exported("/ipam/ip-addresses/", "id", ip9).get("is_oob")), ("false", "false"), "a false value stays false")
    site = s.add("/api/dcim/sites/", {"name": "Units", "slug": "units"})
    rack = s.add("/api/dcim/racks/", {"name": "U1", "site": site, "u_height": 6})
    admin = s.api("GET", "/api/users/users/?username=admin")[1]["results"][0]["id"]
    res = s.add("/api/dcim/rack-reservations/", {"rack": rack, "units": [1, 2, 3], "user": admin, "description": "units"})
    same(exported("/dcim/rack-reservations/", "id", res).get("units"), "1,2,3", "reservation units exported as 1,2,3")

    # Rack types are not YAML in the original: their export is the CSV table, like every list without a YAML export.
    s.add("/api/dcim/rack-types/", {"manufacturer": man, "model": "Cabinet", "slug": "cabinet", "form_factor": "4-post-cabinet", "u_height": 42})
    same(s.page("/dcim/rack-types/?export")[1].split("\n")[0][:3], "id,", "rack types export as CSV")

    # Export, then import the same row again: no change is logged and the export is the same text.
    def again(path, obj):
        text = s.page(path + "?export")[1]
        line = next(l for l in text.splitlines()[1:] if l.split(",")[0] == str(obj))
        before = s.api("GET", "/api/core/object-changes/?limit=1")[1]["count"]
        status = s.post(path + "import/", {"data": text.splitlines()[0] + "\n" + line + "\n"})[0]
        return status, s.api("GET", "/api/core/object-changes/?limit=1")[1]["count"] - before, s.page(path + "?export")[1] == text

    # Wireless links: both devices are exported by name.
    wsite = s.add("/api/dcim/sites/", {"name": "Radio", "slug": "radio"})
    wrole = s.add("/api/dcim/device-roles/", {"name": "Radio", "slug": "radio"})
    ap_type = s.add("/api/dcim/device-types/", {"manufacturer": man, "model": "AP", "slug": "ap"})
    ap1 = s.add("/api/dcim/devices/", {"name": "ap-1", "site": wsite, "role": wrole, "device_type": ap_type})
    ap2 = s.add("/api/dcim/devices/", {"name": "ap-2", "site": wsite, "role": wrole, "device_type": ap_type})
    wa = s.add("/api/dcim/interfaces/", {"device": ap1, "name": "wlan0", "type": "ieee802.11ax"})
    wb = s.add("/api/dcim/interfaces/", {"device": ap2, "name": "wlan0", "type": "ieee802.11ax"})
    link = s.add("/api/wireless/wireless-links/", {"interface_a": wa, "interface_b": wb, "ssid": "Lab"})
    row = exported("/wireless/wireless-links/", "id", link)
    same((row.get("device_a"), row.get("device_b"), row.get("site_a")), ("ap-1", "ap-2", "Radio"), "a wireless link exports both devices")
    same(again("/wireless/wireless-links/", link), (303, 0, True), "a wireless link imports again unchanged")

    # Tunnel terminations: on a device interface, and on a virtual machine interface.
    tun = s.add("/api/vpn/tunnels/", {"name": "tun-1", "status": "active", "encapsulation": "gre"})
    tif = s.add("/api/dcim/interfaces/", {"device": ap1, "name": "tun-if", "type": "virtual"})
    tt_dev = s.add("/api/vpn/tunnel-terminations/", {"tunnel": tun, "role": "peer", "termination_type": "dcim.interface", "termination_id": tif})
    cluster_type = s.add("/api/virtualization/cluster-types/", {"name": "Lab", "slug": "lab"})
    cluster = s.add("/api/virtualization/clusters/", {"name": "Lab", "type": cluster_type})
    vm = s.add("/api/virtualization/virtual-machines/", {"name": "vm-1", "cluster": cluster})
    vif = s.add("/api/virtualization/interfaces/", {"virtual_machine": vm, "name": "eth0"})
    tt_vm = s.add("/api/vpn/tunnel-terminations/", {"tunnel": tun, "role": "hub", "termination_type": "virtualization.vminterface", "termination_id": vif})
    same((exported("/vpn/tunnel-terminations/", "id", tt_dev).get("device"), exported("/vpn/tunnel-terminations/", "id", tt_dev).get("termination")), ("ap-1", "tun-if"), "a tunnel termination exports its device")
    same(exported("/vpn/tunnel-terminations/", "id", tt_vm).get("virtual_machine"), "vm-1", "a tunnel termination exports its virtual machine")
    same(again("/vpn/tunnel-terminations/", tt_dev), (303, 0, True), "a device tunnel termination imports again unchanged")
    same(again("/vpn/tunnel-terminations/", tt_vm), (303, 0, True), "a VM tunnel termination imports again unchanged")

    # Services, journal entries, event rules and choice sets: imported again unchanged.
    svc = s.add("/api/ipam/services/", {"name": "dns", "protocol": "udp", "ports": [53], "parent_object_type": "dcim.device", "parent_object_id": ap1})
    same(exported("/ipam/services/", "id", svc).get("parent"), "ap-1", "a service exports its parent")
    same(again("/ipam/services/", svc), (303, 0, True), "a service imports again unchanged")
    jn = s.add("/api/extras/journal-entries/", {"assigned_object_type": "dcim.site", "assigned_object_id": wsite, "kind": "info", "comments": "Logged"})
    same(again("/extras/journal-entries/", jn), (303, 0, True), "a journal entry imports again unchanged")
    rhook = s.add("/api/extras/webhooks/", {"name": "Radio hook", "payload_url": "https://example.com/radio"})
    rule = s.add("/api/extras/event-rules/", {"name": "Tell", "object_types": ["dcim.site"], "event_types": ["object_created"], "action_type": "webhook", "action_object_type": "extras.webhook", "action_object_id": rhook})
    same(again("/extras/event-rules/", rule), (303, 0, True), "an event rule imports again unchanged")
    sizes = s.add("/api/extras/custom-field-choice-sets/", {"name": "Sizes", "extra_choices": [["s", "S"], ["m", "M"]], "choice_colors": {"s": "red"}})
    same((exported("/extras/custom-field-choices/", "id", sizes).get("extra_choices"), exported("/extras/custom-field-choices/", "id", sizes).get("choice_colors")), ("s:S,m:M", "s:red"), "choice sets export value:label and value:colour")
    same(again("/extras/custom-field-choices/", sizes), (303, 0, True), "a choice set imports again unchanged")
    colons = s.add("/api/extras/custom-field-choice-sets/", {"name": "Colons", "extra_choices": [["a:b", "Label: one"], ["c", "C"]], "choice_colors": {"a:b": "red"}})
    same((exported("/extras/custom-field-choices/", "id", colons).get("extra_choices"), exported("/extras/custom-field-choices/", "id", colons).get("choice_colors")), ("a\\:b:Label\\: one,c:C", "a\\:b:red"), "a colon in a choice is written as \\: in the export")
    same(again("/extras/custom-field-choices/", colons), (303, 0, True), "choices with colons import again unchanged")

    viewer = s.user("viewer", [["view", ["dcim.site"]]])
    same(viewer.page(page)[0], 403, "no permission to import")
    same(viewer.post(page, {"data": "name,slug,status\nZ,z,active\n"})[0], 403, "no permission to add")

# Round trip on the demo data (a copy): export with ids, import the export, export again; the text is the same, and
# importing unchanged text logs no change. Types with no demo rows are not tested; YAML types (device, module and rack
# types) are not CSV and have their own tests. Known exceptions are listed with their reasons.
known = {
    "dcim.cable": "a cable that ends on a circuit termination is refused by the import (NetBox refuses it too)",
}
demo = os.path.join(root, "reference", "demo.sqlite")
with web.Site(sys.argv[1], database=demo) as d:
    tested, failed, empty, ragged = 0, {}, [], []
    for key in sorted(spec):
        lp = models.get(key, {}).get("list_path")
        if not lp or key in known or key in ("dcim.devicetype", "dcim.moduletype"):
            continue
        status, text = d.page(lp + "?export")
        if not text.startswith("id,") or text.count("\n") < 2:
            empty.append(key)
            continue
        rows = list(csv.reader(io.StringIO(text)))
        if any(len(r) != len(rows[0]) for r in rows):
            ragged.append(key)  # a row with fewer or more cells than its header
        tested += 1
        before = d.api("GET", "/api/core/object-changes/?limit=1")[1].get("count")
        status, out = d.post(lp + "import/", {"data": text})
        again = d.page(lp + "?export")[1]
        after = d.api("GET", "/api/core/object-changes/?limit=1")[1].get("count")
        if status != 303 or again != text or after != before:
            failed[key] = [status, again == text, after - before]
    same(failed, {}, f"round trip of {tested} CSV types with demo data: same text and no change logged")
    yes(len(empty) > 0, "types with no demo rows are skipped: " + str(len(empty)))
    same(ragged, [], "every CSV export: each row has as many cells as the header")

web.done()
