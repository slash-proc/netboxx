#!/usr/bin/env python3
"""Row order against the reference NetBox: the ids of the first 50 rows of every list, from the API and from the page.

The reference is only read (GET, one request at a time, answers cached in reference/order/). Ours is signed in with NBX_ADMIN_PASSWORD.
Usage: compare_order.py --port PORT   (our server on a copy of reference/demo.sqlite)
Prints only the types that differ: the first differing row, ours and the reference's ids there; then the totals.
Exit status 1 if anything differs."""
import argparse, http.cookiejar, json, pathlib, re, sys, urllib.error, urllib.parse, urllib.request

from signin import sign_in

ap = argparse.ArgumentParser()
ap.add_argument('--port', default=8001, type=int)
opts = ap.parse_args()
ROOT = pathlib.Path(__file__).resolve().parent.parent
REF, OURS = 'http://127.0.0.1:18000', f'http://127.0.0.1:{opts.port}'
CACHE = ROOT / 'reference' / 'order'
models = json.load(open(ROOT / 'spec' / 'connections.json'))['models']


def ref_login():
    env = dict(line.split('=', 1) for line in (ROOT / 'dev' / 'netbox-ref' / '.env').read_text().split())
    opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))
    text = opener.open(REF + '/login/', timeout=120).read().decode('utf-8', 'replace')
    token = re.search(r'name="csrfmiddlewaretoken" value="([^"]+)"', text)[1]
    data = urllib.parse.urlencode({'csrfmiddlewaretoken': token, 'username': 'admin', 'password': env['ADMIN_PASSWORD'], 'next': '/'}).encode()
    opener.open(urllib.request.Request(REF + '/login/', data, {'Referer': REF + '/login/'}), timeout=120).read()
    return opener


def get(opener, base, path, kind):
    headers = {'Accept': 'application/json'} if kind == 'api' else {}
    try:
        with opener.open(urllib.request.Request(base + path, headers=headers), timeout=120) as r:
            return r.status, r.read().decode('utf-8', 'replace')
    except urllib.error.HTTPError as e:
        return e.code, ''


def ids_of(kind, text, list_path):
    if kind == 'api':
        return [row['id'] for row in json.loads(text)['results']]
    body = re.search(r'<tbody.*?</tbody>', text, re.S)
    rows = re.findall(r'<tr[^>]*>(.*?)</tr>', body[0] if body else '', re.S)
    # the id of each row from its selection box (name="pk" in the reference, data-pick in ours); a row without one (the "no objects" message) is not an object
    picks = (r'data-pick="(\d+)"', r'name="pk"[^>]*value="(\d+)"', r'value="(\d+)"[^>]*name="pk"')
    return [int(m[1]) for r in rows if (m := next((m for p in picks if (m := re.search(p, r))), None))]


def ref_ids(kind, name, path, list_path):
    global ref_opener
    cache = CACHE / f'{kind}_{name}.json'
    if not cache.exists():
        ref_opener = ref_opener or ref_login()
        status, text = get(ref_opener, REF, path, kind)
        cache.write_text(json.dumps({'status': status, 'ids': ids_of(kind, text, list_path) if status == 200 else None}))
    found = json.loads(cache.read_text())
    return found['status'], found['ids']


CACHE.mkdir(parents=True, exist_ok=True)
ours_opener = sign_in(OURS)
ref_opener = None
ours_checked, differing = 0, []
for name, m in sorted(models.items()):
    wanted = []
    if m.get('api_path'):
        wanted.append(('api', m['api_path'] + '?limit=50', m['api_path']))
    if m.get('list_path') and m.get('table'):
        wanted.append(('page', m['list_path'] + '?per_page=50', m['list_path']))
    for kind, query, list_path in wanted:
        ours_status, text = get(ours_opener, OURS, query, kind)
        ref_status, ref = ref_ids(kind, name, query, list_path)
        ours_checked += 1
        if ours_status != 200 or ref_status != 200:
            differing.append(f'{name} {kind}: status ours {ours_status}, reference {ref_status}')
            continue
        ours = ids_of(kind, text, list_path)
        if ours != ref:
            k = next((k for k in range(max(len(ours), len(ref))) if k >= len(ours) or k >= len(ref) or ours[k] != ref[k]), 0)
            differing.append(f'{name} {kind}: row {k + 1}, ours {ours[k:k + 3]} ref {ref[k:k + 3]}, rows {len(ours)} / {len(ref)}')
print("\n".join(differing))
print(f"lists compared (API and page): {ours_checked}, differing: {len(differing)}")
sys.exit(1 if differing else 0)
