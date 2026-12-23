"""Tabs of components on device, device type, module type, virtual machine, cluster and contact pages: counts, what is hidden, what each tab lists, and only what the viewer may see. A fresh database, one server."""
import http.client, json, re, os, socket, subprocess, sys, tempfile, time, urllib.parse

binary, failures, checks = sys.argv[1], 0, 0
with socket.socket() as s:
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
host, password = f"127.0.0.1:{port}", "Correct-Horse-1"


def same(got, want, what):
    global failures, checks
    checks += 1
    if got != want:
        failures += 1
        print(f"FAILED {what}\n  got  {got!r}\n  want {want!r}")


class Browser:
    def __init__(self):
        self.cookie = self.csrf = self.text = self.to = ""

    def ask(self, method, path, body=None, ctype=None, **headers):
        c = http.client.HTTPConnection("127.0.0.1", port, timeout=20)
        h = {"Host": host, **{k.replace("_", "-"): v for k, v in headers.items()}}
        if self.cookie:
            h["Cookie"] = self.cookie
        if ctype:
            h["Content-Type"] = ctype
        c.request(method, path, body, h)
        r = c.getresponse()
        self.text = r.read().decode(errors="replace")
        self.to = r.getheader("Location") or ""
        if made := r.getheader("Set-Cookie"):
            self.cookie = made.split(";")[0]
        if found := re.search(r'name="csrf" value="([^"]+)', self.text):
            self.csrf = found[1]
        return r.status

    def json(self, method, path, data=None):
        body = json.dumps(data).encode() if data is not None else None
        return self.ask(method, path, body, "application/json", X_CSRFToken=self.csrf)

    def made(self, path, data):
        status = self.json("POST", path, data)
        same(status, 201, f"create {path} {'' if status == 201 else self.text[:300]}")
        return json.loads(self.text) if status == 201 else {"id": 0}

    def sign_in(self, name, secret):
        return self.ask("POST", "/login/", urllib.parse.urlencode({"username": name, "password": secret, "next": "/"}).encode(), "application/x-www-form-urlencoded")

    def tab(self, href, label, count):
        """The tab with this link and label shows the count, or is absent when count is None."""
        pattern = rf'href="{re.escape(href)}"[^>]*>{re.escape(label)}(\s*<span class="count">(\d+)</span>)?<'
        found = re.search(pattern, self.text)
        return None if not found else (int(found[2]) if found[2] else 0)


