"""The container as a person uses it. By hand:  python3 tests/container.py        (NETBOXX_IMAGE=netboxx:next for another image)
Needs Docker with Compose. Uses netboxx:latest, building it if it is not there, in projects and on ports of its own, which it
removes afterwards; the parts run side by side. The SSH server it fetches from is an Alpine container of its own, which installs
it from the network. Moving a database in is tried with reference/demo.sqlite, when there is one."""
import atexit, concurrent.futures, http.client, json, os, pathlib, re, shutil, socket, sqlite3, subprocess, sys, tempfile, threading, time, traceback

import web

ROOT = pathlib.Path(__file__).resolve().parent.parent
IMAGE = os.environ.get("NETBOXX_IMAGE", "netboxx:latest")
projects, servers = [], []

counting, count_one = threading.Lock(), web.same


def same_in_turn(got, want, what):
    with counting:
        count_one(got, want, what)


web.same = same_in_turn  # web.yes goes through it too

work = tempfile.TemporaryDirectory()
override = pathlib.Path(work.name) / "image.yaml"
override.write_text(f"services:\n  netboxx:\n    image: {IMAGE}\n")


class Project:
    def __init__(self, name, password=web.PASSWORD, **settings):
        self.name = f"netboxxtest{os.getpid()}-{name}"
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        assert self.port != 8080
        # Nothing from outside decides where the data goes: not the shell, and not a .env file beside compose.yaml.
        self.env = {k: v for k, v in os.environ.items() if not k.startswith(("NBX_", "NETBOXX_", "COMPOSE_"))}
        self.env.update(NETBOXX_PORT=str(self.port), **settings)
        if password:
            self.env["NBX_ADMIN_PASSWORD"] = password
        projects.append(self)

    def run(self, *args, input=None):
        return subprocess.run(["docker", "compose", "--env-file", "/dev/null", "-p", self.name, "-f", ROOT / "compose.yaml", "-f", override, *args], env=self.env, input=input, capture_output=True, timeout=600)

    def compose(self, *args, input=None, check=True):
        r = self.run(*args, input=input)
        if check and r.returncode:
            raise RuntimeError(f"docker compose {' '.join(map(str, args))}: {r.stderr.decode()}")
        return r.stdout.decode()

    def sh(self, script):
        return self.compose("exec", "-T", "netboxx", "sh", "-ec", script)

    def inspect(self, what):
        return subprocess.run(["docker", "inspect", "-f", what, self.compose("ps", "-aq", "netboxx").strip()], capture_output=True, text=True, check=True).stdout.strip()

    def healthy(self):
        for _ in range(480):
            state = self.inspect("{{.State.Health.Status}}")
            if state == "healthy":
                return
            time.sleep(0.5)
        raise RuntimeError(f"{self.name} is {state}: {self.compose('logs', 'netboxx')}")

    def up(self, *args):
        self.compose("up", "-d", "--no-build", *args)
        self.healthy()

    def restart(self):
        self.compose("restart", "netboxx")
        self.healthy()

    def client(self, password=web.PASSWORD):
        return web.Client(self.port, "admin", password)


@atexit.register
def remove():  # only what was made here: the SSH servers, then the projects with their containers, networks and volumes
    while servers:
        subprocess.run(["docker", "rm", "-f", "-v", servers.pop()], capture_output=True)
    while projects:
        projects.pop().compose("down", "-v", "--remove-orphans", "--timeout", "30", check=False)


def wait(ask, seconds=60):
    end = time.time() + seconds
    while not (got := ask()) and time.time() < end:
        time.sleep(0.5)
    return got


def add_source(s, name, url, branch):
    status, made = s.api("POST", "/api/core/data-sources/", {"name": name, "type": "git", "source_url": url, "parameters": {"branch": branch}})
    web.same(status, 201, f"{name}: added: {made}")
    return made["id"]


def sync(s, source):
    web.same(s.api("POST", f"/api/core/data-sources/{source}/sync/")[0], 200, "sync")
    return wait(lambda: (x := s.api("GET", f"/api/core/data-sources/{source}/")[1]["status"]["value"]) in ("completed", "failed") and x, 120)


def files(s, source):
    return [f["path"] for f in s.api("GET", f"/api/core/data-files/?source_id={source}")[1]["results"]]


