#!/usr/bin/env python3
"""Make the same changes in the reference NetBox and here, then compare every answer and both databases.

  compare_writes.py record   run the steps on the reference (needs Docker); keeps everything in reference/writes/
  compare_writes.py check    run them on our server and compare; needs only the recording
Options for check: --binary PATH  --show TEXT (print steps whose name contains it)
"""
import argparse, collections, difflib, json, pathlib, re, shutil, socket, sqlite3, subprocess, sys, tempfile, time, urllib.error, urllib.request

ap = argparse.ArgumentParser()
ap.add_argument('what', choices=['record', 'check'])
ap.add_argument('--binary', default='build/dev/netbox-cxx')
ap.add_argument('--show', default='')
ap.add_argument('--set', default='first', choices=['first', 'more', 'moves'], help='which steps: those built from the demo data, one of every other type, or modules on the move and split ports')
opts = ap.parse_args()
ROOT = pathlib.Path(__file__).resolve().parent.parent
KEEP = ROOT / 'reference/writes' / opts.set
KEEP.mkdir(parents=True, exist_ok=True)
models = json.loads((ROOT / 'spec/connections.json').read_text())
serializers, models = models['serializers'], models['models']
password = dict(l.split('=', 1) for l in (ROOT / 'dev/netbox-ref/.env').read_text().split())['ADMIN_PASSWORD']


class Client:
    def __init__(self, base):
        self.base, self.auth = base, {}
        status, t = self.ask('POST', '/api/users/tokens/provision/', {'username': 'admin', 'password': password})
        assert status == 201, (status, t)
        self.auth = {'Authorization': f"Bearer nbt_{t['key']}.{t['token']}"}

    def ask(self, method, path, body=None):
        r = urllib.request.Request(self.base + path, None if body is None else json.dumps(body).encode(), {'Content-Type': 'application/json', **self.auth}, method=method)
        try:
            with urllib.request.urlopen(r, timeout=120) as a:
                status, text = a.status, a.read().decode()
        except urllib.error.HTTPError as e:
            status, text = e.code, e.read().decode()
        text = text.replace(self.base, 'HOST')
        try:
            return status, json.loads(text) if text else None
        except ValueError:
            return status, text[:300]


# ---- the steps: a generator that is sent each answer, so later steps can use earlier ones ----

SKIP = {'users.token', 'users.userconfig', 'core.datasource', 'extras.imageattachment', 'extras.script', 'extras.taggeditem', 'dcim.cabletermination', 'extras.notification', 'extras.subscription', 'extras.bookmark', 'core.job', 'core.datafile', 'core.objectchange', 'core.objecttype'}


def writable(key, obj):
    """An object as the API shows it, turned into what one would send to make it."""
    out = {}
    for f in serializers[models[key]['serializer']]['fields']:
        name = f['name']
        if f.get('read_only') or name not in obj:
            continue
        v = obj[name]
        if name in ('a_terminations', 'b_terminations'):
            v = [{'object_type': x['object_type'], 'object_id': x['object_id']} for x in v]
        elif f['class'] == 'ImageField':
            continue
        elif isinstance(v, dict) and 'value' in v and 'label' in v:
            v = v['value']
        elif isinstance(v, dict) and 'id' in v and 'url' in v:
            v = v['id']
        elif isinstance(v, list) and v and isinstance(v[0], dict) and 'id' in v[0]:
            v = [{'name': x['name']} for x in v] if name == 'tags' else [x['id'] for x in v]
        elif isinstance(v, list) and v and isinstance(v[0], dict) and 'value' in v[0]:
            v = [x['value'] for x in v]
        elif name == 'custom_fields':
            v = {k: x['id'] if isinstance(x, dict) and 'id' in x else [y['id'] if isinstance(y, dict) else y for y in x] if isinstance(x, list) else x for k, x in v.items()}
        out[name] = v
    return out


def steps():
    api = {k: m['api_path'] for k, m in models.items() if m.get('api_path') and m.get('serializer') is not None and k not in SKIP}
    first = {}
    for key, path in sorted(api.items()):
        names = {f['name'] for f in serializers[models[key]['serializer']]['fields'] if not f.get('read_only')}
        yield f'{key} create from nothing', 'POST', path, {}
        _, page = yield f'{key} read', 'GET', path + '?limit=3', None
        if not isinstance(page, dict) or not page.get('results'):
            continue
        obj = first[key] = page['results'][0]
        yield f'{key} copy as it is', 'POST', path, writable(key, obj)
        copy = writable(key, obj)
        for f in ('name', 'slug', 'cid', 'model', 'label', 'ssid', 'username', 'prefix', 'address', 'vid', 'asn', 'group_id', 'identifier'):
            if f in copy and copy[f] is not None:
                copy[f] = 'zz-copy' if isinstance(copy[f], str) and f not in ('prefix', 'address') else 3999 if isinstance(copy[f], int) else ('198.18.77.0/24' if f == 'prefix' else '198.18.77.9/24')
        for f in ('asset_tag', 'serial', 'position', 'primary_ip4', 'primary_ip6', 'oob_ip', 'installed_device'):
            copy.pop(f, None)
        _, made = yield f'{key} copy under another name', 'POST', path, copy
        one = f"{path}{obj['id']}/"
        if 'description' in names:
            yield f'{key} describe', 'PATCH', one, {'description': 'changed'}
        if 'tags' in names:
            yield f'{key} tag', 'PATCH', one, {'tags': [{'name': 'Alpha'}, {'slug': 'bravo'}]}
            yield f'{key} untag', 'PATCH', one, {'tags': []}
        yield f'{key} save unchanged', 'PATCH', one, {}
        yield f'{key} put', 'PUT', one, writable(key, obj)
        for f, bad in (('name', ''), ('slug', 'a b'), ('status', 'nonsense'), ('site', 99999), ('tenant', {'name': 'nobody'}), ('color', 'red')):
            if f in names:
                yield f'{key} wrong {f}', 'PATCH', one, {f: bad}
        if isinstance(made, dict) and 'id' in made:
            yield f'{key} delete the copy', 'DELETE', f"{path}{made['id']}/", None
    yield from story()
    for key, path in sorted(api.items(), reverse=True):  # what goes along, and what stands in the way
        if key in first and key not in ('users.user',):
            yield f'{key} delete', 'DELETE', f"{path}{first[key]['id']}/", None


