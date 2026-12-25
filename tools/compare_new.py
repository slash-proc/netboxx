#!/usr/bin/env python3
"""NEW objects of the types that have no demo rows in the reference NetBox. One object of each type is made in our server through
its REST API (with the objects it requires, made the same way), exported as CSV and imported into the reference as new objects,
without the id column. What the object refers to is made in the reference too, through its REST API, with the same names.
Everything made in the reference is deleted again. Run it under the lock: tools/compare_new.sh.
The required fields and choices come from the REST metadata (OPTIONS) of each server; the target of a relation from our models.
Usage: compare_new.py --port 8002"""
import argparse, csv, http.cookiejar, io, json, os, pathlib, re, subprocess, traceback, urllib.error, urllib.parse, urllib.request

ap = argparse.ArgumentParser()
ap.add_argument('--port', default=8002, type=int)
ap.add_argument('--only', default='', help='comma-separated list paths, e.g. /dcim/racks/,/vpn/ike-policies/')
opts = ap.parse_args()
ROOT = pathlib.Path(__file__).resolve().parent.parent
REF, OURS = 'http://127.0.0.1:18000', f'http://127.0.0.1:{opts.port}'
env = dict(line.split('=', 1) for line in (ROOT / 'dev/netbox-ref/.env').read_text().split())
BIN = ROOT / 'build/bin/netbox-cxx'
# Values for fields whose type alone is not enough.
OPTIONAL = {'encryption', 'authentication_algorithm', 'protocol', 'mode'}  # optional, but one of them is needed; protocol goes with ports, mode is needed for IKE v1
LISTS = {'object_types': ['dcim.site'], 'event_types': ['object_created'], 'actions': ['view'], 'columns': ['id'], 'extra_choices': [['cmp', 'Cmp']], 'choice_colors': {}}
FORMAT = {'prefix': '10.99.0.0/24', 'address': '10.99.0.1/24', 'vid': 1, 'mac_address': '00:00:5e:00:53:01', 'payload_url': 'https://example.com/cmp', 'ports': [1],
          'username': 'cmp-user', 'end': 2, 'password': 'Correct-Horse-1', 'data': {'cmp': 1}, 'source_url': '/cmp/source'}
# A generic relation (model, its type field) -> the model its object is made from; the id field is that object's id.
GENERIC = {('circuits.circuitgroupassignment', 'member_type'): 'circuits.circuit', ('ipam.service', 'parent_object_type'): 'dcim.device',
           ('extras.journalentry', 'assigned_object_type'): 'dcim.site', ('extras.eventrule', 'action_object_type'): 'extras.webhook',
           ('vpn.tunneltermination', 'termination_type'): 'dcim.interface', ('vpn.l2vpntermination', 'assigned_object_type'): 'ipam.vlan'}
IFACE_TYPE = ['virtual']  # the type of the interfaces made for a list; wireless links need a wireless one
WIRELESS = ['']  # ' wireless' while a wireless link is made: its interfaces are kept apart from the virtual ones (same device, other names)


# Lists whose NetBox has no import page at all: named here, not counted as problems.
NO_IMPORT = {'/extras/config-contexts/': 'NetBox has no bulk import for config contexts (only for their profiles)',
             '/extras/bookmarks/': 'NetBox has no import page for bookmarks (404 on import/)',
             '/extras/subscriptions/': 'NetBox has no import page for subscriptions (404 on import/)',
             '/extras/notifications/': 'NetBox has no import page for notifications (404 on import/)',
             '/extras/table-configs/': 'NetBox has no import page for table configs (404 on import/)',
             '/extras/image-attachments/': 'NetBox has no import page for image attachments (404 on import/; the image is an upload)',
             '/ipam/fhrp-group-assignments/': 'NetBox has no import page for FHRP group assignments (404 on import/)'}
IMPORT = json.load(open(ROOT / 'spec/import.json'))  # the columns NetBox's import forms take: their class, to_field_name
MODELS = json.load(open(ROOT / 'spec/connections.json'))['models']


def web_path(app, name):
    """The list page of a type: not always the API's name (choice sets are listed as custom-field-choices)."""
    return MODELS.get(model_key(app, name), {}).get('list_path') or f'/{app}/{name}/'


class Skip(Exception):
    """This object cannot be made; the message says why."""


