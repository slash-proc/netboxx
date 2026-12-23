"""Script modules through the API: upload (POST), replace (PUT, PATCH) under the same name, the rights of the page, a script that does not load
is refused and the old file stays; a script's display_url is its page, /extras/scripts/<id>/."""
import json, os, sqlite3, sys
import web
from web import same, yes, done

GOOD = '''from extras.scripts import Script


class Hello(Script):
    class Meta:
        name = "Hello"

    def run(self, data, commit):
        return "hi"
'''
OTHER = GOOD.replace('"hi"', '"hello again"')
BROKEN = "class Hello(Script:\n"


def upload(s, method, path, name, content):
    boundary = "NBXBOUNDARY"
    body = f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="{name}"\r\nContent-Type: text/x-python\r\n\r\n'.encode()
    body += content.encode() + f"\r\n--{boundary}--\r\n".encode()
    return s.ask(method, path, body=body, headers={"Content-Type": f"multipart/form-data; boundary={boundary}"})


def read(path):
    with open(path) as f:
        return f.read()


def post(s, path, fields, name=None, content=""):
    boundary = "NBXBOUNDARY"
    body = b""
    for key, value in fields.items():
        body += f'--{boundary}\r\nContent-Disposition: form-data; name="{key}"\r\n\r\n{value}\r\n'.encode()
    if name is not None:
        body += f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="{name}"\r\nContent-Type: text/x-python\r\n\r\n'.encode() + content.encode() + b"\r\n"
    body += f"--{boundary}--\r\n".encode()
    return s.ask("POST", path, body=body, headers={"Content-Type": f"multipart/form-data; boundary={boundary}"})


FORM = {"Content-Type": "application/x-www-form-urlencoded"}