def story():
    """Things that touch more than one object."""
    d = '/api/dcim/'
    def iface(n): return [{'object_type': 'dcim.interface', 'object_id': n}]
    _, site = yield 'story site', 'POST', d + 'sites/', {'name': 'Zed', 'slug': 'zed', 'region': 1, 'time_zone': 'Europe/Rome'}
    _, room = yield 'story location', 'POST', d + 'locations/', {'name': 'Room', 'slug': 'room', 'site': site['id']}
    _, inner = yield 'story inner location', 'POST', d + 'locations/', {'name': 'Cage', 'slug': 'cage', 'site': site['id'], 'parent': room['id']}
    _, rack = yield 'story rack', 'POST', d + 'racks/', {'name': 'Z1', 'site': site['id'], 'location': inner['id'], 'u_height': 42}
    devices = []
    _, types = yield 'story device types', 'GET', d + 'device-types/?limit=20', None
    for i, t in enumerate(types['results']):
        s, made = yield f"story device of type {t['model']}", 'POST', d + 'devices/', {'name': f'zd{i}', 'site': site['id'], 'rack': rack['id'], 'role': 1, 'device_type': t['id']}
        if s == 201:
            devices.append(made)
    a, b = devices[0], devices[1]
    yield 'story device in rack', 'PATCH', d + f"devices/{a['id']}/", {'position': 40, 'face': 'front'}
    yield 'story device on top of it', 'PATCH', d + f"devices/{b['id']}/", {'position': 40, 'face': 'front'}
    yield 'story location to another site', 'PATCH', d + f"locations/{room['id']}/", {'site': 1}
    ports = {}
    for x in devices:
        _, p = yield f"story ports of {x['name']}", 'GET', d + f"interfaces/?device_id={x['id']}&limit=8", None
        ports[x['id']] = [q for q in p['results'] if q['type']['value'] not in ('virtual', 'lag', 'bridge') and 'wireless' not in q['type']['value'] and '802.11' not in q['type']['value']]
    ready = [ports[x['id']] for x in devices if len(ports[x['id']]) >= 3]
    p, q = ready[0], ready[1]
    _, c1 = yield 'story cable', 'POST', d + 'cables/', {'a_terminations': iface(p[0]['id']), 'b_terminations': iface(q[0]['id']), 'length': 3, 'length_unit': 'ft', 'color': 'aa1409'}
    yield 'story port with cable', 'GET', d + f"interfaces/{p[0]['id']}/", None
    yield 'story same port again', 'POST', d + 'cables/', {'a_terminations': iface(p[0]['id']), 'b_terminations': iface(q[1]['id'])}
    yield 'story cable planned', 'PATCH', d + f"cables/{c1['id']}/", {'status': 'planned'}
    yield 'story cable moved', 'PATCH', d + f"cables/{c1['id']}/", {'b_terminations': iface(q[1]['id']), 'status': 'connected'}
    yield 'story cable deleted', 'DELETE', d + f"cables/{c1['id']}/", None
    yield 'story port to nowhere', 'POST', d + 'cables/', {'a_terminations': iface(p[0]['id']), 'b_terminations': []}
    yield 'story mark connected', 'PATCH', d + f"interfaces/{p[1]['id']}/", {'mark_connected': True}
    yield 'story mac', 'PATCH', d + f"interfaces/{p[1]['id']}/", {'mac_address': '00:11:22:33:44:55'}
    yield 'story vlan without mode', 'PATCH', d + f"interfaces/{p[1]['id']}/", {'untagged_vlan': 1}
    yield 'story bad mode', 'PATCH', d + f"interfaces/{p[1]['id']}/", {'mode': 'tagged-all', 'tagged_vlans': [1]}
    dev = devices[0]['id']
    mine = ports[dev] or p
    _, ip = yield 'story address', 'POST', '/api/ipam/ip-addresses/', {'address': '198.18.5.5/24', 'assigned_object_type': 'dcim.interface', 'assigned_object_id': p[0]['id']}
    owner = p[0]['device']['id']
    yield 'story primary address', 'PATCH', d + f'devices/{owner}/', {'primary_ip4': ip['id']}
    yield 'story primary on the wrong device', 'PATCH', d + f"devices/{q[0]['device']['id']}/", {'primary_ip4': ip['id']}
    yield 'story move primary address', 'PATCH', f"/api/ipam/ip-addresses/{ip['id']}/", {'assigned_object_id': q[0]['id']}
    yield 'story delete primary address', 'DELETE', f"/api/ipam/ip-addresses/{ip['id']}/", None
    _, vc = yield 'story chassis', 'POST', d + 'virtual-chassis/', {'name': 'zvc', 'master': owner}
    yield 'story chassis member', 'PATCH', d + f"devices/{q[0]['device']['id']}/", {'virtual_chassis': vc['id'], 'vc_position': 2}
    yield 'story master leaves', 'PATCH', d + f'devices/{owner}/', {'virtual_chassis': None}
    yield 'story chassis deleted', 'DELETE', d + f"virtual-chassis/{vc['id']}/", None
    for text in ('10.99.0.0/16', '10.99.1.0/24', '10.99.1.0/25', '10.99.0.1/16', '10.99.1.0/24'):
        yield f'story prefix {text}', 'POST', '/api/ipam/prefixes/', {'prefix': text, 'scope_type': 'dcim.site', 'scope_id': site['id']}
    yield 'story parent prefix gone', 'DELETE', '/api/ipam/prefixes/', [{'id': 99999}]
    _, cs = yield 'story choices', 'POST', '/api/extras/custom-field-choice-sets/', {'name': 'zcs', 'extra_choices': [['a', 'A'], ['b', 'B']]}
    _, cf = yield 'story custom field', 'POST', '/api/extras/custom-fields/', {'name': 'zcf', 'type': 'select', 'object_types': ['dcim.site', 'dcim.rack'], 'choice_set': cs['id'], 'default': 'a'}
    yield 'story custom value', 'PATCH', d + f"sites/{site['id']}/", {'custom_fields': {'zcf': 'b'}}
    yield 'story wrong custom value', 'PATCH', d + f"sites/{site['id']}/", {'custom_fields': {'zcf': 'c'}}
    yield 'story unknown custom field', 'PATCH', d + f"sites/{site['id']}/", {'custom_fields': {'nope': 'c'}}
    yield 'story custom field deleted', 'DELETE', f"/api/extras/custom-fields/{cf['id']}/", None
    yield 'story bulk create', 'POST', d + 'regions/', [{'name': 'zr1', 'slug': 'zr1'}, {'name': 'zr2', 'slug': 'zr2', 'parent': 1}]
    yield 'story bulk create wrong', 'POST', d + 'regions/', [{'name': 'zr3', 'slug': 'zr3'}, {'name': 'zr2', 'slug': 'zr2', 'parent': 1}, 7]
    _, u = yield 'story user', 'POST', '/api/users/users/', {'username': 'zed', 'password': 'Correct-Horse-9'}
    yield 'story weak password', 'POST', '/api/users/users/', {'username': 'zed2', 'password': 'abc'}
    yield 'story permission', 'POST', '/api/users/permissions/', {'name': 'zp', 'object_types': ['dcim.site'], 'actions': ['view'], 'users': [u['id']], 'constraints': [{'name': 'x'}]}
    yield 'story machine', 'POST', '/api/virtualization/virtual-machines/', {'name': 'zvm', 'cluster': 1, 'vcpus': 2.5, 'memory': 4096}
    for x in devices[:4]:
        yield f"story device {x['name']} deleted", 'DELETE', d + f"devices/{x['id']}/", None
    yield 'story rack deleted', 'DELETE', d + f"racks/{rack['id']}/", None


