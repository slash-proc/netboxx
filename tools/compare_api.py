#!/usr/bin/env python3
"""Compare our REST API with the reference NetBox, list by list and field by field, on the same data.

Reference answers are cached in reference/compare/ (delete it to refetch). Exit status 1 if anything differs.
Usage: compare_api.py [--port 8001] [--show FIELD]
"""
import argparse
import collections
import concurrent.futures as cf
import http.cookiejar
import json
import pathlib
import re
import sys
import urllib.error
import urllib.parse
import urllib.request

from signin import sign_in

ap = argparse.ArgumentParser()
ap.add_argument('--port', default=8001, type=int)
ap.add_argument('--show', help='print examples for one model.field')
opts = ap.parse_args()
ROOT = pathlib.Path(__file__).resolve().parent.parent
REF, OURS = 'http://127.0.0.1:18000', f'http://127.0.0.1:{opts.port}'
cache = ROOT / 'reference/compare'
cache.mkdir(parents=True, exist_ok=True)
models = json.loads((ROOT / 'spec/connections.json').read_text())['models']
opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))


def login():
    env = dict(line.split('=', 1) for line in (ROOT / 'dev/netbox-ref/.env').read_text().split())
    page = opener.open(REF + '/login/').read().decode()
    token = re.search(r'name="csrfmiddlewaretoken" value="([^"]+)"', page)[1]
    data = {'csrfmiddlewaretoken': token, 'username': 'admin', 'password': env['ADMIN_PASSWORD'], 'next': '/'}
    opener.open(urllib.request.Request(REF + '/login/', urllib.parse.urlencode(data).encode(), {'Referer': REF + '/login/'}))


def reference(query):
    f = cache / (re.sub(r'\W+', '_', query.strip('/')) + '.json')
    if not f.exists():
        try:
            f.write_bytes(opener.open(REF + query, timeout=60).read())
        except urllib.error.HTTPError as e:
            f.write_text(json.dumps({'error': e.code}))
    return json.loads(f.read_text().replace(REF, 'HOST'))


def ours(query):
    try:
        with mine_opener.open(OURS + query, timeout=60) as r:
            return json.loads(r.read().decode().replace(OURS, 'HOST')), r.headers.get('X-Unported-Fields')
    except urllib.error.HTTPError as e:
        return {'error': e.code, 'detail': e.read().decode()[:200]}, None


# Data that cannot match: these tables changed in the reference after the import (sessions, logins, schema bookkeeping).
SKIP = {'core.objecttype', 'core.backgroundtask', 'extras.script', 'users.user', 'extras.scriptmodule'}
queries = [(k, m['api_path'] + '?limit=50') for k, m in sorted(models.items()) if m.get('api_path') and k not in SKIP and m.get('serializer') is not None]
extra = [('dcim.device', '/api/dcim/devices/?limit=50&' + q) for q in
         ('site_id=2', 'site=dm-akron', 'role=router', 'q=rtr', 'region=us-nc', 'status=active&has_primary_ip=true', 'tag=alpha', 'name__ic=sw',
          'rack_id=null', 'manufacturer=cisco', 'ordering=-name&name__empty=false', 'has_primary_ip=false', 'site_id=2&status=active&role=router', 'id=1&id=2', 'name__n=dmi01-akron-rtr01')]
extra += [('ipam.prefix', '/api/ipam/prefixes/?limit=50&' + q) for q in ('status=container', 'vrf_id=null', 'family=4')]
extra += [('dcim.interface', '/api/dcim/interfaces/?limit=50&offset=400&' + q) for q in ('device_id=1', 'type=virtual', 'enabled=true', 'cabled=true', 'connected=true', 'occupied=false')]
mine_opener = sign_in(OURS)
if any(not (cache / (re.sub(r'\W+', '_', q.strip('/')) + '.json')).exists() for _, q in queries + extra):
    login()
with cf.ThreadPoolExecutor(2) as pool:
    refs = list(pool.map(lambda q: reference(q[1]), queries + extra))
same_lists = objects = same_objects = 0
bad, notes, unsupported, unported = collections.Counter(), [], [], set()
for (key, query), ref in zip(queries + extra, refs):
    got, missing = ours(query)
    unported |= set((missing or '').split(',')) - {''}
    if 'error' in ref or 'error' in got:
        if 'supported yet' in got.get('detail', ''):
            unsupported.append(query)
        elif 'error' in ref and 'error' in got:
            same_lists += 1
        else:
            notes.append(f"{query}: reference {ref.get('error', 'ok')}, ours {got.get('error', 'ok')} {got.get('detail', '')}")
        continue
    a, b = ref['results'], got['results']
    ids_a, ids_b = [x.get('id') for x in a], [x.get('id') for x in b]
    if ref['count'] != got['count']:
        notes.append(f"{query}: count {ref['count']} vs {got['count']}")
    elif ids_a != ids_b and key != 'extras.taggeditem':  # NetBox itself leaves tagged objects unordered
        notes.append(f'{query}: order differs, first at {next(i for i, (x, y) in enumerate(zip(ids_a, ids_b)) if x != y)}: {ids_a[:6]} vs {ids_b[:6]}')
    else:
        same_lists += 1
    mine = {x.get('id'): x for x in b}
    for x in a:
        y = mine.get(x.get('id'))
        if y is None:
            continue
        objects += 1
        diff = [f for f in x if x[f] != y.get(f, 'MISSING')]
        same_objects += not diff
        for f in diff:
            bad[f'{key}.{f}'] += 1
            if opts.show == f'{key}.{f}' and bad[opts.show] <= 3:
                print('reference', json.dumps(x[f])[:700], '\nours     ', json.dumps(y.get(f, 'MISSING'))[:700])
print(f'lists identical in size and order: {same_lists}/{len(queries + extra) - len(unsupported)}; objects identical: {same_objects}/{objects}')
print('fields that differ:', dict(bad.most_common(40)))
print('fields not ported:', sorted(unported))
print('filters not ported:', unsupported)
print(*notes, sep='\n')
sys.exit(bool(bad or notes))
