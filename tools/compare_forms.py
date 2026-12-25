#!/usr/bin/env python3
"""Pages of every type against the reference NetBox: add form, bulk edit form, filter form, columns, and the tabs and buttons of one
object. The reference is only read (GET, and the login); its extracted facts are kept in reference/forms/facts.json so that the
comparison can be repeated without it (--refresh asks the reference again). Bulk edit fields come from a POST that only shows the original's form, because
the bulk form is only shown after a POST in the reference.
Output: one line per difference kind per type, the names listed. Intended differences are in INTENDED below, with the reason.
Usage: compare_forms.py --port 8181 [--only dcim/sites] [--refresh] > out.txt   (our server must run; NBX_ADMIN_PASSWORD is set)"""
import argparse, http.cookiejar, json, os, pathlib, re, sys, urllib.error, urllib.parse, urllib.request
from html.parser import HTMLParser

from signin import sign_in

ROOT = pathlib.Path(__file__).resolve().parent.parent
REF = 'http://127.0.0.1:18000'
FACTS = ROOT / 'reference/forms/facts.json'
SKIP = {'csrf', 'csrfmiddlewaretoken', '_init_time', '_seen', 'back', 'q', '_save', '_addanother', 'return_url', 'changelog_message', 'per_page', 'sort', 'page', 'embed', 'export'}
# Our name for a field the original calls by another name (none needed so far).
RENAME = {}
# Differences we keep on purpose: a set of (kind, name) or a kind; the reason is given with it.
INTENDED = {
    'English only': 'language choices and labels',
}
# Bulk fields that are not form fields of ours: changelog and the raw custom field JSON.
# background_job is a meta field of the original (BackgroundJobMixin, not shown as a field); _nullify is its Set Null checkbox
# list, which we show as the clear_ boxes that the nullable check compares.
BULK_SKIP = {'changelog_message', 'custom_field_data', 'background_job', '_nullify'}


def req(a):  # the original marks required with the attribute; ours with aria-required (and <i>*</i> in the label)
    return 'required' in a or a.get('aria-required') == 'true'


class Page(HTMLParser):
    """Fields (name -> kind, required, options), forms (id -> names), links and tabs of one HTML page."""

    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.fields, self.forms, self.links, self.tabs, self.columns = {}, {}, set(), set(), {}
        self.form, self.picker, self.select, self.option, self.text, self.in_option = '', '', '', None, [], False
        self.select_name, self.datalist, self.lists, self.list_of = '', '', {}, {}

    def field(self, name, kind, required=False, list_id=''):
        if name in SKIP:
            return
        f = self.fields.setdefault(name, {'kind': kind, 'required': False, 'options': []})
        if list_id:
            self.list_of[name] = list_id
        f['required'] = f['required'] or required
        self.forms.setdefault(self.form, set()).add(name)

    def handle_starttag(self, tag, attrs):
        a = {k: v or '' for k, v in attrs}
        cls = a.get('class', '')
        if tag == 'form':
            # the filter form: an hx-get form, or a GET form to its own page (the original's filters tab)
            filtering = 'hx-get' in a or (a.get('method', '').lower() == 'get' and a.get('action') == '.')
            self.form = 'filters' if filtering else a.get('id', '')
            self.forms.setdefault(self.form, set())
            if a.get('action'):
                self.links.add(a['action'])
        for attr in ('hx-get', 'hx-post'):  # the original's delete is a button that opens a dialog
            if a.get(attr):
                self.links.add(a[attr])
        if tag == 'a' and a.get('href'):
            self.links.add(a['href'])
            if 'nav-link' in cls:
                self.tabs.add(a['href'])
        if 'data-picker' in a:
            self.picker = a['data-picker']
            self.field(self.picker, 'picker')
        if tag == 'datalist':
            self.datalist = a.get('id', '')
            self.lists.setdefault(self.datalist, [])
        if tag == 'option' and self.datalist and 'value' in a:
            self.lists[self.datalist].append(a['value'])
        if tag == 'input' and a.get('name') and a.get('name') not in SKIP:
            kind = a.get('type', 'text')
            if kind in ('submit', 'button', 'image', 'reset'):
                return
            if kind == 'checkbox' and a['name'] == 'column':
                self.columns[a.get('value', '')] = 'checked' in a
                return
            if kind == 'hidden':
                if a['name'] in self.fields:
                    self.field(a['name'], kind)
                return
            if self.picker and a['name'] == self.picker:
                kind = 'picker'
            self.field(a['name'], kind, req(a), a.get('list', ''))
        elif tag == 'input' and req(a) and self.picker and a.get('role') == 'combobox':
            self.fields[self.picker]['required'] = True
        if tag == 'textarea' and a.get('name'):
            self.field(a['name'], 'textarea', req(a))
        if tag == 'select' and a.get('name'):
            self.select_name = a['name']
            self.field(a['name'], 'select', req(a))
            if a['name'] == 'columns':
                self.columns['__selected'] = True
        if tag == 'option' and self.select_name and a.get('value'):
            self.option = a['value']
            self.text = []

    def handle_data(self, data):
        if self.option is not None:
            self.text.append(data)

    def handle_endtag(self, tag):
        if tag == 'option' and self.option is not None:
            label = ' '.join(''.join(self.text).split())
            if self.select_name in self.fields and label:
                self.fields[self.select_name]['options'].append(label)
            self.option = None
        if tag == 'select':
            self.select_name = ''
        if tag == 'datalist':
            self.datalist = ''

    def close(self):
        super().close()
        for name, list_id in self.list_of.items():
            if name in self.fields:
                self.fields[name]['options'] = sorted(self.lists.get(list_id, []))


