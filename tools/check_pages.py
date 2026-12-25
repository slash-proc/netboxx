#!/usr/bin/env python3
"""Load every list page and up to three detail pages of each type; report errors, slow pages and blank output."""
import concurrent.futures as cf
import html
import json
import pathlib
import re
import sys
import time
import urllib.error
import urllib.request

from signin import sign_in

base = f'http://127.0.0.1:{sys.argv[1]}'
opener = sign_in(base)
models = json.loads((pathlib.Path(__file__).resolve().parent.parent / 'spec/connections.json').read_text())['models']


def load(path):
    t = time.time()
    try:
        with opener.open(base + path, timeout=30) as r:
            return path, r.status, r.read().decode(), time.time() - t
    except urllib.error.HTTPError as e:
        return path, e.code, e.read().decode(), time.time() - t
    except OSError as e:
        return path, 0, str(e), time.time() - t


lists = ['/', '/search/?q=akron'] + [m['list_path'] for m in models.values() if m.get('list_path')]
with cf.ThreadPoolExecutor(4) as pool:
    first = list(pool.map(load, lists))
    links, embeds = [], set()
    for path, _, body, _ in first[2:]:
        links += list(dict.fromkeys(re.findall(rf'href="({re.escape(path)}\d+/)"', body)))[:3]
        links += re.findall(rf'href="({re.escape(path)}add/)"', body)
    second = list(pool.map(load, links))
    actions = sorted({u for p, _, body, _ in second if p.count('/') == 4 for u in re.findall(rf'href="({re.escape(p)}[a-z][a-z/-]*/)"', body)})
    fourth = list(pool.map(load, actions + ['/core/changelog/', '/core/config-revisions/', '/core/config-revisions/add/', '/user/']))
    for _, _, body, _ in second:
        embeds |= {html.unescape(u) for u in re.findall(r'hx-get="(/[^"]*embed=1[^"]*)"', body)}
    third = list(pool.map(load, sorted(embeds)))
everything = first + second + third + fourth
empty = lambda p, b: '<main' in b and '<h1' not in b  # a page with a heading has a body
bad = [(s, p, b[:160]) for p, s, b, _ in everything if s != 200 or len(b) < 100 or empty(p, b) or ('class="notice"' in b and not p.endswith('/delete/'))]
print(f'pages: {len(first)} lists, {len(second)} details, {len(third)} embedded tables, {len(fourth)} edit, delete and history pages; {len(bad)} with problems')
print(*bad[:15], sep='\n')
print('slowest:', [(p, round(t, 2)) for p, _, _, t in sorted(everything, key=lambda r: -r[3])[:4]])
sys.exit(bool(bad))
