"""Which columns NetBox's bulk import forms take, read from its Python source with ast (no NetBox needed): spec/import.json.
usage: tools/introspect_import.py NETBOX_SOURCE_DIR > spec/import.json (keeps the models of spec/connections.json)
Per model: the columns in NetBox's order (Meta.fields first, then the declared columns that are not model fields);
per column: class, required, label, help, choices (as written in the source), to_field_name (the related object's
attribute; null means the primary key, as CSVModelChoiceField does) and, for model fields, the type from netbox.json."""
import ast, glob, json, os, sys

root = sys.argv[1]
here = os.path.dirname(os.path.abspath(__file__))
classes = {}  # class name -> bases, declared fields, Meta, file parts
for path in glob.glob(os.path.join(root, '**', '*.py'), recursive=True):
    if '/tests/' in path or '/migrations/' in path:
        continue
    tree = ast.parse(open(path, encoding='utf-8').read())
    parts = os.path.relpath(path, root).split(os.sep)
    for node in tree.body:
        if not isinstance(node, ast.ClassDef):
            continue
        fields, meta = {}, None
        for item in node.body:
            if isinstance(item, ast.Assign) and len(item.targets) == 1 and isinstance(item.targets[0], ast.Name):
                call = item.value
                cls = ''
                if isinstance(call, ast.Call):
                    cls = call.func.attr if isinstance(call.func, ast.Attribute) else getattr(call.func, 'id', '')
                if cls.endswith('Field'):
                    info = {'class': cls, 'required': 'Boolean' not in cls}  # a yes/no box is never required in a form
                    for kw in call.keywords:
                        if kw.arg == 'label':
                            info['label'] = kw.value.args[0].value if isinstance(kw.value, ast.Call) and kw.value.args and isinstance(kw.value.args[0], ast.Constant) else (kw.value.value if isinstance(kw.value, ast.Constant) else ast.unparse(kw.value))
                        elif kw.arg == 'help_text':
                            v = kw.value
                            if isinstance(v, ast.Call) and v.args:  # _('...') or format_html_lazy(...)
                                v = v.args[0] if isinstance(v.args[0], ast.Constant) else v
                            info['help'] = v.value if isinstance(v, ast.Constant) else ast.unparse(kw.value)
                        elif kw.arg == 'choices':
                            info['choices'] = ast.unparse(kw.value)
                        elif kw.arg == 'required':
                            info['required'] = ast.literal_eval(kw.value)
                        elif kw.arg == 'to_field_name':
                            info['to_field_name'] = ast.literal_eval(kw.value)
                    if 'ModelChoice' in cls or 'ModelMultipleChoice' in cls or 'ContentType' in cls:
                        info.setdefault('to_field_name', None)
                    fields[item.targets[0].id] = info
            if isinstance(item, ast.ClassDef) and item.name == 'Meta':
                meta = {}
                for m in item.body:
                    if isinstance(m, ast.Assign) and isinstance(m.targets[0], ast.Name):
                        if m.targets[0].id == 'model':
                            meta['model'] = ast.unparse(m.value)
                        elif m.targets[0].id == 'fields':
                            try:
                                meta['fields'] = list(ast.literal_eval(m.value))
                            except ValueError:  # computed, e.g. tuple(...): the declared columns are all we know
                                print(f'{path}: Meta.fields is not a literal', file=sys.stderr)
        bases = [b.attr if isinstance(b, ast.Attribute) else getattr(b, 'id', '') for b in node.bases]
        classes.setdefault(node.name, {'bases': bases, 'fields': fields, 'meta': meta, 'parts': parts})


def chain(name, seen=()):  # base classes first, so that children override
    if name not in classes or name in seen:
        return []
    out = []
    for b in classes[name]['bases']:
        out += chain(b, seen + (name,))
    return out + [name]


# Model fields of the models we have: type and blank (a blank field is optional in its ModelForm).
netbox = json.load(open(os.path.join(here, '..', 'spec', 'netbox.json')))
model_fields = {}
for m in netbox['models']:
    model_fields[f"{m['app']}.{m['class'].lower()}"] = {f['name']: f for f in m['fields']}

known = json.load(open(os.path.join(here, '..', 'spec', 'connections.json')))['models']
out = {}
for name, c in classes.items():
    if not name.endswith('ImportForm') or c['parts'][-1] != 'bulk_import.py':
        continue
    chained = chain(name)
    declared, meta = {}, {}
    for k in chained:
        declared.update(classes[k]['fields'])
    for k in reversed(chained):  # the most derived Meta that lists the columns
        if classes[k]['meta'] and 'fields' in classes[k]['meta']:
            meta = classes[k]['meta']
            break
    # The model is named in the most derived Meta that has one.
    model_name = None
    for k in reversed(chained):
        if classes[k]['meta'] and 'model' in classes[k]['meta']:
            model_name = classes[k]['meta']['model']
            break
    if model_name is None:
        continue
    key = f"{classes[chained[-1]]['parts'][0]}.{model_name.lower()}"
    if key not in known:
        continue
    names = list(meta.get('fields', []))
    names += [n for n in declared if n not in names]
    # Not columns: the change log message is a field of the page, custom_field_data and _init_time are internal.
    names = [n for n in names if not n.startswith('_') and n not in ('custom_field_data', 'changelog_message')]
    cols, mf = {}, model_fields.get(key, {})
    for n in names:
        if n in declared:
            info = dict(declared[n])
            if n in mf:
                info['model_type'] = mf[n]['type']
        elif n in mf:
            info = {'class': mf[n]['type'], 'required': not mf[n]['blank'] and 'Boolean' not in mf[n]['type'], 'model_type': mf[n]['type']}
        elif n == 'tags' and 'tags' in classes.get('NetBoxModelImportForm', {}).get('fields', {}):
            # Tags are not a model field (netbox.json has none): a form that lists them in Meta gets the base form's column.
            info = dict(classes['NetBoxModelImportForm']['fields']['tags'])
        else:
            continue  # not a column of this model (e.g. a name only the form knows)
        cols[n] = info
    out[key] = {'form': name, 'fields': cols}
json.dump(dict(sorted(out.items())), sys.stdout, indent=1, ensure_ascii=False)
print()