def more():
    """One of each type the demo data lacks, with everything it needs."""
    path = {k: m['api_path'] for k, m in models.items() if m.get('api_path')}
    made = {}

    def fill(v):  # "$name" stands for the id of something made earlier
        if isinstance(v, str) and v.startswith('$'):
            return made[v[1:]]
        return [fill(x) for x in v] if isinstance(v, list) else {k: fill(x) for k, x in v.items()} if isinstance(v, dict) else v

    good = [
        ('mfr', 'dcim.manufacturer', {'name': 'Q', 'slug': 'q'}), ('site', 'dcim.site', {'name': 'Q', 'slug': 'q'}), ('site2', 'dcim.site', {'name': 'Q2', 'slug': 'q2'}),
        ('role', 'dcim.devicerole', {'name': 'Q', 'slug': 'q'}), ('dt', 'dcim.devicetype', {'model': 'Q', 'slug': 'q', 'manufacturer': '$mfr', 'subdevice_role': 'parent'}), ('mt', 'dcim.moduletype', {'model': 'QM', 'manufacturer': '$mfr', 'weight': 2, 'weight_unit': 'lb'}),
        ('bt', 'dcim.modulebaytype', {'name': 'Q', 'slug': 'q', 'manufacturer': '$mfr', 'color': 'aa1409'}), ('irole', 'dcim.inventoryitemrole', {'name': 'Q', 'slug': 'q'}),
        ('it1', 'dcim.interfacetemplate', {'device_type': '$dt', 'name': 'eth{vc_position:1}/1', 'type': '1000base-t'}), ('it2', 'dcim.interfacetemplate', {'device_type': '$dt', 'name': 'eth{vc_position:1}/2', 'type': '1000base-t'}), ('itw', 'dcim.interfacetemplate', {'device_type': '$dt', 'name': 'wlan0', 'type': 'ieee802.11ax', 'rf_role': 'ap'}),
        ('itm', 'dcim.interfacetemplate', {'module_type': '$mt', 'name': 'xe-{module}/0', 'type': '10gbase-x-sfpp'}), ('cst', 'dcim.consoleserverporttemplate', {'device_type': '$dt', 'name': 'CS1', 'type': 'rj-45'}),
        ('cit', 'dcim.coolingintaketemplate', {'device_type': '$dt', 'name': 'In', 'type': 'uqd', 'diameter': 12.5, 'diameter_unit': 'mm', 'max_flow': 3, 'max_flow_unit': 'gpm'}), ('cot', 'dcim.coolingoutflowtemplate', {'device_type': '$dt', 'name': 'Out', 'cooling_intake': '$cit'}),
        ('mbt', 'dcim.modulebaytemplate', {'device_type': '$dt', 'name': 'Slot 1', 'position': '1', 'module_bay_types': ['$bt']}), ('dbt', 'dcim.devicebaytemplate', {'device_type': '$dt', 'name': 'Bay'}),
        ('iit', 'dcim.inventoryitemtemplate', {'device_type': '$dt', 'name': 'Fan', 'role': '$irole', 'part_id': 'F', 'component_type': 'dcim.interfacetemplate', 'component_id': '$it1'}), ('iit2', 'dcim.inventoryitemtemplate', {'device_type': '$dt', 'name': 'Blade', 'parent': '$iit'}),
        ('ig', 'tenancy.tenantgroup', {'name': 'Q', 'slug': 'q'}), ('ten', 'tenancy.tenant', {'name': 'Q', 'slug': 'q', 'group': '$ig'}),
        ('rg', 'dcim.rackgroup', {'name': 'Q', 'slug': 'q'}), ('rt', 'dcim.racktype', {'manufacturer': '$mfr', 'model': 'QR', 'slug': 'qr', 'form_factor': '4-post-cabinet', 'u_height': 20, 'outer_width': 600, 'outer_unit': 'mm', 'max_weight': 900, 'weight_unit': 'kg'}),
        ('rack', 'dcim.rack', {'name': 'QR', 'site': '$site', 'rack_type': '$rt', 'group': '$rg'}),
        ('d1', 'dcim.device', {'name': 'qd1', 'site': '$site', 'role': '$role', 'device_type': '$dt', 'rack': '$rack', 'position': 1, 'face': 'front', 'local_context_data': {'a': 1}}), ('d2', 'dcim.device', {'name': 'qd2', 'site': '$site', 'role': '$role', 'device_type': '$dt', 'tenant': '$ten'}),
        ('module', 'dcim.module', {'device': '$d1', 'module_bay': '?dcim.modulebay', 'module_type': '$mt', 'status': 'active'}), ('cs', 'dcim.consoleserverport', {'device': '$d1', 'name': 'extra', 'speed': 9600}), ('ci', 'dcim.coolingintake', {'device': '$d1', 'name': 'extra'}), ('co', 'dcim.coolingoutflow', {'device': '$d1', 'name': 'extra', 'cooling_intake': '$ci'}),
        ('inv', 'dcim.inventoryitem', {'device': '$d1', 'name': 'PSU', 'manufacturer': '$mfr', 'serial': 'x'}), ('inv2', 'dcim.inventoryitem', {'device': '$d1', 'name': 'Fuse', 'parent': '$inv'}), ('vdc', 'dcim.virtualdevicecontext', {'name': 'V', 'device': '$d1', 'status': 'active', 'identifier': 1}),
        ('mac', 'dcim.macaddress', {'mac_address': '02:00:00:00:00:01', 'assigned_object_type': 'dcim.interface', 'assigned_object_id': '?if1'}), ('src', 'dcim.coolingsource', {'site': '$site', 'name': 'Chiller', 'type': 'chiller', 'cooling_capacity': 10}), ('feed', 'dcim.coolingfeed', {'cooling_source': '$src', 'rack': '$rack', 'name': 'Loop', 'max_flow': 20, 'max_flow_unit': 'm3ph'}),
        ('bundle', 'dcim.cablebundle', {'name': 'Q'}), ('cable', 'dcim.cable', {'bundle': '$bundle', 'a_terminations': [{'object_type': 'dcim.interface', 'object_id': '?if1'}], 'b_terminations': [{'object_type': 'dcim.interface', 'object_id': '?if2'}]}), ('link', 'wireless.wirelesslink', {'interface_a': '?wl1', 'interface_b': '?wl2', 'ssid': 'q', 'distance': 2, 'distance_unit': 'km'}),
        ('cg', 'circuits.circuitgroup', {'name': 'Q', 'slug': 'q', 'tenant': '$ten'}), ('prov', 'circuits.provider', {'name': 'Q', 'slug': 'q'}), ('acc', 'circuits.provideraccount', {'provider': '$prov', 'account': '42', 'name': 'main'}), ('ct', 'circuits.circuittype', {'name': 'Q', 'slug': 'q'}), ('circ', 'circuits.circuit', {'cid': 'Q-1', 'provider': '$prov', 'provider_account': '$acc', 'type': '$ct', 'commit_rate': 1000, 'distance': 5, 'distance_unit': 'mi'}),
        ('cga', 'circuits.circuitgroupassignment', {'group': '$cg', 'member_type': 'circuits.circuit', 'member_id': '$circ', 'priority': 'primary'}), ('ctt', 'circuits.circuittermination', {'circuit': '$circ', 'term_side': 'A', 'termination_type': 'dcim.site', 'termination_id': '$site', 'port_speed': 1000}), ('pn', 'circuits.providernetwork', {'provider': '$prov', 'name': 'Core'}), ('ctz', 'circuits.circuittermination', {'circuit': '$circ', 'term_side': 'Z', 'termination_type': 'circuits.providernetwork', 'termination_id': '$pn'}),
        ('vct', 'circuits.virtualcircuittype', {'name': 'Q', 'slug': 'q', 'color': '0000ff'}), ('vcirc', 'circuits.virtualcircuit', {'cid': 'VC1', 'provider_network': '$pn', 'provider_account': '$acc', 'type': '$vct', 'status': 'active'}), ('vif', 'dcim.interface', {'device': '$d1', 'name': 'lo0', 'type': 'virtual', 'mode': 'access'}), ('vif2', 'dcim.interface', {'device': '$d2', 'name': 'lo0', 'type': 'virtual'}), ('vctt', 'circuits.virtualcircuittermination', {'virtual_circuit': '$vcirc', 'interface': '$vif', 'role': 'hub'}),
        ('prof', 'extras.configcontextprofile', {'name': 'Q', 'schema': {'type': 'object', 'properties': {'ntp': {'type': 'string'}}}}), ('ctx', 'extras.configcontext', {'name': 'Q', 'weight': 500, 'profile': '$prof', 'data': {'ntp': 'x'}, 'sites': ['$site'], 'roles': ['$role']}), ('tpl', 'extras.configtemplate', {'name': 'Q', 'template_code': 'hostname {{ device.name }}'}),
        ('cs2', 'extras.customfieldchoiceset', {'name': 'Q', 'extra_choices': [['r', 'Red'], ['g', 'Green']], 'choice_colors': {'r': 'red'}, 'order_alphabetically': True}), ('cl', 'extras.customlink', {'object_types': ['dcim.site'], 'name': 'Q', 'link_text': 'go', 'link_url': 'https://example.com/{{ object.name }}'}), ('hook', 'extras.webhook', {'name': 'Q', 'payload_url': 'http://127.0.0.1:9/', 'additional_headers': 'X-A: 1', 'secret': 's'}),
        ('rule', 'extras.eventrule', {'object_types': ['circuits.circuitgroup'], 'name': 'Q', 'event_types': ['object_deleted'], 'action_type': 'webhook', 'action_object_type': 'extras.webhook', 'action_object_id': '$hook', 'enabled': False}), ('exp', 'extras.exporttemplate', {'object_types': ['dcim.site'], 'name': 'Q', 'template_code': '{{ queryset }}', 'file_extension': 'txt'}), ('jrn', 'extras.journalentry', {'assigned_object_type': 'dcim.site', 'assigned_object_id': '$site', 'comments': 'Hello', 'kind': 'warning'}),
        ('grp', 'users.group', {'name': 'Q'}), ('usr', 'users.user', {'username': 'quinn', 'password': 'Correct-Horse-1', 'groups': ['$grp']}), ('ng', 'extras.notificationgroup', {'name': 'Q', 'groups': ['$grp'], 'users': ['$usr']}), ('sf', 'extras.savedfilter', {'object_types': ['dcim.site'], 'name': 'Q', 'slug': 'q', 'parameters': {'status': ['active']}}), ('tc', 'extras.tableconfig', {'object_type': 'dcim.site', 'table': 'SiteTable', 'name': 'Q', 'columns': ['name', 'status'], 'ordering': ['name']}),
        ('perm', 'users.objectpermission', {'name': 'Q', 'object_types': ['dcim.site', 'dcim.rack'], 'actions': ['view', 'change'], 'constraints': {'name': 'Q'}, 'groups': ['$grp']}), ('og', 'users.ownergroup', {'name': 'Q'}), ('own', 'users.owner', {'name': 'Q', 'group': '$og', 'users': ['$usr']}),
        ('rir', 'ipam.rir', {'name': 'Q', 'slug': 'q', 'is_private': True}), ('asr', 'ipam.asnrange', {'name': 'Q', 'slug': 'q', 'rir': '$rir', 'start': 64600, 'end': 64610}), ('fg', 'ipam.fhrpgroup', {'protocol': 'vrrp3', 'group_id': 7, 'auth_type': 'plaintext', 'auth_key': 'k'}), ('fip', 'ipam.ipaddress', {'address': '198.18.9.1/24', 'assigned_object_type': 'ipam.fhrpgroup', 'assigned_object_id': '$fg', 'role': 'vrrp', 'dns_name': 'Gw.Example.com'}), ('fga', 'ipam.fhrpgroupassignment', {'group': '$fg', 'interface_type': 'dcim.interface', 'interface_id': '$vif', 'priority': 100}),
        ('ip', 'ipam.ipaddress', {'address': '198.18.9.2/24', 'assigned_object_type': 'dcim.interface', 'assigned_object_id': '$vif'}), ('svc', 'ipam.service', {'parent_object_type': 'dcim.device', 'parent_object_id': '$d1', 'name': 'web', 'port_mappings': ['TCP/443', 'tcp/80'], 'ipaddresses': ['$ip']}), ('svt', 'ipam.servicetemplate', {'name': 'web', 'protocol': 'udp', 'ports': [53, 5353]}), ('vg', 'ipam.vlangroup', {'name': 'Q', 'slug': 'q', 'vid_ranges': [[10, 20], [30, 40]], 'scope_type': 'dcim.site', 'scope_id': '$site'}), ('vlan', 'ipam.vlan', {'name': 'Q', 'vid': 15, 'group': '$vg'}), ('svlan', 'ipam.vlan', {'name': 'QS', 'vid': 16, 'group': '$vg', 'qinq_role': 'svlan'}), ('cvlan', 'ipam.vlan', {'name': 'QC', 'vid': 17, 'group': '$vg', 'qinq_role': 'cvlan', 'qinq_svlan': '$svlan'}),
        ('vtp', 'ipam.vlantranslationpolicy', {'name': 'Q'}), ('vtr', 'ipam.vlantranslationrule', {'policy': '$vtp', 'local_vid': 100, 'remote_vid': 200}), ('rtg', 'ipam.routetarget', {'name': '65000:77'}), ('vrf', 'ipam.vrf', {'name': 'Q', 'rd': '65000:77', 'import_targets': ['$rtg'], 'export_targets': ['$rtg']}), ('range', 'ipam.iprange', {'start_address': '198.18.9.10/24', 'end_address': '198.18.9.20/24', 'status': 'active'}),
        ('clt', 'virtualization.clustertype', {'name': 'Q', 'slug': 'q'}), ('cl2', 'virtualization.cluster', {'name': 'Q', 'type': '$clt', 'scope_type': 'dcim.site', 'scope_id': '$site'}), ('vmt', 'virtualization.virtualmachinetype', {'name': 'Q', 'slug': 'q', 'default_vcpus': 2, 'default_memory': 2048}), ('vm', 'virtualization.virtualmachine', {'name': 'qvm', 'cluster': '$cl2', 'virtual_machine_type': '$vmt'}), ('disk', 'virtualization.virtualdisk', {'virtual_machine': '$vm', 'name': 'sda', 'size': 100}), ('disk2', 'virtualization.virtualdisk', {'virtual_machine': '$vm', 'name': 'sdb', 'size': 50}), ('nic', 'virtualization.vminterface', {'virtual_machine': '$vm', 'name': 'eth0', 'mode': 'tagged', 'tagged_vlans': ['$vlan'], 'mac_address': '02:00:00:00:00:0A'}),
        ('ikep', 'vpn.ikeproposal', {'name': 'Q', 'authentication_method': 'preshared-keys', 'encryption_algorithm': 'aes-128-cbc', 'authentication_algorithm': 'hmac-sha1', 'group': 14}), ('ike', 'vpn.ikepolicy', {'name': 'Q', 'version': 1, 'mode': 'main', 'proposals': ['$ikep'], 'preshared_key': 'x'}), ('ipp', 'vpn.ipsecproposal', {'name': 'Q', 'encryption_algorithm': 'aes-128-cbc', 'authentication_algorithm': 'hmac-sha1'}), ('ips', 'vpn.ipsecpolicy', {'name': 'Q', 'proposals': ['$ipp'], 'pfs_group': 14}), ('ipf', 'vpn.ipsecprofile', {'name': 'Q', 'mode': 'esp', 'ike_policy': '$ike', 'ipsec_policy': '$ips'}),
        ('tg', 'vpn.tunnelgroup', {'name': 'Q', 'slug': 'q'}), ('tun', 'vpn.tunnel', {'name': 'Q', 'status': 'active', 'group': '$tg', 'encapsulation': 'ipsec-tunnel', 'ipsec_profile': '$ipf', 'tunnel_id': 5}), ('tt', 'vpn.tunneltermination', {'tunnel': '$tun', 'role': 'peer', 'termination_type': 'dcim.interface', 'termination_id': '$vif2'}), ('l2', 'vpn.l2vpn', {'name': 'Q', 'slug': 'q', 'type': 'vxlan', 'identifier': 9, 'import_targets': ['$rtg']}), ('l2t', 'vpn.l2vpntermination', {'l2vpn': '$l2', 'assigned_object_type': 'ipam.vlan', 'assigned_object_id': '$vlan'}),
        ('wg', 'wireless.wirelesslangroup', {'name': 'Q', 'slug': 'q'}), ('wg2', 'wireless.wirelesslangroup', {'name': 'Q2', 'slug': 'q2', 'parent': '$wg'}), ('wl', 'wireless.wirelesslan', {'ssid': 'q', 'group': '$wg2', 'status': 'active', 'vlan': '$vlan', 'scope_type': 'dcim.site', 'scope_id': '$site', 'auth_type': 'wpa-personal', 'auth_cipher': 'aes', 'auth_psk': 's3cret'}),
        ('con', 'tenancy.contact', {'name': 'Kim', 'email': 'kim@example.com'}), ('cor', 'tenancy.contactrole', {'name': 'Q', 'slug': 'q'}), ('coa', 'tenancy.contactassignment', {'object_type': 'dcim.site', 'object_id': '$site', 'contact': '$con', 'role': '$cor', 'priority': 'primary'}),
    ]
    order = []
    for name, key, body in good:
        text = json.dumps(body)
        if '"?' in text:  # parts that came with the devices
            _, bays = yield 'more bays', 'GET', path['dcim.modulebay'] + f"?device_id={made['d1']}", None
            made['?dcim.modulebay'] = bays['results'][0]['id']
            for n, dev in enumerate(('d1', 'd2'), 1):
                _, p = yield f'more ports of {dev}', 'GET', path['dcim.interface'] + f'?device_id={made[dev]}', None
                for q in p['results']:
                    if q['name'] == 'eth1/1': made[f'?if{n}'] = q['id']
                    if q['name'] == 'wlan0': made[f'?wl{n}'] = q['id']
            swap = lambda v: made[v] if isinstance(v, str) and v.startswith('?') else [swap(x) for x in v] if isinstance(v, list) else {k: swap(x) for k, x in v.items()} if isinstance(v, dict) else v
            body = swap(body)
        body = fill(body)
        status, answer = yield f'more {name} ({key})', 'POST', path[key], body
        if status != 201:
            continue
        made[name] = answer['id']
        order.append((name, key))
        twice, second = yield f'more {name} again', 'POST', path[key], body
        if twice == 201:
            yield f'more {name} not twice', 'DELETE', f"{path[key]}{second['id']}/", None
        one = f"{path[key]}{answer['id']}/"
        names = {f['name'] for f in serializers[models[key]['serializer']]['fields'] if not f.get('read_only')}
        yield f'more {name} read', 'GET', one, None
        if 'description' in names:
            yield f'more {name} described', 'PATCH', one, {'description': 'd', 'changelog_message': 'why'}
    def change(name, body):
        key = dict(order).get(name)
        return (f'more change {name} {json.dumps(body)[:60]}', 'PATCH', f'{path[key]}{made[name]}/', fill(body)) if key else ('more skipped', 'GET', '/api/status/', None)
    for name, body in [('d1', {'site': '$site2'}), ('rack', {'site': '$site2'}), ('site', {'region': 2, 'group': 1}), ('cl2', {'scope_id': '$site2'}), ('vm', {'disk': 7}), ('disk', {'size': 10}), ('d1', {'primary_ip4': '$ip'}), ('d1', {'oob_ip': '$fip'}), ('vif', {'mode': 'q-in-q', 'qinq_svlan': '$svlan'}), ('vif', {'mode': 'q-in-q', 'qinq_svlan': '$vlan'}),
                       ('vif', {'parent': '$vif2'}), ('vif', {'bridge': '$vif'}), ('vif', {'type': 'channel'}), ('inv', {'parent': '$inv2'}), ('inv', {'component_type': 'dcim.interface', 'component_id': '$vif2'}), ('ci', {'cooling_outflow': '$co'}), ('it1', {'device_type': None}), ('mt', {'weight_unit': ''}), ('dt', {'u_height': 0.7}), ('dt', {'subdevice_role': ''}), ('rt', {'u_height': 30}), ('rt', {'starting_unit': 5}),
                       ('vlan', {'vid': 25}), ('vg', {'vid_ranges': [[30, 40]]}), ('vg', {'vid_ranges': [[10, 20], [15, 40]]}), ('cvlan', {'qinq_role': 'svlan'}), ('range', {'end_address': '198.18.9.5/24'}), ('asr', {'end': 5}), ('ike', {'version': 2}), ('l2t', {'assigned_object_id': '$svlan'}), ('l2', {'type': 'vpws'}), ('tun', {'tunnel_id': 5}), ('wg', {'parent': '$wg2'}), ('ctx', {'data': {'ntp': 5}}), ('ctx', {'data': []}), ('prof', {'schema': {'type': 'nope'}}),
                       ('cs2', {'extra_choices': [['r', 'Red']]}), ('rule', {'action_object_id': 9999}), ('hook', {'additional_headers': 'oops'}), ('hook', {'ssl_verification': False, 'ca_file_path': '/x'}), ('svc', {'port_mappings': ['icmp/1']}), ('svc', {'port_mappings': ['tcp/99999']}), ('svc', {'ports': [1, 2], 'protocol': 'tcp'}), ('ctt', {'termination_id': None}), ('ctt', {'term_side': 'Z'}), ('circ', {'commit_rate': -1}), ('fip', {'nat_inside': '$fip'}), ('coa', {'priority': 'x'}), ('vdc', {'primary_ip4': '$fip'}), ('sf', {'parameters': 'x'}), ('cl', {'link_url': ''}), ('jrn', {'kind': 'danger'}), ('grp', {'permissions': ['$perm']}), ('own', {'user_groups': ['$grp'], 'users': []}), ('mac', {'assigned_object_id': None}), ('link', {'status': 'planned'}), ('site', {'owner': '$own'}), ('site', {'asns': [1]})]:
        yield change(name, body)
    for name in ('d1', 'vif', 'cable', 'link', 'site', 'vm', 'ctz'):
        if name in dict(order):
            yield f'more state of {name}', 'GET', f'{path[dict(order)[name]]}{made[name]}/', None
    for name, key in reversed(order):
        yield f'more delete {name} ({key})', 'DELETE', f'{path[key]}{made[name]}/', None