def ssh_server(p):
    """A throwaway SSH server with one repository on the project's network; returns its name and the start of the script."""
    name = f"{p.name}-sshd"
    servers.append(name)
    script = """set -e
apk add -q --no-cache openssh-server git
ssh-keygen -q -A
adduser -D git && sed -i 's/^git:!/git:*/' /etc/shadow
git init -q -b main /tmp/work && cd /tmp/work && echo over-ssh > b.txt && git add b.txt && git -c user.name=t -c user.email=t@example.org commit -qm first
git clone -q --bare /tmp/work /home/git/repo.git && mkdir -m 700 /home/git/.ssh && touch /home/git/.ssh/authorized_keys && chown -R git /home/git
exec /usr/sbin/sshd -D -e
"""
    subprocess.run(["docker", "run", "-d", "--name", name, "--network", f"{p.name}_default", "alpine:3.22", "sh", "-c", script], check=True, capture_output=True)
    ready = wait(lambda: "Server listening" in subprocess.run(["docker", "logs", name], capture_output=True, text=True).stderr, 180)
    web.yes(ready, "the SSH server for the test listens")
    return name


def over_ssh(p, s, who):
    server = ssh_server(p)
    at = lambda script: subprocess.run(["docker", "exec", server, "sh", "-ec", script], capture_output=True, text=True, check=True).stdout.strip()
    # As README.md says: the key is made in the container; its public half goes to the server.
    public = p.sh('mkdir -p ssh && ssh-keygen -q -t ed25519 -N "" -C netboxx -f ssh/id_ed25519 && cat ssh/id_ed25519.pub').strip()
    at(f"echo '{public}' >> /home/git/.ssh/authorized_keys")
    source = add_source(s, "over-ssh", f"ssh://git@{server}/home/git/repo.git", "main")
    web.same(sync(s, source), "failed", f"{who}: a host that is not known is refused")
    other = at("ssh-keygen -q -t ed25519 -N '' -f /tmp/other && cut -d' ' -f1,2 /tmp/other.pub")
    p.compose("exec", "-T", "netboxx", "sh", "-c", "cat > ssh/known_hosts", input=f"{server} {other}\n".encode())
    web.same(sync(s, source), "failed", f"{who}: a host with another key is refused")
    host = at("cut -d' ' -f1,2 /etc/ssh/ssh_host_ed25519_key.pub")
    p.compose("exec", "-T", "netboxx", "sh", "-c", "cat > ssh/known_hosts", input=f"{server} {host}\n".encode())
    web.same(sync(s, source), "completed", f"{who}: with the right key of the host it is fetched")
    web.same(files(s, source), ["b.txt"], f"{who}: its file")
    short = add_source(s, "over-ssh-short", f"git@{server}:repo.git", "main")
    web.same(sync(s, short), "completed", f"{who}: the short form of the address works too")
    web.same(p.sh("cat ssh/known_hosts").split()[0], server, f"{who}: known_hosts is as it was written")
    p.sh(f"rm ssh/known_hosts && ssh-keyscan -q {server} >> ssh/known_hosts && ssh-keygen -lf ssh/known_hosts")
    web.same(sync(s, source), "completed", f"{who}: with known_hosts from ssh-keyscan, as README.md says")