with tempfile.TemporaryDirectory() as folder:
    db = folder + "/test.sqlite"
    subprocess.run([binary, "init", db], check=True, stdout=subprocess.DEVNULL, env={**os.environ, "NBX_ADMIN_PASSWORD": password})
    server = subprocess.Popen([binary, "serve", db, str(port)], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    try:
        for _ in range(200):
            try:
                socket.create_connection(("127.0.0.1", port), 0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        b = Browser()
        same(b.sign_in("admin", password), 303, "sign in")
        b.ask("GET", "/dcim/sites/")
        site = b.made("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})["id"]
        maker = b.made("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})["id"]
        role = b.made("/api/dcim/device-roles/", {"name": "Switch", "slug": "switch"})["id"]
        dtype = b.made("/api/dcim/device-types/", {"manufacturer": maker, "model": "DT-1", "slug": "dt-1"})["id"]
        mtype = b.made("/api/dcim/module-types/", {"manufacturer": maker, "model": "MT-1"})["id"]
        for name in ("eth0", "eth1"):
            b.made("/api/dcim/interface-templates/", {"device_type": dtype, "name": name, "type": "1000base-t"})
        b.made("/api/dcim/interface-templates/", {"module_type": mtype, "name": "mod0", "type": "1000base-t"})
        dev = b.made("/api/dcim/devices/", {"name": "sw1", "device_type": dtype, "role": role, "site": site})["id"]
        b.made("/api/dcim/console-ports/", {"device": dev, "name": "con0"})  # the interfaces came with the device type

        # The device page: tabs with counts; a tab with nothing in it is not there.
        same(b.ask("GET", f"/dcim/devices/{dev}/"), 200, "the device page")
        same(b.tab(f"/dcim/devices/{dev}/interfaces/", "Interfaces", 2), 2, "interfaces counted")
        same(b.tab(f"/dcim/devices/{dev}/console-ports/", "Console Ports", 1), 1, "console ports counted")
        same(b.tab(f"/dcim/devices/{dev}/power-ports/", "Power Ports", 0), None, "an empty tab is hidden")
        same(b.tab(f"/dcim/devices/{dev}/device-bays/", "Device Bays", 0), None, "device bays hidden when empty")
        same(b.tab(f"/dcim/devices/{dev}/inventory/", "Inventory Items", 0), None, "inventory hidden when empty")

        # The tab pages: the rows, and an Add button with the device filled in.
        same(b.ask("GET", f"/dcim/devices/{dev}/interfaces/"), 200, "the interfaces tab")
        same("eth0" in b.text and "eth1" in b.text, True, "lists both interfaces")
        same(f"/dcim/interfaces/add/?device={dev}&amp;return_url=" in b.text or f"/dcim/interfaces/add/?device={dev}&return_url=" in b.text, True, "add button with the device")
        same(b.ask("GET", f"/dcim/devices/{dev}/console-ports/"), 200, "the console ports tab")
        same("con0" in b.text, True, "lists the console port")
        same(b.ask("GET", f"/dcim/devices/{dev}/power-outlets/"), 200, "an empty tab still answers")
        same(b.ask("GET", f"/dcim/devices/999999/interfaces/"), 404, "no such device")

        # Long lists: a type with 48 templates shows the 48th; a device with 60 interfaces reaches the 60th on page 2, and
        # sorting and paging links stay on the tab.
        many_type = b.made("/api/dcim/device-types/", {"manufacturer": maker, "model": "Many", "slug": "many"})["id"]
        for n in range(1, 49):
            b.made("/api/dcim/interface-templates/", {"device_type": many_type, "name": f"ge{n}", "type": "1000base-t", "mgmt_only": n == 48})
        same(b.ask("GET", f"/dcim/device-types/{many_type}/interfaces/"), 200, "the 48 templates")
        same(bool(re.search(r">\s*ge48\s*<", b.text)) and bool(re.search(r">\s*ge1\s*<", b.text)), True, "all 48 listed")
        same("Management only" in b.text and "Yes" in b.text, True, "with their own columns")
        big = b.made("/api/dcim/devices/", {"name": "big", "device_type": many_type, "role": role, "site": site})["id"]
        for n in range(1, 61):
            if n > 48:  # the first 48 came with the device type
                b.made("/api/dcim/interfaces/", {"device": big, "name": f"if{n:02d}", "type": "1000base-t"})
        b.ask("GET", f"/dcim/devices/{big}/")
        same(b.tab(f"/dcim/devices/{big}/interfaces/", "Interfaces", 60), 60, "sixty interfaces counted")
        same(b.ask("GET", f"/dcim/devices/{big}/interfaces/"), 200, "the first page")
        same(bool(re.search(rf'href="/dcim/devices/{big}/interfaces/\?[^"]*page=2', b.text)), True, "next page link stays on the tab")
        same(bool(re.search(rf'href="/dcim/devices/{big}/interfaces/\?[^"]*sort=name', b.text)), True, "sort link stays on the tab")
        same(b.ask("GET", f"/dcim/devices/{big}/interfaces/?page=2"), 200, "page 2")
        same(bool(re.search(r">\s*if60\s*<", b.text)), True, "reaches the 60th interface")
        same(b.ask("GET", f"/dcim/devices/{big}/interfaces/?sort=-name", None, None, HX_Request="true"), 200, "a sort from htmx")
        same("<html" in b.text or "<table" in b.text, True, "answers with the table")
        same("<html" in b.text, False, "as a piece, not a whole page")

        # Device types and module types: their component templates.
        same(b.ask("GET", f"/dcim/device-types/{dtype}/"), 200, "the device type page")
        same(b.tab(f"/dcim/device-types/{dtype}/interfaces/", "Interfaces", 2), 2, "device type: templates counted")
        same(b.ask("GET", f"/dcim/device-types/{dtype}/interfaces/"), 200, "the device type tab")
        same("eth0" in b.text and "eth1" in b.text, True, "lists its templates")
        same("add/?device_type=" in b.text, True, "and offers to add one")
        same(b.ask("GET", f"/dcim/module-types/{mtype}/"), 200, "the module type page")
        same(b.tab(f"/dcim/module-types/{mtype}/interfaces/", "Interfaces", 1), 1, "module type: templates counted")
        same(b.ask("GET", f"/dcim/module-types/{mtype}/interfaces/"), 200, "the module type tab")
        same("mod0" in b.text, True, "lists its templates")

        # Only what the viewer may see: carol may see devices and the interface eth0 only.
        carol_id = b.made("/api/users/users/", {"username": "carol", "password": "Correct-Horse-2"})["id"]
        b.made("/api/users/permissions/", {"name": "devices", "object_types": ["dcim.device"], "actions": ["view"], "users": [carol_id]})
        b.made("/api/users/permissions/", {"name": "eth0", "object_types": ["dcim.interface"], "actions": ["view"], "constraints": {"name": "eth0"}, "users": [carol_id]})
        carol = Browser()
        carol.sign_in("carol", "Correct-Horse-2")
        same(carol.ask("GET", f"/dcim/devices/{dev}/"), 200, "carol sees the device")
        same(carol.tab(f"/dcim/devices/{dev}/interfaces/", "Interfaces", 1), 1, "counts only the interface she may see")
        same(carol.ask("GET", f"/dcim/devices/{dev}/interfaces/"), 200, "her tab")
        same("eth0" in carol.text and "eth1" not in carol.text, True, "lists only that one")
        same(carol.tab(f"/dcim/devices/{dev}/console-ports/", "Console Ports", None), None, "no tab for what she may not see")
        same(carol.ask("GET", f"/dcim/devices/{dev}/console-ports/"), 403, "nor its page")

        # Virtual machines and clusters.
        ctype = b.made("/api/virtualization/cluster-types/", {"name": "Lab", "slug": "lab"})["id"]
        cluster = b.made("/api/virtualization/clusters/", {"name": "Lab-1", "type": ctype})["id"]
        vm = b.made("/api/virtualization/virtual-machines/", {"name": "vm1", "cluster": cluster})["id"]
        b.made("/api/virtualization/interfaces/", {"virtual_machine": vm, "name": "vnic0"})
        b.made("/api/virtualization/virtual-disks/", {"virtual_machine": vm, "name": "disk0", "size": 10})
        same(b.ask("GET", f"/virtualization/virtual-machines/{vm}/"), 200, "the VM page")
        same(b.tab(f"/virtualization/virtual-machines/{vm}/interfaces/", "Interfaces", 1), 1, "VM interfaces counted")
        same(b.tab(f"/virtualization/virtual-machines/{vm}/disks/", "Virtual Disks", 1), 1, "VM disks counted")
        same(b.ask("GET", f"/virtualization/virtual-machines/{vm}/disks/"), 200, "the disks tab")
        same("disk0" in b.text, True, "lists the disk")
        same(b.ask("GET", f"/virtualization/clusters/{cluster}/"), 200, "the cluster page")
        same(b.tab(f"/virtualization/clusters/{cluster}/virtual-machines/", "Virtual Machines", 1), 1, "cluster: VMs counted")
        same(b.tab(f"/virtualization/clusters/{cluster}/devices/", "Devices", 0), 0, "cluster: devices counted, none yet")
        same(b.json("PATCH", f"/api/dcim/devices/{dev}/", {"cluster": cluster}), 200, "put the switch into the cluster")
        b.ask("GET", f"/virtualization/clusters/{cluster}/")
        same(b.tab(f"/virtualization/clusters/{cluster}/devices/", "Devices", 1), 1, "cluster: device counted")
        same(b.ask("GET", f"/virtualization/clusters/{cluster}/devices/"), 200, "the cluster's devices tab")
        same("sw1" in b.text, True, "lists the device")

        # Contacts, for every type that has them.
        contact = b.made("/api/tenancy/contacts/", {"name": "Ann Lee"})["id"]
        contact_role = b.made("/api/tenancy/contact-roles/", {"name": "Admin", "slug": "admin"})["id"]
        b.made("/api/tenancy/contact-assignments/", {"object_type": "dcim.device", "object_id": dev, "contact": contact, "role": contact_role})
        b.ask("GET", f"/dcim/devices/{dev}/")
        same(b.tab(f"/dcim/devices/{dev}/contacts/", "Contacts", 1), 1, "device: contacts counted")
        same(b.ask("GET", f"/dcim/devices/{dev}/contacts/"), 200, "the contacts tab")
        same("Ann Lee" in b.text, True, "lists the contact")
        same(f"/tenancy/contact-assignments/add/?object_type=dcim.device&amp;object_id={dev}" in b.text or f"object_id={dev}&return_url" in b.text, True, "add button for contacts")
        same(b.ask("GET", f"/tenancy/contact-assignments/add/?object_type=dcim.device&object_id={dev}"), 200, "the contact form opens for the device")
        b.ask("GET", f"/dcim/sites/{site}/")
        same(b.tab(f"/dcim/sites/{site}/contacts/", "Contacts", 0), 0, "a site shows its contacts tab even when empty")
        same(b.ask("GET", "/dcim/devices/" + str(dev) + "/interfaces/?page=1"), 200, "the list keeps working")
        same(server.poll(), None, "the server is still running")
    finally:
        server.terminate()
        log = server.communicate()[1]
    same(log, "", "nothing in the server's log")
print(f"{checks} checks, {failures} failed")
sys.exit(failures > 0)
