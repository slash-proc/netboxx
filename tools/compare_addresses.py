#!/usr/bin/env python3
"""Asks our server every address and every filter of the original NetBox (reference/addresses/ref.json, which is local data, not in the repository).

Before asking, one object of every type that has none is made through our REST API, with the objects it requires (made the
same way). Everything runs on a copy of reference/demo.sqlite, so no user data is touched.
Addresses: 200, 302 and 303 are answers; anything else is printed with its status, grouped, unless it is named in NAMED.
Filters: each is asked with the value 1 first; when refused, with values that fit its field (a choice, an id of an object of
the related type, a date, a UUID, an object type); the ones refused for every value are printed.

Usage: tools/light.sh python3 tools/compare_addresses.py [BINARY] [--json OUT]"""
import argparse, collections, concurrent.futures, json, os, pathlib, re, struct, subprocess, sys, threading, time, urllib.parse, zlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
import web  # noqa: E402  (tests/web.py: a server on a copy of the database, signed-in clients)

ap = argparse.ArgumentParser()
ap.add_argument('binary', nargs='?', default=str(ROOT / 'build/bin/netbox-cxx'))
ap.add_argument('--json', default='', help='also write the problems to this file')
ap.add_argument('--threads', default=6, type=int)
opts = ap.parse_args()
ENV = {**os.environ, 'NBX_ROOT': str(ROOT)}
ADDRESSES = json.loads((ROOT / 'reference/addresses/ref.json').read_text())

# Addresses that are not answered on purpose: the reason is printed for each of them.
NAMED = [(r'^graphql', 'GraphQL: not in this server'),
         (r'^oauth/', 'OAuth/social login: later (SSO is off for now)'),
         (r'^plugins?/|^core/plugins/', 'plugins: not supported'),
         (r'^extras/scripts/|^extras/script-modules/|^api/extras/scripts/', 'Python scripts and reports: not supported'),
         (r'^static/|^media/|^__debug__', 'files served by the web server, not by the application'),
         (r'^api/.*/(sync|render-config|render)/?(\\..*)?$', 'POST only in NetBox too (an action; GET answers 405)'),
         (r'^extras/render/markdown/|^extras/dashboard/widgets/[^/]*/(configure|delete)/', 'POST only in NetBox too (the preview; a widget that a fresh demo does not have)'),
         (r'^api/users/tokens/provision', 'POST only in NetBox too (GET answers 405)'),
         (r'^api/dcim/connected-device', 'needs peer_device and peer_interface: 400 with the message of NetBox'),
         (r'^core/system/db-schema/|^htmx/|^media-failure/', 'an internal page of NetBox (schema, htmx helper, error image): not part of the API or the UI'),
         (r'^api/core/background-|^core/background-', 'a background job or worker (RQ): a fresh demo has none, so the id is unknown')]
# Parameters the original takes from the URL, as values that exist (or are the ones the original accepts) in a fresh demo.
PARAMS = {'queue_index': '0', 'association_id': '1', 'status': 'queued', 'backend': 'github', 'name': 'default', 'key': 'default'}


def model_key(app, name):
    """The catalog model of a list: its app, and its name without dashes, singular or plural."""
    words = name.replace('-', '')
    for key in CATALOG:
        model = key.split('.')[1]
        if key.split('.')[0] == app and words in (model, model + 's', model + 'es', model[:-1] + 'ies'):
            return key
    return f'{app}.{words}'


CATALOG = [line.split()[0] for line in subprocess.run([opts.binary, 'models'], capture_output=True, text=True, env=ENV).stdout.splitlines() if '.' in line]
_targets = {}
MODELS = json.loads((ROOT / 'spec/connections.json').read_text())['models']


def targets(key):
    """The relations of a model: field name -> "app.model" of the target, from our models."""
    if key not in _targets:
        text = subprocess.run([opts.binary, 'model', key], capture_output=True, text=True, env=ENV).stdout
        _targets[key] = {m[1]: m[2] for m in (re.match(r'\s+(\S+)\s+\S+.*?->\s+(\S+)\s*$', line) for line in text.splitlines()) if m}
    return _targets[key]