def moves():
    """Modules that adopt parts and move around; ports split into channels, cabled and changed."""
    path = {k: m['api_path'] for k, m in models.items() if m.get('api_path')}
    made = {}

    def fill(v):  # "$name" stands for the id of something made earlier
        if isinstance(v, str) and v.startswith('$'):
            return made[v[1:]]
        return [fill(x) for x in v] if isinstance(v, list) else {k: fill(x) for k, x in v.items()} if isinstance(v, dict) else v

    def add(name, key, body):
        status, answer = yield f'moves {name} ({key})', 'POST', path[key], fill(body)
        if status == 201:
            made[name] = answer['id']

    def change(name, key, body):
        yield f'moves change {name} {json.dumps(body)[:70]}', 'PATCH', f'{path[key]}{made[name]}/', fill(body)

    def drop(name, key):
        yield f'moves delete {name}', 'DELETE', f'{path[key]}{made[name]}/', None

    def look(*devices):
        for d in devices:
            for key in ('dcim.device', 'dcim.modulebay', 'dcim.module', 'dcim.interface', 'dcim.frontport', 'dcim.rearport', 'dcim.poweroutlet'):
                _, a = yield f'moves look at {d}: {key}', 'GET', path[key] + (f'{made[d]}/' if key == 'dcim.device' else f'?device_id={made[d]}&limit=100'), None
                for x in a.get('results', []) if key == 'dcim.modulebay' else []:
                    made[f"{d}/{x['name']}"] = x['id']

    for name, key, body in [
            ('mfr', 'dcim.manufacturer', {'name': 'Q', 'slug': 'q'}), ('site', 'dcim.site', {'name': 'Q', 'slug': 'q'}), ('role', 'dcim.devicerole', {'name': 'Q', 'slug': 'q'}), ('site2', 'dcim.site', {'name': 'Q2', 'slug': 'q2'}),
            ('dt', 'dcim.devicetype', {'model': 'Frame', 'slug': 'frame', 'manufacturer': '$mfr'}), ('line', 'dcim.moduletype', {'model': 'Line', 'manufacturer': '$mfr'}), ('optic', 'dcim.moduletype', {'model': 'Optic', 'manufacturer': '$mfr'}), ('deep', 'dcim.moduletype', {'model': 'Deep', 'manufacturer': '$mfr'}),
            *[(f'bay{n}', 'dcim.modulebaytemplate', {'device_type': '$dt', 'name': f'Bay {n}', 'position': str(n)}) for n in (1, 2, 3)], ('bay4', 'dcim.modulebaytemplate', {'device_type': '$dt', 'name': 'Bay 4', 'position': ''}),
            ('l1', 'dcim.interfacetemplate', {'module_type': '$line', 'name': 'xe-{module}/0', 'label': 'L{module}', 'type': '10gbase-x-sfpp'}), ('l2', 'dcim.interfacetemplate', {'module_type': '$line', 'name': 'xe-{module}/0.1', 'type': 'virtual', 'parent': '$l1'}),
            ('lr', 'dcim.rearporttemplate', {'module_type': '$line', 'name': 'R{module}', 'type': 'lc', 'positions': 2}), ('lf', 'dcim.frontporttemplate', {'module_type': '$line', 'name': 'F{module}', 'type': 'lc', 'rear_ports': [{'position': 1, 'rear_port': '$lr', 'rear_port_position': 2}]}),
            ('lp', 'dcim.powerporttemplate', {'module_type': '$line', 'name': 'P{module}'}), ('lo', 'dcim.poweroutlettemplate', {'module_type': '$line', 'name': 'O{module}', 'power_port': '$lp'}),
            ('lb', 'dcim.modulebaytemplate', {'module_type': '$line', 'name': 'Sub {module}', 'position': '{module}/9'}), ('o1', 'dcim.interfacetemplate', {'module_type': '$optic', 'name': 'opt-{module}', 'type': '10gbase-x-sfpp'}), ('x1', 'dcim.interfacetemplate', {'module_type': '$deep', 'name': 'd-{module}-{module}', 'type': '10gbase-x-sfpp'}),
            ('f1', 'dcim.device', {'name': 'qf1', 'site': '$site', 'role': '$role', 'device_type': '$dt'}), ('f2', 'dcim.device', {'name': 'qf2', 'site': '$site2', 'role': '$role', 'device_type': '$dt'}),
            ('old', 'dcim.interface', {'device': '$f1', 'name': 'xe-1/0', 'type': '10gbase-x-sfpp', 'description': 'kept'}), ('oldr', 'dcim.rearport', {'device': '$f1', 'name': 'R1', 'type': 'lc', 'positions': 2})]:
        yield from add(name, key, body)
    yield from look('f1', 'f2')
    card = {'device': '$f1', 'module_bay': '$f1/Bay 1', 'module_type': '$line', 'status': 'active'}
    yield from add('no', 'dcim.module', card)
    yield from add('card', 'dcim.module', {**card, 'adopt_components': True})
    yield from look('f1')
    yield from add('taken', 'dcim.module', {**card, 'module_bay': '$f1/Bay 2', 'module_type': '$optic', 'replicate_components': False, 'adopt_components': False})
    yield from add('nowhere', 'dcim.module', {**card, 'module_bay': '$f1/Bay 4'})
    yield from add('shallow', 'dcim.module', {**card, 'module_bay': '$f1/Bay 3', 'module_type': '$deep'})
    yield from add('plug', 'dcim.module', {**card, 'module_bay': '$f1/Sub 1', 'module_type': '$optic'})
    yield from change('card', 'dcim.module', {'module_bay': '$f1/Bay 2'})
    yield from drop('taken', 'dcim.module')
    yield from change('card', 'dcim.module', {'module_bay': '$f1/Bay 4'})
    yield from change('card', 'dcim.module', {'module_bay': '$f1/Sub 1'})
    yield from change('card', 'dcim.module', {'module_bay': '$f1/Bay 2', 'module_type': '$optic'})
    yield from change('card', 'dcim.module', {'module_bay': '$f1/Bay 2'})
    yield from look('f1')
    yield from add('spare', 'dcim.modulebay', {'device': '$f1', 'module': '$card', 'name': 'Spare'})
    yield from change('card', 'dcim.module', {'module_bay': '$spare'})
    yield from add('vrf', 'ipam.vrf', {'name': 'Q'})
    yield from add('ip', 'ipam.ipaddress', {'address': '198.18.9.2/24', 'assigned_object_type': 'dcim.interface', 'assigned_object_id': '$old'})
    yield from change('old', 'dcim.interface', {'vrf': '$vrf', 'mark_connected': True})
    yield from add('stray', 'dcim.interface', {'device': '$f1', 'name': 'stray', 'type': 'virtual', 'parent': '$old'})
    yield from add('item', 'dcim.inventoryitem', {'device': '$f1', 'name': 'SFP', 'component_type': 'dcim.interface', 'component_id': '$old'})
    yield from change('card', 'dcim.module', {'module_bay': '$f2/Bay 1'})
    yield from change('old', 'dcim.interface', {'vrf': None, 'mark_connected': False})
    for name, key in (('ip', 'ipam.ipaddress'), ('stray', 'dcim.interface'), ('item', 'dcim.inventoryitem')):
        yield from drop(name, key)
    yield from add('clash', 'dcim.interface', {'device': '$f2', 'name': 'xe-1/0', 'type': 'virtual'})
    yield from change('card', 'dcim.module', {'module_bay': '$f2/Bay 1'})
    yield from change('card', 'dcim.module', {'module_bay': '$f2/Bay 1', 'device': '$f1'})
    yield from drop('clash', 'dcim.interface')
    yield from change('card', 'dcim.module', {'module_bay': '$f2/Bay 1'})
    yield from look('f1', 'f2')
    yield from change('old', 'dcim.interface', {'name': 'renamed by hand'})
    yield from change('card', 'dcim.module', {'module_bay': '$f2/Bay 3', 'device': '$f2'})
    yield from look('f2')

    end = lambda name: [{'object_type': 'dcim.interface', 'object_id': name}]
    ports = ['q0', 'q1', *[f'c{i}' for i in (1, 2, 3, 4)], *[f'e{i}' for i in (1, 2, 3, 4)]]

    def trace():
        for n in ports:
            if n in made:
                yield f'moves state of {n}', 'GET', f"{path['dcim.interface']}{made[n]}/", None
                yield f'moves trace {n}', 'GET', f"{path['dcim.interface']}{made[n]}/trace/", None

    yield from add('q0', 'dcim.interface', {'device': '$f1', 'name': 'q0', 'type': '40gbase-x-qsfpp', 'channels': 4})
    yield from add('q1', 'dcim.interface', {'device': '$f2', 'name': 'q1', 'type': '40gbase-x-qsfpp'})
    for i in (1, 2, 3):
        yield from add(f'c{i}', 'dcim.interface', {'device': '$f1', 'name': f'q0:{i}', 'type': 'channel', 'parent': '$q0', 'channel_id': i})
    for i in (1, 2, 3, 4):
        yield from add(f'e{i}', 'dcim.interface', {'device': '$f2', 'name': f'e{i}', 'type': '10gbase-x-sfpp'})
    yield from add('direct', 'dcim.cable', {'a_terminations': end('$c1'), 'b_terminations': end('$e1')})
    yield from add('plain', 'dcim.cable', {'a_terminations': end('$q0'), 'b_terminations': end('$q1')})
    yield from trace()
    yield from change('plain', 'dcim.cable', {'profile': 'single-1c4p'})
    yield from trace()
    yield from drop('plain', 'dcim.cable')
    yield from add('split', 'dcim.cable', {'profile': 'breakout-1c4p-4c1p', 'a_terminations': end('$q0'), 'b_terminations': [end(f'$e{i}')[0] for i in (1, 2, 3, 4)]})
    yield from trace()
    yield from add('c4', 'dcim.interface', {'device': '$f1', 'name': 'q0:4', 'type': 'channel', 'parent': '$q0', 'channel_id': 4})
    yield from change('c1', 'dcim.interface', {'description': 'same path'})
    yield from trace()
    yield from drop('c1', 'dcim.interface')
    del made['c1']
    yield from change('c2', 'dcim.interface', {'channel_id': 1})
    yield from trace()
    yield from change('q0', 'dcim.interface', {'name': 'q9'})
    yield from change('q0', 'dcim.interface', {'channels': 2})
    yield from change('q0', 'dcim.interface', {'channels': None})
    yield from change('split', 'dcim.cable', {'status': 'planned'})
    yield from trace()
    for name in ('c2', 'c3', 'c4'):
        yield from drop(name, 'dcim.interface')
        del made[name]
    yield from change('q0', 'dcim.interface', {'channels': None})
    yield from trace()
    yield from change('q0', 'dcim.interface', {'channels': 4})
    yield from add('c1', 'dcim.interface', {'device': '$f1', 'name': 'q9:1', 'type': 'channel', 'parent': '$q0', 'channel_id': 1})
    yield from trace()
    yield from drop('split', 'dcim.cable')
    yield from trace()
    for name in ('f1', 'f2'):
        yield from drop(name, 'dcim.device')


