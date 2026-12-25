"""tools/install.sh, tried apart from the real installation: a HOME of its own below build/, a free port and a stand-in systemctl
that starts and stops the program by process id. Not part of the test run:  python3 tests/install_move.py OLD
OLD is a folder with tools/install.sh and build/stage of the last netbox-cxx; this copy's build/stage must be made (tools/build.sh release)."""
import atexit, os, pathlib, shutil, signal, socket, sqlite3, subprocess, sys, tempfile, time

import web

ROOT = pathlib.Path(__file__).resolve().parent.parent
OLD = pathlib.Path(sys.argv[1]).resolve()

SYSTEMCTL = r'''#!/usr/bin/env python3
import os, pathlib, signal, subprocess, sys, time
run, units = pathlib.Path(os.environ["XDG_RUNTIME_DIR"]), pathlib.Path(os.environ["XDG_CONFIG_HOME"]) / "systemd/user"
verb, *name = [a for a in sys.argv[1:] if not a.startswith("--")]
name = name[0] if name else ""
with open(run / "calls", "a") as f: print(verb, name, file=f)
pid, on = run / (name + ".pid"), run / (name + ".enabled")

def alive():
    try: return pathlib.Path(f"/proc/{int(pid.read_text())}/stat").read_text().rsplit(")", 1)[1].split()[0] != "Z"
    except (OSError, ValueError): return False

def stop():
    if alive():
        os.kill(int(pid.read_text()), signal.SIGTERM)
        for _ in range(100):
            if not alive(): break
            time.sleep(0.05)
        else: sys.exit("did not stop")
    pid.unlink(missing_ok=True)

if verb == "is-active": sys.exit(0 if alive() else 3)
if verb == "is-enabled": sys.exit(0 if on.exists() else 1)
if verb == "enable": on.touch()
if verb == "disable": on.unlink(missing_ok=True)
if verb == "stop": stop()
if verb in ("start", "restart"):
    stop()
    if name != os.environ.get("BROKEN"):
        lines = (units / (name + ".service")).read_text().splitlines()
        env = dict(line[len("Environment="):].split("=", 1) for line in lines if line.startswith("Environment="))
        command = next(line for line in lines if line.startswith("ExecStart="))[len("ExecStart="):].split()
        with open(run / (name + ".log"), "a") as log:
            pid.write_text(str(subprocess.Popen(command, env={**os.environ, **env}, stdin=subprocess.DEVNULL, stdout=log, stderr=log, start_new_session=True).pid))
'''

top = pathlib.Path(tempfile.mkdtemp(prefix="install-test-", dir=ROOT / "build"))
cases = []


@atexit.register
def stop_all():  # only what the stand-in started
    while cases:
        case = cases.pop()
        for name in ("netboxx", "netbox-cxx"):
            case.systemctl("stop", name)


def source(folder, script, stage):
    """A checkout as far as install.sh sees it, whose build has been done already."""
    (folder / "tools").mkdir(parents=True)
    (folder / "build").mkdir()
    shutil.copy(script, folder / "tools/install.sh")
    (folder / "tools/build.sh").write_text("#!/bin/sh\n")
    (folder / "tools/build.sh").chmod(0o755)
    (folder / "build/stage").symlink_to(stage)


class Case:
    def __init__(self, name):
        at = top / name
        home, run, bin = at / "home", at / "run", at / "bin"
        for folder in (home, run, bin):
            folder.mkdir(parents=True)
        (bin / "systemctl").write_text(SYSTEMCTL)
        (bin / "systemctl").chmod(0o755)
        source(at / "old", OLD / "tools/install.sh", OLD / "build/stage")
        source(at / "new", ROOT / "tools/install.sh", ROOT / "build/stage")
        self.at, self.run_folder = at, run
        self.data, self.units = home / ".local/share", home / ".config/systemd/user"
        self.was, self.home = self.data / "netbox-cxx", self.data / "netboxx"
        # No session bus: even a real systemctl could not reach the user's services from here.
        self.env = {**os.environ, "HOME": str(home), "XDG_DATA_HOME": str(self.data), "XDG_CONFIG_HOME": str(home / ".config"), "XDG_RUNTIME_DIR": str(run),
                    "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent", "PATH": f"{bin}:{os.environ['PATH']}", "NBX_ADMIN_PASSWORD": web.PASSWORD}
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        assert self.port != 8080
        cases.append(self)

    def systemctl(self, *args, **env):
        return subprocess.run([self.at / "bin/systemctl", "--user", *args], env={**self.env, **env}).returncode

    def install(self, which="new", **env):
        time.sleep(1.1)  # copies are named by the second
        r = subprocess.run([self.at / which / "tools/install.sh", str(self.port)], env={**self.env, **env}, capture_output=True, text=True, timeout=120)
        self.said = r.stdout + r.stderr
        return r.returncode

    def client(self):
        return web.Client(self.port, "admin", web.PASSWORD)

    def old_installation(self):
        web.same(self.install("old"), 0, "the old version installs")
        web.same(self.client().api("POST", "/api/dcim/sites/", {"name": "Kept", "slug": "kept"})[0], 201, "a site in the old one")
        db = self.was / "data/netbox.sqlite"
        for extra in (".media", ".scripts", ".validators", ".plugins"):
            pathlib.Path(f"{db}{extra}").mkdir(exist_ok=True)
            pathlib.Path(f"{db}{extra}/mine").write_text(extra)
        pathlib.Path(f"{db}.conf").write_text(f"# a comment\nldap_ca_file = {self.was}/data/ca.pem\n")
        with sqlite3.connect(db) as c:
            c.execute("INSERT INTO core_datasource (custom_field_data, description, comments, name, type, source_url, status, enabled, ignore_rules) "
                      "VALUES ('{}', '', '', 'inside', 'local', ?, 'new', 1, '')", (f"{self.was}/data/configs",))
        c.close()

    def state(self):
        data = self.was / "data"
        return {"inode": (data / "netbox.sqlite").stat().st_ino, "pepper": (data / "netbox.sqlite.pepper").read_bytes(),
                "mine": [(data / f"netbox.sqlite{e}/mine").read_text() for e in (".media", ".scripts", ".validators", ".plugins")],
                "unit": (self.units / "netbox-cxx.service").read_text()}

    def as_before(self, before, what):
        web.same(self.state(), before, f"{what}: the old data and unit are as before")
        web.yes(not (self.home / "data").exists() and not (self.units / "netboxx.service").exists(), f"{what}: nothing of the new one is left")
        web.same((self.systemctl("is-active", "netbox-cxx"), self.systemctl("is-enabled", "netbox-cxx"), self.systemctl("is-active", "netboxx")), (0, 0, 3), f"{what}: the old service runs again")
        time.sleep(0.5)
        web.yes("Kept" in self.client().page("/dcim/sites/")[1], f"{what}: and answers with the site")


