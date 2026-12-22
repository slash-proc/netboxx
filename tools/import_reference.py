#!/usr/bin/env python3
"""Copy the reference NetBox's PostgreSQL data into a SQLite database using our schema.

Storage formats (the C++ side relies on these):
  timestamps  YYYY-MM-DDTHH:MM:SS.ffffffZ   addresses  bytes: 4|6, address, prefix length
  arrays      JSON                          ranges     JSON [first, last], inclusive
"""
import ipaddress
import json
import pathlib
import re
import sqlite3
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
out = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / 'reference/demo.sqlite'
models = [m for m in json.loads((ROOT / 'spec/netbox.json').read_text())['models'] if not m['proxy']]
schema = (ROOT / 'generated/schema.sql').read_text()
models = [m for m in models if f'CREATE TABLE "{m["table"]}"' in schema]


def ip(v):
    i = ipaddress.ip_interface(v)
    return bytes([i.version]) + i.ip.packed + bytes([i.network.prefixlen])


def int_range(v):
    a, b = re.fullmatch(r'([\[(]-?\d+),(-?\d+[\])])', v).groups()
    return [int(a[1:]) + (a[0] == '('), int(b[:-1]) - (b[-1] == ')')]


def convert(f, v):
    if v is None:
        return None
    t = f['type']
    if t == 'DateTimeField':
        base, _, frac = v.removesuffix('+00:00').partition('.')
        return f'{base}.{frac:0<6}Z'
    if t in ('IPAddressField', 'IPNetworkField'):
        return ip(v)
    if t == 'BinaryField':
        return bytes.fromhex(v[2:])
    if t == 'DurationField':
        h, m, s = v.split(':')
        return int(h) * 3600 + int(m) * 60 + int(float(s))
    if t == 'ArrayField' and f.get('base_type') == 'IntegerRangeField':
        return json.dumps([int_range(x) for x in v])
    if t in ('JSONField', 'ArrayField', 'ChoiceSetField', 'PathField') or isinstance(v, (list, dict)):
        return json.dumps(v)
    return int(v) if isinstance(v, bool) else v


# json null in a jsonb column and SQL NULL look the same through row_to_json; both mean "no value" here.
sql = "SET timezone='UTC';\n" + ''.join(
    f"SELECT '{m['table']}' || chr(9) || row_to_json(t) FROM \"{m['table']}\" t;\n" for m in models)
dump = subprocess.run(['docker', 'compose', '-f', ROOT / 'dev/netbox-ref/compose.yaml', 'exec', '-T', 'postgres', 'psql', '-qAtX',
                       '-v', 'ON_ERROR_STOP=1', '-U', 'netbox', 'netbox'], input=sql, capture_output=True, text=True, check=True)
out.parent.mkdir(exist_ok=True)
out.unlink(missing_ok=True)
db = sqlite3.connect(out)
db.executescript(schema)
by_table = {m['table']: m for m in models}
rows = 0
for line in dump.stdout.splitlines():
    table, _, body = line.partition('\t')
    row, fields = json.loads(body), by_table[table]['fields']
    values = [convert(f, row[f['column']]) for f in fields]
    db.execute(f'INSERT INTO "{table}" ({",".join(chr(34) + f["column"] + chr(34) for f in fields)}) '
               f'VALUES ({",".join("?" * len(fields))})', values)
    rows += 1
db.commit()
bad = db.execute('PRAGMA foreign_key_check').fetchall()
print(f'{rows} rows, {len(by_table)} tables -> {out}; broken references: {len(bad)}', bad[:3])
sys.exit(bool(bad))