with web.Site(sys.argv[1], conf="scripts = on\n") as s:
    DB, FOLDER = s.db, s.db + ".scripts"
    UP = "/api/extras/scripts/upload/"

    # upload: 201 with the module's fields, and its file is in the scripts folder
    status, text = upload(s, "POST", UP, "hello.py", GOOD)
    made = json.loads(text)
    same(status, 201, "an upload is created")
    same(sorted(made), ["created", "display", "file_path", "id", "last_updated"], "the module has the fields of the original")
    same((made["display"], made["file_path"]), ("hello.py", "hello.py"), "the module is named by its file")
    same(read(FOLDER + "/hello.py"), GOOD, "the file is stored as sent")
    mid = made["id"]

    # the script's display_url is its page
    script = s.api("GET", "/api/extras/scripts/hello.Hello/")[1]
    same(script["display_url"], f"http://127.0.0.1:{s.port}/extras/scripts/{script['id']}/", "display_url is the script's page")

    # the same name, a broken script, and no file are refused; the file stays as it was
    status, text = upload(s, "POST", UP, "hello.py", OTHER)
    same(status, 400, "a name in use is refused")
    same(json.loads(text), {"non_field_errors": ["A script module with this file name already exists."]}, "with the original's message")
    status, text = upload(s, "POST", UP, "broken.py", BROKEN)
    same(status, 400, "a script that does not load is refused")
    yes(text.startswith('{"non_field_errors":["Error loading script: '), "with the reason")
    yes(not os.path.exists(FOLDER + "/broken.py"), "and no file is left")
    same(read(FOLDER + "/hello.py"), GOOD, "the old file stays")
    status, text = s.ask("POST", UP, body=b"{}", headers={"Content-Type": "application/json"})
    same(json.loads(text), {"file": ["This field is required."]}, "no file is refused with the original's message")

    # GET is not allowed on the upload route; PUT is not allowed without an id
    same(s.api("GET", UP)[0], 405, "GET on the upload route is 405")
    same(s.api("PUT", UP)[0], 405, "PUT without an id is 405")

    # replace: under the same name by file name or by id; another name is refused; a broken script leaves the old one
    status, _ = upload(s, "PUT", UP + "hello.py/", "hello.py", OTHER)
    same(status, 200, "a replace by file name is 200")
    same(read(FOLDER + "/hello.py"), OTHER, "the content is replaced")
    status, _ = upload(s, "PATCH", UP + f"{mid}/", "hello.py", GOOD)
    same(status, 200, "a patch by id is 200")
    same(read(FOLDER + "/hello.py"), GOOD, "the content is replaced by id")
    status, text = upload(s, "PUT", UP + "hello.py/", "other.py", GOOD)
    same(status, 400, "another file name is refused")
    same(json.loads(text), {"file": ["The uploaded file name must match the existing file path (hello.py)."]}, "with the original's message")
    status, _ = upload(s, "PUT", UP + "hello.py/", "hello.py", BROKEN)
    same(status, 400, "a replace that does not load is refused")
    same(read(FOLDER + "/hello.py"), GOOD, "and the old content stays")
    same(upload(s, "PUT", UP + "99999/", "hello.py", GOOD)[0], 404, "an unknown module is 404")

    # the rights of the page: add on the module and on the file; change for a replace; and a token that may not write
    viewer = s.user("viewer", [("view", ["extras.scriptmodule", "core.managedfile"])])
    same(upload(viewer, "POST", UP, "nope.py", GOOD)[0], 403, "without add a POST is 403")
    same(upload(viewer, "PUT", UP + "hello.py/", "hello.py", OTHER)[0], 403, "without change a PUT is 403")
    adder = s.user("adder", [("add", ["extras.scriptmodule"])])
    same(upload(adder, "POST", UP, "nope.py", GOOD)[0], 403, "add on the module alone is not enough")
    same(os.path.exists(FOLDER + "/nope.py"), False, "and nothing is stored")
    editor = s.user("editor", [("add", ["extras.scriptmodule", "core.managedfile"]), ("change", ["extras.scriptmodule", "core.managedfile"])])
    same(upload(editor, "POST", UP, "mine.py", GOOD)[0], 201, "with add on both it is created")
    same(upload(editor, "PUT", UP + "mine.py/", "mine.py", OTHER)[0], 200, "and replaced with change on both")

    # the pages: the list's delete leads to a confirmation that names the scripts; the delete removes the file; no page is a raw 404 when the file is there
    upload(s, "POST", UP, "gone.py", GOOD.replace("Hello", "Gone"))
    gone = json.loads(upload(s, "POST", UP, "gone2.py", GOOD.replace("Hello", "Bye"))[1])["id"]
    yes(f"/extras/script-modules/{gone}/delete/" in s.ask("GET", "/extras/scripts/")[1], "the list's delete leads to the module's page")
    status, text = s.ask("GET", f"/extras/script-modules/{gone}/delete/")
    same(status, 200, "the confirmation is shown")
    yes("Bye" in text and "gone2.py" in text, "and names the script and the file")
    same(viewer.ask("GET", f"/extras/script-modules/{gone}/delete/")[0], 403, "without delete the confirmation is 403")
    same(viewer.ask("POST", f"/extras/script-modules/{gone}/delete/", body=b"csrf=x", headers={"Content-Type": "application/x-www-form-urlencoded"})[0], 403, "and the delete is 403")
    same(os.path.exists(FOLDER + "/gone2.py"), True, "the file stays")
    s.ask("POST", f"/extras/script-modules/{gone}/delete/", body=b"delete=1", headers={"Content-Type": "application/x-www-form-urlencoded"})
    same(os.path.exists(FOLDER + "/gone2.py"), False, "the delete removes the file")
    same(s.ask("GET", f"/extras/script-modules/{gone}/delete/")[0], 404, "and its page is 404 when there is no module")
    same(s.ask("GET", f"/extras/script-modules/{mid}/jobs/")[0], 200, "the jobs page of a module is shown")
    same(viewer.ask("GET", f"/extras/script-modules/{mid}/sync/")[0], 403, "sync needs change")
    same(s.ask("GET", f"/extras/script-modules/{mid}/sync/")[0], 200, "the sync page is shown")
    status, text = upload(s, "POST", f"/extras/script-modules/{mid}/edit/", "other.py", OTHER)
    yes("must match the existing file path (hello.py)" in text, "an edit with another name is refused on the page")
    upload(s, "POST", f"/extras/script-modules/{mid}/edit/", "hello.py", OTHER)
    same(read(FOLDER + "/hello.py"), OTHER, "an edit on the page replaces the file")

    # a data source: a module takes the content of one of its files; a sync of the source brings the automatic ones along, a sync of the module the others
    import pathlib, tempfile, time
    ADD = "/extras/scripts/add/"
    GOOD3 = GOOD.replace('"hi"', '"v3"')

    def module_row(name):
        return sqlite3.connect(DB).execute("SELECT id, data_file_id, auto_sync_enabled FROM core_managedfile WHERE file_path = ?", (name,)).fetchone()

    with tempfile.TemporaryDirectory() as folder:
        top = pathlib.Path(folder)
        for name in ("src.py", "manual.py", "second.py"):
            (top / name).write_text(GOOD)
        source = s.add("/api/core/data-sources/", {"name": "scripts", "type": "local", "source_url": "file://" + folder})

        def sync_source():
            s.api("POST", f"/api/core/data-sources/{source}/sync/")
            for _ in range(150):
                if s.api("GET", f"/api/core/data-sources/{source}/")[1]["status"]["value"] not in ("queued", "syncing"): break
                time.sleep(0.1)

        sync_source()
        files = {f["path"]: f["id"] for f in s.api("GET", f"/api/core/data-files/?source_id={source}")[1]["results"]}

        # the sentences of the form: neither, both, and a data file the person may not see
        yes("Choose a file." in post(s, ADD, {}, name="")[1], "neither an upload nor a data file is refused on the form")
        yes("not both" in post(s, ADD, {"var_data_source": source, "var_data_file": files["src.py"]}, name="x.py", content=GOOD)[1], "both are refused on the form")
        seer = s.user("seer", [("add", ["extras.scriptmodule", "core.managedfile"]), ("view", ["core.datasource"])])
        yes("Choose a file in the data source." in post(seer, ADD, {"var_data_source": source, "var_data_file": files["src.py"]}, name="")[1], "a data file the person may not see is refused")
        same(os.path.exists(FOLDER + "/src.py"), False, "and nothing is stored")

        # added from the source, it runs; linked to the file, with automatic sync or without
        post(s, ADD, {"var_data_source": source, "var_data_file": files["src.py"], "auto_sync": "1"}, name="")
        same(read(FOLDER + "/src.py"), GOOD, "a file of the source is added as the module")
        same(s.api("GET", "/api/extras/scripts/src.Hello/")[0], 200, "and its script is there")
        same(module_row("src.py")[1:], (files["src.py"], 1), "it is linked to that file, with automatic sync")
        post(s, ADD, {"var_data_source": source, "var_data_file": files["manual.py"]}, name="")
        same(module_row("manual.py")[1:], (files["manual.py"], 0), "another is linked without automatic sync")
        post(s, ADD, {"var_data_source": source, "var_data_file": files["second.py"], "auto_sync": "1"}, name="")

        # changed in the source: the automatic ones follow the sync of the source, the others the sync of the module
        for name in ("src.py", "second.py", "manual.py"):
            (top / name).write_text(OTHER)
        sync_source()
        same(read(FOLDER + "/src.py"), OTHER, "a change in the source comes by its sync, automatically")
        same(read(FOLDER + "/second.py"), OTHER, "the other automatic one too")
        same(read(FOLDER + "/manual.py"), GOOD, "without automatic sync the module keeps its content")
        s.ask("POST", f"/extras/script-modules/{module_row('manual.py')[0]}/sync/", body=b"sync=1", headers=FORM)
        same(read(FOLDER + "/manual.py"), OTHER, "a sync of the module takes the new content")

        # a broken new version keeps the old file; the other objects are synchronised all the same
        (top / "src.py").write_text(BROKEN), (top / "second.py").write_text(GOOD3)
        sync_source()
        same(read(FOLDER + "/src.py"), OTHER, "a broken new version keeps the old file")
        same(read(FOLDER + "/second.py"), GOOD3, "and the other objects are synchronised all the same")

        # a data file that is gone leaves the script as it is
        (top / "second.py").unlink()
        sync_source()
        same(read(FOLDER + "/second.py"), GOOD3, "a data file that is gone leaves the script as it is")

        # deleting the module removes its automatic sync; an upload over a synced file ends the link
        src_id = module_row("src.py")[0]
        s.ask("POST", f"/extras/script-modules/{src_id}/delete/", body=b"delete=1", headers=FORM)
        same(sqlite3.connect(DB).execute("SELECT count(*) FROM core_autosyncrecord WHERE object_id = ? AND datafile_id = ?", (src_id, files["src.py"])).fetchone()[0], 0, "deleting the module removes its automatic sync")
        post(s, f"/extras/script-modules/{module_row('manual.py')[0]}/edit/", {}, name="manual.py", content=GOOD)
        same(module_row("manual.py")[1:], (None, 0), "an upload over a synced file ends the link")