def run(client, before=lambda: None):
    log, walk, answer = [], {'first': steps, 'more': more, 'moves': moves}[opts.set](), None
    try:
        while True:
            name, method, path, body = walk.send(answer)
            before()
            answer = client.ask(method, path, body)
            log.append({'name': name, 'method': method, 'path': path, 'body': body, 'status': answer[0], 'answer': answer[1]})
    except StopIteration:
        pass
    except Exception as e:  # a later step needs something this side did not deliver
        log.append({'name': f'STOPPED: {type(e).__name__} {e}', 'method': '', 'path': '', 'body': None, 'status': 0, 'answer': None})
    return log


def record():
    ref = ['docker', 'exec', '-i', 'netbox-ref-postgres-1', 'psql', '-qAtX', '-U', 'netbox', 'netbox']
    psql = subprocess.Popen(ref, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)

    def sql(text):
        psql.stdin.write(text + "\n\\echo done\n")
        psql.stdin.flush()
        while psql.stdout.readline().strip() != 'done':
            pass
    # New rows get the highest id in use plus one, as in SQLite, so ids can be compared directly.
    sql("""CREATE OR REPLACE FUNCTION pg_temp.align() RETURNS void AS $$ DECLARE r record; n bigint; BEGIN
      FOR r IN SELECT c.table_name t, c.column_name c FROM information_schema.columns c JOIN information_schema.tables t USING (table_schema, table_name)
               WHERE c.table_schema='public' AND c.is_identity='YES' AND t.table_type='BASE TABLE' LOOP
        EXECUTE format('SELECT coalesce(max(%I),0)+1 FROM %I', r.c, r.t) INTO n;
        PERFORM setval(pg_get_serial_sequence(quote_ident(r.t), r.c), n, false); END LOOP; END $$ LANGUAGE plpgsql;""")
    client = Client('http://127.0.0.1:18000')
    subprocess.run([sys.executable, ROOT / 'tools/import_reference.py', KEEP / 'start.sqlite'], check=True, stdout=subprocess.DEVNULL)
    (KEEP / 'token.json').write_text(json.dumps(client.auth))
    log = run(client, lambda: sql('SELECT pg_temp.align();'))
    subprocess.run([sys.executable, ROOT / 'tools/import_reference.py', KEEP / 'end.sqlite'], check=True, stdout=subprocess.DEVNULL)
    (KEEP / 'answers.json').write_text(json.dumps(log))
    print(f'recorded {len(log)} steps', collections.Counter(x['status'] for x in log), log[-1]['name'])


