"""Dump how NetBox objects connect and how they are presented, plus how much each connection is used.
Runs inside the reference container (see tools/refresh_spec.sh)."""
import json
import os
import sys
import warnings

warnings.simplefilter('ignore')
out, sys.stdout = sys.stdout, sys.stderr
sys.path.insert(0, '/opt/netbox/netbox')
os.chdir('/opt/netbox/netbox')
os.environ.setdefault('DJANGO_SETTINGS_MODULE', 'netbox.settings')
import django

django.setup()

from collections import Counter, defaultdict
from decimal import Decimal

from django.apps import apps
from django.contrib.contenttypes.models import ContentType
from django.db import models
from django.db.models import Count, UniqueConstraint
from django.urls import URLResolver, get_resolver
from django.utils import translation
from django.utils.functional import Promise

from netbox.registry import registry

translation.activate('en')
APPS = ('account', 'circuits', 'core', 'dcim', 'extras', 'ipam', 'tenancy', 'users', 'virtualization', 'vpn',
        'wireless')
problems = []


def label(m):
    return m._meta.label_lower


def plain(v, depth=0):
    if isinstance(v, (str, int, float, bool, type(None))):
        return v
    if isinstance(v, Promise):
        return str(v)
    if isinstance(v, (list, tuple, set)) and depth < 4:
        return [plain(x, depth + 1) for x in v]
    if isinstance(v, dict) and depth < 4:
        return {str(k): plain(x, depth + 1) for k, x in v.items()}
    if isinstance(v, type) and issubclass(v, models.Model):
        return label(v)
    return f'<{type(v).__name__}>'


class Probe:
    """Stands in for the object on the page, so filter lambdas reveal which attribute they use."""
    def __init__(self, path=''):
        self._p = path

    def __getattr__(self, n):
        return Probe(f'{self._p}.{n}' if self._p else n)

    def __getitem__(self, n):
        return self if n == 'object' else Probe(n)


def probe(v):
    if callable(v):
        try:
            v = v({'object': Probe(), 'request': Probe('request')})
        except Exception as e:
            return f'<callable {e!r}>'
    return f'{{{v._p}}}' if isinstance(v, Probe) else plain(v)


# --- URL -> view class -------------------------------------------------------------------------------------------
def walk(resolver, prefix=''):
    for p in resolver.url_patterns:
        path = prefix + str(p.pattern)
        if isinstance(p, URLResolver):
            yield from walk(p, path)
        else:
            yield path, p


list_tables, api_views = {}, {}
for path, p in walk(get_resolver()):
    cb = p.callback
    if path.startswith('api/'):
        actions = getattr(cb, 'actions', None)
        if actions and actions.get('get') == 'list' and getattr(cb.cls, 'queryset', None) is not None:
            api_views.setdefault(label(cb.cls.queryset.model), (path.replace('^', '').replace('$', ''), cb.cls))
    else:
        cls = getattr(cb, 'view_class', None)
        if cls is not None and getattr(cls, 'table', None) and getattr(cls, 'queryset', None) is not None \
                and '<' not in path and any(b.__name__ == 'ObjectListView' for b in cls.__mro__):
            list_tables.setdefault(label(cls.queryset.model), ('/' + path, cls))

# --- serializers (shared by content) -------------------------------------------------------------------------------
serializers, ser_ids = [], {}


def dump_input(f, inner):
    """What the REST API accepts for a writable field."""
    d = {k: True for k, a in (('write_only', 'write_only'), ('null', 'allow_null'), ('blank', 'allow_blank')) if getattr(f, a, False)}
    if f.required:
        d['required'] = True
    if inner is not f and getattr(f, 'allow_empty', True) is False:
        d['not_empty'] = True
    for a in ('max_length', 'min_length', 'min_value', 'max_value', 'max_digits', 'decimal_places'):
        v = getattr(inner, a, None)
        if v is not None:
            d[a] = v if isinstance(v, int) else float(v)
    for v in inner.validators:
        rx = getattr(v, 'regex', None)
        if rx is not None and not getattr(v, 'inverse_match', False):
            d.setdefault('patterns', []).append([rx.pattern, str(v.message)])
    choices = inner.choices if type(inner).__name__ in ('ChoiceField', 'MultipleChoiceField') else None  # relations would load every object
    if choices:
        d['choices'] = [[a, str(b)] for a, b in choices.items()]
    if type(inner).__name__ == 'ContentTypeField':
        types = inner.get_queryset()
        if types.count() < ContentType.objects.count():
            d['types'] = sorted(f'{t.app_label}.{t.model}' for t in types)
    return d


