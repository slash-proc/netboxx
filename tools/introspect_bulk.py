"""Which fields NetBox's bulk edit forms offer, read from its Python source with ast (no NetBox needed): spec/bulk.json.
usage: tools/introspect_bulk.py NETBOX_SOURCE_DIR > spec/bulk.json (keeps the models of spec/connections.json)"""
import ast, glob, json, os, sys

root = sys.argv[1]
classes = {}  # class name -> bases, fields, Meta options, file parts
for path in glob.glob(os.path.join(root, '**', '*.py'), recursive=True):
    if '/tests/' in path or '/migrations/' in path:
        continue
    tree = ast.parse(open(path, encoding='utf-8').read())
    parts = os.path.relpath(path, root).split(os.sep)
    for node in tree.body:
        if not isinstance(node, ast.ClassDef):
            continue
        fields, meta = {}, {}
        for item in node.body:
            if isinstance(item, ast.Assign) and len(item.targets) == 1 and isinstance(item.targets[0], ast.Name):
                name = item.targets[0].id
                if name == 'nullable_fields':
                    meta['nullable'] = list(ast.literal_eval(item.value))
                elif isinstance(item.value, ast.Call):
                    call = item.value
                    cls = call.func.attr if isinstance(call.func, ast.Attribute) else getattr(call.func, 'id', '')
                    if not cls.endswith('Field'):
                        continue
                    info = {'class': cls}
                    for kw in call.keywords:
                        if kw.arg == 'label':
                            v = kw.value.args[0] if isinstance(kw.value, ast.Call) and kw.value.args else kw.value
                            info['label'] = v.value if isinstance(v, ast.Constant) else ast.unparse(kw.value)
                        elif kw.arg == 'choices':
                            info['choices'] = ast.unparse(kw.value)
                        elif kw.arg == 'required':
                            info['required'] = ast.literal_eval(kw.value)
                        elif kw.arg == 'disabled' and ast.literal_eval(kw.value):
                            info['disabled'] = True
                    fields[name] = info
            if isinstance(item, ast.ClassDef) and item.name == 'Meta':
                for m in item.body:
                    if isinstance(m, ast.Assign) and isinstance(m.targets[0], ast.Name):
                        if m.targets[0].id == 'model':
                            meta['model'] = ast.unparse(m.value)
                        elif m.targets[0].id == 'nullable_fields':
                            meta['nullable'] = list(ast.literal_eval(m.value))
        for b in node.bases:  # form_from_model(Model, [names]) makes one field per name
            if isinstance(b, ast.Call) and getattr(b.func, 'id', '') == 'form_from_model':
                for n in ast.literal_eval(b.args[1]):
                    fields[n] = {'class': 'ModelField'}
        bases = [b.attr if isinstance(b, ast.Attribute) else getattr(b, 'id', '') for b in node.bases if not isinstance(b, ast.Call)]
        # Several classes share a name (OwnerMixin is in models, forms, graphql and serializers): all are kept.
        classes.setdefault(node.name, []).append({'bases': bases, 'fields': fields, 'meta': meta, 'parts': parts})


def pick(name, parts):  # the definition the form means: the one in a forms module of the same app, else in forms, else the first
    cands = classes[name]
    for test in (lambda c: c['parts'][0] == parts[0] and 'forms' in c['parts'], lambda c: 'forms' in c['parts'], lambda c: True):
        hit = [c for c in cands if test(c)]
        if hit:
            return hit[0]


def chain(name, parts, seen=()):  # base classes first, so that children override; returns the definitions
    if name not in classes or name in seen:
        return []
    c = pick(name, parts)
    out = []
    for b in c['bases']:
        out += chain(b, c['parts'], seen + (name,))
    return out + [c]


out = {}
for name, cands in classes.items():
    if not name.endswith('BulkEditForm') or cands[0]['parts'][-1] != 'bulk_edit.py':
        continue
    fields, nullable = {}, []
    defs = chain(name, cands[0]['parts'])
    for c in defs:
        fields.update(c['fields'])
        nullable = c['meta'].get('nullable', nullable)
    # NetBox adds owner and comments to the Set Null list of every bulk edit form that has them (netbox/forms/bulk_edit.py).
    nullable = list(nullable) + [n for n in ('owner', 'comments') if n in fields and n not in nullable]
    model = name[:-len('BulkEditForm')]  # SiteBulkEditForm is the form of Site; the forms do not name their model
    out[f"{cands[0]['parts'][0]}.{model.lower()}"] = {'form': name, 'fields': fields, 'nullable': nullable}
# Only the models we have, and not the form plumbing that every form has.
known = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'spec', 'connections.json')))['models']
for c in out.values():
    c['fields'] = {k: v for k, v in c['fields'].items() if k not in ('pk', 'background_job') and not v.get('disabled')}
json.dump({k: v for k, v in sorted(out.items()) if k in known}, sys.stdout, indent=1, ensure_ascii=False)
print()
