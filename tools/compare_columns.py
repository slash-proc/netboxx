#!/usr/bin/env python3
"""Lists against the reference NetBox, column by column: the default columns of each list, the first 5 rows, cell by cell.

The reference is only read (GET, one request at a time, answers cached in reference/columns/). Columns that are off by default
cannot be compared this way: switching them on needs a POST to the reference, which is not allowed; they are counted as not measured.
Usage: compare_columns.py --port PORT   (our server on PORT, signed in with NBX_ADMIN_PASSWORD)
Prints differing "type.column" lines, then the totals. Exit status 1 if anything differs."""
import argparse, html, http.cookiejar, json, pathlib, re, sys, urllib.error, urllib.parse, urllib.request

from signin import sign_in

ap = argparse.ArgumentParser()
ap.add_argument('--port', default=8001, type=int)
ap.add_argument('--counts', action='store_true', help='only the count columns: the reference gets them with include_columns, ours as chosen columns')
ap.add_argument('--optional', action='store_true', help='all optional columns, BATCH per request: ours as chosen columns (the old choice is put back), the reference with include_columns')
opts = ap.parse_args()
ROOT = pathlib.Path(__file__).resolve().parent.parent
REF, OURS = 'http://127.0.0.1:18000', f'http://127.0.0.1:{opts.port}'
CACHE = ROOT / 'reference' / 'columns'
ROWS = 5

LIVE = {'core.jobs'}  # the reference's job runs are its own live data: not comparable row by row


def same_cell(ours, ref):  # a boolean is an icon in the reference (empty text), "Yes" or "No" here
    return ours == ref or (ours in ('Yes', 'No') and ref == '')


models = json.load(open(ROOT / 'spec' / 'connections.json'))['models'].values()
paths = sorted({m['list_path'] for m in models if m.get('list_path') and m.get('table')} - {'/core/config-revisions/'})


def clean(s):
    return ' '.join(html.unescape(re.sub(r'<[^>]+>', ' ', s)).split())


def table(text):
    """Heads (empty ones kept, so they line up with the cells) and the cells of the first rows."""
    head = re.search(r'<thead.*?</thead>', text, re.S)
    body = re.search(r'<tbody.*?</tbody>', text, re.S)
    heads = [clean(h) for h in re.findall(r'<th[^>]*>(.*?)</th>', head[0] if head else '', re.S)]
    rows = [[clean(c) for c in re.findall(r'<td[^>]*>(.*?)</td>', r, re.S)] for r in re.findall(r'<tr[^>]*>(.*?)</tr>', body[0] if body else '', re.S)]
    return heads, [r for r in rows if len(r) > 1][:ROWS]  # one cell is the "no objects" message of an empty list


def ref_login():
    env = dict(line.split('=', 1) for line in (ROOT / 'dev' / 'netbox-ref' / '.env').read_text().split())
    opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))
    text = opener.open(REF + '/login/', timeout=120).read().decode('utf-8', 'replace')
    token = re.search(r'name="csrfmiddlewaretoken" value="([^"]+)"', text)[1]
    data = urllib.parse.urlencode({'csrfmiddlewaretoken': token, 'username': 'admin', 'password': env['ADMIN_PASSWORD'], 'next': '/'}).encode()
    opener.open(urllib.request.Request(REF + '/login/', data, {'Referer': REF + '/login/'}), timeout=120).read()
    return opener


def get(opener, base, path):
    try:
        with opener.open(base + path, timeout=120) as r:
            return r.status, r.read().decode('utf-8', 'replace')
    except urllib.error.HTTPError as e:
        return e.code, ''


BATCH = 8
OPT = ROOT / 'reference' / 'forms'
ref_opener = None


def ref_answer(query, cache):
    global ref_opener
    if cache.exists():
        return json.loads(cache.read_text())
    ref_opener = ref_opener or ref_login()
    status, text = get(ref_opener, REF, query)
    ref = {'status': status, 'heads': [], 'rows': []}
    if status == 200:
        ref['heads'], ref['rows'] = table(text)
    cache.write_text(json.dumps(ref))
    return ref


