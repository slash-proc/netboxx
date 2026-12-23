"""Uploaded pictures over HTTP: REST and forms, what is refused, who may see files, and their removal. A fresh database, one server."""
import http.client, json, os, re, socket, struct, subprocess, sys, tempfile, time, urllib.parse, uuid, zlib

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


def png(w, h, pad=b""):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    raw = b"".join(b"\x00" + b"\xff\x00\x00" * w for _ in range(h))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"") + pad)


def multipart(fields, files):
    boundary = "b" + uuid.uuid4().hex
    out = []
    for k, v in fields.items():
        out.append(f'--{boundary}\r\nContent-Disposition: form-data; name="{k}"\r\n\r\n{v}\r\n'.encode())
    for k, (name, content) in files.items():
        out.append(f'--{boundary}\r\nContent-Disposition: form-data; name="{k}"; filename="{name}"\r\n'
                   f"Content-Type: application/octet-stream\r\n\r\n".encode() + content + b"\r\n")
    out.append(f"--{boundary}--\r\n".encode())
    return b"".join(out), f"multipart/form-data; boundary={boundary}"


class Browser:
    def __init__(self):
        self.cookie = self.csrf = self.text = self.to = ""
        self.head = {}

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
        self.head = {k.lower(): v for k, v in r.getheaders()}
        self.to = r.getheader("Location") or ""
        if made := r.getheader("Set-Cookie"):
            self.cookie = made.split(";")[0]
        if found := re.search(r'name="csrf" value="([^"]+)', self.text):
            self.csrf = found[1]
        return r.status

    def json(self, method, path, data):
        return self.ask(method, path, json.dumps(data).encode(), "application/json", X_CSRFToken=self.csrf)

    def upload(self, method, path, fields, files, **headers):
        body, ctype = multipart(fields, files)
        return self.ask(method, path, body, ctype, **headers)

    def sign_in(self, name, secret):
        return self.ask("POST", "/login/", urllib.parse.urlencode({"username": name, "password": secret, "next": "/"}).encode(), "application/x-www-form-urlencoded")