def main_part(main):
    main.up()
    s = main.client()
    web.same(s.api("POST", "/api/dcim/sites/", {"name": "Kept", "slug": "kept"})[0], 201, "signed in, a site is added")
    web.same(main.sh("ls backups").split(), [], "no copy of a database that was just made")

    wrong = [web.Client(main.port, "admin", "not the password").page("/dcim/sites/")[0] for _ in range(3)]
    web.yes(all(x != 200 for x in wrong) and main.client().page("/dcim/sites/")[0] == 200, "wrong passwords from this address do not shut others out")
    c = http.client.HTTPConnection("127.0.0.1", main.port, timeout=30)
    c.request("GET", "/login/", headers={"Host": "elsewhere.example"})
    web.same(c.getresponse().status, 403, "a name the server does not know is refused")

    # --- How it is shut in ---
    web.same(main.sh("id -u; grep -h ^Uid: /proc/[0-9]*/status | cut -f2 | sort -u").split(), ["10001", "10001"], "every process runs as the user of the image, not root")
    web.same(main.sh("grep -hE '^(CapEff|NoNewPrivs):' /proc/1/status").split(), ["CapEff:", "0000000000000000", "NoNewPrivs:", "1"], "no capabilities, no new privileges")
    web.same(main.sh(r"find / \( -path /proc -o -path /sys -o -path /etc/netboxx -o -path /tmp \) -prune -o \( -type d -o -type f \) -writable -print 2>/dev/null || true").split(), [], "nothing else is writable")
    web.same(main.sh("for d in / /usr/local/bin /usr/local/share/netboxx /var/tmp /run /dev /dev/shm /dev/mqueue /etc; do if touch $d/x 2>/dev/null; then echo $d; fi; done").split(), [], "and writing there fails")
    web.same(main.sh("touch /tmp/x x && rm /tmp/x x && echo both").strip(), "both", "/tmp and /etc/netboxx are writable")
    web.same(main.inspect('{{.HostConfig.ReadonlyRootfs}} {{.HostConfig.Memory}} {{.HostConfig.RestartPolicy.Name}} {{(index (index .HostConfig.PortBindings "%d/tcp") 0).HostIp}} {{.HostConfig.LogConfig.Config}}' % main.port),
             "true 2147483648 unless-stopped 127.0.0.1 map[max-file:3 max-size:10m]", "read-only, 2 GB, restarted, published on this computer only, logs limited")
    web.same(main.sh("command -v g++ gcc cc make cmake ninja || true").split(), [], "no compiler in the image")
    web.same(main.sh("ls /usr/local/share/netboxx/licenses").split(), ["LICENSE", "LICENSE-APACHE", "LICENSE-lua.txt", "LICENSE-luau.txt", "NOTICE"], "the licences are there")

    # --- A new container, the same data ---
    main.up("--force-recreate")
    s = main.client()
    web.yes("Kept" in s.page("/dcim/sites/")[1], "the site is there after the container is made anew")

    # --- Settings: a plugin and scripts ---
    web.same(s.page("/plugins/netbox_topology_views/topology/")[0], 404, "the plugin is off")
    with tempfile.TemporaryDirectory() as folder:
        plugin = pathlib.Path(folder) / "mine"
        plugin.mkdir()
        (plugin / "plugin.yaml").write_text("name: mine\ntitle: Mine\nversion: 1.0.0\n")
        (plugin / "main.luau").write_text('nbx.page("", {}, function() return {file = "my own page", type = "text/plain", name = "a.txt"} end)\n')
        tar = subprocess.run(["tar", "-cf", "-", "mine"], cwd=folder, capture_output=True, check=True).stdout
    main.compose("run", "--rm", "-T", "netboxx", "sh", "-c", "mkdir -p netbox.sqlite.plugins && tar -xf - -C netbox.sqlite.plugins", input=tar)
    main.compose("run", "--rm", "-T", "netboxx", "sh", "-c", "cat > netbox.sqlite.conf", input=b"plugins = netbox_topology_views, mine\nscripts = on\n")
    main.restart()
    s = main.client()
    web.same(s.page("/plugins/netbox_topology_views/topology/")[0], 303, "the plugin is on by its setting")
    status, text = s.page(s.headers["location"])
    web.yes(status == 200 and 'id="tv-map"' in text, f"and shows its map: {status}")

    web.same(s.page("/plugins/mine/"), (200, "my own page"), "and so is one's own")

    HELLO = '''
import jinja2
import netaddr
import requests
import yaml

from dcim.models import Site
from extras.scripts import Script


class Hello(Script):
    def run(self, data, commit):
        block = netaddr.IPNetwork(yaml.safe_load("prefix: 10.0.0.0/24")["prefix"])
        answer = requests.head("https://github.com", timeout=30).status_code
        text = jinja2.Template("{{ n }} addresses, answer {{ a }}").render(n=block.size, a=answer)
        site = Site(name="Scripted", slug="scripted", status="active", description=text)
        site.save()
        self.log_success(f"Made {site}", site)
        return "done"
'''
    s.page("/extras/scripts/add/")
    body = f'--XX\r\nContent-Disposition: form-data; name="file"; filename="hello.py"\r\nContent-Type: text/x-python\r\n\r\n{HELLO}\r\n--XX--\r\n'.encode()
    web.same(s.ask("POST", "/extras/scripts/add/", body=body, headers={"Content-Type": "multipart/form-data; boundary=XX"})[0], 303, "a script is uploaded")
    web.same(s.api("POST", "/api/extras/scripts/hello.Hello/", {"commit": True, "data": {}})[0], 200, "and started")
    made = wait(lambda: s.api("GET", "/api/dcim/sites/?slug=scripted")[1]["results"], 90)
    web.same(made and made[0]["description"], "256 addresses, answer 200", "the script imported netaddr, yaml, requests and jinja2, used them and saved its site")

    # --- Data sources from Git ---
    main.sh("git init -q -b main /tmp/repo && cd /tmp/repo && echo hello > a.txt && git add a.txt && git -c user.name=t -c user.email=t@example.org commit -qm first")
    for name, url, branch, file in (("local Git source", "file:///tmp/repo", "main", "a.txt"), ("public Git source", "https://github.com/octocat/Hello-World.git", "master", "README")):
        source = add_source(s, name, url, branch)
        web.same(sync(s, source), "completed", f"{name}: fetched")
        web.same(files(s, source), [file], f"{name}: its file")

    # --- Where do requests seem to come from? ---
    gateway = subprocess.run(["docker", "network", "inspect", f"{main.name}_default", "--format", "{{(index .IPAM.Config 0).Gateway}}"], capture_output=True, text=True, check=True).stdout.strip()
    admin = s.api("GET", "/api/users/users/?username=admin")[1]["results"][0]["id"]
    status, token = s.api("POST", "/api/users/tokens/", {"user": admin, "allowed_ips": ["10.9.9.9/32"]})
    web.same(status, 201, f"a token limited to another address: {token}")
    status, text = web.Client.ask(s, "GET", "/api/dcim/sites/", headers={"Authorization": f"Bearer nbt_{token['key']}.{token['token']}", "Cookie": ""})
    seen = re.search(r"Source IP (\S+) is not permitted", text)
    web.same(seen and seen[1], gateway, f"behind the published port a request comes from the gateway: {status} {text}")

    # --- Copies ---
    main.sh("netboxx backup netbox.sqlite backups/manual.sqlite")
    kept = ["manual.sqlite", "manual.sqlite.conf", "manual.sqlite.plugins", "manual.sqlite.pepper", "manual.sqlite.scripts"]
    web.same(sorted(main.sh("ls backups").split()), sorted(kept), "a backup on request, with all beside the database")
    with tempfile.TemporaryDirectory() as folder:
        main.compose("cp", "netboxx:/etc/netboxx/backups", folder + "/backups")
        web.yes((pathlib.Path(folder) / "backups/manual.sqlite").stat().st_size > 100000, "and can be copied out of the volume")
        tar = subprocess.run(["tar", "-cf", "-", *kept], cwd=folder + "/backups", capture_output=True, check=True).stdout
    main.compose("run", "--rm", "-T", "netboxx", "tar", "-xf", "-", "-C", "backups", input=tar)
    main.sh("cd backups; for i in 1 2 3 4 5 6; do touch 2000-01-0$i-000000.sqlite 2000-01-0$i-000000.sqlite.pepper; done; echo another > ../program")
    main.restart()
    listed = sorted(main.sh("ls backups").split())
    dated = [x for x in listed if re.fullmatch(r"[0-9-]+\.sqlite", x)]
    web.yes(len(dated) == 5 and dated[:4] == [f"2000-01-0{i}-000000.sqlite" for i in (3, 4, 5, 6)], f"another version: a copy first, and five are kept: {dated}")
    web.yes("manual.sqlite" in listed and "2000-01-01-000000.sqlite.pepper" not in listed and f"{dated[-1]}.pepper" in listed, "with what belongs to them; the one made by hand stays")
    web.yes(int(main.sh(f"stat -c %s backups/{dated[-1]}")) > 100000, "the copy holds the database")
    main.restart()
    web.same(sorted(main.sh("ls backups").split()), listed, "the same version again: no further copy")

    # --- Restoring ---
    s = main.client()
    s.api("POST", "/api/dcim/sites/", {"name": "After", "slug": "after"})
    main.compose("stop")
    main.compose("run", "--rm", "-T", "netboxx", "sh", "-ec", """old=replaced-$(date +%s); mkdir $old; mv netbox.sqlite* $old/
    for f in backups/manual.sqlite*; do cp -a "$f" "netbox.sqlite${f#backups/manual.sqlite}"; done""")
    main.up()
    s = main.client()
    names = [x["name"] for x in s.api("GET", "/api/dcim/sites/")[1]["results"]]
    web.yes("Kept" in names and "Scripted" in names and "After" not in names, f"restored: what came after the backup is gone: {names}")
    web.same(s.page("/plugins/mine/")[0], 200, "with settings and plugins")
    web.same(main.sh("ls -d replaced-*/netbox.sqlite").split()[0].endswith("/netbox.sqlite"), True, "what was there before is kept")

    # --- A clean stop ---
    s = main.client()
    s.api("POST", "/api/dcim/sites/", {"name": "Last", "slug": "last"})
    memory = subprocess.run(["docker", "stats", "--no-stream", "--format", "{{.MemUsage}}", main.compose("ps", "-q", "netboxx").strip()], capture_output=True, text=True).stdout.strip()
    print(f"memory in use: {memory}")
    web.yes("netbox.sqlite-wal" in main.sh("ls").split(), "while it runs there is a write-ahead log")
    started = time.time()
    main.compose("stop", "netboxx")
    took = time.time() - started
    web.yes(took < 20, f"it stops when asked: {took:.1f} s")
    web.same(main.inspect("{{.State.ExitCode}} {{.State.OOMKilled}}"), "0 false", "and ends well")
    web.same([x for x in main.compose("run", "--rm", "-T", "netboxx", "ls").split() if x.endswith(("-wal", "-shm"))], [], "no write-ahead log is left over")
    print(f"image: {int(subprocess.run(['docker', 'image', 'inspect', IMAGE, '--format', '{{.Size}}'], capture_output=True, text=True).stdout) / 1e6:.0f} MB as docker inspect counts")