def optional(path, name):
    global compared
    if name in LIVE:
        live.append(name)
        return
    stem = path.strip('/').replace('/', '_')
    page = get(ours_opener, OURS, path + 'columns/')[1]
    tags = re.findall(r'<input[^>]*name="column"[^>]*>', page)
    names = [re.search(r'value="([^"]+)"', t)[1] for t in tags]
    chosen = [re.search(r'value="([^"]+)"', t)[1] for t in tags if 'checked' in t]
    csrf = re.search(r'name="csrf" value="([^"]+)', page)[1]
    default = table(get(ours_opener, OURS, path + '?per_page=5')[1])[0]
    for i in range(0, len(names), BATCH):
        batch = names[i:i + BATCH]
        body = urllib.parse.urlencode({'column': batch, 'csrf': csrf}, doseq=True).encode()
        ours_opener.open(urllib.request.Request(OURS + path + 'columns/', data=body), timeout=120).read()
        heads, rows = table(get(ours_opener, OURS, path + '?per_page=5')[1])
        ref = ref_answer(f"{path}?per_page=5&include_columns={','.join(batch)}", OPT / f'{stem}_optional_{i // BATCH}.json')
        for j, label in enumerate(heads):
            if not label or label in default:
                continue
            column = f'{name}.{re.sub(r"[^a-z0-9_]+", "_", label.lower()).strip("_")}'
            match = next((k for k, h in enumerate(ref['heads']) if h == label), None)
            if match is None:
                missing.append(column + ' (optional, on ours only or not on reference)')
                continue
            compared += 1
            ours_cells = [r[j] if j < len(r) else None for r in rows]
            ref_cells = [r[match] if match < len(r) else None for r in ref['rows'] if len(r) > 1]
            if not (len(rows) == len(ref_cells) and all(same_cell(a, b) for a, b in zip(ours_cells, ref_cells))):
                differing.append(column)
                print(column, 'ours', ours_cells[:1], 'ref', ref_cells[:1], f'rows {len(rows)} / {len(ref_cells)}', file=sys.stderr)
    body = urllib.parse.urlencode({'column': chosen, 'csrf': csrf}, doseq=True).encode()
    ours_opener.open(urllib.request.Request(OURS + path + 'columns/', data=body), timeout=120).read()  # back to the old choice (none: the default)


CACHE.mkdir(parents=True, exist_ok=True)
ours_opener = sign_in(OURS)
differing, missing, unmeasured, compared, live = [], [], 0, 0, []
for path in paths:
    name = path.strip('/').replace('/', '.')
    if opts.optional:
        optional(path, name)
        continue
    query = ''
    if opts.counts:
        page = get(ours_opener, OURS, path + 'columns/')[1]
        names = [re.search(r'value="([^"]+)"', tag)[1] for tag in re.findall(r'<input[^>]*name="column"[^>]*>', page)]
        names = [n for n in names if 'count' in n]
        if not names:
            continue
        query = '&include_columns=' + ','.join(names)
        body = urllib.parse.urlencode({'column': names, 'csrf': re.search(r'name="csrf" value="([^"]+)', page)[1]}, doseq=True).encode()
        ours_opener.open(urllib.request.Request(OURS + path + 'columns/', data=body), timeout=120).read()  # ours: the same columns as chosen columns
    cached = CACHE / (path.strip('/').replace('/', '_') + ('_counts' if query else '') + '.json')
    if cached.exists():
        ref = json.loads(cached.read_text())
    else:
        ref_opener = ref_opener or ref_login()
        status, text = get(ref_opener, REF, path + '?per_page=5' + query)
        ref = {'status': status, 'heads': [], 'rows': []}
        if status == 200:
            ref['heads'], ref['rows'] = table(text)
        cached.write_text(json.dumps(ref))
    status, text = get(ours_opener, OURS, path + '?per_page=5')
    if status != 200 or ref['status'] != 200:
        differing.append(f'{name} (status ours {status}, reference {ref["status"]})')
        continue
    heads, rows = table(text)
    ref_heads = ref['heads']
    used = set()
    for i, label in enumerate(heads):
        if not label:
            continue
        match = next((j for j, h in enumerate(ref_heads) if h == label and j not in used), None)
        column = f'{name}.{re.sub(r"[^a-z0-9_]+", "_", label.lower()).strip("_")}'
        if match is None:
            missing.append(column)
            continue
        used.add(match)
        compared += 1
        ours_cells = [r[i] if i < len(r) else None for r in rows]
        ref_cells = [r[match] if match < len(r) else None for r in ref['rows'] if len(r) > 1]
        if name in LIVE:  # the reference's rows are its own live data (jobs run by itself): counted, not compared
            live.append(column)
            continue
        if not (len(rows) == len(ref_cells) and all(same_cell(a, b) for a, b in zip(ours_cells, ref_cells))):
            differing.append(column)
            k = next((k for k in range(len(ours_cells)) if k >= len(ref_cells) or not same_cell(ours_cells[k], ref_cells[k])), 0)
            print(column, 'ours', ours_cells[k:k + 1], 'ref', ref_cells[k:k + 1], f'rows {len(rows)} / {len(ref_cells)}', file=sys.stderr)  # the first differing row
    for j, h in enumerate(ref_heads):
        if h and j not in used:
            missing.append(f'{name}.{re.sub(r"[^a-z0-9_]+", "_", h.lower()).strip("_")} (on reference only)')
print("\n".join(differing))
print("missing on ours:", len(missing), " ".join(missing))
print(f"compared columns: {compared}, differing: {len(differing)}, default columns of the reference missing on ours: {len(missing)}, "
      f"live data, not compared: {len(live)}, not measured: columns off by default on the reference")
sys.exit(1 if differing or missing else 0)
