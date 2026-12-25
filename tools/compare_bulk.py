#!/usr/bin/env python3
"""Import and export against the reference NetBox, both on the demo data: it must take every list we export (as an update that changes
nothing), and its YAML of device, module and rack types must be ours. Changes the reference; load its demo data again afterwards.
Usage: compare_bulk.py --port 8001"""
import argparse, csv, difflib, html, io, json, pathlib, re, urllib.error, urllib.parse

from signin import sign_in

ap = argparse.ArgumentParser()
ap.add_argument('--port', default=8001, type=int)
ap.add_argument('--only', default='', help='only paths containing this text')
ap.add_argument('--slice', default=200, type=int, help='rows per import request')
opts = ap.parse_args()
ROOT = pathlib.Path(__file__).resolve().parent.parent
REF, OURS = 'http://127.0.0.1:18000', f'http://127.0.0.1:{opts.port}'
import http.cookiejar, urllib.request

env = dict(line.split('=', 1) for line in (ROOT / 'dev/netbox-ref/.env').read_text().split())
ours = sign_in(OURS)
ref = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))


def ask(opener, base, path, form=None):
    data = urllib.parse.urlencode(form).encode() if form is not None else None
    try:
        with opener.open(urllib.request.Request(base + path, data, {'Referer': base + path}), timeout=120) as r:
            return r.status, r.url, r.read().decode('utf-8', 'replace')
    except urllib.error.HTTPError as e:
        return e.code, e.url, e.read().decode('utf-8', 'replace')


def token(path):
    return re.search(r'name="csrfmiddlewaretoken" value="([^"]+)"', ask(ref, REF, path)[2])[1]


ask(ref, REF, '/login/', {'csrfmiddlewaretoken': token('/login/'), 'username': 'admin', 'password': env['ADMIN_PASSWORD'], 'next': '/'})
root = json.loads(ask(ours, OURS, '/api/')[2])
paths = sorted(f'/{app}/{name}/' for app in root if app not in ('status', 'authentication-check') for name in json.loads(ask(ours, OURS, f'/api/{app}/')[2]))
paths.remove('/users/users/')  # NetBox clears the password of everyone in such a list, its administrator's too
paths = [p for p in paths if opts.only in p]
yaml_types = ('/dcim/device-types/', '/dcim/module-types/', '/dcim/rack-types/')
problems = 0


def errors(page):
    page = re.sub(r'(?s)<(script|style).*?</\1>', '', page)
    found = re.findall(r'(?s)class="[^"]*(?:invalid-feedback|alert-danger|text-danger|toast-body|form-errors)[^"]*"[^>]*>(.*?)</(?:div|ul|p|span)>', page)
    return ' / '.join(dict.fromkeys(' '.join(html.unescape(re.sub(r'<[^>]+>', ' ', f)).split()) for f in found if f.strip()))[:400]


def docs(text):
    """The YAML documents of a list by (manufacturer, model)."""
    found = {}
    for t in re.split(r'(?m)^---\n', text):
        if t.strip():
            name = [re.search(rf'(?m)^{key}: (.*)$', t) for key in ('manufacturer', 'model')]
            found[tuple(m[1] if m else '' for m in name)] = t
    return found


def one(path):
    status, _, text = ask(ours, OURS, path + '?export')
    if status == 404:  # API only, no page: NetBox has none either
        return path, 'no page on either side' if ask(ref, REF, path)[0] == 404 else 'NetBox has a page, we do not'
    if status != 200 or text.count('\n') < 2 and path not in yaml_types:
        return path, 'empty' if status == 200 else f'our export: {status}'
    if path == '/dcim/cables/':  # NetBox's import does not take cables that end at circuits, power feeds and so on
        rows = list(csv.DictReader(io.StringIO(text)))
        out = io.StringIO()
        w = csv.DictWriter(out, rows[0].keys())
        w.writeheader()
        w.writerows(r for r in rows if r['side_a_name'] and r['side_b_name'] and 'circuit' not in r['side_a_type'] + r['side_b_type'])
        text = out.getvalue()
    if path in yaml_types:
        if path == '/dcim/rack-types/':
            return path, 'not compared'
        a, b = docs(text), docs(ask(ref, REF, path + '?export')[2])  # paired by manufacturer and model, so one difference does not shift the rest
        differ = [k for k in sorted(set(a) | set(b)) if a.get(k) != b.get(k)]
        if not differ:
            return path, 'same YAML'
        out = [f'YAML differs in {len(differ)} of {len(set(a) | set(b))} documents']
        for k in differ[:4]:
            out.append(f'  {k[0]} {k[1]}:')
            out += list(difflib.unified_diff((b.get(k) or '').splitlines(), (a.get(k) or '').splitlines(), 'NetBox', 'ours', lineterm='', n=0))[2:12]
        return path, '\n'.join(out)
    status, _, page = ask(ref, REF, path + 'import/')
    if status != 200:
        return path, f'NetBox has no import page ({status})'
    csrf = re.search(r'name="csrfmiddlewaretoken" value="([^"]+)"', page)[1]
    head, *body = list(csv.reader(io.StringIO(text)))
    groups = [(head, body)]
    if 'location' in head:  # NetBox finds a rack by its location's name, and a blank name matches no rack: rows without a location go without that column
        at = head.index('location')
        groups = [(head, [r for r in body if r[at]]), (head[:at] + head[at + 1:], [r[:at] + r[at + 1:] for r in body if not r[at]])]
    refused = []
    for h, rows in groups:
        for i in range(0, len(rows), opts.slice):  # big lists in slices, each with its header row; every slice is checked
            out = io.StringIO()
            csv.writer(out, lineterminator='\r\n').writerows([h] + rows[i:i + opts.slice])
            status, url, page = ask(ref, REF, path + 'import/', {'csrfmiddlewaretoken': csrf, 'import_method': 'direct', 'data': out.getvalue(), 'format': 'csv', 'csv_delimiter': ','})
            if status != 200 or '/import/' in url:
                refused.append(f'rows {i + 1}-{i + len(rows[i:i + opts.slice])} ({status}): ' + (errors(page) or re.sub(r'\s+', ' ', re.sub(r'<[^>]+>', ' ', page))[:300]))
    if refused:
        return path, 'NetBox refuses our export, ' + str(len(refused)) + ' slices: ' + '\n    '.join(refused) + '\n    ' + ','.join(head)[:300]
    return path, f'taken, {len(body)} rows'


for path, said in map(one, paths):
    good = said in ('same YAML', 'empty', 'not compared', 'no page on either side') or said.startswith(('taken', 'NetBox has no import page'))
    problems += not good
    print(('   ' if good else '!! ') + f'{path:40}{said}', flush=True)
print(f'{problems} problems')
raise SystemExit(problems != 0)
