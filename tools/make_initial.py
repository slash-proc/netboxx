#!/usr/bin/env python3
"""Write spec/initial.json: the rows a new NetBox starts with (object types and module type profiles)."""
import json
import pathlib
import sqlite3

ROOT = pathlib.Path(__file__).resolve().parent.parent
db = sqlite3.connect(f'file:{ROOT}/reference/demo.sqlite?mode=ro', uri=True)
types = [{'id': i, 'app_label': a, 'model': m, 'public': p, 'features': f} for i, a, m, p, f in db.execute(
    'SELECT t.id, app_label, model, public, features FROM django_content_type t LEFT JOIN core_objecttype ON contenttype_ptr_id = t.id ORDER BY 1')]
profiles = [json.loads(p.read_text()) for p in sorted((ROOT.parent / 'netbox/netbox/dcim/migrations/initial_data/module_type_profiles').glob('*.json'))]
(ROOT / 'spec/initial.json').write_text(json.dumps({'types': types, 'module_type_profiles': profiles}, indent=1) + '\n')
print(len(types), 'types,', len(profiles), 'profiles')