# ---- the two servers: the reference with its session and CSRF cookie, ours with a token of the admin ----
ref_jar = http.cookiejar.CookieJar()
ref = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(ref_jar))
token = re.search(r'name="csrfmiddlewaretoken" value="([^"]+)"', ref.open(REF + '/login/').read().decode())[1]
ref.open(urllib.request.Request(REF + '/login/', urllib.parse.urlencode({'csrfmiddlewaretoken': token, 'username': 'admin', 'password': env['ADMIN_PASSWORD'], 'next': '/'}).encode(), {'Referer': REF + '/login/'}))
_t = json.loads(urllib.request.urlopen(urllib.request.Request(OURS + '/api/users/tokens/provision/', json.dumps({'username': 'admin', 'password': os.environ['NBX_ADMIN_PASSWORD']}).encode(), {'Content-Type': 'application/json'}, method='POST')).read())
ours_auth = {'Authorization': f"Bearer nbt_{_t['key']}.{_t['token']}"}
ours_web = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))
ours_web.open(urllib.request.Request(OURS + '/login/', urllib.parse.urlencode({'username': 'admin', 'password': os.environ['NBX_ADMIN_PASSWORD']}).encode()))


def call(side, method, path, body=None):
    """A REST request: (status, data), the data JSON when it is."""
    if side == 'ref':
        base, opener = REF, ref
        headers = {'X-CSRFToken': next(c.value for c in ref_jar if c.name == 'csrftoken'), 'Referer': REF}
    else:
        base, opener, headers = OURS, urllib.request.build_opener(), ours_auth
    req = urllib.request.Request(base + path, None if body is None else json.dumps(body).encode(), {'Content-Type': 'application/json', 'Accept': 'application/json', **headers}, method=method)
    try:
        with opener.open(req, timeout=120) as r:
            return r.status, json.loads(r.read() or b'null')
    except urllib.error.HTTPError as e:
        text = e.read().decode('utf-8', 'replace')
        try:
            return e.code, json.loads(text)
        except ValueError:
            return e.code, text[:300]


def web(opener, base, path, form=None):
    data = urllib.parse.urlencode(form).encode() if form is not None else None
    try:
        with opener.open(urllib.request.Request(base + path, data, {'Referer': base + path}), timeout=120) as r:
            return r.status, r.url, r.read().decode('utf-8', 'replace')
    except urllib.error.HTTPError as e:
        return e.code, e.url, e.read().decode('utf-8', 'replace')


CATALOG = [line.split()[0] for line in subprocess.run([BIN, 'models'], capture_output=True, text=True, env={**os.environ, 'NBX_ROOT': str(ROOT)}).stdout.splitlines() if '.' in line]


def model_key(app, name):
    """The catalog model of a list: its app, and its name without dashes, singular or plural."""
    words = name.replace('-', '')
    for key in CATALOG:
        model = key.split('.')[1]
        if key.split('.')[0] == app and words in (model, model + 's', model + 'es', model[:-1] + 'ies'):
            return key
    return f'{app}.{words}'


def targets(key):
    """The relations of a model: field name -> "app.model" of the target, from our models."""
    out = {}
    text = subprocess.run([BIN, 'model', key], capture_output=True, text=True, env={**os.environ, 'NBX_ROOT': str(ROOT)}).stdout
    for line in text.splitlines():
        m = re.match(r'\s+(\S+)\s+\S+\s+.*?->\s+(\S+)\s*$', line)
        if m:
            out[m[1]] = m[2]
    return out


# every list of our API: model key -> (app, list name)
paths = {}
for app in call('ours', 'GET', '/api/')[1]:
    if app in ('status', 'authentication-check'):
        continue
    for name in call('ours', 'GET', f'/api/{app}/')[1]:
        paths[model_key(app, name)] = (app, name)

options = {}


def post_fields(side, app, name):
    """The writable fields of a list in the REST metadata of the side, or None when it has no POST."""
    if (side, app, name) not in options:
        status, data = call(side, 'OPTIONS', f'/api/{app}/{name}/')
        options[(side, app, name)] = data.get('actions', {}).get('POST') if status == 200 else None
    return options[(side, app, name)]


made = {'ours': {}, 'ref': {}}  # model key -> id, per side
busy = set()
created_ref = []  # (path, id) of everything made in the reference