TIMES = re.compile(r'\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(\.\d+)?(Z|\+00:00)?')


def plain(v):
    """Without what must differ: moments, request ids, secrets."""
    if isinstance(v, dict):
        return {k: plain(x) for k, x in v.items() if k not in ('request_id', 'last_login', 'date_joined', 'token', 'key')}
    if isinstance(v, list):
        return [plain(x) for x in v]
    if isinstance(v, str):
        if v[:1] in '[{':
            try:
                return plain(json.loads(v))
            except ValueError:
                pass
        return TIMES.sub('TIME', v)
    return v


def differences(a, b, at=''):
    if isinstance(a, dict) and isinstance(b, dict):
        for k in {**a, **b}:
            yield from differences(a.get(k, 'MISSING'), b.get(k, 'MISSING'), f'{at}.{k}')
    elif a != b or type(a) is not type(b) and not {type(a), type(b)} <= {int, float}:
        yield at or '.', a, b


def tables(path):
    db = sqlite3.connect(path)
    db.create_collation('natural_sort', lambda a, b: (a > b) - (a < b))
    db.row_factory = sqlite3.Row
    skip = {'django_session', 'users_token', 'nbx_session', 'extras_cachedvalue', 'core_job', 'sqlite_sequence', 'django_migrations'}
    for (t,) in db.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall():
        if t not in skip:
            yield t, [dict(r) for r in db.execute(f'SELECT * FROM "{t}"')]


