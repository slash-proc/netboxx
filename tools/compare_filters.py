#!/usr/bin/env python3
"""Ask the reference NetBox and our server the same filtered lists on the demo data and compare status, count and ids.

  compare_filters.py --port 8023                 compare with the recorded answers (needs NBX_ADMIN_PASSWORD for our server)
  compare_filters.py --record                    first ask a running reference NetBox what is not recorded yet
  compare_filters.py --port 8023 --only dcim.device [--show 20]

The questions are made from the filters in spec/connections.json and values found in reference/demo.sqlite. The reference's answers
are kept in reference/filters/. Exit status 1 if anything differs that explained() does not name.
"""
import argparse
import collections
import concurrent.futures as cf
import http.cookiejar
import json
import pathlib
import re
import sqlite3
import sys
import threading
import urllib.error
import urllib.parse
import urllib.request

ap = argparse.ArgumentParser()
ap.add_argument('--port', type=int)
ap.add_argument('--record', action='store_true')
ap.add_argument('--only', help='one model')
ap.add_argument('--show', type=int, default=40)
opts = ap.parse_args()
ROOT = pathlib.Path(__file__).resolve().parent.parent
REF, OURS = 'http://127.0.0.1:18000', f'http://127.0.0.1:{opts.port}'
cache = ROOT / 'reference/filters'
cache.mkdir(parents=True, exist_ok=True)
spec = json.loads((ROOT / 'spec/connections.json').read_text())['models']
shape = {f"{m['app']}.{m['name']}": m for m in json.loads((ROOT / 'spec/netbox.json').read_text())['models']}
db = sqlite3.connect(f"file:{ROOT / 'reference/demo.sqlite'}?mode=ro", uri=True)
db.row_factory = sqlite3.Row
db.text_factory = lambda b: b.decode(errors='replace')

# --- finding values ---

tables, types = {}, {f'{a}.{m}': i for i, a, m in db.execute('SELECT id, app_label, model FROM django_content_type')}
keys = {i: k for k, i in types.items()}


def rows(key):
    if key not in tables:
        try:
            tables[key] = {r[0]: dict(r) for r in db.execute(f'SELECT id AS _pk, * FROM "{shape[key]["table"]}"')}
        except sqlite3.Error:
            tables[key] = {}
    return tables[key]


def field(key, name):
    return next((f for f in shape[key]['fields'] if name in (f['name'], f['column'])), None)


joined = {}


def join(table, near):
    if (table, near) not in joined:
        joined[table, near] = d = collections.defaultdict(list)
        for r in db.execute(f'SELECT * FROM "{table}"'):
            d[r[near]].append(dict(r))
    return joined[table, near]


def step(key, row, name):
    """The related (model, row)s one step along a relation."""
    f = field(key, name)
    if f and f.get('to') and f['name'] == name:
        other = rows(f['to']).get(row[f['column']])
        return [(f['to'], other)] if other else []
    for g in shape[key].get('generic_fks', []):
        if g['name'] == name:
            to = keys.get(row[field(key, g['type_field'])['column']])
            other = rows(to).get(row[field(key, g['id_field'])['column']]) if to in shape else None
            return [(to, other)] if other else []
    if name == 'tags':
        return [('extras.tag', rows('extras.tag')[r['tag_id']]) for r in join('extras_taggeditem', 'object_id')[row['_pk']] if r['content_type_id'] == types[key]]
    for r in spec[key].get('reverse', []):
        if name not in (r['query_name'], r['accessor']):
            continue
        if 'type_field' in r:
            t, i = field(r['from'], r['type_field'])['column'], field(r['from'], r['id_field'])['column']
            return [(r['from'], x) for x in rows(r['from']).values() if x[t] == types[key] and x[i] == row['_pk']]
        if not r['many_to_many']:
            c = field(r['from'], r['field'])['column']
            return [(r['from'], x) for x in rows(r['from']).values() if x[c] == row['_pk']]
    return []


