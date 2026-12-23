"""Sign in, sessions, forged requests and permissions, over HTTP against a running server with a new database."""
import html.parser, http.client, json, os, re, socket, subprocess, sys, tempfile, time, urllib.parse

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


class Form(html.parser.HTMLParser):
    """What a browser would send for the page's main form if nothing were changed."""
    def __init__(self, text, action):
        super().__init__()
        self.action, self.values, self.on, self.area, self.pick = action, [], False, None, None
        self.feed(text)

    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        if tag == "form":
            self.on = a.get("action") == self.action
        elif self.on and tag == "input" and a.get("name") and (a.get("type") not in ("checkbox", "radio") or "checked" in a):
            self.values.append([a["name"], a.get("value") or ""])
        elif self.on and tag == "textarea":
            self.area = [a["name"], ""]
            self.values.append(self.area)
        elif self.on and tag == "select":
            self.pick = [a["name"], None]
            self.values.append(self.pick)
        elif self.on and tag == "option" and self.pick and ("selected" in a or self.pick[1] is None):
            self.pick[1] = a.get("value") or ""

    def handle_endtag(self, tag):
        self.on &= tag != "form"
        self.area = None if tag == "textarea" else self.area
        self.pick = None if tag == "select" else self.pick

    def handle_data(self, data):
        if self.area:
            self.area[1] += data.removeprefix("\n") if not self.area[1] else data  # HTML drops the first line break