def made_part(made):
    made.up()
    passwords = re.findall(r"password (\S+)", made.compose("logs", "netboxx"))
    web.same(len(passwords), 1, "a password is made up and printed")
    web.same(made.client(passwords[0] if passwords else "").page("/dcim/sites/")[0], 200, "and signs in")
    made.restart()
    web.same(len(re.findall(r"password (\S+)", made.compose("logs", "netboxx"))), 1, "it is printed once")
    again = re.findall(r"password (\S+)", made.compose("exec", "-T", "netboxx", "netboxx", "password", "netbox.sqlite", "admin"))
    web.same(made.client(again[0] if again else "").page("/dcim/sites/")[0], 200, "a new one can be had")


def moved_part(moved):
    demo = ROOT / "reference/demo.sqlite"
    if demo.exists():
        with tempfile.TemporaryDirectory() as folder:
            folder = pathlib.Path(folder)
            (folder / "old").mkdir(), (folder / "move").mkdir()
            shutil.copy(demo, folder / "old/netbox.sqlite")
            (folder / "old/netbox.sqlite.pepper").write_text("p" * 64)
            (folder / "old/netbox.sqlite.conf").write_text("time_zone = Europe/Paris\n")
            (folder / "old/netbox.sqlite.media").mkdir()
            (folder / "old/netbox.sqlite.media/marker").write_text("here")
            old_program = ROOT / "build/dev/netboxx"
            if old_program.exists():
                subprocess.run([old_program, "backup", folder / "old/netbox.sqlite", folder / "move/netbox.sqlite"], check=True, capture_output=True)
            else:
                shutil.copytree(folder / "old", folder / "move", dirs_exist_ok=True)
            with sqlite3.connect(folder / "move/netbox.sqlite") as db:
                sites = db.execute("SELECT count(*) FROM dcim_site").fetchone()[0]
            db.close()
            names = sorted(p.name for p in (folder / "move").iterdir())
            tar = subprocess.run(["tar", "-cf", "-", *names], cwd=folder / "move", capture_output=True, check=True).stdout
        moved.compose("run", "--rm", "-T", "netboxx", "tar", "-xf", "-", input=tar)
        moved.compose("run", "--rm", "-T", "-e", "NBX_ADMIN_PASSWORD", "netboxx", "netboxx", "password", "netbox.sqlite", "admin")
        moved.up()
        s = moved.client()
        web.same(s.api("GET", "/api/dcim/sites/?limit=1")[1]["count"], sites, f"moved in: all {sites} sites")
        web.same(moved.sh("cat netbox.sqlite.pepper; echo; cat netbox.sqlite.media/marker netbox.sqlite.conf").split(), ["p" * 64, "heretime_zone", "=", "Europe/Paris"], "with its pepper, uploads and settings")
        web.same(moved.sh("find . -not -user netboxx").split(), [], "all of it belongs to the server's user")
        web.yes("Europe/Paris" in s.page("/system/")[1] or "+01:00" in json.dumps(s.api("GET", "/api/dcim/sites/?limit=1")[1]), "the settings are read")
        web.same(int(moved.sh("ls backups | grep -cE '^[0-9-]+\\.sqlite$'")), 1, "a copy was made before it was first served")
    else:
        print("not tried: no reference/demo.sqlite to move in")


