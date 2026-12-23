"""The filter panel of every list of NetBox: the fields and fieldsets of each list's FilterForm, with a kind per field.
Runs inside the reference container (see tools/refresh_spec.sh); reads only: spec/filter_forms.json
usage: docker compose -f dev/netbox-ref/compose.yaml exec -T netbox /opt/netbox/venv/bin/python - < tools/introspect_filters.py"""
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

from django import forms
from django.urls import URLResolver, get_resolver
from django.utils import translation
from django.utils.functional import Promise

from netbox.registry import registry

translation.activate('en')
problems = []


def label(m):
    return m._meta.label_lower


def plain(v):
    if isinstance(v, Promise):
        return str(v)
    if isinstance(v, (str, int, float, bool)) or v is None:
        return v
    if isinstance(v, dict):
        return {str(k): plain(x) for k, x in v.items()}
    if isinstance(v, (list, tuple)):
        return [plain(x) for x in v]
    return str(v)


def walk(resolver, prefix=''):
    for p in resolver.url_patterns:
        path = prefix + str(p.pattern)
        if isinstance(p, URLResolver):
            yield from walk(p, path)
        else:
            yield path, p


def kind(f):
    """One of: object, tag, choice, yesno, number, date, datetime, time, text."""
    if type(f).__name__ == 'TagFilterField':
        return 'tag'
    if getattr(f, 'queryset', None) is not None:
        return 'object'
    if isinstance(f, (forms.NullBooleanField, forms.BooleanField)):
        return 'yesno'
    if isinstance(f, forms.ChoiceField):
        values = {str(v) for v, _ in f.choices if v not in ('', None)}
        return 'yesno' if values == {'True', 'False'} else 'choice'
    if isinstance(f, (forms.IntegerField, forms.FloatField, forms.DecimalField)):
        return 'number'
    if isinstance(f, forms.DateTimeField):
        return 'datetime'
    if isinstance(f, forms.DateField):
        return 'date'
    if isinstance(f, forms.TimeField):
        return 'time'
    return 'text'


def dump_field(name, f):
    d = {'kind': kind(f), 'label': plain(f.label) or name, 'many': isinstance(f, (forms.MultipleChoiceField, forms.ModelMultipleChoiceField))}
    if f.help_text:
        d['help'] = plain(f.help_text)
    qs = getattr(f, 'queryset', None)
    if qs is not None:
        d['to'] = label(qs.model)
    if getattr(f, 'query_params', None):
        d['query_params'] = plain(f.query_params)
    if d['kind'] == 'choice':
        d['choices'] = [[plain(v), str(t)] for v, t in f.choices if v not in ('', None)]
    return d


def dump_form(form):
    fieldsets = []
    for fs in getattr(form, 'fieldsets', ()) or ():
        items = []
        for i in fs.items:
            if isinstance(i, str):
                items.append(i)
            else:
                problems.append(f'{form.__name__}: fieldset item {i!r} is not a name')
        fieldsets.append({'name': plain(fs.name), 'items': items})
    fields = {n: dump_field(n, f) for n, f in form.base_fields.items()}
    return {'fieldsets': fieldsets, 'fields': fields}


# The list view of every model, with the FilterForm of its table.
result = {}
for path, p in walk(get_resolver()):
    cb = p.callback
    if path.startswith('api/') or '<' in path:
        continue
    cls = getattr(cb, 'view_class', None)
    if cls is None or not getattr(cls, 'table', None) or getattr(cls, 'queryset', None) is None:
        continue
    if not any(b.__name__ == 'ObjectListView' for b in cls.__mro__):
        continue
    k = label(cls.queryset.model)
    if k in result:
        continue
    form = getattr(cls, 'filterset_form', None)
    if form is None:
        result[k] = {'fieldsets': [], 'fields': {}}
        continue
    try:
        result[k] = dump_form(form)
    except Exception as e:
        problems.append(f'{k}: {e!r}')

json.dump({'models': dict(sorted(result.items())), 'problems': problems}, out, indent=1, sort_keys=True, ensure_ascii=False)
print()
