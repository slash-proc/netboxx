"""Dump NetBox's own definitions as JSON. Runs inside the reference container (see tools/refresh_spec.sh)."""
import json
import os
import sys

# The image's config loader prints banners to stdout; keep that stream for the JSON only.
sys.stdout = sys.stderr
sys.path.insert(0, '/opt/netbox/netbox')
os.chdir('/opt/netbox/netbox')
os.environ.setdefault('DJANGO_SETTINGS_MODULE', 'netbox.settings')
import django

django.setup()

from django.apps import apps
from django.urls import URLResolver, get_resolver, reverse
from django.utils import translation

translation.activate('en')

APPS = ('account', 'circuits', 'core', 'dcim', 'extras', 'ipam', 'tenancy', 'users', 'virtualization', 'vpn',
        'wireless')
# Django's own tables that NetBox models point at.
FRAMEWORK = ('contenttypes.contenttype', 'auth.permission')
problems = []


def plain(v):
    return v if isinstance(v, (str, int, float, bool, type(None))) else None


def label(model):
    return model._meta.label_lower


def field(f):
    d = {'name': f.name, 'column': getattr(f, 'column', None), 'type': type(f).__name__,
         'null': f.null, 'blank': f.blank, 'unique': f.unique, 'primary_key': f.primary_key,
         'max_length': f.max_length, 'editable': f.editable, 'db_index': f.db_index}
    if getattr(f, 'db_collation', None):
        d['collation'] = f.db_collation
    if getattr(f, 'max_digits', None):
        d['max_digits'], d['decimal_places'] = f.max_digits, f.decimal_places
    if hasattr(f, 'base_field'):
        d['base_type'] = type(f.base_field).__name__
    if f.is_relation and f.related_model:
        d['to_column'] = f.target_field.column
        d['to'] = label(f.related_model)
        rel = getattr(f.remote_field, 'on_delete', None)
        d['on_delete'] = rel.__name__ if rel else None
    if f.has_default() and not callable(f.default):
        d['default'] = plain(f.default)
    if f.choices:
        d['choices'] = [[plain(k), str(v)] for k, v in f.flatchoices]
    return d


def model_info(m):
    meta = m._meta
    constraints = []
    for c in meta.constraints:
        constraints.append({'name': c.name, 'kind': type(c).__name__, 'fields': list(getattr(c, 'fields', ()) or ()),
                            'condition': str(c.condition) if getattr(c, 'condition', None) is not None else None,
                            'nulls_distinct': getattr(c, 'nulls_distinct', None),
                            'expressions': [str(e) for e in getattr(c, 'expressions', ()) or ()]})
    return {
        'app': meta.app_label, 'name': meta.model_name, 'class': m.__name__, 'table': meta.db_table,
        'verbose_name': str(meta.verbose_name), 'verbose_name_plural': str(meta.verbose_name_plural),
        'proxy': meta.proxy, 'auto_created': bool(meta.auto_created),
        'ordering': [str(o) for o in meta.ordering],
        'bases': [c.__name__ for c in m.__mro__[1:] if c not in (object,)],
        # A model extending another table has only its own columns; a proxy has none, so show its parent's.
        'fields': [field(f) for f in (meta.fields if meta.proxy else meta.local_fields)],
        'many_to_many': [{'name': f.name, 'blank': f.blank, 'to': label(f.related_model), 'type': type(f).__name__,
                          'through': label(f.remote_field.through) if getattr(f.remote_field, 'through', None) else None}
                         for f in meta.many_to_many],
        'indexes': [{'name': i.name, 'kind': type(i).__name__, 'fields': list(i.fields),
                     'expressions': [str(e) for e in i.expressions]} for i in meta.indexes],
        'generic_fks': [{'name': f.name, 'type_field': f.ct_field, 'id_field': f.fk_field}
                        for f in meta.private_fields if hasattr(f, 'fk_field')],
        'unique_together': [list(u) for u in meta.unique_together],
        'constraints': constraints,
    }


def menu():
    from netbox.navigation.menu import get_menus
    out = []
    for m in get_menus():
        groups = []
        for g in m.groups:
            items = []
            for i in g.items:
                try:
                    url = reverse(i.link)
                except Exception as e:
                    url = None
                    problems.append(f'menu {i.link}: {e}')
                items.append({'label': str(i.link_text), 'view': i.link, 'path': url,
                              'permissions': list(i.permissions or ())})
            groups.append({'label': str(g.label), 'items': items})
        out.append({'label': str(m.label), 'icon': m.icon_class, 'groups': groups})
    return out


def walk(resolver, prefix=''):
    for p in resolver.url_patterns:
        path = prefix + str(p.pattern)
        if isinstance(p, URLResolver):
            yield from walk(p, path)
        else:
            yield path, p


def routes():
    api, ui = [], []
    for path, p in walk(get_resolver()):
        cb = p.callback
        cls = getattr(cb, 'cls', None) or getattr(cb, 'view_class', None)
        if cls is None or '(?P<format>' in path or '<drf_format_suffix' in path:
            continue
        qs = getattr(cls, 'queryset', None)
        model = label(qs.model) if qs is not None else None
        if path.startswith('api/'):
            actions = getattr(cb, 'actions', None)
            r = {'path': path, 'view': cls.__name__, 'model': model,
                 'methods': sorted(actions) if actions else
                 sorted(m for m in ('get', 'post', 'put', 'patch', 'delete') if hasattr(cls, m))}
            if actions and actions.get('get') == 'list':
                fs = getattr(cls, 'filterset_class', None)
                r['filters'] = sorted(fs.base_filters) if fs else []
                try:
                    ser = cls.serializer_class(context={'request': None})
                    r['serializer'] = [{'name': n, 'type': type(f).__name__, 'read_only': f.read_only,
                                        'required': f.required} for n, f in ser.fields.items()]
                except Exception as e:
                    problems.append(f'serializer {cls.__name__}: {e!r}')
            api.append(r)
        else:
            r = {'path': path, 'name': p.name, 'view': cls.__name__, 'model': model}
            table = getattr(cls, 'table', None)
            meta = getattr(table, 'Meta', None)
            if meta is not None:
                r['columns'] = list(getattr(meta, 'default_columns', ()) or ())
            ui.append(r)
    return api, ui


models = sorted((model_info(m) for m in apps.get_models(include_auto_created=True)
                 if m._meta.app_label in APPS or label(m) in FRAMEWORK), key=lambda d: (d['app'], d['name']))
api, ui = routes()
from django.conf import settings

json.dump({'netbox_version': settings.RELEASE.version, 'menu': menu(), 'models': models,
           'api_routes': sorted(api, key=lambda r: r['path']), 'ui_routes': sorted(ui, key=lambda r: r['path']),
           'problems': problems}, sys.__stdout__, indent=1, sort_keys=True)