# Values for fields whose type alone is not enough (from compare_new.py).
OPTIONAL = {'encryption', 'authentication_algorithm', 'protocol', 'mode'}
LISTS = {'object_types': ['dcim.site'], 'event_types': ['object_created'], 'actions': ['view'], 'columns': ['id'], 'extra_choices': [['cmp', 'Cmp']], 'choice_colors': {}}
FORMAT = {'prefix': '10.99.0.0/24', 'address': '10.99.0.1/24', 'vid': 1, 'mac_address': '00:00:5e:00:53:01', 'payload_url': 'https://example.com/cmp', 'ports': [1],
          'username': 'cmp-user', 'end': 2, 'password': 'Correct-Horse-1', 'data': {'cmp': 1}, 'source_url': '/cmp/source'}
GENERIC = {('circuits.circuitgroupassignment', 'member_type'): 'circuits.circuit', ('ipam.service', 'parent_object_type'): 'dcim.device',
           ('extras.journalentry', 'assigned_object_type'): 'dcim.site', ('extras.eventrule', 'action_object_type'): 'extras.webhook',
           ('vpn.tunneltermination', 'termination_type'): 'dcim.interface', ('vpn.l2vpntermination', 'assigned_object_type'): 'ipam.vlan',
           ('ipam.fhrpgroupassignment', 'interface_type'): 'dcim.interface'}  # a generic relation: the type is named, its id is of an object of that type
ASKED = {('dcim.device', 'name'), ('dcim.coolingfeed', 'rack'), ('extras.configtemplate', 'tags'), ('vpn.ipsecpolicy', 'proposals'), ('vpn.ikepolicy', 'proposals'),
         ('virtualization.virtualmachine', 'cluster')}  # optional here, but a list needs it to be made (as NetBox's import asks)
FIXED = {'integer': 1, 'decimal': '1.0', 'boolean': False, 'datetime': '2026-01-01T00:00:00Z', 'date': '2026-01-01', 'json': {}}


class Skip(Exception):
    """This object cannot be made; the message says why."""


made, busy = {}, set()
paths = {}  # model key -> (app, list name) of our API
key_of = {}  # (app, list name) -> model key


def value(key, field, spec):
    """A value for one field of a model: a relation is made first; a choice takes its first value."""
    if field in LISTS:
        return LISTS[field]
    if (key, field) in GENERIC:
        return GENERIC[(key, field)]
    if field.endswith('_id') and (key, field[:-3] + '_type') in GENERIC:
        return ensure(GENERIC[(key, field[:-3] + '_type')])
    if (key, field) == ('extras.savedfilter', 'parameters'):
        return {'q': 'cmp'}
    if key == 'circuits.virtualcircuittermination' and field == 'interface':  # a virtual circuit terminates only on virtual interfaces
        return ensure('dcim.interface', slot='virtual interface', over={'type': 'virtual'})
    if key == 'wireless.wirelesslink' and field in ('interface_a', 'interface_b'):  # a wireless link needs wireless interfaces
        return ensure('dcim.interface', slot='wireless interface', over={'type': 'ieee802.11ax', 'name': 'cmp wireless'})
    if key.startswith('dcim.') and key.endswith('template') and field == 'device_type':  # a component template of a device type
        return ensure('dcim.devicetype')
    if field in ('tags', 'proposals') and key in ('extras.configtemplate', 'vpn.ipsecpolicy', 'vpn.ikepolicy'):
        return [ensure(targets(key)[field])]
    if key == 'dcim.interface' and field == 'type':  # virtual: a virtual circuit terminates only on virtual interfaces
        return 'virtual'
    if spec.get('choices'):
        first = next(c['value'] for c in spec['choices'] if c['value'] not in (None, ''))
        return [first] if spec['type'] in ('list', 'multiple choice') else first
    if field in ('object_type', 'assigned_object_type'):
        return 'dcim.site'
    if field in targets(key):
        return ensure(targets(key)[field])
    if field in FORMAT:
        return FORMAT[field]
    if spec['type'] in FIXED:
        return FIXED[spec['type']]
    if spec['type'] in ('string', 'slug'):
        return f'cmp-{key.replace(".", "-")}' if spec['type'] == 'slug' or field == 'slug' else f'cmp {key.split(".")[1]} {field}'
    raise Skip(f'{field}: type {spec["type"]} not known')