def parse(text):
    p = Page()
    p.feed(text)
    p.close()
    return p


def names_of(select_html):
    return re.findall(r'<option value="([^"]*)"', select_html)


def columns_of(text):
    """Columns the list offers and the ones it shows: (offered, shown), from the reference's two selects or our checkboxes."""
    p = parse(text)
    if '__selected' not in p.columns and not p.columns:
        return set(), set()
    if '__selected' in p.columns:
        shown = re.search(r'name="columns".*?</select>', text, re.S)
        avail = re.search(r'name="available_columns".*?</select>', text, re.S)
        shown_names = names_of(shown[0]) if shown else []
        return set(shown_names) | set(names_of(avail[0]) if avail else []), set(shown_names)
    checks = {k: v for k, v in p.columns.items() if k != '__selected'}
    return set(checks), {k for k, v in checks.items() if v}


def ref_login():
    env = dict(line.split('=', 1) for line in (ROOT / 'dev/netbox-ref/.env').read_text().split())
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


def facts_of(opener, base, path, obj_id):
    """Everything the comparison needs about one type, from one server (base)."""
    f = {'add': None, 'list': None, 'filters': None, 'columns': None, 'tabs': None, 'obj_id': obj_id}
    status, text = get(opener, base, path + 'add/')
    if status == 200:
        p = parse(text)
        f['add'] = {n: v for n, v in p.fields.items() if n not in SKIP}
    status, text = get(opener, base, path)
    if status == 200:
        p = parse(text)
        f['list'] = status
        f['filters'] = sorted(p.forms.get('filters', set()))
        status, text = get(opener, base, path + '?panel=filters')  # the filter panel (ours; the original has none)
        if status == 200 and 'fp-form' in text:
            f['panel'] = sorted(n for n in parse(text).forms.get('filters', set()) if n not in SKIP)
        offered, shown = columns_of(text)
        if not offered:  # ours: the columns are chosen on their own page
            offered, shown = columns_of(get(opener, base, path + 'columns/')[1])
        f['columns'] = sorted(offered), sorted(shown)
    if obj_id is not None:
        status, text = get(opener, base, f'{path}{obj_id}/')
        if status == 200:
            p = parse(text)
            prefix = f'{path}{obj_id}/'
            f['tabs'] = sorted(x.removeprefix(prefix) for x in p.links if x.startswith(prefix))
    return f


def first_id(opener, base, api):
    status, text = get(opener, base, api + '?limit=1')
    try:
        rows = json.loads(text)['results']
    except (ValueError, KeyError, TypeError):
        return None
    return rows[0]['id'] if rows else None


def our_bulk(ours, base, path, obj_id):
    """Our bulk edit form: POSTed with one selected object; its clear_ checkboxes mark the nullable fields."""
    if obj_id is None:
        return None
    token = re.search(r'name="csrf" value="([^"]+)"', get(ours, base, path)[1])
    req = urllib.request.Request(base + path + 'edit/', urllib.parse.urlencode({'csrf': token[1] if token else '', 'pk': obj_id}).encode())
    try:
        with ours.open(req, timeout=120) as r:
            text = r.read().decode('utf-8', 'replace')
    except urllib.error.HTTPError:  # 404: no bulk edit for this type
        return None
    p = parse(text)
    nullable = sorted(n.removeprefix('clear_') for n in p.fields if n.startswith('clear_'))
    fields = {n: v for n, v in p.fields.items() if not n.startswith('clear_') and n not in SKIP}
    return {'fields': fields, 'nullable': nullable}