with tempfile.TemporaryDirectory() as folder:
    db = folder + "/test.sqlite"
    media = db + ".media"
    outside = folder + "/outside.png"
    with open(outside, "wb") as f:
        f.write(png(2, 2))
    subprocess.run([binary, "init", db], check=True, stdout=subprocess.DEVNULL, env={**os.environ, "NBX_ADMIN_PASSWORD": password})
    server = subprocess.Popen([binary, "serve", db, str(port)], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)

    def files():
        return sorted(os.path.relpath(os.path.join(d, f), media) for d, _, names in os.walk(media) for f in names) if os.path.isdir(media) else []

    def media_path(url):
        return urllib.parse.urlparse(url).path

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
        same(b.json("POST", "/api/dcim/sites/", {"name": "Rome", "slug": "rome"}), 201, "a site to attach to")
        site = json.loads(b.text)["id"]
        same(b.json("POST", "/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"}), 201, "a manufacturer")
        maker = json.loads(b.text)["id"]
        pic = png(4, 3)
        attach = {"object_type": "dcim.site", "object_id": str(site), "name": "Front"}

        # REST, multipart: the file is kept, served to its owner with nosniff, and named after its object.
        same(b.upload("POST", "/api/extras/image-attachments/", attach, {"image": ("front.png", pic)}, X_CSRFToken=b.csrf), 201, "REST upload of a picture")
        att = json.loads(b.text)
        url = media_path(att["image"])
        same(url.startswith(f"/media/image-attachments/site_{site}_Front"), True, "kept under the object's name")
        same(files() == [url[len("/media/"):]], True, "one file, where the record says")
        same(b.ask("GET", url), 200, "served to a signed-in administrator")
        same((b.head.get("content-type"), b.head.get("x-content-type-options")), ("image/png", "nosniff"), "with its type by content and nosniff")
        same(b.ask("GET", "/media/image-attachments/rome"), 404, "a name that is not a file")

        # The form, multipart: same result.
        b.ask("GET", "/extras/image-attachments/add/")
        same(b.upload("POST", "/extras/image-attachments/add/", {"csrf": b.csrf, **attach, "name": "Form"}, {"image": ("form.png", png(5, 5))}), 303, "form upload")
        same(len(files()), 2, "form upload keeps its file")

        # Refused: no file left behind, whatever the name says.
        before = files()
        bad = [("notes.png", b"hello, this is text"), ("logo.png", b'<svg xmlns="http://www.w3.org/2000/svg" width="9" height="9"><script>alert(1)</script></svg>'),
               ("huge.png", png(2, 2, b"\0" * (10 * 1024 * 1024))), ("empty.png", b"")]
        for name, content in bad:
            same(b.upload("POST", "/api/extras/image-attachments/", attach, {"image": (name, content)}, X_CSRFToken=b.csrf) in (400, 413), True, f"REST refuses {name}")
            b.ask("GET", "/extras/image-attachments/add/")
            same(b.upload("POST", "/extras/image-attachments/add/", {"csrf": b.csrf, **attach}, {"image": (name, content)}) == 303, False, f"form refuses {name}")
        same(b.upload("POST", "/api/extras/image-attachments/", {**attach, "object_id": "999999"}, {"image": ("ok.png", pic)}, X_CSRFToken=b.csrf), 400, "a picture for no object is refused")
        same(files(), before, "refused requests leave no file")

        # Paths that try to leave the folder, or to reach files that no record names.
        for path in ("/media/../../etc/passwd", "/media/%2e%2e%2f..%2f..%2fetc%2fpasswd", "/media//etc/passwd", "/media/image-attachments/../../../../etc/passwd"):
            same(b.ask("GET", path), 404, f"{path} is not a file")

        # A link that replaces a picture: served as nothing.
        name = url[len("/media/"):]
        os.remove(media + "/" + name)
        os.symlink(outside, media + "/" + name)
        same(b.ask("GET", url), 404, "a symbolic link is not served")
        os.remove(media + "/" + name)
        with open(media + "/" + name, "wb") as f:
            f.write(pic)

        # Who may see it: not signed in, then a user who sees the pictures but not their object.
        anon = Browser()
        same((anon.ask("GET", url), anon.to.startswith("/login/")), (303, True), "not signed in: sent to sign in")
        same(b.json("POST", "/api/users/users/", {"username": "carol", "password": "Correct-Horse-2"}), 201, "a second account")
        carol_id = json.loads(b.text)["id"]
        same(b.json("POST", "/api/users/permissions/", {"name": "pictures", "object_types": ["extras.imageattachment"], "actions": ["view"], "users": [carol_id]}), 201, "may see pictures")
        carol = Browser()
        carol.sign_in("carol", "Correct-Horse-2")
        same(carol.ask("GET", url), 404, "without the site: not found")
        same(b.json("POST", "/api/users/permissions/", {"name": "sites", "object_types": ["dcim.site"], "actions": ["view"], "users": [carol_id]}), 201, "may see sites")
        same(carol.ask("GET", url), 200, "with the site: shown")

        # A device type picture, multipart in REST: same rules, removed with its type.
        same(b.upload("POST", "/api/dcim/device-types/", {"manufacturer": str(maker), "model": "DT-1", "slug": "dt-1"}, {"front_image": ("front.png", pic)}, X_CSRFToken=b.csrf), 201, "device type with a picture")
        dtype = json.loads(b.text)
        type_url = media_path(dtype["front_image"])
        same(b.ask("GET", type_url), 200, "device type picture for an administrator")
        same(carol.ask("GET", type_url), 404, "device type picture for someone who may not see types")
        same((b.ask("GET", f"/dcim/device-types/{dtype['id']}/"), f'src="{type_url}"' in b.text), (200, True), "shown on its own page")
        same(b.ask("DELETE", f"/api/dcim/device-types/{dtype['id']}/", X_CSRFToken=b.csrf), 204, "delete the device type")
        same(os.path.exists(media + "/" + type_url[len("/media/"):]), False, "its picture is removed with it")

        # The Images tab of the site: shown to whoever may see it.
        same(b.ask("GET", f"/dcim/sites/{site}/image-attachments/"), 200, "the site's images")
        same("Front" in b.text and "Form" in b.text, True, "both listed")

        # The form edits a picture's name and keeps its file; the form deletes one and removes its file.
        form_id = next(r["id"] for r in json.loads(b.ask("GET", "/api/extras/image-attachments/") and b.text)["results"] if r["name"] == "Form")
        b.ask("GET", f"/extras/image-attachments/{form_id}/edit/")
        same(b.upload("POST", f"/extras/image-attachments/{form_id}/edit/", {"csrf": b.csrf, "object_type": "dcim.site", "object_id": str(site), "name": "Renamed"}, {}), 303, "edit a picture in the form")
        same(json.loads(b.ask("GET", f"/api/extras/image-attachments/{form_id}/") and b.text)["name"], "Renamed", "with its new name")
        same(len(files()), 2, "and its file kept")
        same(b.upload("POST", f"/extras/image-attachments/{form_id}/delete/", {"csrf": b.csrf}, {}), 303, "delete a picture in the form")
        same(len(files()), 1, "its file is removed with it")

        # Deleting the attachment removes its file.
        same(b.ask("DELETE", f"/api/extras/image-attachments/{att['id']}/", X_CSRFToken=b.csrf), 204, "delete a picture")
        same(os.path.exists(media + "/" + name), False, "its file is removed with it")
        same(carol.ask("GET", url), 404, "and it is gone")
        same(server.poll(), None, "the server is still running")
    finally:
        server.terminate()
        log = server.communicate()[1]
    same(log, "", "nothing in the server's log")
print(f"{checks} checks, {failures} failed")
sys.exit(failures > 0)