fresh = Case("fresh")
web.same(fresh.install(), 0, "a fresh install")
web.yes((fresh.home / "data/netbox.sqlite").exists() and not fresh.was.exists() and "netbox-cxx" not in (fresh.run_folder / "calls").read_text(), "fresh: nothing to do with the old name")
web.same(fresh.client().api("POST", "/api/dcim/sites/", {"name": "Kept", "slug": "kept"})[0], 201, "a site in the fresh one")
web.same(fresh.install(), 0, "a second run")
web.same(len(list((fresh.home / "backups").glob("*.sqlite"))), 1, "the update saved a copy")
web.yes("Kept" in fresh.client().page("/dcim/sites/")[1], "and kept the data")

moved = Case("move")
moved.old_installation()
before = moved.state()
web.same(moved.install(), 0, "the move")
print(moved.said)
data = moved.home / "data"
web.same((data / "netbox.sqlite").stat().st_ino, before["inode"], "the database was renamed, not copied")
web.same((data / "netbox.sqlite.pepper").read_bytes(), before["pepper"], "with its pepper")
web.same([(data / f"netbox.sqlite{e}/mine").read_text() for e in (".media", ".scripts", ".validators", ".plugins")], before["mine"], "uploads, scripts, validators and plugins too")
web.yes((data / "netbox.sqlite.conf").exists(), "and the settings")
web.yes(not moved.was.exists() and not (moved.units / "netbox-cxx.service").exists(), "the old folder and unit are gone")
web.same((moved.systemctl("is-active", "netboxx"), moved.systemctl("is-enabled", "netboxx"), moved.systemctl("is-active", "netbox-cxx"), moved.systemctl("is-enabled", "netbox-cxx")), (0, 0, 3, 1), "only the new service")
web.yes("data source 'inside' still points into" in moved.said, "a data source with a path into the old folder is named")
web.yes("line 2 (ldap_ca_file) still points into" in moved.said, "a setting too")
web.same(len(list((moved.home / "backups").glob("*.sqlite"))), 1, "the copy made before the move is with the others")
web.yes("Kept" in moved.client().page("/dcim/sites/")[1], "the site is there")
web.same(moved.install(), 0, "a second run after the move")
web.yes("moved from" not in moved.said, "is an ordinary update")
web.same(len(list((moved.home / "backups").glob("*.sqlite"))), 2, "that saved a copy")
web.yes("Kept" in moved.client().page("/dcim/sites/")[1], "and kept the data")

broken = Case("broken")
broken.old_installation()
before = broken.state()
web.yes(broken.install(BROKEN="netboxx") != 0, "a new service that does not start fails")
web.yes("the old service netbox-cxx is running again" in broken.said, "and says what happened")
broken.as_before(before, "not starting")

held = Case("held")
held.old_installation()
before = held.state()
with open(held.was / "data/netbox.sqlite", "rb"):
    web.yes(held.install() != 0, "a database that is open elsewhere is not moved")
web.yes("still open" in held.said, "and says so")
held.as_before(before, "held open")

both = Case("both")
both.old_installation()
before = both.state()
(both.home / "data").mkdir(parents=True)
(both.home / "data/netbox.sqlite").write_text("other")
calls = (both.run_folder / "calls").read_text()
web.yes(both.install() != 0 and "nothing was touched" in both.said, "both exist: it stops with the reason")
web.same((both.state(), (both.home / "data/netbox.sqlite").read_text(), (both.run_folder / "calls").read_text()), (before, "other", calls), "both exist: nothing was touched")

stop_all()
if web.failures:
    print(f"kept for a look: {top}")
else:
    shutil.rmtree(top)
web.done()
