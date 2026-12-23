#!/usr/bin/env python3
"""The other direction: what the reference NetBox exports must import into ours, and export again the same. Ours runs on an empty
database (tools/compare_import.sh makes it). The lists go in dependency order: manufacturers and platforms first, then the YAML
of device and module types, which name them. Rack types are not compared (their YAML has no component lists).
The CSV "as shown" of the original has display headers ("Name", "Rack Types"), which its own import refuses too, so the CSV lists
that the types need are fed from its REST API with the import columns. The YAML is the original's own export.
Usage: compare_import.py --port 8002"""
import argparse, csv, difflib, http.cookiejar, io, json, pathlib, re, urllib.error, urllib.parse, urllib.request

from signin import sign_in

ap = argparse.ArgumentParser()
ap.add_argument('--port', default=8002, type=int)
opts = ap.parse_args()
ROOT = pathlib.Path(__file__).resolve().parent.parent
REF, OURS = 'http://127.0.0.1:18000', f'http://127.0.0.1:{opts.port}'
env = dict(line.split('=', 1) for line in (ROOT / 'dev/netbox-ref/.env').read_text().split())
ours = sign_in(OURS)
ref = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))

# (list, import columns or None for the YAML export of the original)
STEPS = [('/dcim/manufacturers/', ['name', 'slug', 'description']),
         ('/dcim/platforms/', ['name', 'slug', 'manufacturer', 'description']),
         ('/dcim/device-types/', None),
         ('/dcim/module-types/', None)]


def ask(opener, base, path, form=None):
    data = urllib.parse.urlencode(form).encode() if form is not None else None
    try:
        with opener.open(urllib.request.Request(base + path, data, {'Referer': base + path}), timeout=120) as r:
            return r.status, r.url, r.read().decode('utf-8', 'replace')
    except urllib.error.HTTPError as e:
        return e.code, e.url, e.read().decode('utf-8', 'replace')


def login_ref():
    token = re.search(r'name="csrfmiddlewaretoken" value="([^"]+)"', ask(ref, REF, '/login/')[2])[1]
    ask(ref, REF, '/login/', {'csrfmiddlewaretoken': token, 'username': 'admin', 'password': env['ADMIN_PASSWORD'], 'next': '/'})


def docs(text):
    """The YAML documents of a list by (manufacturer, model), so one difference does not shift the others."""
    found = {}
    for t in re.split(r'(?m)^---\n', text):
        if t.strip():
            name = [re.search(rf'(?m)^{key}: (.*)$', t) for key in ('manufacturer', 'model')]
            found[tuple(m[1] if m else '' for m in name)] = t
    return found


def api_rows(path):
    """The rows of the original's REST API for a list."""
    return json.loads(ask(ref, REF, f'/api{path}?limit=1000')[2])['results']


def api_csv(path, fields):
    """The rows of the original's REST API as the import columns take them: a related object by its name."""
    def cell(value):
        if isinstance(value, dict):
            return value.get('name', '')
        return '' if value is None else value
    out = io.StringIO()
    csv.writer(out).writerows([fields] + [[cell(r.get(f)) for f in fields] for r in api_rows(path)])
    return out.getvalue()


def import_into_ours(path, text, fmt):
    """Import a list through its own import page; returns '' when taken, else the errors."""
    csrf = re.search(r'name="csrf" value="([^"]+)', ask(ours, OURS, path + 'import/')[2])[1]
    status, url, out = ask(ours, OURS, path + 'import/', {'csrf': csrf, 'data': text, 'format': fmt})
    if status == 303 or (status == 200 and '/import/' not in url):
        return ''
    found = re.findall(r'(?s)class="[^"]*(?:invalid-feedback|alert-danger|text-danger|form-errors)[^"]*"[^>]*>(.*?)</(?:div|ul|p|span)>', out)
    return f'{status} ' + ' / '.join(' '.join(re.sub(r'<[^>]+>', ' ', f).split()) for f in found if f.strip())[:400]


login_ref()
problems = 0
for path, fields in STEPS:
    if fields:  # a CSV list, checked by its names
        err = import_into_ours(path, api_csv(path, fields), 'csv')
        if err:
            problems += 1
            print(f'!! {path:30}refused by ours: {err}', flush=True)
            continue
        want = sorted(r['name'] for r in api_rows(path))
        got = sorted(row['name'] for row in csv.DictReader(io.StringIO(ask(ours, OURS, path + '?export')[2])))
        problems += got != want
        print(('!! ' if got != want else '   ') + f'{path:30}taken, {len(want)} rows, names {"DIFFER" if got != want else "the same"}', flush=True)
        continue
    theirs = ask(ref, REF, path + '?export')[2]
    err = import_into_ours(path, theirs, 'yaml')
    if err:
        problems += 1
        print(f'!! {path:30}NetBox export refused by ours: {err}', flush=True)
        continue
    a, b = docs(ask(ours, OURS, path + '?export')[2]), docs(theirs)
    differ = [k for k in sorted(set(a) | set(b)) if a.get(k) != b.get(k)]
    said = f'same YAML, {len(b)} documents' if not differ else f'YAML differs in {len(differ)} of {len(set(a) | set(b))} documents'
    for k in differ[:4]:
        said += f'\n    {k[0]} {k[1]}:\n' + '\n'.join(list(difflib.unified_diff((b.get(k) or '').splitlines(), (a.get(k) or '').splitlines(), 'NetBox', 'ours', lineterm='', n=0))[2:12])
    problems += bool(differ)
    print(('!! ' if differ else '   ') + f'{path:30}{said}', flush=True)
print(f'{problems} problems')
raise SystemExit(problems != 0)