def ref_bulk(opener, path, obj_id):
    """The original's bulk edit form: a POST with one object and no change, which only shows the form."""
    if obj_id is None:
        return None
    token = re.search(r'name="csrfmiddlewaretoken" value="([^"]+)"', get(opener, REF, path)[1])
    req = urllib.request.Request(REF + path + 'edit/', urllib.parse.urlencode({'csrfmiddlewaretoken': token[1] if token else '', 'pk': obj_id}).encode(), {'Referer': REF + path})
    try:
        with opener.open(req, timeout=120) as r:
            text = r.read().decode('utf-8', 'replace')
    except urllib.error.HTTPError as e:  # 404: the original has no bulk edit for this type
        return None
    # "Set Null" is one checkbox per field: name="_nullify" value="<field>"
    nullable = sorted(set(re.findall(r'name="_nullify" value="([^"]+)"', text)))
    return {'fields': {n: v for n, v in parse(text).fields.items() if n not in SKIP}, 'nullable': nullable}


# In the original only, but intended: its group fields only narrow the choice of the field beside them; ours searches instead.
INTENDED = {'owner_group', 'tenant_group', 'vlan_group', 'wireless_lan_group'}
COLOUR_NAMES = {'Amber', 'Aqua', 'Black', 'Blue', 'Brown', 'Cyan', 'Dark Green', 'Dark Grey', 'Dark Orange', 'Dark Purple', 'Dark Red', 'Fuchsia', 'Green', 'Grey', 'Indigo', 'Light Blue', 'Light Green', 'Light Grey', 'Lime', 'Orange', 'Pink', 'Purple', 'Red', 'Rose', 'Teal', 'White', 'Yellow'}


def diff(ours_names, ref_names):
    return sorted(set(ref_names) - set(ours_names)), sorted(set(ours_names) - set(ref_names))


# The original's add form names a generic relation by its parts, and so do we: content type and id, or the picker of each target.
# Ours has one assigned_object_type and one assigned_object_id instead of the pickers; a formset name (rear_ports.position) is one field.
ALIAS = {'member_content_type': 'member_type', 'member_object_id': 'member_id', 'termination_content_type': 'termination_type',
         'termination_object_id': 'termination_id', 'scope_content_type': 'scope_type', 'scope_object_id': 'scope_id',
         'parent_content_type': 'parent_object_type', 'a_terminations_type': 'a_terminations', 'b_terminations_type': 'b_terminations',
         'interface': 'assigned_object_type', 'vminterface': 'assigned_object_type', 'fhrpgroup': 'assigned_object_type',
         'vlan': 'assigned_object_type', 'termination': 'termination_id', 'type': 'termination_type'}
ALIAS.update({n: 'component_type|assigned_object_type' if n == 'interface' else 'component_type' for n in (
    'interface', 'consoleport', 'consoleserverport', 'frontport', 'poweroutlet', 'powerport', 'rearport', 'consoleporttemplate',
    'consoleserverporttemplate', 'frontporttemplate', 'interfacetemplate', 'poweroutlettemplate', 'powerporttemplate', 'rearporttemplate')})
# Our id field of a generic relation: its type field is the one the original names (interface, vminterface, ...).
PARTNER = {'assigned_object_id': 'assigned_object_type', 'component_id': 'component_type', 'action_object_id': 'action_object_type'}
# Named as intended: a picker that only narrows the choice of the field beside it (as owner_group does); ours searches instead.
FILTER_OF_CHOICE = {('/dcim/interfaces/', 'wireless_lan_group'), ('/dcim/virtual-chassis/', 'rack'), ('/dcim/virtual-chassis/', 'region'),
                    ('/dcim/virtual-chassis/', 'site'), ('/dcim/virtual-chassis/', 'site_group')} | {
                    ('/wireless/wireless-links/', n) for n in ('device_a', 'device_b', 'location_a', 'location_b', 'site_a', 'site_b')}