def ensure(key, slot=None, over=None):
    """Makes one object of the model key on our server, once (under the slot, if given); returns its id. over: fields to set."""
    slot = slot or key
    if slot in made:
        return made[slot]
    if key not in paths:
        raise Skip(f'{key}: no list in our API')
    if slot in busy:
        raise Skip(f'{key}: refers to itself')
    app, name = paths[key]
    status, data = s.api('GET', f'/api/{app}/{name}/?limit=1')
    if status == 200 and data.get('count') and not over:
        made[slot] = data['results'][0]['id']
        return made[slot]
    status, meta = s.api('OPTIONS', f'/api/{app}/{name}/')
    fields = meta.get('actions', {}).get('POST') if status == 200 else None
    if fields is None:
        raise Skip(f'{key}: no POST in the API')
    busy.add(slot)
    try:
        body = {f: value(key, f, spec) for f, spec in fields.items()
                if not spec.get('read_only') and (spec.get('required') or f in OPTIONAL or f in FORMAT or (key, f) in ASKED or (key, f) in GENERIC
                                                  or (key, f[:-3] + '_type') in GENERIC or (key.startswith('dcim.') and key.endswith('template') and f == 'device_type'))}
        body.update(over or {})
        status, data = s.api('POST', f'/api/{app}/{name}/', body)
        if status != 201:
            raise Skip(f'POST /api/{app}/{name}/: {status} {json.dumps(data)[:200]}')
        made[slot] = data['id']
        return made[slot]
    finally:
        busy.discard(slot)


def make_all():
    """One object of every list that has none; the reasons of those that cannot be made."""
    notes = {}
    for key in sorted(set(paths) | set(WEB_KEY.values())):
        try:
            ensure(key)
        except Skip as why:
            notes[key] = str(why)
    return notes


# ---- addresses ----
ALIAS = {'core/changelog': 'core.objectchange', 'core/object-types': 'core.objecttype', 'user/api-tokens': 'cmp token',
         'core/config-revisions': 'cmp config', 'dcim/virtual-chassis-members': 'cmp member'}  # a page's address -> the object made for it (a slot name if no list)
WEB_KEY = {m['list_path'].strip('/'): key for key, m in MODELS.items() if m.get('list_path')}  # a page's list where it differs from the API's


def first_id(prefix):
    """The id of the first object of the list with this address prefix (made before the asking, see make_all)."""
    prefix = prefix.strip('/')
    key = ALIAS.get(prefix) or key_of.get(tuple(prefix.split('/')[:2])) or WEB_KEY.get(prefix)
    return made.get(key)


local = threading.local()


def client():
    if not hasattr(local, 'c'):
        local.c = web.Client(s.port, 'admin', web.PASSWORD)
        local.c.cookie, local.c.csrf = s.cookie, s.csrf
    return local.c


def concrete(path):
    """The address with real values for its parameters: (address, None); or (None, (kind, reason)) where kind is
    named (not answered on purpose, see NAMED) or missing (no object of that kind in a fresh demo)."""
    clean = path.replace('^', '').replace('$', '').replace('\\Z', '')
    for pattern, reason in NAMED:
        if re.search(pattern, clean):
            return None, ('named', reason)
    clean = re.sub(r'\\\.\(\?P<format>[^)]*\)/\?$', '.json', clean)  # the .json format
    clean = clean.replace('/?', '/').replace('\\.', '.').replace('<drf_format_suffix:format>', '.json')
    # a primary key: the id of the first object of the list before it
    while True:
        m = re.search(r'<int:pk>|<int:job_pk>|\(\?P<pk>[^)]*\)|\(\?P<id>\[\^/\.\]\+\)', clean)
        if not m:
            break
        i = first_id(clean[:m.start()].removeprefix('api/'))
        if i is None:
            return None, ('missing', f'no object in {clean[:m.start()]}')
        clean = clean[:m.start()] + str(i) + clean[m.end():]
    clean = clean.replace('<uuid:id>', UUID)
    clean = re.sub(r'<(?:int|str):(\w+)>', lambda m: PARAMS.get(m[1], '1'), clean)
    clean = re.sub(r'\(\?P<(\w+)>[^)]*\)', lambda m: PARAMS.get(m[1], '1'), clean)
    if '<' in clean or '(' in clean or '[' in clean:
        return None, ('missing', f'parameter not known: {clean}')
    return '/' + clean, None