def dump_serializer(s):
    fields = []
    for n, f in s.fields.items():
        d = {'name': n, 'class': type(f).__name__, 'source': f.source}
        if type(f).__name__ == 'ChoiceField' and type(f).__module__.startswith('rest_framework'):
            d['class'] = 'PlainChoiceField'
        if hasattr(f, 'relation'):
            d['relation'] = f.relation
        inner = getattr(f, 'child', None) or getattr(f, 'child_relation', None) or f
        if inner is not f:
            d['many'] = True
            d['child'] = type(inner).__name__
        nested = getattr(inner, 'serializer', None) if type(inner).__name__ == 'SerializedPKRelatedField' else inner
        if isinstance(nested, type):
            nested = nested(nested=getattr(inner, 'nested', False), context={'request': None})
        if hasattr(nested, 'fields') and hasattr(getattr(nested, 'Meta', None), 'model'):
            d['nested'] = dump_serializer(nested)
            d['to'] = label(nested.Meta.model)
        if getattr(f, 'read_only', False):
            d['read_only'] = True
        default = getattr(f, 'default', None)
        if isinstance(default, (int, str, bool)):
            d['default'] = default
        if not getattr(f, 'read_only', False):
            d.update(dump_input(f, inner))
        fields.append(d)
    body = json.dumps([type(s).__name__, fields], sort_keys=True)
    if body not in ser_ids:
        ser_ids[body] = len(serializers)
        serializers.append({'class': type(s).__name__, 'fields': fields})
    return ser_ids[body]


# --- UI declarations ------------------------------------------------------------------------------------------------
def dump_panel(p):
    d = {'class': type(p).__name__, 'bases': [c.__name__ for c in type(p).__mro__[1:] if c.__name__.endswith('Panel')]}
    for k, v in vars(p).items():
        if k in ('actions', 'only', 'exclude'):
            continue
        d[k] = {a: probe(b) for a, b in v.items()} if k == 'filters' and v else plain(v)
    if getattr(type(p), 'title', None) and not d.get('title'):
        d['title'] = plain(type(p).title)
    attrs = getattr(p, '_attrs', None)
    if attrs:
        d['attrs'] = [{'name': n, 'class': type(a).__name__, **{k: plain(v) for k, v in vars(a).items() if v is not None}}
                      for n, a in attrs.items()]
    d.pop('_attrs', None)
    return d


def dump_layout(view):
    lay = getattr(view, 'layout', None)
    if lay is None:
        return None
    return [[[dump_panel(p) for p in col.panels] for col in row.columns] for row in lay.rows]


def dump_fieldset(fs):
    def item(i):
        if isinstance(i, str):
            return i
        kids = getattr(i, 'items', None) or getattr(i, 'fields', None) or getattr(i, 'groups', None)
        d = {'group': type(i).__name__, **{k: plain(v) for k, v in vars(i).items() if k not in ('items', 'fields', 'groups')}}
        if kids and not callable(kids):
            d['items'] = [item(k) for k in kids]
        return d
    return {'name': plain(fs.name), 'items': [item(i) for i in fs.items]}


def dump_form(form):
    fields = {}
    for n, f in form.base_fields.items():
        d = {'class': type(f).__name__, 'label': plain(f.label), 'required': f.required, 'help': plain(f.help_text) or None}
        qs = getattr(f, 'queryset', None)
        if qs is not None:
            d['to'] = label(qs.model)
        if getattr(f, 'query_params', None):
            d['query_params'] = plain(f.query_params)
        fields[n] = {k: v for k, v in d.items() if v is not None}
    return {'fieldsets': [dump_fieldset(f) for f in getattr(form, 'fieldsets', ()) or ()], 'fields': fields}