def alias(fields, names, present=None):
    """Names renamed by ALIAS (the first candidate that ours has) so that a field of ours is never hidden by a rename."""
    out = {}
    for n, v in fields.items():
        cands = names.get(n, n).split('|')
        m = next((c for c in cands if present is None or c in present), n)
        out.setdefault(m.split('.')[0] if present is None else m, v)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--port', default=8181, type=int)
    ap.add_argument('--only', default='', help='only types whose path contains this')
    ap.add_argument('--refresh', action='store_true', help='ask the reference again')
    opts = ap.parse_args()
    base = f'http://127.0.0.1:{opts.port}'
    ours = sign_in(base)
    ref_root = json.loads(get(ours, base, '/api/')[1])
    cached = json.loads(FACTS.read_text()) if FACTS.exists() else {}
    refo = None
    types = sorted(f'/{app}/{name}/' for app in ref_root if app not in ('status', 'authentication-check') for name in json.loads(get(ours, base, f'/api/{app}/')[1]))
    types = [t for t in types if opts.only in t and t != '/users/users/']
    counts = {}
    for path in types:
        if path not in cached or opts.refresh:
            refo = refo or ref_login()
            cached[path] = facts_of(refo, REF, path, first_id(refo, REF, '/api' + path.rstrip('/') + '/'))
            FACTS.parent.mkdir(parents=True, exist_ok=True)
            FACTS.write_text(json.dumps(cached, indent=1, sort_keys=True))
        ref = cached[path]
        obj_id = first_id(ours, base, '/api' + path.rstrip('/') + '/')
        mine = facts_of(ours, base, path, obj_id)
        out = []
        # 1 add form
        if ref['add'] is not None and mine['add'] is not None:
            mine = dict(mine, add=alias(mine['add'], PARTNER))
            ref = dict(ref, add=alias(ref['add'], ALIAS, set(mine['add'])))
        if ref['add'] is not None:
            if mine['add'] is None:
                out.append('add form missing')
            else:
                miss, extra = diff(mine['add'], ref['add'])
                miss = [n for n in miss if n not in INTENDED and (path, n) not in FILTER_OF_CHOICE]
                if miss:
                    out.append(f'1 add: missing {", ".join(miss)}')
                if extra:
                    out.append(f'1 add: extra {", ".join(extra)}')
                for n in sorted(set(mine['add']) & set(ref['add'])):
                    r, m = ref['add'][n], mine['add'][n]
                    if r['required'] != m['required']:
                        out.append(f'1 add: {n} required {"in the original only" if r["required"] else "here only"}')
                    # time zones: the original also lists the aliases; ours accepts them and lists only the usual names
                    # colours: the original picks one of 27 named colours; ours is a hex colour picker (intended, see COLOUR_NAMES)
                    if r['kind'] == 'select' and n != 'time_zone' and not set(r['options']) & COLOUR_NAMES and sorted(r['options']) != sorted(m['options']):
                        out.append(f'1 add: {n} choices differ: missing {sorted(set(r["options"]) - set(m["options"]))}, extra {sorted(set(m["options"]) - set(r["options"]))}')
        # 2 bulk edit: the original's form, shown by a POST that changes nothing
        refo = refo or ref_login()
        ref_bulk_form = ref_bulk(refo, path, first_id(refo, REF, '/api' + path.rstrip('/') + '/'))
        mine_bulk = our_bulk(ours, base, path, obj_id)
        if ref_bulk_form and mine_bulk is None:
            out.append('2 bulk: form missing')
        if ref_bulk_form and mine_bulk is not None:
            miss, extra = diff(mine_bulk['fields'], ref_bulk_form['fields'])
            # owner_group, tenant_group, vlan_group and wireless_lan_group only narrow the choice of the field beside them: intended
            miss = [n for n in miss if not n.startswith('cf_') and n not in BULK_SKIP and n not in ('owner_group', 'tenant_group', 'vlan_group', 'wireless_lan_group')]
            if miss:
                out.append(f'2 bulk: missing {", ".join(miss)}')
            if extra:
                out.append(f'2 bulk: extra {", ".join(extra)}')
            if ref_bulk_form['nullable'] != mine_bulk['nullable']:
                out.append(f'2 bulk: can be empty: original {ref_bulk_form["nullable"]}, here {mine_bulk["nullable"]}')
        # 3 filter form: the panel of ours against the original's filter form
        if ref['filters'] is not None and mine.get('panel') is None:
            out.append('3 filter: no panel')
        if ref['filters'] is not None and mine.get('panel') is not None:
            miss, extra = diff(mine['panel'], ref['filters'])
            if miss:
                out.append(f'3 filter: missing {len(miss)}: {", ".join(miss)}')
            if extra:
                out.append(f'3 filter: extra {", ".join(extra)}')
        # 4 columns
        if ref['columns'] is not None and mine['columns'] is not None:
            (roff, rshow), (moff, mshow) = ref['columns'], mine['columns']
            miss, extra = diff(moff, roff)
            if miss:
                out.append(f'4 columns: not offered {", ".join(miss)}')
            if extra:
                out.append(f'4 columns: offered only here {", ".join(extra)}')
            if sorted(rshow) != sorted(mshow):
                out.append(f'4 columns: shown first: original {sorted(rshow)}, here {sorted(mshow)}')
        # 5 tabs and buttons of one object
        if ref['tabs'] is not None and mine['tabs'] is not None:
            miss, extra = diff(mine['tabs'], ref['tabs'])
            if miss or extra:
                out.append(f'5 tabs: missing {miss}, extra {extra}')
        for line in out:
            print(f'{path} {line}')
        for line in out:
            num = line.split()[0]
            counts[num] = counts.get(num, 0) + 1
    print('counts: ' + ', '.join(f'{k}={v}' for k, v in sorted(counts.items())))
    print(f'{len(types)} types compared')


if __name__ == '__main__':
    sys.exit(main())