def ask_address(item):
    path, name = item
    clean, why = concrete(path)
    if clean is None:
        return why[0], why[1], path, name
    try:
        status, _ = client().ask('GET', clean)
    except Exception as e:  # keep going; the error is reported
        return 'error', repr(e)[:80], path, name
    return status, clean, path, name


# ---- filters ----
DATE_TIME = '2026-01-01T00:00:00Z'
UUID = '00000000-0000-0000-0000-000000000000'
_rows, _choices = {}, {}


def listing(path):
    """The first rows of a list of ours, as dictionaries."""
    if path not in _rows:
        status, data = client().api('GET', path + '?limit=20')
        _rows[path] = data['results'] if status == 200 and isinstance(data, dict) else []
    return _rows[path]


def choices_of(path, field):
    """The choice values of a writable field of a list, from its REST metadata."""
    if path not in _choices:
        status, meta = client().api('OPTIONS', path)
        _choices[path] = meta.get('actions', {}).get('POST', {}) if status == 200 and isinstance(meta, dict) else {}
    spec = _choices[path].get(field, {})
    return [c['value'] for c in spec.get('choices', [])]


def candidates(api_path, key, filt, message):
    """Values that fit the filter, in the order they are tried; the message of the refusal says what it wants."""
    base = filt.split('__')[0]
    if 'valid date/time' in message:
        return [DATE_TIME]
    if 'valid date' in message:
        return ['2026-01-01']
    if 'UUID' in message:
        return [UUID]
    if 'time zone' in message:
        return ['UTC']
    if 'object types' in message:
        return ['dcim.site']
    if base == 'status' and api_path == '/api/core/data-sources/':  # read-only, so no POST choices: the status choices
        return ['new', 'completed']
    if base == 'status' and api_path == '/api/core/jobs/':
        return ['completed', 'failed']
    out = choices_of(api_path, base)
    rel = base[:-3] if base.endswith('_id') else base
    rels = targets(key) if key else {}
    if not out and '_' in rel and rel.split('_', 1)[0] in rels:  # device_status: the choice of the related object's field
        target = rels[rel.split('_', 1)[0]]
        out = choices_of('/api/%s/%s/' % paths[target], rel.split('_', 1)[1]) if target in paths else []
    target = rels.get(rel) or rels.get(rel + 's')  # a relation or the many-to-many named in the plural
    if target is None:  # a filter through another relation (site of an interface): the model of that name
        target = next((k for k in paths if k.split('.')[1] == rel.replace('_', '')), None)
    if target in paths:
        target_path = '/api/%s/%s/' % paths[target]
        for r in listing(target_path):
            out.append(r['id'] if base.endswith('_id') else (r.get('slug') or r.get('name') or r['id']))
    for r in listing(api_path):
        v = r.get(base)
        out.append(v.get('slug', v.get('id')) if isinstance(v, dict) else v)
    return [v for v in dict.fromkeys(out) if v is not None and v != '']


# ---- filters that ignore their value: a value that fits no object must give 0 (negations: all of them) ----
NEGATED = ('n', 'nic', 'nie', 'niew', 'nisw')
FITS_NOTHING = {'gte': ['999999999', '2999-01-01'], 'gt': ['999999999', '2999-01-01'], 'lte': ['-1', '1900-01-01'],
                'lt': ['-1', '1900-01-01'], 'after': ['2999-01-01'], 'before': ['1900-01-01']}
TEXT = ['zzz-no-such-value', '999999999']


def count(path, query=''):
    """(status, count) of a list of ours, with a limit of 1 row."""
    status, text = client().ask('GET', path + '?limit=1' + query)
    try:
        data = json.loads(text)
    except ValueError:
        return status, None
    return status, data.get('count') if isinstance(data, dict) else None


