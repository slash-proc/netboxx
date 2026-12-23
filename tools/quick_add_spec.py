"""Writes spec/quick_add.json: the object fields of the original's edit forms that offer quick add (quick_add=True).

  python3 tools/quick_add_spec.py /path/to/netbox/netbox > spec/quick_add.json

Result: {"form type": {"field": "type of the object it picks", ...}}, found in */forms/model_forms.py.
"""
import ast, glob, json, os, sys

root = sys.argv[1]
known = {f"{m['app']}.{m['class'].lower()}" for m in json.load(open(os.path.join(os.path.dirname(__file__), "..", "spec", "netbox.json")))["models"]}
PICKERS = {"DynamicModelChoiceField", "DynamicModelMultipleChoiceField"}
out = {}

def qualify(name, apps):  # the type a name refers to, as "app.model"; apps: where it may come from, first is best
    return next((key for key in (f"{a}.{name.lower()}" for a in apps) if key in known), None)

for path in sorted(glob.glob(os.path.join(root, "*", "forms", "model_forms.py"))):
    app = os.path.basename(os.path.dirname(os.path.dirname(path)))
    tree = ast.parse(open(path).read())
    imported, starred = {}, []  # class name -> app of its models module; apps of "from x.models import *"
    for node in tree.body:
        if isinstance(node, ast.ImportFrom) and node.module and node.module.endswith(".models"):
            for alias in node.names:
                if alias.name == "*":
                    starred.append(node.module.split(".")[0])
                else:
                    imported[alias.asname or alias.name] = node.module.split(".")[0]
    for cls in (n for n in tree.body if isinstance(n, ast.ClassDef)):
        model = None
        for meta in (n for n in cls.body if isinstance(n, ast.ClassDef) and n.name == "Meta"):
            for stmt in meta.body:
                if isinstance(stmt, ast.Assign) and isinstance(stmt.targets[0], ast.Name) and stmt.targets[0].id == "model" and isinstance(stmt.value, ast.Name):
                    model = stmt.value.id
        if model is None:
            continue
        form_key = qualify(model, [imported.get(model, app), app, *starred])
        for stmt in cls.body:
            if not (isinstance(stmt, ast.Assign) and isinstance(stmt.value, ast.Call) and isinstance(stmt.value.func, ast.Name) and stmt.value.func.id in PICKERS):
                continue
            kw = {k.arg: k.value for k in stmt.value.keywords}
            if not (isinstance(kw.get("quick_add"), ast.Constant) and kw["quick_add"].value is True):
                continue
            names = [n.id for n in ast.walk(kw.get("queryset", ast.Constant(None))) if isinstance(n, ast.Name) and n.id[:1].isupper()]
            to = next((qualify(n, [imported.get(n, ""), *starred, app]) for n in names if qualify(n, [imported.get(n, ""), *starred, app])), None)
            if form_key is None or to is None:
                print(f"skipped {app} {cls.name}.{stmt.targets[0].id}", file=sys.stderr)
                continue
            out.setdefault(form_key, {})[stmt.targets[0].id] = to
print(json.dumps(dict(sorted(out.items())), indent=1, sort_keys=True))
