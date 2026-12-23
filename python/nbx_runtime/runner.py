# Runs one custom script for netbox-cxx. The server starts it as: python3 -I runner.py, with its requests on file descriptor 3.
import ast
import json
import os
import resource
import sys
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nbx  # noqa: E402
from extras import scripts  # noqa: E402
from extras.validators import check  # noqa: E402
from utilities.exceptions import AbortScript  # noqa: E402

OUTPUT_LIMIT = 64 * 1024
FILE_LIMIT = 1024 * 1024


class Output:
    """What the script prints goes to the log, up to a limit: a script that prints forever cannot fill the log."""

    def __init__(self, level):
        self.level, self.size, self.full = level, 0, False

    def write(self, text):
        if not self.full and text:
            self.size += len(text)
            if self.size > OUTPUT_LIMIT:
                self.full = True
                nbx.log(self.level, "The output is longer than 64 KB; the rest is left out.")
            else:
                nbx.log(self.level, text)
        return len(text)

    def flush(self):
        pass


def limit_resources():
    """Memory (script_memory, in MB, the first argument) and file size (what print writes to the output file, 1 MB) before the script is loaded."""
    memory = int(sys.argv[1]) << 20
    resource.setrlimit(resource.RLIMIT_AS, (memory, memory))
    resource.setrlimit(resource.RLIMIT_FSIZE, (FILE_LIMIT, FILE_LIMIT))


def _name(node):
    return node.id if isinstance(node, ast.Name) else node.attr if isinstance(node, ast.Attribute) else ""


def _literal(node, default=None):
    try:
        return ast.literal_eval(node)
    except ValueError:
        return default


def describe(path):
    """The script classes of a module file, read from its source and never run: the list and the form show them. A file that does not parse says why."""
    try:
        with open(path, encoding="utf-8") as f:
            tree = ast.parse(f.read(), path)
    except (OSError, SyntaxError, ValueError) as e:
        return {"classes": [], "error": f"{type(e).__name__}: {e}"}
    classes = []
    for node in tree.body:
        if not (isinstance(node, ast.ClassDef) and any(_name(b) in ("Script", "Report") for b in node.bases)):
            continue
        meta = {}
        for item in node.body:
            if isinstance(item, ast.ClassDef) and item.name == "Meta":
                meta = {t.id: _literal(s.value) for s in item.body if isinstance(s, ast.Assign) for t in s.targets if isinstance(t, ast.Name)}
        fields = []
        for stmt in node.body:
            if not (isinstance(stmt, ast.Assign) and len(stmt.targets) == 1 and isinstance(stmt.targets[0], ast.Name) and isinstance(stmt.value, ast.Call)):
                continue
            cls = _name(stmt.value.func)
            if not cls.endswith("Var"):
                continue
            nodes = {k.arg: k.value for k in stmt.value.keywords if k.arg}
            kw = {k: _literal(v) for k, v in nodes.items()}
            field = {"name": stmt.targets[0].id, "class": cls, "label": kw.get("label") or stmt.targets[0].id, "description": kw.get("description") or "",
                     "required": kw.get("required", True) is not False, "options": {k: v for k, v in kw.items() if k not in ("label", "description", "required", "default") and isinstance(v, (str, int, float, bool))}}
            if "model" in nodes: field["model"] = _name(nodes["model"])  # the class name, e.g. Site
            if isinstance(kw.get("query_params"), dict): field["query_params"] = kw["query_params"]
            if cls in ("ChoiceVar", "MultiChoiceVar"): field.update(_choices(nodes.get("choices"), tree))
            fields.append(field)
        classes.append({"name": node.name, "meta": {"name": meta.get("name") or node.name, "description": meta.get("description") or _class_text(node), "commit_default": meta.get("commit_default", True)}, "fields": fields})
    return {"classes": classes, "error": ""}


CHOICES_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "choices.json")


