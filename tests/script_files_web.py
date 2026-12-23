"""FileVar: the form uploads a file that the script gets with its name, size and read(); a file over 1 MB is refused beside the field
and starts no run; the API takes no file; the stored run keeps no file once it has run."""
import sqlite3, sys, time
import web
from web import same, yes, done

FILES = '''from extras.scripts import Script, FileVar


class Upload(Script):
    class Meta:
        name = "Upload"

    doc = FileVar()

    def run(self, data, commit):
        self.log_info(f"{data['doc'].name} {data['doc'].size} {len(data['doc'].read())}")
        return "done"
'''

PAGE = "/extras/scripts/files.Upload/"


def upload(s, name, content):
    boundary = "NBXBOUNDARY"
    head = f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="{name}"\r\nContent-Type: text/x-python\r\n\r\n'
    body = head.encode() + content.encode() + f"\r\n--{boundary}--\r\n".encode()
    return s.ask("POST", "/extras/scripts/add/", body=body, headers={"Content-Type": f"multipart/form-data; boundary={boundary}"})


def run_form(client, fields, name, content):
    boundary = "NBXBOUNDARY"
    body = "".join(f'--{boundary}\r\nContent-Disposition: form-data; name="{k}"\r\n\r\n{v}\r\n' for k, v in fields.items()).encode()
    body += f'--{boundary}\r\nContent-Disposition: form-data; name="var_doc"; filename="{name}"\r\nContent-Type: application/octet-stream\r\n\r\n'.encode()
    body += content + f"\r\n--{boundary}--\r\n".encode()
    return client.ask("POST", PAGE, body=body, headers={"Content-Type": f"multipart/form-data; boundary={boundary}"})


def rows(db, sql, args=()):
    con = sqlite3.connect(db, timeout=5)
    try:
        return con.execute(sql, args).fetchall()
    finally:
        con.close()


def wait_for(db, sql, args, ok, seconds=30):
    end = time.time() + seconds
    got = rows(db, sql, args)
    while not ok(got) and time.time() < end:
        time.sleep(0.2)
        got = rows(db, sql, args)
    return got


with web.Site(sys.argv[1], conf="scripts = on\n") as s:
    DB = s.db
    upload(s, "files.py", FILES)
    sid = s.api("GET", "/api/extras/scripts/files.Upload/")[1]["id"]
    runs = lambda: rows(DB, "SELECT count(*) FROM core_job WHERE object_id = ?", (sid,))[0][0]

    # one right file: the script gets its name, size and bytes, and the stored run keeps no file afterwards
    run_form(s, {"commit": "on"}, "note.txt", b"x" * 1000)
    ran = rows(DB, "SELECT max(id) FROM core_job WHERE object_id = ?", (sid,))[0][0]
    same(wait_for(DB, "SELECT status FROM core_job WHERE id = ?", (ran,), lambda g: g and g[0][0] in ("completed", "errored", "failed"))[0][0],
         "completed", "a file of 1000 bytes runs")
    yes("note.txt 1000 1000" in s.ask("GET", f"/extras/scripts/results/{ran}/")[1], "the script reads the file's name, size and bytes")
    same(rows(DB, "SELECT count(*) FROM core_job WHERE id = ? AND data LIKE '%content%'", (ran,))[0][0], 0, "the file is taken out of the stored run")

    # a file over 1 MB is refused beside the field and starts no run
    before = runs()
    status, text = run_form(s, {"commit": "on"}, "big.bin", b"x" * (1024 * 1024 + 1))
    yes("The file is larger than 1 MB." in text, "a file over 1 MB is refused with its message")
    same(runs(), before, "a refused file starts no run")

    # the API takes no file
    status, _ = s.api("POST", "/api/extras/scripts/files.Upload/", {"data": {"doc": "aGk="}, "commit": True})
    same(status, 400, "the API refuses a file in the data")
    same(runs(), before, "a refused API post starts no run")

done()
