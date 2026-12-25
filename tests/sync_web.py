"""Data sources and the objects that follow their files, over HTTP."""
import base64, os, pathlib, sqlite3, subprocess, sys, tempfile, threading, time, http.server, web
from web import same, yes

with tempfile.TemporaryDirectory() as folder, web.Site(sys.argv[1]) as s:
    top = pathlib.Path(folder, "files")
    (top / "sub/.hidden").mkdir(parents=True), (top / ".git").mkdir()
    (top / "base.yaml").write_text("ntp: [10.0.0.1]\non: yes\n")
    (top / "sub/router.j2").write_text("hostname {{ device.name }}\n{% include 'sub/common.j2' %}")
    (top / "sub/common.j2").write_text("banner {{ x|default('none') }}")
    for hidden in (".env", ".git/config", "skip.log", "sub/also.log"):
        (top / hidden).write_text("no")
    (top / "picture.bin").write_bytes(b"\xff\x00\xfe")
    pathlib.Path(folder, "outside.txt").write_text("outside")
    os.symlink(folder + "/outside.txt", top / "leak.txt"), os.symlink(s.db + ".pepper", top / "pepper"), os.symlink(folder, top / "up")

    post = lambda **d: s.api("POST", "/api/core/data-sources/", d)
    same(post(name="x", type="amazon-s3", source_url="https://a/b")[0], 400, "S3 needs its keys (sync_s3_web.py has the rest)")
    same(post(name="x", type="local", source_url="https://a/b")[0], 400, "a local source needs a path")
    same(post(name="x", type="local", source_url="relative")[0], 400, "a complete one")
    for bad in ("ext::sh -c id", "--upload-pack=id", "ftp://x/y"):
        same(post(name="x", type="git", source_url=bad)[0], 400, f"git does not get {bad}")
    same(post(name="x", type="git", source_url="https://a/b", parameters={"what": "x"})[0], 400, "unknown parameters")

    def settle(id):
        for _ in range(150):
            got = s.api("GET", f"/api/core/data-sources/{id}/")[1]
            if got["status"]["value"] not in ("queued", "syncing"):
                return got
            time.sleep(0.1)
        return got
    source = s.add("/api/core/data-sources/", {"name": "files", "type": "local", "source_url": "file://" + str(top), "ignore_rules": "*.log"})
    same(settle(source)["status"]["value"], "new", "nothing happens by itself")
    same(s.api("POST", f"/api/core/data-sources/{source}/sync/")[0], 200, "sync")
    got = settle(source)
    same((got["status"]["value"], got["file_count"]), ("completed", 4), "done")
    files = {f["path"]: f["id"] for f in s.api("GET", "/api/core/data-files/")[1]["results"]}
    same(sorted(files), ["base.yaml", "picture.bin", "sub/common.j2", "sub/router.j2"], "the files; none hidden, ignored or outside")
    status, text = s.page(f"/core/data-files/{files['sub/common.j2']}/")
    yes(status == 200 and "banner {{ x|default(" in text.replace("&#39;", "'"), "a file's page shows it")
    yes("<h1" in s.page(f"/core/data-sources/{source}/")[1] and "/sync/" in s.page(f"/core/data-sources/{source}/")[1], "the source's page has a button")
    same(s.post(f"/core/data-sources/{source}/sync/")[0], 303, "which works")
    same(settle(source)["status"]["value"], "completed", "too")

    # Objects that follow files
    ctx = s.add("/api/extras/config-contexts/", {"name": "base", "data": {}, "data_file": files["base.yaml"]})
    same(s.api("GET", f"/api/extras/config-contexts/{ctx}/")[1]["data"], {"ntp": ["10.0.0.1"], "true": True}, "a context takes its file's YAML")
    tpl = s.add("/api/extras/config-templates/", {"name": "router", "data_file": files["sub/router.j2"], "auto_sync_enabled": True})
    got = s.api("GET", f"/api/extras/config-templates/{tpl}/")[1]
    same((got["template_code"][:8], got["data_path"], got["data_source"]["name"], got["auto_sync_enabled"]), ("hostname", "sub/router.j2", "files", True), "a template takes its text")
    same(s.api("POST", f"/api/extras/config-templates/{tpl}/render/", {"device": {"name": "a"}, "x": 5})[1].get("content"), "hostname a\nbanner 5", "and includes the files next to it")
    same(s.api("POST", "/api/extras/config-templates/", {"name": "bin", "data_file": files["picture.bin"]})[0], 400, "not from pictures")
    same(s.api("POST", "/api/extras/config-contexts/", {"name": "t", "data": {}, "data_file": files["sub/common.j2"]})[0], 400, "nor a context from something else")

    (top / "sub/router.j2").write_text("new {{ device.name }}"), (top / "base.yaml").write_text('{"a": 1}'), (top / "sub/common.j2").unlink()
    s.api("POST", f"/api/core/data-sources/{source}/sync/"), settle(source)
    same(s.api("GET", f"/api/extras/config-templates/{tpl}/")[1]["template_code"], "new {{ device.name }}", "follows by itself when told to")
    yes("ntp" in s.api("GET", f"/api/extras/config-contexts/{ctx}/")[1]["data"], "and not otherwise")
    same(s.api("POST", f"/api/extras/config-contexts/{ctx}/sync/")[1]["data"], {"a": 1}, "but when asked")
    same(s.api("GET", "/api/core/data-files/?path=sub/common.j2")[1]["count"], 0, "a removed file is gone")
    same(s.api("DELETE", f"/api/core/data-sources/{source}/")[0], 409, "a source in use stays")

    # Git, with a password
    env = {**os.environ, "GIT_CONFIG_GLOBAL": "/dev/null", **{f"GIT_{a}_{b}": "t@example.org" for a in ("AUTHOR", "COMMITTER") for b in ("NAME", "EMAIL")}}
    repo = pathlib.Path(folder, "repo")
    git = lambda *a: subprocess.run(["git", "-C", str(repo), *a], check=True, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    repo.mkdir(), git("init", "-b", "main"), (repo / "a.txt").write_text("A"), os.symlink("/etc/passwd", repo / "passwd"), git("add", "."), git("commit", "-m", "1")
    git("checkout", "-b", "other"), (repo / "b.txt").write_text("B"), git("add", "."), git("commit", "-m", "2"), git("update-server-info")
    seen = []

    class Web(http.server.SimpleHTTPRequestHandler):
        def __init__(self, *a):
            super().__init__(*a, directory=folder)

        def do_GET(self):
            seen.append(self.headers.get("Authorization"))
            if seen[-1] != "Basic " + base64.b64encode(b"me:s3cret-word").decode():
                self.send_response(401), self.send_header("WWW-Authenticate", 'Basic realm="x"'), self.send_header("Content-Length", "0"), self.end_headers()
            else:
                super().do_GET()

        def log_message(self, *a):
            pass
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Web)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    plain = s.add("/api/core/data-sources/", {"name": "git", "type": "git", "source_url": str(repo), "parameters": {"branch": "main"}})
    s.api("POST", f"/api/core/data-sources/{plain}/sync/")
    same(settle(plain)["status"]["value"], "completed", "a repository")
    same([f["path"] for f in s.api("GET", f"/api/core/data-files/?source_id={plain}")[1]["results"]], ["a.txt"], "its branch, without links that lead out")
    far = s.add("/api/core/data-sources/", {"name": "web", "type": "git", "source_url": f"http://127.0.0.1:{server.server_port}/repo/.git", "parameters": {"username": "me", "password": "wrong-word"}})
    s.api("POST", f"/api/core/data-sources/{far}/sync/")
    same(settle(far)["status"]["value"], "failed", "a wrong password")
    status, text = s.page(f"/core/data-sources/{far}/")
    yes("Fetching remote data failed" in text, "says why")
    s.api("PATCH", f"/api/core/data-sources/{far}/", {"parameters": {"username": "me", "password": "s3cret-word"}})
    s.api("POST", f"/api/core/data-sources/{far}/sync/"), settle(far)
    yes("Basic " + base64.b64encode(b"me:s3cret-word").decode() in seen, "the password is sent")
    entries = [c["id"] for c in s.api("GET", "/api/core/object-changes/?limit=200")[1]["results"]]
    log = "".join(s.ask("GET", f"/api/core/object-changes/{i}/")[1] + s.page(f"/core/changelog/{i}/")[1] for i in entries)
    yes(log.count("***CHANGED***") > 1 and "********" in log, "changes of it are marked in the change log")
    yes("s3cret-word" not in log and "wrong-word" not in log, "but the password is not kept there")
    server.shutdown()

    # Permissions
    bob = s.user("bob", [("view", ["core.datasource", "extras.configtemplate"])])
    same((bob.api("POST", f"/api/core/data-sources/{plain}/sync/")[0], bob.post(f"/core/data-sources/{plain}/sync/")[0], bob.api("POST", f"/api/extras/config-templates/{tpl}/sync/")[0]), (403, 403, 403), "only with permission")
    yes("/sync/" not in bob.page(f"/core/data-sources/{plain}/")[1], "and no button")
    yes("s3cret-word" not in s.page(f"/core/data-sources/{far}/")[1], "the page does not show the password")
    # A schedule
    timed = s.add("/api/core/data-sources/", {"name": "timed", "type": "local", "source_url": str(top), "sync_interval": 60})
    same(settle(timed)["status"]["value"], "completed", "a schedule begins at once")
    jobs = [j["status"]["value"] for j in s.api("GET", "/api/core/jobs/?limit=200")[1]["results"] if j["object_id"] == timed]
    same(sorted(jobs), ["completed", "scheduled"], "and the next is planned")
    same(s.api("DELETE", f"/api/core/data-sources/{timed}/")[0], 204, "deleted with its files")

    # A database error while the job is claimed, or while its result is recorded, passes: the background thread tries again
    s.expected_log = [r"^data sources: .*test: "]
    def refuse(name, status):  # a trigger that refuses this step of a job; without a status it goes again
        with sqlite3.connect(s.db, timeout=10) as con:
            con.execute(f"CREATE TRIGGER {name} BEFORE UPDATE OF status ON core_job WHEN NEW.status = '{status}' BEGIN SELECT RAISE(ABORT, 'test: {name}'); END"
                        if status else f"DROP TRIGGER {name}")
        con.close()
    def jobs():
        with sqlite3.connect(s.db, timeout=10) as con:
            got = con.execute("SELECT status, error FROM core_job WHERE object_id = ? AND object_type_id = (SELECT id FROM django_content_type WHERE app_label = 'core' AND model = 'datasource') ORDER BY id", (plain,)).fetchall()
        con.close()
        return got
    def closed():  # the source says "completed" a moment before the job's result is recorded
        for _ in range(100):
            if jobs()[-1][0] not in ("pending", "running"):
                break
            time.sleep(0.1)
        return jobs()[-1]
    refuse("no_claim", "running")
    s.api("POST", f"/api/core/data-sources/{plain}/sync/")
    time.sleep(1.5)
    same(jobs()[-1][0], "pending", "a job that cannot be claimed waits")
    refuse("no_claim", None)
    same(closed(), ("completed", ""), "and runs once it can")
    refuse("no_result", "completed")
    s.api("POST", f"/api/core/data-sources/{plain}/sync/")
    same(closed(), ("errored", "Interrupted before its result could be recorded."), "a result that cannot be recorded: the job is closed and says so")
    same(settle(plain)["status"]["value"], "failed", "and so does its source")
    refuse("no_result", None)
    s.api("POST", f"/api/core/data-sources/{plain}/sync/")
    same(closed(), ("completed", ""), "the worker goes on with the next job")
web.done()