def found(key, path, limit=3):
    """Up to `limit` different values at the end of a path, as seen from this model's own rows."""
    out = []
    for row in rows(key).values():
        at = [(key, row)]
        parts = re.split(r'__(?!_)|(?<=[a-z])__(?=_)', path)
        for i, part in enumerate(parts):
            f = at and field(at[0][0], 'id' if part == 'pk' else part)
            if i == len(parts) - 1 and f and not (f.get('to') and f['name'] == part and False):
                for _, r in at:
                    v = r[f['column']]
                    if v is not None and v != '' and v not in out:
                        out.append(v)
                break
            at = [n for k, r in at for n in step(k, r, part)]
        if len(out) >= limit * 5:
            break
    return out[:: max(1, len(out) // limit)][:limit]


def ip(blob, mask=True):
    import ipaddress
    return str(ipaddress.ip_address(bytes(blob[1:-1]))) + (f'/{blob[-1]}' if mask else '')


def plain(v):
    return ip(v) if isinstance(v, bytes) else str(v)


# --- the questions ---

def ids(key, n=3):
    all_ = list(rows(key))
    return [str(i) for i in all_[:: max(1, len(all_) // n)][:n]]


def names(key, column, n=3):
    all_ = [r[column] for r in rows(key).values() if r[column]]
    return [str(i) for i in all_[:: max(1, len(all_) // n)][:n]]


def pairs(name, values, none=(), wrong=()):
    values = [str(v) for v in values]
    out = [[(name, v)] for v in values]
    if len(values) > 1:
        out.append([(name, values[0]), (name, values[-1])])
    return out + [[(name, v)] for v in [*none, *wrong]]


BIG = '99999999'
part = {'consoleport_id': 'dcim.consoleport', 'consoleserverport_id': 'dcim.consoleserverport', 'powerport_id': 'dcim.powerport', 'poweroutlet_id': 'dcim.poweroutlet',
        'interface_id': 'dcim.interface', 'frontport_id': 'dcim.frontport', 'rearport_id': 'dcim.rearport', 'powerfeed_id': 'dcim.powerfeed', 'circuittermination_id': 'circuits.circuittermination'}
nets = ['10.112.128.0/17', '10.112.0.0/15', '10.112.129.0/24', '192.168.0.0/16', '172.16.0.0/22', '2001:db8::/32', '0.0.0.0/0', '10.112.129.5', '10.112.129.77/24', '::/0', '999.1.1.1', 'abc']


def by_method(key, name, method):
    """Values for the filters NetBox implements by hand."""
    if method == 'search':
        texts = ['a', 'zzqqxx', '10.112', '10.112.129.0/24', '10.112.129.5', '64512', '1', ' ', ' a ', '%', 'A_', "o'b"]
        for f in shape[key]['fields']:
            for v in found(key, f['name'], 1) if not f.get('to') else []:
                texts += [v[1:7].strip(), v] if isinstance(v, str) and len(v) < 60 and v.strip() else []
                texts += [ip(v), ip(v, False)] if isinstance(v, bytes) else []
        for path in ('device__name', 'manufacturer__name', 'virtual_chassis__name', 'rack__name', 'user__username', 'circuit__cid', 'group__name', 'terminations__xconnect_id', 'members__name', 'contact__name', 'role__name',
                     'tunnel__name', 'power_panel__name', 'l2vpn__name', 'tag__name', 'asns__asn', 'primary_ip4__address', 'policy__name', 'virtual_circuit__cid'):
            try:
                texts += [plain(v).split('/')[0] for v in found(key, path, 1)]
            except (KeyError, TypeError):
                pass
        return [[(name, t)] for t in dict.fromkeys(texts)]
    if method == 'filter_by_request':
        some = [r['request_id'] for r in db.execute('SELECT DISTINCT request_id FROM core_objectchange WHERE changed_object_type_id = ?', (types[key],))][:2]
        return pairs(name, some, ['00000000-0000-0000-0000-000000000000'], ['nonsense'])
    if name in part:
        used = [str(i) for i, in db.execute('SELECT termination_id FROM dcim_cabletermination WHERE termination_type_id = ? LIMIT 2', (types[part[name]],))]
        return pairs(name, used or ids(part[name]), [BIG], ['x'])
    if method in ('filter_by_cable_end_a', 'filter_by_cable_end_b'):
        return pairs(name, [i for i, in db.execute('SELECT termination_id FROM dcim_cabletermination ORDER BY id LIMIT 3')], [BIG], ['x'])
    if method == 'filter_by_termination':
        to = {'site': 'dcim.site', 'rack': 'dcim.rack', 'location': 'dcim.location', 'device': 'dcim.device'}[name.removesuffix('_id')]
        c = {'device_id': 'dcim.device', 'device': 'dcim.device'}.get(name, to)
        used = [i for i, in db.execute(f'SELECT DISTINCT _{name.removesuffix("_id")}_id FROM dcim_cabletermination WHERE _{name.removesuffix("_id")}_id IS NOT NULL LIMIT 3')]
        return pairs(name, used if name.endswith('_id') else [rows(c)[i]['slug' if name == 'site' else 'name'] for i in used], [BIG])
    if name in ('device', 'virtual_machine', 'virtual_chassis_member', 'virtual_chassis_member_or_master'):
        to = 'virtualization.virtualmachine' if name == 'virtual_machine' else 'dcim.device'
        chassis = [r['name'] for r in rows('dcim.device').values() if r['virtual_chassis_id']] if to == 'dcim.device' else []
        return pairs(name, [*names(to, 'name', 4), *chassis[:3]], ['nobody'])
    if name in ('device_id', 'virtual_machine_id', 'virtual_chassis_member_id', 'virtual_chassis_member_or_master_id'):
        to = 'virtualization.virtualmachine' if name == 'virtual_machine_id' else 'dcim.device'
        chassis = [i for i, r in rows('dcim.device').items() if r['virtual_chassis_id']] if to == 'dcim.device' else []
        used = [i for i, in db.execute('SELECT DISTINCT i.%s FROM ipam_ipaddress a JOIN %s i ON i.id = a.assigned_object_id WHERE a.assigned_object_type_id = ? LIMIT 3' % (
            ('virtual_machine_id', 'virtualization_vminterface') if 'machine' in name else ('device_id', 'dcim_interface')), (types['virtualization.vminterface' if 'machine' in name else 'dcim.interface'],))]
        return pairs(name, [*ids(to, 4), *chassis[:3], *used], [BIG], ['x'])
    if name in ('circuit', 'virtual_circuit'):
        return pairs(name, names('circuits.' + name.replace('_', ''), 'cid'), ['none'])
    if name in ('circuit_id', 'virtual_circuit_id', 'provider_id', 'fhrpgroup_id'):
        return pairs(name, ids({'circuit_id': 'circuits.circuit', 'virtual_circuit_id': 'circuits.virtualcircuit', 'provider_id': 'circuits.provider', 'fhrpgroup_id': 'ipam.fhrpgroup'}[name]), [BIG], ['x'])
    if name in ('provider', 'region', 'site') and method != 'filter_scope':
        return pairs(name, names({'provider': 'circuits.provider', 'region': 'dcim.region', 'site': 'dcim.site'}[name], 'slug'), ['none'])
    if name in ('region_id', 'site_id'):
        return pairs(name, ids('dcim.' + name[:-3]), [BIG], ['x'])
    if method == 'filter_scope':
        return pairs(name, [*found(key, 'scope_id', 3), *range(1, 6)], [BIG], ['x'])
    if name in ('present_in_vrf', 'present_in_vrf_id'):
        return [[(name, v)] for v in (names('ipam.vrf', 'rd', 4) if name.endswith('vrf') else ids('ipam.vrf', 4)) + [BIG, 'x']]
    if name in ('within', 'within_include', 'contains', 'prefix'):
        used = [plain(v) for f in ('prefix', 'start_address') if field(key, f) for v in found(key, f, 4)]
        return [[(name, v)] for v in nets + used] + ([[(name, used[0]), (name, used[-1])], [(name, used[0]), (name, 'abc')]] if used else [])
    if method == 'search_by_parent':
        return [[('parent', v)] for v in nets] + [[('parent', nets[2]), ('parent', nets[3])], [('parent', nets[2]), ('parent', 'abc')]]
    if method == 'filter_address':
        used = [v for v in found(key, name, 3)]
        return [[(name, v)] for u in used for v in (ip(u), ip(u, False), ip(u, False) + '/31')] + ([[(name, ip(used[0])), (name, ip(used[-1], False))], [(name, ip(used[0])), (name, 'abc')]] if used else []) + [[(name, 'abc')], [(name, '203.0.113.9')]]
    if name in ('vlan_id', 'interface_id', 'vminterface_id', 'available_on_device', 'available_on_virtualmachine', 'available_at_site', 'available_at_site_group', 'available_for_device_type'):
        to = {'vlan_id': 'ipam.vlan', 'interface_id': 'dcim.interface', 'vminterface_id': 'virtualization.vminterface', 'available_on_device': 'dcim.device', 'available_on_virtualmachine': 'virtualization.virtualmachine',
              'available_at_site': 'dcim.site', 'available_at_site_group': 'dcim.sitegroup', 'available_for_device_type': 'dcim.devicetype'}[name]
        extra = [str(i) for i, r in rows(to).items() if r.get('untagged_vlan_id')][:2]
        if name == 'vlan_id':
            extra = [str(i) for i, in db.execute('SELECT DISTINCT untagged_vlan_id FROM dcim_interface WHERE untagged_vlan_id IS NOT NULL UNION SELECT vlan_id FROM dcim_interface_tagged_vlans LIMIT 4')]
        return [[(name, v)] for v in ids(to, 8) + extra + [BIG, 'x', 'null']]
    if name == 'vlan':
        return [[(name, v)] for v in names('ipam.vlan', 'vid', 6) + ['4094', 'x']]
    if method.startswith('filter_related_to_site'):
        return pairs(name, ids('dcim.site', 5), [], [BIG, 'x'])
    if method == 'filter_related_ip':
        return pairs(name, ids('ipam.ipaddress', 4), [], [BIG, 'x'])
    if name == 'kind':
        return [[(name, v)] for v in ('physical', 'virtual', 'wireless', 'Virtual ', 'other')]
    if name.startswith('port_mappings'):
        return pairs(name, ['tcp/80', 'TCP/0443', 'udp/53'], ['tcp/9', 'junk'])
    if name.startswith('protocol'):
        return pairs(name, ['tcp', 'udp', 'sctp'], [], ['icmp', 'null']) + [[(name, 'tcp'), ('port', '80')], [(name, 'udp'), ('port__gte', '50'), ('port__lt', '100')]]
    if name.startswith('port'):
        return pairs(name, ['80', '443', '53'], ['9'], ['x']) + [[(name, '80'), ('protocol', 'tcp')], [(name, '80'), ('protocol', 'udp')]]
    if name in ('content_type_id', 'for_object_type_id'):
        return pairs(name, [types['dcim.site'], types['dcim.device'], types['ipam.prefix']], [BIG], ['x'])
    if name == 'content_type':
        return pairs(name, ['dcim.site', 'dcim.Device', 'ipam.prefix'], ['x', 'a.b'])
    if name == 'event_type':
        return pairs(name, ['object_created', 'object_deleted'], ['x'])
    if name == 'features':
        return [[(name, v)] for v in ('tags', 'journaling', 'nope')]
    if name == 'choice':
        return pairs(name, ['a', 'b'])
    if name == 'choice_colors':
        return pairs(name, ['red', 'blue'], [], ['aa1409'])
    return [[(name, v)] for v in ('true', 'false', 'maybe')]  # yes or no


def by_field(key, f):
    """Values for a filter that NetBox declares, by its kind and lookup."""
    name, cls, path, lookup, _, _, to = f
    if cls == 'BooleanFilter' or lookup in ('isnull', 'empty'):
        return [[(name, v)] for v in ('true', 'false')]
    if 'ContentType' in cls:
        return pairs(name, [keys[v] for v in found(key, path + '_id' if '__' not in path else path + '_id')], ['x', 'a.b'])
    if to and not path.endswith('__' + to):
        path += '__' + to
    if 'Tree' in cls:
        path = path.removesuffix('__' + to) if to else path
        path += '__' + (to or 'id')
    try:
        values = [plain(v) for v in found(key, path)]
    except (KeyError, TypeError):
        values = []
    if 'DateTime' in cls:
        values = [v.replace('T', ' ').rstrip('Z') for v in values]
    if 'ArrayFilter' in cls or lookup in ('family', 'range_contains') or 'mask_length' in lookup:
        values = {'family': ['4', '6'], 'range_contains': ['100', '4000']}.get(lookup, ['24', '32', '11'])
        return [[(name, v)] for v in values + ['x']]
    if cls == 'NumberFilter':
        return [[(name, v)] for v in (values or ['1', '3']) + ['x']]
    if lookup in ('icontains', 'istartswith', 'iendswith', 'iexact', 'regex', 'iregex'):
        cut = {'icontains': lambda v: v[1:4].upper(), 'istartswith': lambda v: v[:3].upper(), 'iendswith': lambda v: v[-3:].upper(), 'iexact': str.upper}.get(lookup, lambda v: '^' + re.escape(v[:3]))
        return [[(name, cut(v))] for v in values[:2] if v.strip()] + [[(name, 'zzqq')]]
    if cls in ('ModelChoiceFilter', 'ChoiceFilter', 'CharFilter', 'DateTimeFilter', 'UUIDFilter', 'DurationFilter'):
        return [[(name, v)] for v in values[:3] + ['zzqq']]
    wrong = [BIG] if 'Model' in cls and not to else []
    out = pairs(name, values, [], wrong + ['zzqq'])
    if ('Model' in cls or cls in ('MultipleChoiceFilter', 'MultiValueCharFilter')) and 'Tag' not in cls and '__' not in name:
        out.append([(name, 'null')])
        if values:
            out.append([(name, 'null'), (name, values[0])])
    return out


SKIP = {'core.objecttype', 'core.backgroundtask', 'extras.script', 'extras.scriptmodule', 'extras.dashboard'}
questions = collections.OrderedDict()
for key, m in sorted(spec.items()):
    if key in SKIP or not m.get('api_path') or m.get('serializer') is None or not m.get('filters') or (opts.only and key != opts.only):
        continue
    asked, kinds = [], set()
    for f in m['filters']:
        if f[5]:
            if f[5] == 'filter_by_request' and (f[0] != 'modified_by_request' and not key.endswith(('.site', '.device'))):
                continue
            asked += by_method(key, f[0], f[5])
        elif not rows(key):
            if '__' not in f[0]:
                asked += by_field(key, f)[-1:]
        elif '__' in f[0]:  # each lookup once per kind of filter
            kind = (f[1], f[0].split('__')[-1])
            if kind in kinds:
                continue
            some = by_field(key, f)
            if len(some) > 1:
                kinds.add(kind)
            asked += some[:3]
        else:
            asked += by_field(key, f)
    if key == 'tenancy.tenant':
        for n, v in (('', 'INI04'), ('__ic', 'ini'), ('__n', 'INI04'), ('__isw', 'INI'), ('__empty', 'true'), ('__empty', 'false'), ('', 'null'), ('__nic', 'ini'), ('__regex', '^INI'), ('__ie', 'ini04'), ('', 'nope')):
            asked.append([('cf_cust_id' + n, v)])
    questions[key] = list(dict.fromkeys(urllib.parse.urlencode(q) for q in asked))


def sign_in(base):
    opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))
    env = dict(line.split('=', 1) for line in (ROOT / 'dev/netbox-ref/.env').read_text().split())
    page = opener.open(base + '/login/').read().decode()
    data = {'csrfmiddlewaretoken': re.search(r'name="csrfmiddlewaretoken" value="([^"]+)"', page)[1], 'username': 'admin', 'password': env['ADMIN_PASSWORD'], 'next': '/'}
    opener.open(urllib.request.Request(base + '/login/', urllib.parse.urlencode(data).encode(), {'Referer': base + '/login/'}))
    return opener


def ask(opener, base, key, query):
    url = f"{base}{spec[key]['api_path']}?limit=1000&fields=id&{query}"
    for _ in range(3):
        try:
            with opener.open(url, timeout=120) as r:
                a = json.loads(r.read())
                return [200, a['count'], [x.get('id') for x in a['results']]]
        except urllib.error.HTTPError as e:
            return [e.code, e.read().decode(errors='replace')[:300]]
        except OSError as e:
            why = str(e)
    return [0, why]


answers = {k: json.loads(p.read_text()) if (p := cache / f'{k}.json').exists() else {} for k in questions}
if opts.record:
    opener = sign_in(REF)
    lock = threading.Lock()
    todo = [(k, q) for k, qs in questions.items() for q in qs if q not in answers[k]]
    print('to record:', len(todo), flush=True)

    def one(kq):
        a = ask(opener, REF, *kq)
        with lock:
            answers[kq[0]][kq[1]] = a
    for start in range(0, len(todo), 400):
        with cf.ThreadPoolExecutor(4) as pool:
            list(pool.map(one, todo[start:start + 400]))
        for k in {k for k, _ in todo[start:start + 400]}:
            (cache / f'{k}.json').write_text(json.dumps(answers[k], separators=(',', ':')))
        print(min(start + 400, len(todo)), flush=True)
print('questions:', sum(map(len, questions.values())), 'answers:', collections.Counter(answers[k][q][0] for k, qs in questions.items() for q in qs if q in answers[k]))
if not opts.port:
    sys.exit()

# --- the comparison ---

sys.path.insert(0, str(ROOT / 'tools'))
from signin import sign_in as sign_in_here  # noqa: E402

UNORDERED = {'extras.taggeditem'}


def explained(key, query, ref, got):
    """Differences that are intended."""
    if ref[0] == 200 and got[0] == 400 and 'Enter true or false' in got[1]:
        return 'NetBox ignores a yes/no filter that is neither; we refuse it'
    if ref[0] == 200 and got[0] == 400 and 'use time_after' in got[1] or 'use created_after' in str(got[1]):
        return 'NetBox ignores a range of time without _after or _before; we refuse it'
    if ref[0] == got[0] == 200 and len(set(ref[2])) < len(ref[2]) and sorted(set(ref[2])) == sorted(got[2]):
        return 'NetBox lists the same object more than once'
    if key == 'extras.notificationgroup' and ref[0] == 200:
        return 'NetBox has no filters for notification groups in its API; we do'
    if 'Enter object types such as' in str(got[1]):
        return 'NetBox takes a malformed object type to mean any type; we refuse it'
    if ref[0] == 500 and got[0] in (200, 400):
        return 'NetBox fails with an internal error'
    return None


mine = sign_in_here(OURS)
todo = [(k, q) for k, qs in questions.items() for q in qs if q in answers[k]]
with cf.ThreadPoolExecutor(8) as pool:
    ours = list(pool.map(lambda kq: ask(mine, OURS, *kq), todo))
same, matching, reasons, wrong = 0, 0, collections.Counter(), []
for (k, q), got in zip(todo, ours):
    ref = answers[k][q]
    if ref[0] == got[0] and (ref[0] != 200 or (ref[1] == got[1] and (sorted(ref[2]) == sorted(got[2]) if k in UNORDERED or ref[1] > 1000 else ref[2] == got[2]))):
        same += 1
        matching += ref[0] == 200 and ref[1] > 0
    elif why := explained(k, q, ref, got):
        reasons[why] += 1
    else:
        wrong.append((k, q, ref, got))
print(f'identical: {same}/{len(todo)} ({matching} of them with objects found), explained: {dict(reasons)}, different: {len(wrong)}')
groups = collections.defaultdict(list)
for w in wrong:
    groups[re.sub(r'=[^&]*', '', w[1]), w[2][0], w[3][0]].append(w)
for (names_, a, b), ws in sorted(groups.items(), key=lambda g: -len(g[1]))[:opts.show]:
    k, q, ref, got = ws[0]
    brief = lambda r: f'{r[1]} {str(r[2][:6])}' if r[0] == 200 else f'{r[0]} {r[1][:110]}'
    print(f'{len(ws):4} {names_}: {k}?{q}\n       netbox {brief(ref)}\n       ours   {brief(got)}')
sys.exit(bool(wrong))
