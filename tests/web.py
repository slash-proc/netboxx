"""For tests over HTTP: a server with a new, empty database, and clients that are signed in or use the API.

    with web.Site(sys.argv[1]) as s:
        s.api("POST", "/api/dcim/sites/", {...})      # as admin: returns (status, answer)
        s.page("/dcim/sites/")                        # as admin: returns (status, text)
        bob = s.user("bob", [("view", ["dcim.site"])])  # another client with these permissions only
    web.done()
"""
import atexit, http.client, json, os, re, shutil, socket, subprocess, sys, tempfile, time, urllib.parse

failures = checks = 0
PASSWORD = "Correct-Horse-1"


def same(got, want, what):
    global failures, checks
    checks += 1
    if got != want:
        failures += 1
        print(f"FAILED {what}\n  got  {got!r}\n  want {want!r}")


def yes(ok, what):
    same(bool(ok), True, what)


finished = False


def done():
    global finished
    finished = True
    print(f"{checks} checks, {failures} failed")
    sys.exit(failures > 0)


@atexit.register
def forgotten():  # a test that ends without done() would count as passed whatever it found
    if checks and not finished:
        print(f"{checks} checks, {failures} failed, and the test ended without web.done()", flush=True)
        os._exit(1)


class Client:
    def __init__(self, port, name, password):
        self.port, self.cookie, self.csrf = port, "", ""
        self.ask("POST", "/login/", form={"username": name, "password": password})
        self.page("/")

    def ask(self, method, path, body=None, form=None, headers={}):
        """Returns (status, text); self.headers has the answer's headers."""
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=30)
        h = {"Cookie": self.cookie, "X-CSRFToken": self.csrf, **headers}
        if form is not None:
            body, h["Content-Type"] = urllib.parse.urlencode({"csrf": self.csrf, **form}, doseq=True), "application/x-www-form-urlencoded"
        c.request(method, path, body, h)
        r = c.getresponse()
        text = r.read().decode("utf-8", "replace")
        self.headers = {k.lower(): v for k, v in r.getheaders()}
        if (made := r.getheader("Set-Cookie")) and "_theme_" not in made:
            self.cookie = made.split(";")[0]
        if found := re.search(r'name="csrf" value="([^"]+)', text):
            self.csrf = found[1]
        return r.status, text.replace(self.csrf, "TOKEN") if self.csrf else text  # random letters may look like what a test searches for

    def page(self, path):
        return self.ask("GET", path)

    def post(self, path, form={}):
        return self.ask("POST", path, form=form)

    def api(self, method, path, data=None, headers={}):
        status, text = self.ask(method, path, None if data is None else json.dumps(data), headers={"Content-Type": "application/json", **headers})
        try:
            return status, json.loads(text)
        except ValueError:
            return status, text


def listening(proc, port):
    """Whether the process listens on the port with a socket of its own, as the kernel's tables of sockets show it."""
    hexport = f"{port:04X}"
    for _ in range(300):  # it may not have bound yet; if it exited, it did not bind
        if proc.poll() is not None: return False
        inodes = set()
        for name in ("/proc/net/tcp", "/proc/net/tcp6"):
            with open(name) as table:
                inodes |= {r[9] for r in (line.split() for line in table.readlines()[1:]) if r[1].endswith(":" + hexport) and r[3] == "0A"}
        try:
            mine = {os.readlink(f"/proc/{proc.pid}/fd/{fd}") for fd in os.listdir(f"/proc/{proc.pid}/fd")}
        except OSError:
            return False  # it has exited meanwhile
        if any(f"socket:[{i}]" in mine for i in inodes): return True
        time.sleep(0.05)
    return False


class Site(Client):
    expected_log = []  # regular expressions for lines the server may write on purpose
    def __init__(self, binary, files={}, database=None, conf=""):
        """A new, empty database, or a copy of the one given (its administrator gets PASSWORD). conf: text of the settings file, read at start."""
        self.folder = tempfile.TemporaryDirectory()
        self.db = self.folder.name + "/test.sqlite"
        env = {**os.environ, "NBX_ADMIN_PASSWORD": PASSWORD}
        if database:
            shutil.copy(database, self.db)
            subprocess.run([binary, "password", self.db, "admin"], check=True, stdout=subprocess.DEVNULL, env=env)
        else:
            subprocess.run([binary, "init", self.db], check=True, stdout=subprocess.DEVNULL, env=env)
        if conf:
            open(self.db + ".conf", "w").write(conf)
        # The port is free when we look, but another test may take it before the server binds: then ours exits, and the
        # answering server is theirs. So a port counts only when the server process itself listens on it.
        for _ in range(20):
            with socket.socket() as s:
                s.bind(("127.0.0.1", 0))
                port = s.getsockname()[1]
            self.server = subprocess.Popen([binary, "serve", self.db, str(port)], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
            if listening(self.server, port): break
            self.server.kill(), self.server.wait()
        else:
            raise RuntimeError("the test server does not listen")
        super().__init__(port, "admin", PASSWORD)

    def add(self, path, data):
        """Creates through the API and returns the id."""
        status, made = self.api("POST", path, data)
        same(status, 201, f"add {path} {data}: {made}")
        return made["id"] if status == 201 else 0

    def user(self, name, grants):
        bob = self.add("/api/users/users/", {"username": name, "password": PASSWORD})
        for i, (action, types, *limits) in enumerate(grants):
            self.add("/api/users/permissions/", {"name": f"{name} {i}", "object_types": types, "actions": [action] if isinstance(action, str) else action, "users": [bob], "constraints": limits[0] if limits else None})
        return Client(self.port, name, PASSWORD)

    def __enter__(self):
        return self

    def __exit__(self, *error):
        running = self.server.poll()
        self.server.terminate()
        log = self.server.communicate()[1]
        self.folder.cleanup()
        same(running, None, "the server is still running")
        # Lines a test expects (such as a refused request that is logged on purpose) are kept in self.log but not counted.
        self.log = log
        unexpected = [line for line in log.splitlines() if not any(re.search(pattern, line) for pattern in self.expected_log)]
        same("\n".join(unexpected), "", "nothing unexpected in the server's log")