with web.Site(sys.argv[1]) as off:
    status, text = upload(off, "POST", UP, "off.py", GOOD)
    same(status, 403, "with scripts off the upload is 403")
    yes("Custom scripts are off" in text, "with the usual sentence")
    yes(not os.path.exists(off.db + ".scripts/off.py"), "and nothing is stored")

    # A linked script is left alone by a sync of its data source while scripts are off: no Python starts to read it.
    with tempfile.TemporaryDirectory() as folder:
        open(folder + "/linked.py", "w").write(GOOD)
        source = off.add("/api/core/data-sources/", {"name": "src", "type": "local", "source_url": "file://" + folder})

        def sync():
            off.api("POST", f"/api/core/data-sources/{source}/sync/")
            for _ in range(150):
                if off.api("GET", f"/api/core/data-sources/{source}/")[1]["status"]["value"] not in ("queued", "syncing"): break
                time.sleep(0.1)
        sync()
        file = off.api("GET", f"/api/core/data-files/?source_id={source}")[1]["results"][0]["id"]
        os.makedirs(off.db + ".scripts", exist_ok=True)
        open(off.db + ".scripts/linked.py", "w").write("# old\n")
        db = sqlite3.connect(off.db)
        module = db.execute("INSERT INTO core_managedfile (created, file_root, file_path, data_path, data_source_id, data_file_id, auto_sync_enabled) VALUES ('2026-01-01T00:00:00Z', 'scripts', 'linked.py', 'linked.py', ?, ?, 1)", (source, file)).lastrowid
        db.execute("INSERT INTO core_autosyncrecord (datafile_id, object_type_id, object_id) SELECT ?, id, ? FROM django_content_type WHERE app_label = 'core' AND model = 'managedfile'", (file, module))
        db.commit()
        open(folder + "/linked.py", "a").write("\n# new\n")
        sync()
        same(off.api("GET", f"/api/core/data-sources/{source}/")[1]["status"]["value"], "completed", "the source is synchronised")
        same(open(off.db + ".scripts/linked.py").read(), "# old\n", "with scripts off the linked script stays as it is")

done()