def _shipped(tree, name):
    """The choices of a class imported from NetBox's choices, e.g. from dcim.choices import SiteStatusChoices; None when it is not one of them."""
    for top in tree.body:
        if not (isinstance(top, ast.ImportFrom) and top.module):
            continue
        for alias in top.names:
            if (alias.asname or alias.name) != name:
                continue
            try:
                with open(CHOICES_FILE, encoding="utf-8") as f:
                    entry = json.load(f).get(top.module.split(".")[0], {}).get(alias.name, {})
            except (OSError, ValueError):
                return None
            return [[c[0], c[1]] for c in entry["choices"]] if "choices" in entry else None
    return None


def _choices(node, tree):
    """The choices of a choice variable: a literal list, or a class of this file with CHOICES. Anything imported is not read, and says so."""
    if node is None:
        return {"choices": [], "choices_note": "No choices given."}
    if isinstance(node, ast.Name):
        shipped = _shipped(tree, node.id)
        if shipped is not None:
            return {"choices": shipped}
        for top in tree.body:
            if isinstance(top, ast.ClassDef) and top.name == node.id:
                for stmt in top.body:
                    if isinstance(stmt, ast.Assign) and any(isinstance(t, ast.Name) and t.id == "CHOICES" for t in stmt.targets):
                        node = stmt.value
    value = _literal(node)
    if isinstance(value, (list, tuple)) and all(isinstance(c, (list, tuple)) and len(c) >= 2 for c in value):
        return {"choices": [[c[0], c[1]] for c in value]}
    return {"choices": [], "choices_note": f"Choices from {ast.unparse(node)} are not read from this file."}


def _class_text(node):
    for stmt in node.body:
        if isinstance(stmt, ast.Assign) and any(isinstance(t, ast.Name) and t.id == "description" for t in stmt.targets):
            return _literal(stmt.value, "") or ""
    return ""


def main():
    limit_resources()
    nbx.connect(3)
    nbx.install()
    start = nbx.call("start")
    sys.stdout, sys.stderr = Output("output"), Output("output")
    status, result, error = "completed", None, ""
    try:
        namespace = {"__name__": "nbx_script", "__file__": start["script"]}
        with open(start["script"], encoding="utf-8") as f:
            exec(compile(f.read(), start["script"], "exec"), namespace)
        script = namespace[start["class"]]()
        if hasattr(script, "run"):
            result = script.run(scripts.prepare(type(script), start["data"]), start["commit"])
        else:  # a report: its test methods in order, as NetBox's run_tests
            names = [n for n in dir(script) if n.startswith("test_") and callable(getattr(script, n))]
            if not names:
                raise NotImplementedError(f"{start['class']} has no run() and no test_ methods.")
            nbx.tests(names)
            getattr(script, "pre_run", lambda: None)()
            for name in names:
                script._test = name
                getattr(script, name)()
                script._test = None
            getattr(script, "post_run", lambda: None)()
    except AbortScript as e:  # ends the run as failed with its message only, as in NetBox
        status, error = "errored", str(e)
    except Exception as e:
        status, error = "errored", "".join(traceback.format_exception_only(type(e), e)).strip()
        nbx.log("failure", traceback.format_exc())
    nbx.call("end", status=status, result=result, error=error)


def validators(folder):
    """Custom validator classes, one call at a time from the server: each call is a job, its reads go back to the server."""
    limit_resources()
    nbx.connect(3)
    nbx.install()
    while True:
        try:
            job = nbx.receive()
        except nbx.NbxError:  # the server closed the channel
            return
        try:
            done = {"op": "result", "ok": True, "refused": check(folder, job)}
        except Exception as e:  # the server refuses the change and logs this
            done = {"op": "result", "ok": False, "error": "".join(traceback.format_exception_only(type(e), e)).strip(), "traceback": traceback.format_exc()}
        nbx.send(done)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--describe":  # the server asks what a module file holds; no requests, no limits
        print(json.dumps(describe(sys.argv[2])))
    elif len(sys.argv) == 4 and sys.argv[2] == "--validators":  # the warm process of the custom validators; the folder is argv[3]
        validators(sys.argv[3])
    else:
        main()
