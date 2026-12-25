"""backup copies everything that belongs to a database, while the server runs, and the copy is a working database.

Usage: backup_web.py BINARY (run by the test runner)"""
import os, subprocess, sys
import web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    s.add("/api/dcim/sites/", {"name": "Oslo", "slug": "oslo"})
    kept = {".media/image-attachments/a.png": "picture", ".scripts/hello.py": "# script", ".validators/shop.py": "# validator", ".plugins/shop/plugin.yaml": "name: shop", ".conf": "listen = 127.0.0.1\n"}
    for name, text in kept.items():
        os.makedirs(os.path.dirname(s.db + name), exist_ok=True)
        open(s.db + name, "w").write(text)
    to = s.folder.name + "/copy.sqlite"
    run = lambda *args: subprocess.run([sys.argv[1], *args], capture_output=True, text=True, timeout=60)
    same(run("backup", s.db, to).returncode, 0, "the backup is made while the server runs")
    for name, text in kept.items(): same(open(to + name).read(), text, f"{name} is in it")
    same(open(to + ".pepper", "rb").read(), open(s.db + ".pepper", "rb").read(), "and the key")
    yes(run("backup", s.db, to).returncode != 0, "an existing copy is not overwritten")
    import sqlite3
    copy = sqlite3.connect(to)
    same((copy.execute("PRAGMA integrity_check").fetchone()[0], copy.execute("SELECT name FROM dcim_site").fetchall()), ("ok", [("Oslo",)]), "the copy is whole and has the data")
web.done()