def dump_table(t):
    return {'default': list(getattr(t.Meta, 'default_columns', ()) or ()),
            'columns': [{'name': n, 'class': type(c).__name__, 'label': plain(c.verbose_name),
                         'accessor': str(c.accessor) if c.accessor else None}
                        for n, c in t.base_columns.items()]}


def dump_filters(fs):
    return [[n, type(f).__name__, f.field_name, f.lookup_expr, bool(f.exclude),
             f.method if isinstance(f.method, str) else None, f.extra.get('to_field_name')]
            for n, f in fs.base_filters.items()]


def attempt(what, fn, *a):
    try:
        return fn(*a)
    except Exception as e:
        problems.append(f'{what}: {e!r}')


def dump_constraint(m, c):
    custom = c.violation_error_message != c.default_violation_error_message
    simple = c.fields and c.condition is None
    return {'name': c.name, 'message': str(c.get_violation_error_message()) if custom or not simple else m().unique_error_message(m, c.fields).messages[0]}


def dump_validators(f):
    out = []
    for v in f.validators:
        limit = getattr(v, 'limit_value', None)
        if isinstance(limit, (int, float, Decimal)):
            out.append([type(v).__name__, float(limit) if isinstance(limit, Decimal) else limit, str(v.message)])
        elif getattr(v, 'regex', None) is not None:
            out.append(['RegexValidator', v.regex.pattern, str(v.message)])
        else:
            out.append([type(v).__name__ if not callable(getattr(v, '__name__', None)) and not hasattr(v, '__name__') else v.__name__, None, None])
    return out


# --- per model --------------------------------------------------------------------------------------------------------
result = {}
for m in apps.get_models():
    if m._meta.app_label not in APPS:
        continue
    k, meta = label(m), m._meta
    d = {'features': sorted(n for n, test in registry['model_features'].items() if test(m)), 'reverse': [],
         'link_targets': {}}
    for r in meta.related_objects:
        d['reverse'].append({'query_name': r.name, 'accessor': r.get_accessor_name(), 'from': label(r.related_model),
                             'field': r.field.name, 'many_to_many': r.many_to_many, 'hidden': r.hidden})
    for g in meta.private_fields:
        if hasattr(g, 'ct_field'):
            q = meta.get_field(g.ct_field).get_limit_choices_to()
            d['link_targets'][g.name] = sorted(
                f'{c.app_label}.{c.model}' for c in ContentType.objects.filter(q)) if q else None
        elif hasattr(g, 'object_id_field_name'):
            d['reverse'].append({'query_name': g.name, 'accessor': g.name, 'from': label(g.related_model),
                                 'type_field': g.content_type_field_name, 'id_field': g.object_id_field_name})
    if k in api_views:
        d['api_path'], cls = '/' + api_views[k][0], api_views[k][1]
        if getattr(cls, 'serializer_class', None):
            d['serializer'] = attempt(f'serializer {k}', lambda: dump_serializer(cls.serializer_class(context={'request': None})))
    def nested():
        from utilities.api import get_serializer_for_model
        return dump_serializer(get_serializer_for_model(m)(nested=True, context={'request': None}))
    if k in api_views:
        d['nested_serializer'] = attempt(f'nested serializer {k}', nested)
    d['clone_fields'] = list(getattr(m, 'clone_fields', ()))
    d['unique'] = {f.name: str(m().unique_error_message(m, (f.name,))) for f in meta.fields if f.unique and not f.primary_key}
    d['constraints'] = [dump_constraint(m, c) for c in meta.constraints if isinstance(c, UniqueConstraint)]
    clean_fields = getattr(getattr(api_views.get(k, (0, None))[1], 'serializer_class', None), 'Meta', None)
    d['model_clean_fields'] = list(getattr(clean_fields, 'model_clean_fields', ()))
    d['validators'] = {f.name: v for f in meta.fields if (v := dump_validators(f))}
    colors = {}
    for f in meta.fields:
        getter = getattr(m, f'get_{f.name}_color', None)
        if f.choices and getter:
            def palette():
                o, found = m(), {}
                for value, _ in f.flatchoices:
                    setattr(o, f.name, value)
                    found[str(value)] = plain(getter(o))
                return found
            colors[f.name] = attempt(f'colors {k}.{f.name}', palette)
    if colors:
        d['colors'] = colors
    fs = registry['filtersets'].get(k)
    if fs:
        d['filters'] = dump_filters(fs)
    if k in list_tables:
        path, cls = list_tables[k]
        d['list_path'], d['table'] = path, attempt(f'table {k}', dump_table, cls.table)
        if getattr(cls, 'filterset_form', None):
            d['filter_form'] = attempt(f'filter form {k}', dump_form, cls.filterset_form)
    d['tabs'] = []
    for v in registry['views'][meta.app_label].get(meta.model_name, []):
        view = v['view']
        if isinstance(view, str):
            continue
        if v['name'] == '':
            d['layout'] = attempt(f'layout {k}', dump_layout, view)
        if v['name'] == 'edit' and getattr(view, 'form', None):
            d['form'] = attempt(f'form {k}', dump_form, view.form)
        if getattr(view, 'tab', None):
            d['tabs'].append({'name': v['name'], 'path': v['path'], 'label': plain(view.tab.label),
                              'weight': view.tab.weight, 'child_model': label(view.child_model)
                              if getattr(view, 'child_model', None) else None})
    result[k] = d