def by_content(data):
    """Change records are ordered within their request, and cable paths named by what they connect; their row numbers mean nothing."""
    paths = {p['id']: json.dumps(json.loads(p['path'])) for p in data['dcim_cablepath']}
    for rows in data.values():
        for r in rows:
            r.pop('_config_context_generation', None)  # we work contexts out when asked
            r.pop('_config_context_data', None)
            for k in ('path', '_nodes'):  # spacing means nothing
                if isinstance(r.get(k), str) and r[k][:1] == '[':
                    r[k] = json.dumps(json.loads(r[k]))
            if r.get('_path_id'):
                r['_path_id'] = paths.get(r['_path_id'])
    for p in data['dcim_cablepath']:
        p['id'] = p['path']
    return data


def pair_requests(a, b):
    """Name each change record by its request and object. Requests are matched by what they did, in order."""
    def grouped(rows):
        out = {}
        for c in sorted(rows, key=lambda c: c['id']):
            out.setdefault(c.pop('request_id'), []).append(c)
            c.pop('time')
        return list(out.values())
    what = lambda c: (c['changed_object_type_id'], c['changed_object_id'], c['action'])
    left, right = grouped(a), grouped(b)
    sign = lambda g: tuple(sorted(map(what, g)))
    names = [[None] * len(left), [None] * len(right)]
    match = difflib.SequenceMatcher(None, list(map(sign, left)), list(map(sign, right)), autojunk=False)
    for i, j, n in match.get_matching_blocks():
        for k in range(n):
            names[0][i + k] = names[1][j + k] = f'request {i + k}'
    for tag, i, i2, j, j2 in match.get_opcodes():  # similar places in both: compare them record by record
        if tag == 'replace' and i2 - i == j2 - j:
            for k in range(i2 - i):
                names[0][i + k] = names[1][j + k] = f'request {i + k}'
    for side, groups in enumerate((left, right)):
        for n, g in enumerate(groups):
            seen = collections.Counter()
            for c in g:
                seen[what(c)] += 1
                c['id'] = (names[side][n] or f'only {"reference" if side == 0 else "ours"} {n}', *what(c), seen[what(c)])