def judge(path, filt, total):
    """(class, detail): ok, suspect (gives the wrong count), refused (400 for every value), unjudged (empty list), error."""
    lookup = filt.split('__')[-1] if '__' in filt else ''
    if not lookup and filt.endswith(('_max', '_min')): lookup = 'lte' if filt.endswith('_max') else 'gte'  # unit_count_max: a bound
    if lookup == 'empty':
        t, f = count(path, '&' + urllib.parse.quote(filt) + '=true')[1], count(path, '&' + urllib.parse.quote(filt) + '=false')[1]
        if t is None or f is None: return 'refused', 'empty: not a boolean'
        return ('ok', '') if t + f == total else ('suspect', f'empty: true {t} + false {f} != {total}')
    if total == 0: return 'unjudged', 'empty list'
    want = total if lookup in NEGATED else 0
    for v in FITS_NOTHING.get(lookup, TEXT):
        status, got = count(path, '&' + urllib.parse.quote(filt) + '=' + urllib.parse.quote(v))
        if status == 200 and got is not None:
            return ('ok', '') if got == want else ('suspect', f"{v!r} gives {got} of {total}, want {want}")
        if status != 400: return 'error', f'{status} for {v!r}'
    return 'refused', f'400 for {FITS_NOTHING.get(lookup, TEXT)}'


def ask_nothing(item):
    api_path, filt = item
    path = '/' + api_path.replace('^', '').replace('$', '')
    try:
        status, total = count(path)
        if status != 200 or total is None: return 'error', f'list {status}', path, filt
        return (*judge(path, filt, total), path, filt)
    except Exception as e:
        return 'error', repr(e)[:80], path, filt


def ask_filter(item):
    api_path, filt = item
    path = '/' + api_path.replace('^', '').replace('$', '')
    app, name = path.removeprefix('/api/').strip('/').split('/')[:2]
    key = key_of.get((app, name))
    q = '?limit=1&' + urllib.parse.quote(filt) + '='
    try:
        status, text = client().ask('GET', path + q + '1')
        if status == 200:
            return status, path, filt, '1'
        if status != 400:
            return status, path, filt, text[:200]
        tried = ['1']
        for v in candidates(path, key, filt, text)[:8]:
            status, text = client().ask('GET', path + q + urllib.parse.quote(str(v)))
            tried.append(str(v))
            if status == 200:
                return status, path, filt, str(v)
        return status, path, filt, f'{text[:150]} (tried {", ".join(tried[:4])})'
    except Exception as e:
        return 'error', path, filt, repr(e)[:80]


def png(w, h):
    """A small picture (red), as PNG bytes."""
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    raw = b''.join(b'\x00' + b'\xff\x00\x00' * w for _ in range(h))
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b'')


def make_extra():
    """Objects that a list cannot make by its POST: a data file (a sync of a local data source on the tools folder), an image
    attachment (an upload), a config revision (the settings form), a virtual chassis member (a device in a chassis)."""
    source = ensure('core.datasource', slot='cmp source', over={'name': 'cmp source', 'type': 'local', 'source_url': 'file://' + str(ROOT / 'tools')})
    s.api('POST', f'/api/core/data-sources/{source}/sync/')
    for _ in range(300):
        if s.api('GET', f'/api/core/data-sources/{source}/')[1]['status']['value'] not in ('queued', 'syncing'):
            break
        time.sleep(0.1)
    files = s.api('GET', '/api/core/data-files/?limit=1')[1]['results']
    if files:
        made['core.datafile'] = files[0]['id']
    boundary, site = 'cmpboundary', ensure('dcim.site')
    fields = {'object_type': 'dcim.site', 'object_id': str(site), 'name': 'cmp'}
    body = b''.join(f'--{boundary}\r\nContent-Disposition: form-data; name="{k}"\r\n\r\n{v}\r\n'.encode() for k, v in fields.items())
    body += (f'--{boundary}\r\nContent-Disposition: form-data; name="image"; filename="cmp.png"\r\nContent-Type: image/png\r\n\r\n').encode()
    body += png(4, 3) + f'\r\n--{boundary}--\r\n'.encode()
    status, text = s.ask('POST', '/api/extras/image-attachments/', body, headers={'Content-Type': f'multipart/form-data; boundary={boundary}'})
    if status == 201:
        made['extras.imageattachment'] = json.loads(text)['id']
    page, form = s.page('/core/config-revisions/add/')[1], {}  # the settings form as a browser sends it: its own fields, as they are
    for tag in re.findall(r'<input\b[^>]*>', page):
        name = re.search(r'name="([^"]+)"', tag)
        if name and name[1] != 'csrf' and ('type="checkbox"' not in tag or ' checked' in tag):  # a box that is not ticked is not sent
            form[name[1]] = re.search(r'value="([^"]*)"', tag)[1] if 'value="' in tag else ''
    form.update({n: body for n, body in re.findall(r'<textarea[^>]*name="([^"]+)"[^>]*>(.*?)</textarea>', page, re.S)})
    s.ask('POST', '/core/config-revisions/add/?comment=cmp', form=form)
    revisions = re.findall(r'/core/config-revisions/(\d+)/', s.page('/core/config-revisions/')[1])
    if revisions:
        made['cmp config'] = int(revisions[0])
    me = s.api('GET', '/api/users/users/?username=admin')[1]['results'][0]['id']  # the token of the person who signs in
    ensure('users.token', slot='cmp token', over={'user': me})
    chassis = ensure('dcim.virtualchassis', slot='cmp chassis')
    made['cmp member'] = ensure('dcim.device', slot='cmp member', over={'virtual_chassis': chassis, 'vc_position': 50})


