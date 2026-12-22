"""Load generated/schema.sql into SQLite and check the constraints SQLite cannot express directly."""
import pathlib
import sqlite3
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parent.parent
db = sqlite3.connect(':memory:', isolation_level=None)
db.executescript((root / 'generated/schema.sql').read_text())
db.execute('PRAGMA foreign_key_check')  # errors if a reference names a missing table or column


def insert(table, **values):
    """Insert a row, filling other required columns with unique placeholders."""
    n = db.execute(f'SELECT count(*) FROM "{table}"').fetchone()[0] + 1
    for _, col, ctype, notnull, _, pk in db.execute(f'PRAGMA table_info("{table}")').fetchall():
        if notnull and not pk and col not in values:
            values[col] = n if ctype in ('INTEGER', 'NUMERIC') else f'{col}{n}'
    cols = ', '.join(f'"{c}"' for c in values)
    db.execute(f'INSERT INTO "{table}" ({cols}) VALUES ({", ".join("?" * len(values))})', list(values.values()))


def rejects(table, **values):
    try:
        insert(table, **values)
    except sqlite3.IntegrityError:
        return
    sys.exit(f'{table} accepted {values}')


insert('dcim_region', name='EU', slug='eu')
rejects('dcim_region', name='EU', slug='eu2')            # two top-level regions, same name
insert('dcim_region', name='EU', slug='eu', parent_id=1)  # same name under a parent is fine

insert('core_configrevision', active=1)
insert('core_configrevision', active=0)
insert('core_configrevision', active=0)
rejects('core_configrevision', active=1)                 # only one active revision

insert('dcim_device', name='sw1', site_id=1)
rejects('dcim_device', name='SW1', site_id=1)            # case-insensitive, no tenant
insert('dcim_device', name='sw1', site_id=2)
insert('dcim_device', name=None, site_id=1)
insert('dcim_device', name=None, site_id=1)              # unnamed devices may repeat

rejects('users_token', version=1, plaintext=None)
insert('users_token', version=1, plaintext='x' * 40)

db.execute('PRAGMA foreign_keys = ON')
rejects('dcim_region', name='Lost', slug='lost', parent_id=999)

with tempfile.TemporaryDirectory() as tmp:
    subprocess.run([sys.executable, root / 'tools/generate.py', tmp], check=True, stdout=subprocess.DEVNULL)
    names = {p.name for p in pathlib.Path(tmp).iterdir()} | {p.name for p in (root / 'generated').iterdir()}
    for name in names:
        a, b = pathlib.Path(tmp, name), root / 'generated' / name
        if not (a.exists() and b.exists() and a.read_bytes() == b.read_bytes()):
            sys.exit(f'generated/{name} is stale; run tools/generate.py')
print(db.execute("SELECT count(*) FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%'").fetchone()[0],
      'tables ok')
