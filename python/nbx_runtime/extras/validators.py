"""Custom validator classes (CUSTOM_VALIDATORS and PROTECTION_RULES), as NetBox's extras.validators: validation_rules by attribute
path, then validate(instance, request). fail(message, field) refuses the change. Related objects are read through the server."""
import importlib.util
import os
import re
from types import SimpleNamespace

from nbx import Row, ValidationError, call

MESSAGES = {"eq": "Ensure this value is equal to {}.", "neq": "Ensure this value does not equal {}.",
            "min": "Ensure this value is greater than or equal to {}.", "max": "Ensure this value is less than or equal to {}.",
            "min_length": "Ensure this value has at least {} characters.", "max_length": "Ensure this value has at most {} characters.",
            "regex": "Enter a valid value.", "required": "This field must not be empty."}


class Instance(Row):
    """The object a validator is called with: its values, and the related objects it names (instance.site.name)."""

    def __init__(self, model, values, relations):
        super().__init__(values)
        self.__dict__["_key"] = model
        self.__dict__["_relations"] = relations

    def __getattr__(self, name):
        target = self.__dict__.get("_relations", {}).get(name)
        if target is None:
            return super().__getattr__(name)
        pk = self.__dict__["_data"].get(name)
        found = None if pk is None else call("get", model=target, pk=pk)
        return None if found is None else Instance(found["model"], found["values"], found["relations"])


class CustomValidator:
    """The base class. Subclasses may set validation_rules and override validate(instance, request)."""

    validation_rules = {}

    def __init__(self, validation_rules=None):
        if validation_rules is not None:
            self.validation_rules = validation_rules

    def __call__(self, instance, request):
        for path, tests in self.validation_rules.items():
            value = instance
            for step in path.split("."):
                value = None if value is None else getattr(value, step)
            for test, limit in tests.items():
                if not _holds(test, value, limit):
                    self.fail(MESSAGES[test].format(limit), field=path)
        self.validate(instance, request)

    def validate(self, instance, request):
        pass

    def fail(self, message, field=None):
        raise ValidationError({field or "__all__": [message]})


def _holds(test, value, limit):
    if test == "eq":
        return value == limit
    if test == "neq":
        return value != limit
    if test == "min":
        return value is not None and value >= limit
    if test == "max":
        return value is not None and value <= limit
    if test == "min_length":
        return len(value or "") >= limit
    if test == "max_length":
        return len(value or "") <= limit
    if test == "regex":
        return re.search(limit, str(value or "")) is not None
    if test == "required":
        return limit is not True or value not in (None, "", [], {})
    raise ValueError(f"There is no validation test {test}.")


_modules = {}


def _load(folder, module, name):
    """The class of a module: a.b is the file a/b.py in the folder. The server has checked the name and the folder."""
    path = os.path.join(folder, *module.split(".")) + ".py"
    if path not in _modules:
        if not os.path.isfile(path):
            raise ImportError(f"There is no file for the module {module}.")
        spec = importlib.util.spec_from_file_location("nbx_validators." + module, path)
        loaded = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(loaded)
        _modules[path] = loaded
    cls = getattr(_modules[path], name, None)
    if cls is None:
        raise AttributeError(f"{module} has no class {name}.")
    return cls


def check(folder, job):
    """Runs the validator of a job on its object. Returns the refusals as [field, message] pairs; none lets the change through."""
    validator = _load(folder, job["module"], job["class"])()
    instance = Instance(**job["instance"])
    request = SimpleNamespace(user=SimpleNamespace(**job["user"]))
    try:
        if isinstance(validator, CustomValidator):
            validator(instance, request)
        else:
            validator.validate(instance, request)
    except ValidationError as e:
        errors = e.error_dict if hasattr(e, "error_dict") else {"__all__": e.error_list}
        return [[field, message] for field, messages in errors.items() for message in messages]
    return []