class Browser:
    def __init__(self):
        self.cookie = self.csrf = ""

    def ask(self, method, path, form=None, data=None, **headers):
        c = http.client.HTTPConnection("127.0.0.1", port, timeout=20)
        h = {"Host": host, **{k.replace("_", "-"): v for k, v in headers.items()}}
        if self.cookie:
            h["Cookie"] = self.cookie
        body = None
        if form is not None:
            body, h["Content-Type"] = urllib.parse.urlencode(form if isinstance(form, dict) else [tuple(v) for v in form]), h.get("Content-Type", "application/x-www-form-urlencoded")
        if data is not None:
            body, h["Content-Type"] = json.dumps(data), "application/json"
        c.request(method, path, body, h)
        r = c.getresponse()
        self.text, self.to = r.read().decode(), r.getheader("Location") or ""
        if made := r.getheader("Set-Cookie"):
            self.cookie, self.flags = made.split(";")[0], made
        if found := re.search(r'name="csrf" value="([^"]+)', self.text):
            self.csrf = found[1]
        return r.status

    def submit(self, path, changes):
        self.ask("GET", path)
        return self.ask("POST", path, [v for v in Form(self.text, path).values if v[0] not in changes] + list(changes.items()))

    def sign_in(self, name, secret, next="/"):
        return self.ask("POST", "/login/", {"username": name, "password": secret, "next": next})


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
        same((b.ask("GET", "/dcim/sites/?q=a"), b.to), (303, "/login/?next=%2Fdcim%2Fsites%2F%3Fq%3Da"), "pages need a login")
        same(b.ask("GET", "/api/dcim/sites/"), 403, "so does the API")
        same(b.ask("GET", "/login/"), 200, "the login page")
        same(b.sign_in("admin", "wrong"), 401, "a wrong password")
        same(b.cookie, "", "gives no session")
        same(b.ask("POST", "/login/", {"username": "admin", "password": password}, Origin="http://evil.example"), 403, "a login form on another site")
        same(b.ask("GET", "/login/", Host="evil.example"), 403, "another name for this address")
        same((Browser().sign_in("admin", password, "//evil.example/"), ), (303, ), "sign in")
        away = Browser()
        for target in ("//evil.example/", "/\\evil.example", "https://evil.example/", "/\tx"):
            away.sign_in("admin", password, target)
            same(away.to, "/", f"never sent on to {target!r}")
        same((b.sign_in("admin", password, "/dcim/sites/"), b.to), (303, "/dcim/sites/"), "sent on to where one was going")
        same(("HttpOnly" in b.flags, "SameSite=Lax" in b.flags), (True, True), "scripts and other sites cannot use the cookie")
        for page in ("/", "/dcim/sites/", "/dcim/sites/add/", "/core/changelog/", "/core/config-revisions/", "/core/config-revisions/add/", "/user/", "/users/users/", "/users/users/1/", "/users/users/1/changelog/", "/search/?q=admin"):
            same(b.ask("GET", page), 200, f"page {page}")
        same(b.ask("GET", "/nothing/"), 404, "no such page")

        site = {"name": "Rome", "slug": "rome"}
        same(b.ask("POST", "/api/dcim/sites/", data=site), 403, "the API with a cookie only")
        same(b.ask("POST", "/api/dcim/sites/", data=site, X_CSRFToken="x" * 43), 403, "or a made-up token")
        same(b.ask("POST", "/api/dcim/sites/", data=site, X_CSRFToken=b.csrf, Origin="http://evil.example"), 403, "or from another site")
        same(b.ask("POST", "/api/dcim/sites/", data=site, X_CSRFToken=b.csrf), 201, "with the session's token")
        same(b.ask("POST", "/api/dcim/sites/", {"name": "B"}, X_CSRFToken=b.csrf), 415, "the API takes JSON only")
        same(b.ask("POST", "/dcim/sites/1/delete/", {}), 403, "a form without the token")
        same(b.ask("GET", "/dcim/sites/1/"), 200, "changed nothing")
        same("History" in b.text and "/dcim/sites/1/delete/" in b.text, True, "an administrator may delete it")

        same(b.ask("POST", "/api/users/users/", data={"username": "bob", "password": "Correct-Horse-2"}, X_CSRFToken=b.csrf), 201, "a second account")
        bob = json.loads(b.text)["id"]
        same(b.ask("POST", "/api/users/permissions/", data={"name": "look", "object_types": ["dcim.site"], "actions": ["view"], "users": [bob]}, X_CSRFToken=b.csrf), 201, "who may only look at sites")
        other = Browser()
        other.sign_in("bob", "Correct-Horse-2")
        same(other.ask("GET", "/dcim/sites/1/"), 200, "looks at a site")
        same("/dcim/sites/1/edit/" in other.text or "/dcim/sites/1/delete/" in other.text, False, "with no buttons to change it")
        same(other.ask("POST", "/dcim/sites/1/delete/", {"csrf": other.csrf}), 403, "and cannot delete it anyway")
        same(other.ask("POST", "/dcim/sites/add/", {"csrf": other.csrf, "name": "X", "slug": "x"}), 403, "nor add one")
        same(other.ask("GET", "/users/users/"), 403, "nor see accounts")
        same(other.ask("GET", "/core/config-revisions/"), 403, "nor settings")
        same(other.ask("POST", "/core/config-revisions/add/", {"csrf": b.csrf}), 403, "nor use someone else's form")
        same(other.ask("POST", "/user/api-tokens/add/", {"csrf": other.csrf, "description": "mine"}), 200, "but makes a token of their own")

        for i in range(4):
            b.ask("POST", "/api/dcim/sites/", data={"name": f"S{i}", "slug": f"s{i}"}, X_CSRFToken=b.csrf)
        rows = lambda: b.ask("GET", "/dcim/sites/") == 200 and len(re.findall(r'href="/dcim/sites/\d+/"', b.text))
        everything = rows()
        same(everything >= 5, True, "all sites on one page")
        settings = "/core/config-revisions/"
        for size in (2, 3):
            same((b.submit(settings + "add/", {"PAGINATE_COUNT": size, "comment": f"{size} rows"}), b.to), (303, settings), f"set {size} rows")
            same(rows(), size, f"lists show {size} rows")
        same(b.submit(settings + "add/", {"PAGINATE_COUNT": "many"}) >= 400, True, "a wrong setting is refused")
        same(rows(), 3, "and changes nothing")
        b.ask("GET", settings)
        same(b.ask("POST", settings + "1/restore/", {"csrf": b.csrf}), 303, "switch to the first revision")
        same(rows(), 2, "which applies at once")
        same(other.ask("POST", settings + "2/restore/", {"csrf": other.csrf}), 403, "others cannot switch")
        same(rows(), 2, "and nothing changed")

        same(b.submit("/dcim/sites/1/edit/", {"description": "Eternal", "changelog_message": "why not"}), 303, "edit in the browser")
        same(b.ask("GET", "/dcim/sites/1/changelog/") == 200 and "why not" in b.text, True, "with its reason in the history")
        seen = json.loads(b.ask("GET", "/api/dcim/sites/1/") and b.text)["last_updated"]
        same(b.submit("/dcim/sites/1/edit/", {}), 303, "save without a change")
        same(json.loads(b.ask("GET", "/api/dcim/sites/1/") and b.text)["last_updated"], seen, "is no change")

        same(b.submit("/users/users/add/", {"username": "chief", "password": "Correct-Horse-9", "confirm_password": "Correct-Horse-9", "is_active": "on", "_administrator": "on"}), 303, "add an administrator")
        chief = next(u["id"] for u in json.loads(b.ask("GET", "/api/users/users/?username=chief") and b.text)["results"])
        same(["_administrator", "on"] in Form(b.text if b.ask("GET", f"/users/users/{chief}/edit/") else "", f"/users/users/{chief}/edit/").values, True, "who is one from the start")
        same(b.submit(f"/users/users/{bob}/edit/", {"_administrator": "on"}), 303, "make bob an administrator")
        same(other.ask("GET", settings), 200, "who now sees the settings")
        same("_administrator" in (other.ask("GET", f"/users/users/{bob}/edit/") and other.text), False, "but cannot change that for themselves")
        page = Form(b.text if b.ask("GET", f"/users/users/{bob}/edit/") else "", f"/users/users/{bob}/edit/").values
        same(["_administrator", "on"] in page, True, "the form shows it")
        page = [v for v in page if v[0] != "_administrator"]
        same(b.ask("POST", f"/users/users/{bob}/edit/", page), 303, "and take it away")
        same(other.ask("GET", settings), 403, "settings are closed again")
        same(other.ask("POST", f"/users/users/{bob}/edit/", {"csrf": other.csrf, "_administrator": "on"}), 404, "nobody promotes themselves")

        token = Browser()
        same(token.ask("POST", "/api/users/tokens/provision/", data={"username": "bob", "password": "Correct-Horse-2"}), 201, "a token for a script")
        t = json.loads(token.text)
        key = f"Bearer nbt_{t['key']}.{t['token']}"
        same(token.ask("GET", "/api/dcim/sites/1/", Authorization=key), 200, "reads the API")
        same(token.ask("PATCH", "/api/dcim/sites/1/", data={"name": "X"}, Authorization=key), 403, "with the permissions of its owner")
        same(token.ask("GET", "/api/dcim/sites/1/", Authorization=key[:-1] + "!"), 403, "a wrong token")

        same(b.ask("PATCH", f"/api/users/users/{bob}/", data={"password": "Correct-Horse-3"}, X_CSRFToken=b.csrf), 200, "a new password")
        same(other.ask("GET", "/dcim/sites/1/"), 303, "ends the sessions opened with the old one")
        new = {"new_password1": "Correct-Horse-9", "new_password2": "Correct-Horse-9"}
        b.ask("GET", "/user/")
        same(b.ask("POST", "/user/password/", {"csrf": b.csrf, "old_password": "wrong", **new}) in (303, 200), False, "a new password needs the old one")
        b.ask("GET", "/user/")
        same(b.ask("POST", "/user/password/", {"csrf": b.csrf, "old_password": password, **new}), 303, "change my own password")
        same(b.ask("GET", "/user/"), 200, "and stay signed in")
        same(b.ask("GET", "/logout/"), 303, "a link cannot sign out")
        same(b.ask("GET", "/"), 200, "still in")
        before = b.cookie
        same((b.ask("POST", "/logout/", {"csrf": b.csrf}), b.to), (303, "/login/"), "sign out")
        b.cookie = before
        same(b.ask("GET", "/"), 303, "the old cookie is worthless")
        same(server.poll(), None, "the server is still running")
    finally:
        server.terminate()
        log = server.communicate()[1]
    same(log, "", "nothing in the server's log")
print(f"{checks} checks, {failures} failed")
sys.exit(failures > 0)