def check():
    expected = json.loads((KEEP / 'answers.json').read_text())
    with tempfile.TemporaryDirectory() as folder:
        db = pathlib.Path(folder) / 'ours.sqlite'
        shutil.copy(KEEP / 'start.sqlite', db)
        with socket.socket() as s:
            s.bind(('127.0.0.1', 0))
            port = s.getsockname()[1]
        server = subprocess.Popen([opts.binary, 'serve', db, str(port)], cwd=ROOT, stdout=subprocess.DEVNULL)
        try:
            for _ in range(200):
                try:
                    socket.create_connection(('127.0.0.1', port), .2).close()
                    break
                except OSError:
                    time.sleep(.1)
            client = Client(f'http://127.0.0.1:{port}')
            ids = sqlite3.connect(db, timeout=20, isolation_level=None)
            align = 'BEGIN IMMEDIATE;' + ''.join(f"""UPDATE sqlite_sequence SET seq=(SELECT coalesce(max(id),0) FROM "{t}") WHERE name='{t}';""" for (t, s) in
                    ids.execute("SELECT name, sql FROM sqlite_master WHERE sql LIKE '%AUTOINCREMENT%'")) + 'COMMIT;'
            same, kinds = 0, collections.Counter()
            examples = {}
            for x in expected:
                if not x['method']:
                    continue
                ids.executescript(align)  # as in record(): highest id in use plus one
                status, answer = client.ask(x['method'], x['path'], x['body'])
                a, b = plain(x['answer']), plain(answer)
                diff = [('status', x['status'], status)] if status != x['status'] else list(differences(a, b))
                if diff and status == x['status'] and isinstance(a, dict) and set(a) == {'detail'} and 'dependent objects' in str(a['detail']):
                    parts = lambda t: (t['detail'].split(': ', 1)[0], sorted(t['detail'].split(': ', 1)[-1].split(', ')))
                    diff = [] if isinstance(b, dict) and 'detail' in b and parts(a) == parts(b) else diff
                same += not diff
                if diff:
                    kind = re.sub(r'\[?\d+\]?', '#', diff[0][0]) if diff[0][0] != 'status' else f'status {x["status"]} -> {status}'
                    kinds[kind] += 1
                    examples.setdefault(kind, []).append((x['name'], diff, answer))
                if opts.show and opts.show in x['name']:
                    print(x['name'], x['method'], x['path'], json.dumps(x['body'])[:600], '\n  reference', x['status'], json.dumps(a)[:1500], '\n  ours     ', status, json.dumps(b)[:1500])
        finally:
            server.terminate()
            server.wait()
        print(f'answers identical: {same}/{sum(bool(x["method"]) for x in expected)}')
        for kind, n in kinds.most_common(60):
            name, diff, answer = examples[kind][0]
            print(f'{n:4} {kind}: {", ".join(e[0] for e in examples[kind][:4])}')
            print('       ', str(diff[0][1])[:260], '\n     -> ', str(answer if kind.startswith('status') else diff[0][2])[:260])
        want, got = by_content(dict(tables(KEEP / 'end.sqlite'))), by_content(dict(tables(db)))
        pair_requests(want['core_objectchange'], got['core_objectchange'])
        rows = bad = 0
        for t, reference in want.items():
            pk = lambda r: r.get('id') if 'id' in r else json.dumps(r, default=str)
            a = {pk(r): r for r in reference}
            b = {pk(r): r for r in got.get(t, [])}
            rows += len(a)
            lost, extra = [k for k in a if k not in b], [k for k in b if k not in a]
            fields, example = collections.Counter(), {}
            for k in a.keys() & b.keys():
                d = list(differences({c: plain(v) for c, v in a[k].items()}, {c: plain(v) for c, v in b[k].items()}))
                bad += bool(d)
                for f, x, y in d:
                    fields[f] += 1
                    example.setdefault(f, (k, x, y))
            bad += len(lost) + len(extra)
            if lost or extra or fields:
                print(f'table {t}: {len(a)} rows, {len(lost)} missing {lost[:4]}, {len(extra)} extra {extra[:4]}')
                if t == 'dcim_cablepath':
                    for k in lost[:20]:
                        near = next((x for x in extra if json.loads(x)[0] == json.loads(k)[0]), None)
                        print('     reference', k, '\n     ours     ', near)
                for f, n in fields.most_common(6):
                    print(f'   {n:4} {f} e.g. id {example[f][0]}: {str(example[f][1])[:160]} -> {str(example[f][2])[:160]}')
        print(f'database rows compared: {rows}, differing: {bad}')


record() if opts.what == 'record' else check()
