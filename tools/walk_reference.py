#!/usr/bin/env python3
"""Log in to the reference NetBox and fetch every menu page and API list, saving them under reference/ (gitignored)."""
import concurrent.futures as cf
import http.cookiejar
import json
import pathlib
import re
import urllib.error
import urllib.parse
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parent.parent
BASE = 'http://127.0.0.1:18000'
env = dict(line.split('=', 1) for line in (ROOT / 'dev/netbox-ref/.env').read_text().split())
spec = json.loads((ROOT / 'spec/netbox.json').read_text())
opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))


def get(path, data=None):
    req = urllib.request.Request(BASE + path, data, {'Referer': BASE + path})
    try:
        with opener.open(req, timeout=60) as r:
            return r.status, r.geturl(), r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.geturl(), e.read()


def save(kind, path):
    status, url, body = get(path + ('?limit=5' if kind == 'api' else ''))
    ok = status == 200 and '/login/' not in url
    name = path.strip('/').replace('/', '_') + ('.json' if kind == 'api' else '.html')
    out = ROOT / 'reference' / kind
    out.mkdir(parents=True, exist_ok=True)
    (out / name).write_bytes(body)
    return kind, path, status, ok, body


token = re.search(rb'name="csrfmiddlewaretoken" value="([^"]+)"', get('/login/')[2])[1].decode()
status, url, _ = get('/login/', urllib.parse.urlencode(
    {'csrfmiddlewaretoken': token, 'username': 'admin', 'password': env['ADMIN_PASSWORD'], 'next': '/'}).encode())
if '/login/' in url:
    raise SystemExit('login failed')

pages = ['/'] + [i['path'] for m in spec['menu'] for g in m['groups'] for i in g['items']]
lists = ['/' + re.sub(r'[\^$]', '', r['path']) for r in spec['api_routes'] if 'filters' in r]
with cf.ThreadPoolExecutor(2) as pool:  # gentle: the container is capped at 2 CPUs
    results = list(pool.map(lambda a: save(*a), [('ui', p) for p in pages] + [('api', p) for p in lists]))
for kind in ('ui', 'api'):
    mine = [r for r in results if r[0] == kind]
    print(kind, sum(r[3] for r in mine), 'of', len(mine), 'ok')
for kind, path, status, ok, _ in results:
    if not ok:
        print('  not ok', status, path)
empty = [r[1] for r in results if r[0] == 'api' and r[3] and json.loads(r[4]).get('count') == 0]
print('api lists with no demo data:', len(empty), empty)