def ssh_part(p):
    p.up()
    over_ssh(p, p.client(), "user 10001")
    r = p.run("run", "--rm", "-T", "--user", "12345:12345", "netboxx", "ssh", "localhost", "true")
    web.yes(b"No user exists for uid 12345" in r.stderr, f"a number the image has no account for cannot use ssh, as README.md says: {r.stderr[-200:]}")


def folder_part(p):
    data, uid = pathlib.Path(p.env["NETBOXX_DATA"]), os.getuid()
    p.up()
    s = p.client()
    web.same(s.api("POST", "/api/dcim/sites/", {"name": "Kept", "slug": "kept"})[0], 201, "data in a folder: a site is added")
    web.same(p.sh("id -u").strip(), str(uid), "runs as the folder's owner")
    web.yes((data / "netbox.sqlite").stat().st_uid == uid, "the database is in the folder, and the owner's")
    web.same(subprocess.run(["docker", "volume", "ls", "-q", "--filter", f"name={p.name}_"], capture_output=True, text=True).stdout, "", "and no volume was made")
    if uid in (1000, 10001):
        over_ssh(p, s, f"user {uid}, data in a folder")
    else:
        print(f"not tried: Git over SSH as user {uid}, which the image has no account for")

    # --- Backup and restore, as README.md says ---
    p.sh("netboxx backup netbox.sqlite backups/mine.sqlite")
    web.yes((data / "backups/mine.sqlite").stat().st_size > 100000, "the backup is in the folder")
    s.api("POST", "/api/dcim/sites/", {"name": "After", "slug": "after"})
    p.compose("stop")
    p.compose("run", "--rm", "-T", "netboxx", "sh", "-ec", """old=replaced-$(date +%s); mkdir $old; mv netbox.sqlite* $old/
    for f in backups/mine.sqlite*; do cp -a "$f" "netbox.sqlite${f#backups/mine.sqlite}"; done""")
    p.up()
    names = [x["name"] for x in p.client().api("GET", "/api/dcim/sites/")[1]["results"]]
    web.same(names, ["Kept"], "restored in the folder")

    r = p.run("run", "--rm", "-T", "--user", "12345:12345", "netboxx")
    web.yes(r.returncode != 0 and b"cannot be written by user 12345" in r.stderr + r.stdout, f"a folder of another user is refused with the reason: {r.stderr[-300:]}")
    p.compose("down", "-v")
    web.yes((data / "netbox.sqlite").stat().st_size > 100000, "'down -v' leaves the folder's data")


if subprocess.run(["docker", "image", "inspect", IMAGE], capture_output=True).returncode:
    subprocess.run(["docker", "build", "-t", IMAGE, ROOT], check=True)
data = pathlib.Path(work.name) / "data"
data.mkdir(mode=0o700)
parts = {  # each with a project, port and data of its own, so they can run side by side
    "first start, settings, scripts, copies, stop": (main_part, Project("main")),
    "made-up password": (made_part, Project("made", password=None)),
    "moving a database in": (moved_part, Project("moved")),
    "Git over SSH": (ssh_part, Project("ssh")),
    "data in a folder": (folder_part, Project("folder", NETBOXX_DATA=str(data), NETBOXX_USER=f"{os.getuid()}:{os.getgid()}")),
}


def timed(name, part, project):
    began = time.time()
    try:
        part(project)
    except Exception as e:
        traceback.print_exc()
        web.yes(False, f"{name}: {e}")
    print(f"{time.time() - began:4.0f} s  {name}", flush=True)


started = time.time()
with concurrent.futures.ThreadPoolExecutor(len(parts)) as pool:
    list(pool.map(lambda x: timed(x[0], *x[1]), parts.items()))
remove()
print(f"{time.time() - started:4.0f} s  in all")
web.done()