def value(side, key, field, spec):
    """A value for one field of a model: a relation is made first; a choice takes its first value."""
    kind = spec['type']
    if field in LISTS:
        return LISTS[field]
    if (key, field) in GENERIC:
        return GENERIC[(key, field)]
    if (key, field) == ('extras.savedfilter', 'parameters'):  # a filter with a query, as the list page saves it
        return {'q': 'cmp'}
    if (key, field[:-3] + '_type') in GENERIC:  # the id of that object
        return ensure(side, GENERIC[(key, field[:-3] + '_type')])
    if field in ('tags', 'proposals') and key in ('extras.configtemplate', 'vpn.ipsecpolicy', 'vpn.ikepolicy'):
        return [ensure(side, targets(key)[field])]
    if key == 'dcim.interface' and field == 'type':  # a virtual circuit terminates only on virtual interfaces
        return IFACE_TYPE[0]
    if spec.get('choices'):
        first = next(c['value'] for c in spec['choices'] if c['value'] not in (None, ''))
        return [first] if kind in ('list', 'multiple choice') else first
    if field in ('object_type', 'assigned_object_type'):  # a content type, as "app.model"
        return 'dcim.site'
    if field in FORMAT:
        return FORMAT[field]
    if kind in ('field', 'nested object'):
        target = targets(key).get(field)
        if not target:
            raise Skip(f'{field}: target unknown')
        return ensure(side, target)
    fixed = {'integer': 1, 'decimal': '1.0', 'boolean': False, 'datetime': '2026-01-01T00:00:00Z', 'date': '2026-01-01', 'json': {}}
    if kind in fixed:
        return fixed[kind]
    if kind in ('string', 'slug'):
        return f'cmp-{key.replace(".", "-")}' if kind == 'slug' or field == 'slug' else f'cmp {key.split(".")[1]}{WIRELESS[0] if key == "dcim.interface" else ""} {field}'
    raise Skip(f'{field}: type {kind} not known')


def wanted(key, fields):
    """The fields a new object is given: the required ones, the choices, and the device type of a component template."""
    template = key.startswith('dcim.') and key.endswith('template') and 'device_type' in fields
    # NetBox's import forms ask for these even though the model does not require them: a feed needs a rack (its site comes from the rack), a config template tags, an IPSec policy proposals
    asked = {('dcim.device', 'name'), ('dcim.coolingfeed', 'rack'), ('extras.configtemplate', 'tags'), ('vpn.ipsecpolicy', 'proposals'), ('vpn.ikepolicy', 'proposals'),
             ('virtualization.virtualmachine', 'cluster')}  # a virtual machine needs a site, cluster or device; the cluster is what we make
    return {f: s for f, s in fields.items() if not s.get('read_only') and (s.get('required') or f in OPTIONAL or f in FORMAT or (template and f == 'device_type') or (key, f) in asked or (key, f) in GENERIC or (key, f[:-3] + '_type') in GENERIC)}


relations = {}  # model key -> the model keys its object refers to, on the side it was made


def ensure(side, key):
    """Makes one object of the model key on the side, once; returns its id."""
    slot = key + WIRELESS[0] if key == 'dcim.interface' else key
    if slot in made[side]:
        return made[side][slot]
    if key not in paths:
        raise Skip(f'{key}: no list in our API')
    if slot in busy:
        raise Skip(f'{key}: refers to itself')
    app, name = paths[key]
    path = f'/{app}/{name}/'
    fields = post_fields(side, app, name)
    if fields is None:
        raise Skip(f'{key}: no POST in the API')
    busy.add(slot)
    try:
        body = {f: value(side, key, f, spec) for f, spec in wanted(key, fields).items()}
        relations[key] = [targets(key)[f] for f in body if f in targets(key) and f not in LISTS and (key, f) not in GENERIC] + [GENERIC[(key, f)] for f in body if (key, f) in GENERIC]
        status, data = call(side, 'POST', f'/api{path}', body)
        if status == 400 and side == 'ref' and 'already exists' in json.dumps(data):  # made by an earlier list of this run
            found = [r for r in call('ref', 'GET', f'/api{path}?limit=1000')[1]['results'] if r.get('name') == body.get('name')]
            if len(found) == 1:
                made[side][slot] = found[0]['id']
                return found[0]['id']
        if status != 201:
            raise Skip(f'{side} POST {path}: {status} {json.dumps(data)[:300]}')
        made[side][slot] = data['id']
        if side == 'ref':
            created_ref.append((path, data['id']))
        return data['id']
    finally:
        busy.discard(slot)


def ids(path):
    return {r['id'] for r in call('ref', 'GET', f'/api{path}?limit=1000')[1]['results']}


