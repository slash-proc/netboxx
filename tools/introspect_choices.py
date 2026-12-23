"""Writes the choice sets of NetBox's */choices.py as JSON (values and CHOICES), read from the source: nothing is imported.
Run: python3 tools/introspect_choices.py PATH/TO/netbox/netbox > python/nbx_runtime/choices.json"""
import ast
import json
import pathlib
import sys


def literal(node, names):
    if isinstance(node, ast.Constant):
        return node.value
    if isinstance(node, ast.Name) and node.id in names:
        return names[node.id]
    if isinstance(node, ast.Call) and getattr(node.func, 'id', '') == '_' and node.args:  # _('Label')
        return literal(node.args[0], names)
    raise ValueError(f'not a literal: {ast.dump(node)[:80]}')


def pair(parts, names):
    return [literal(parts[0], names), literal(parts[1], names)]


def entries(items, names):
    """Choice(value, label, ...) or (value, label); a tuple of Choice calls is flattened; (label, (choices...)) is a group."""
    out = []
    for item in items:
        if isinstance(item, ast.Call):
            out.append(pair(item.args, names))
        elif isinstance(item, ast.Tuple) and isinstance(item.elts[0], ast.Call):
            out.extend(entries(item.elts, names))
        elif isinstance(item, ast.Tuple) and len(item.elts) == 2 and isinstance(item.elts[1], ast.Tuple):
            out.append([literal(item.elts[0], names), entries(item.elts[1].elts, names)])
        elif isinstance(item, ast.Tuple):
            out.append(pair(item.elts, names))
        else:
            raise ValueError(f'not a choice: {ast.dump(item)[:80]}')
    return out


def choice_set(cls, module_names):
    names, choices = dict(module_names), []
    for node in cls.body:
        if not isinstance(node, ast.Assign) or len(node.targets) != 1 or not isinstance(node.targets[0], ast.Name):
            continue
        target = node.targets[0].id
        if target == 'CHOICES':
            choices = entries(node.value.elts, names)
        elif target.isupper() and isinstance(node.value, ast.Constant):
            names[target] = node.value.value
    return {k: v for k, v in names.items() if k not in module_names or k in cls_names(cls)}, choices


def cls_names(cls):
    return {n.targets[0].id for n in cls.body if isinstance(n, ast.Assign) and isinstance(n.targets[0], ast.Name)}


root = pathlib.Path(sys.argv[1])
out, problems = {}, []
for path in sorted(root.glob('*/choices.py')):
    app = path.parent.name
    tree = ast.parse(path.read_text(encoding='utf-8')).body
    module_names = {}
    for node in tree:
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name) and isinstance(node.value, ast.Constant):
            module_names[node.targets[0].id] = node.value.value
    for cls in tree:
        if not (isinstance(cls, ast.ClassDef) and cls.name.endswith('Choices')):
            continue
        try:
            values, choices = choice_set(cls, module_names)
        except (ValueError, AttributeError, IndexError, TypeError) as e:
            problems.append(f'{app}.{cls.name}: {e}')
            continue
        out.setdefault(app, {})[cls.name] = {'values': {k: v for k, v in values.items() if k.isupper()}, 'choices': choices}
json.dump(out, sys.stdout, indent=1, ensure_ascii=False)
print(f'{sum(len(v) for v in out.values())} choice sets written; not read: {problems}', file=sys.stderr)