# --- usage in the loaded data ------------------------------------------------------------------------------------------
usage = {}
for m in apps.get_models():
    if m._meta.app_label not in APPS or m._meta.proxy:
        continue
    total = m._base_manager.count()
    u = {'rows': total, 'relations': {}}
    if total:
        for f in m._meta.fields:
            if f.is_relation:
                u['relations'][f.name] = m._base_manager.filter(**{f.name + '__isnull': False}).count()
        for f in m._meta.many_to_many:
            if hasattr(f.remote_field, 'through') and f.remote_field.through._meta.label_lower != 'extras.taggeditem':
                u['relations'][f.name] = f.remote_field.through._base_manager.count()
        for g in m._meta.private_fields:
            if hasattr(g, 'ct_field'):
                rows = m._base_manager.values(f'{g.ct_field}__app_label', f'{g.ct_field}__model').annotate(n=Count('pk')).order_by()
                u.setdefault('generic', {})[g.name] = {f"{r[f'{g.ct_field}__app_label']}.{r[f'{g.ct_field}__model']}": r['n'] for r in rows}
    usage[label(m)] = u

from dcim.models import Cable
from dcim import constants

pairs = Counter()
for c in Cable.objects.prefetch_related('terminations'):
    ends = defaultdict(set)
    for t in c.terminations.all():
        ends[t.cable_end].add(label(t.termination_type.model_class()))
    pairs[' <-> '.join(sorted('+'.join(sorted(ends[e])) or '(open)' for e in 'AB'))] += 1

profiles = {}
for value, _ in Cable._meta.get_field('profile').flatchoices:
    prof = Cable(profile=value).profile_class()
    profiles[value] = {end: [[c, p, *(prof.get_mapped_position(end, c, p) or (None, None))]
                             for c, n in getattr(prof, f'{end.lower()}_connectors').items() for p in range(1, n + 1)]
                       for end in 'AB'}

json.dump({
    'cable_profiles': profiles,
    'models': result, 'serializers': serializers, 'usage': usage, 'cable_pairs': dict(pairs),
    'cable_compatibility': constants.COMPATIBLE_TERMINATION_TYPES,
    'counters': {label(m): {str(k): list(map(str, v)) if isinstance(v, (list, tuple)) else str(v) for k, v in f.items()}
                 for m, f in registry['counter_fields'].items()},
    'problems': problems,
}, out, indent=0, sort_keys=True)