def make(app, name):
    """Makes one object in ours, what it needs in the reference, and imports the CSV of ours there as new objects."""
    path, key = f'/{app}/{name}/', model_key(app, name)
    IFACE_TYPE[0] = 'ieee802.11ax' if key == 'wireless.wirelesslink' else 'virtual'
    WIRELESS[0] = ' wireless' if key == 'wireless.wirelesslink' else ''
    ensure('ours', key)
    wp = web_path(app, name)
    exported = web(ours_web, OURS, wp + '?export')
    if exported[0] != 200:
        raise Skip(f'ours export {wp}: {exported[0]}')
    rows = list(csv.reader(io.StringIO(exported[2])))
    if len(rows) < 2:
        raise Skip('ours exports no row')
    for target in relations[key]:
        ensure('ref', target)  # the names the import refers to, made in the reference the same way
    refs = {}  # "field.id" column -> the reference's id of the object: our ids mean other objects there
    for i, h in enumerate(rows[0]):
        if h.endswith('.id') and h[:-3] in targets(key):
            refs[i] = ensure('ref', targets(key)[h[:-3]])
            rows[0][i] = h[:-3]
        elif h in targets(key) and IMPORT.get(key, {}).get('fields', {}).get(h, {}).get('class') == 'ForeignKey' and 'to_field_name' not in IMPORT[key]['fields'][h] and rows[1][i]:
            refs[i] = ensure('ref', targets(key)[h])  # NetBox takes this one by primary key: the reference's id of the object
        elif h.endswith('_id') and h[:-3] + '_type' in rows[0] and rows[1][rows[0].index(h[:-3] + '_type')]:  # a generic relation: the id of an object of the type in the row
            refs[i] = ensure('ref', rows[1][rows[0].index(h[:-3] + '_type')])
    for r in rows[1:]:
        for i, rid in refs.items():
            r[i] = str(rid)
    keep = [i for i, h in enumerate(rows[0]) if h != 'id']
    text = io.StringIO()
    csv.writer(text, lineterminator='\r\n').writerows([[r[i] for i in keep] for r in rows])
    before = ids(path)
    page = web(ref, REF, wp + 'import/')
    if page[0] != 200:
        return f'NetBox has no import page ({page[0]})'
    csrf = re.search(r'name="csrfmiddlewaretoken" value="([^"]+)"', page[2])[1]
    status, url, out = web(ref, REF, wp + 'import/', {'csrfmiddlewaretoken': csrf, 'import_method': 'direct', 'data': text.getvalue(), 'format': 'csv', 'csv_delimiter': ','})
    if status != 200 or '/import/' in url:
        if os.environ.get('SAVE_PAGES'):  # for a look at what the reference answered
            pathlib.Path(os.environ['SAVE_PAGES'], path.strip('/').replace('/', '_') + '.html').write_text(out)
        found = re.findall(r'(Row \d+[^<]{0,200}|Unexpected column[^<]{0,80}|Required column[^<]{0,80}|Object not found[^<]{0,80}|Expected \d+ columns[^<]{0,60})', out)
        lines = text.getvalue().split(chr(13) + chr(10))
        return f'NetBox refuses ours ({status}): ' + ' / '.join(dict.fromkeys(found))[:300] + '\n    ' + lines[0][:300] + '\n    ' + lines[1][:300]
    new = ids(path) - before
    created_ref.extend((path, i) for i in new)
    return f'taken, {len(new)} new'


results = []
try:
    for key, (app, name) in sorted(paths.items()):
        if opts.only and web_path(app, name) not in opts.only.split(','):
            continue
        status, data = call('ref', 'GET', f'/api/{app}/{name}/?limit=1')
        if status != 200 or data.get('count') != 0:
            continue  # the demo data has rows of it
        if web_path(app, name) in NO_IMPORT:
            results.append((web_path(app, name), NO_IMPORT[web_path(app, name)]))
            continue
        if post_fields('ref', app, name) is None:
            results.append((web_path(app, name), 'no POST in the API'))
            continue
        try:
            results.append((web_path(app, name), make(app, name)))
        except Exception as why:  # one list does not stop the others
            if not isinstance(why, Skip):
                traceback.print_exc()
            results.append((web_path(app, name), f'not made: {type(why).__name__}: {why}'))
finally:
    failed = []
    for path, object_id in reversed(created_ref):  # everything made in the reference goes again, last first
        status, _ = call('ref', 'DELETE', f'/api{path}{object_id}/')
        if status != 204:
            failed.append((path, object_id, status))
    print(f'reference: {len(created_ref)} made, {len(failed)} not deleted {failed[:5]}')
bad = 0
for path, said in results:
    problem = said.startswith(('NetBox refuses', 'not made'))
    bad += problem
    print(('!! ' if problem else '   ') + f'{path:34}{said}', flush=True)
print(f'{bad} problems')
raise SystemExit(bad != 0)