# ---- the run ----
with web.Site(opts.binary, database=str(ROOT / 'reference/demo.sqlite')) as s:
    lists = s.api('GET', '/api/')[1]
    for app in lists:
        if app in ('status', 'authentication-check'):
            continue
        for name in s.api('GET', f'/api/{app}/')[1]:
            key = model_key(app, name)
            paths[key] = (app, name)
            key_of[(app, name)] = key
    notes = make_all()
    make_extra()
    print(f'made: {len(made)} objects of {len(paths)} types; {len(notes)} types without an object:')
    for key, why in sorted(notes.items()):
        print(f'   {key}: {why[:160]}')

    problems = []
    with concurrent.futures.ThreadPoolExecutor(opts.threads) as ex:
        res = list(ex.map(ask_address, ADDRESSES['urls']))
    counts = collections.Counter(str(r[0]) for r in res)
    print('addresses:', len(res), dict(counts))
    named = collections.Counter(r[1] for r in res if r[0] == 'named')  # reason
    for reason, n in named.most_common():
        print(f'   named {n}: {reason}')
    for status, where, path, name in res:
        if status in (200, 302, 303, 'named'):
            continue
        problems.append({'kind': 'address', 'status': str(status), 'path': path, 'name': name, 'asked': where})
    for p in problems:
        print(f"   {p['status']:>6} {p['asked']}  ({p['name']})")

    with concurrent.futures.ThreadPoolExecutor(opts.threads) as ex:
        todo = [(p, f) for p, fs in ADDRESSES['filters'].items() if 'format' not in p for f in fs]
        fres = list(ex.map(ask_filter, todo))
    print('filters:', len(fres), dict(collections.Counter(str(r[0]) for r in fres)))
    for status, path, filt, text in fres:
        if status != 200:
            problems.append({'kind': 'filter', 'status': str(status), 'path': path, 'filter': filt, 'answer': text})
    for reason, n in collections.Counter(re.sub(r"'[^']*'|\"[a-z_]+__?[a-z_]*\"", 'X', p['answer'])[:110] for p in problems if p['kind'] == 'filter').most_common(12):
        print(f'   {n} {reason}')
    with concurrent.futures.ThreadPoolExecutor(opts.threads) as ex:
        nothing = list(ex.map(ask_nothing, todo))
    print('filters, a value that fits nothing:', dict(collections.Counter(r[0] for r in nothing)))
    for cls, why in collections.Counter((r[0], r[1].split(' gives')[0].split(' for')[0]) for r in nothing if r[0] not in ('ok', 'suspect')).most_common():
        print(f'   {cls[0]} {cls[1]}: {why}')
    for cls, why, path, filt in sorted((r for r in nothing if r[0] == 'suspect'), key=lambda r: (r[2], r[3])):
        print(f'   suspect {path} {filt}: {why}')
    for r in nothing:
        if r[0] != 'ok': problems.append({'kind': 'nothing', 'class': r[0], 'path': r[2], 'filter': r[3], 'why': r[1]})
    if opts.json:
        pathlib.Path(opts.json).write_text(json.dumps(problems, indent=1))
    bad = [p for p in problems if p['kind'] == 'address']
    print(f'{len(bad)} addresses not answered, {len(problems) - len(bad)} filters refused')
