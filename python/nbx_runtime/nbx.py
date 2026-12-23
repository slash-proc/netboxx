# Connection to netbox-cxx, and the models of its apps (dcim.models, ipam.models, ...) made from the server's catalog.
# Every object is read through the server with the rights of the user who runs the script.
import importlib.abc
import importlib.util
import json
import socket

_sock = None
_ids = 0
_buffer = b""
_keys = None
_classes = {}
PAGE = 500
LOOKUPS = {"exact", "iexact", "contains", "icontains", "startswith", "istartswith", "endswith", "iendswith", "in", "gt", "gte", "lt", "lte",
           "isnull", "empty", "regex", "iregex"}
RAW = {"custom_fields", "local_context_data", "config_context"}  # JSON objects whose keys are the user's own names: plain dicts


class NbxError(Exception):
    pass


def connect(fd):
    global _sock
    _sock = socket.socket(fileno=fd)


def receive():
    global _buffer
    while b"\n" not in _buffer:
        chunk = _sock.recv(65536)
        if not chunk:
            raise NbxError("The server closed the connection.")
        _buffer += chunk
    line, _buffer = _buffer.split(b"\n", 1)
    return json.loads(line)


def send(message):
    _sock.sendall((json.dumps(message, default=str) + "\n").encode())


def call(op, **args):
    global _ids
    _ids += 1
    send(dict(args, op=op, id=_ids))
    reply = receive()
    if not reply["ok"]:
        raise NbxError(reply["error"])
    return reply["result"]


def log(level, message, obj=None, test=""):
    call("log", level=level, message=str(message), object=_describe(obj), test=test)


def tests(names):
    call("tests", names=list(names))


def _describe(obj):
    if obj is None:
        return None
    if isinstance(obj, Row) and obj._key:
        return {"model": obj._key, "id": obj.id, "display": str(obj)}
    return str(obj)


def keys():
    global _keys
    if _keys is None:
        _keys = set(call("models"))
    return _keys


class ObjectDoesNotExist(Exception):
    pass


class MultipleObjectsReturned(Exception):
    pass


class ValidationError(Exception):
    """Django's ValidationError: messages by field, or a list of messages for the whole object."""

    def __init__(self, message, code=None, params=None):
        super().__init__(message)
        if isinstance(message, dict):
            self.error_dict = {k: list(v) if isinstance(v, (list, tuple)) else [v] for k, v in message.items()}
        else:
            self.error_list = [str(m) for m in message] if isinstance(message, (list, tuple)) else [str(message)]

    @property
    def message_dict(self):
        if not hasattr(self, "error_dict"):
            raise AttributeError("message_dict")
        return self.error_dict

    @property
    def messages(self):
        if hasattr(self, "error_dict"):
            return [m for msgs in self.error_dict.values() for m in msgs]
        return list(self.error_list)

    def __str__(self):
        return "; ".join(self.messages)


def _is_choice(v):
    return isinstance(v, dict) and set(v) == {"value", "label"}


def _wrap(value):
    if _is_choice(value):  # a choice field is its value, as in NetBox; get_<field>_display() gives the label
        return value["value"]
    if isinstance(value, dict):
        return Row(value)
    if isinstance(value, list):
        return [_wrap(v) for v in value]
    return value


def _plain(v):
    if isinstance(v, Row):
        return v.id
    if isinstance(v, (list, tuple)):
        return [_plain(x) for x in v]
    return v


def _has_row(value):
    return isinstance(value, Row) or (isinstance(value, (list, tuple)) and any(isinstance(x, Row) for x in value))


def _lookups(kwargs):
    # an object means its id: site=site is site__id=<id>, and site__in=[a, b] is site__id__in=[...]
    out = {}
    for key, value in kwargs.items():
        if _has_row(value):
            head, _, last = key.rpartition("__")
            key = head + "__id__" + last if last in LOOKUPS else key + "__id"
            value = _plain(value)
        out[key] = value
    return out


def _terms(args, kwargs):
    terms = [q.tree for q in args]
    if kwargs:
        terms.append(_lookups(kwargs))
    return terms


def _fetch(model, pk):
    rows = call("list", model=model, where=[{"id": pk}], limit=1)
    return rows[0] if rows else {}


class Q:
    """Conditions for filter() and exclude(): & and | combine them, ~ negates one."""

    def __init__(self, *args, **kwargs):
        self.tree = {"$and": _terms(args, kwargs)}

    def _combine(self, op, other):
        q = Q()
        q.tree = {op: [self.tree, other.tree]}
        return q

    def __and__(self, other):
        return self._combine("$and", other)

    def __or__(self, other):
        return self._combine("$or", other)

    def __invert__(self):
        q = Q()
        q.tree = {"$not": self.tree}
        return q


class Row:
    """An object as the REST API shows it. Nested objects are rows too. Changed attributes are saved by save()."""

    _key = None

    def __init__(self, _data=None, /, **changes):
        self.__dict__["_data"] = dict(_data or {})
        self.__dict__["_changes"] = dict(changes)

    def __getattr__(self, name):
        if name.startswith("_"):
            raise AttributeError(name)
        if name in self.__dict__["_changes"]:
            return self.__dict__["_changes"][name]
        data = self.__dict__["_data"]
        if name.startswith("get_") and name.endswith("_display"):
            return lambda: self._label(name[4:-8])  # a method, as in NetBox
        if name == "custom_field_data":
            name = "custom_fields"
        if name in data:
            return data[name] if name in RAW else _wrap(data[name])
        raise NotImplementedError(f"{self._key or 'object'}.{name} is not in the API representation, so scripts cannot read it yet.")

    def _label(self, field):
        raw = self.__dict__["_data"].get(field)
        if _is_choice(raw):
            return raw["label"]
        raise AttributeError(f"{self._key or 'object'} has no choice field {field}.")

    def __setattr__(self, name, value):
        if name.startswith("_"):
            raise AttributeError(f"{name} cannot be set")
        self.__dict__["_changes"][name] = value

    def save(self):
        changes = {k: _plain(v) for k, v in self._changes.items()}
        if "id" in self._data:
            if changes:
                call("update", model=self._key, pk=self.id, data=changes)
        else:
            self.__dict__["_data"] = _fetch(self._key, call("create", model=self._key, data=changes))
        self.__dict__["_changes"] = {}
        self.__dict__["_data"] = _fetch(self._key, self.id)

    def delete(self):
        call("delete", model=self._key, pk=self.id)
        self.__dict__["_data"] = {}

    def full_clean(self):
        """The same rules as the web forms: a dry save that the server undoes at once. Raises ValidationError by field."""
        changes = {k: _plain(v) for k, v in self._changes.items()}
        errors = call("check", model=self._key, pk=self.id, data=changes)
        if errors:
            raise ValidationError({("__all__" if k == "detail" else k): v for k, v in errors.items()})

    @property
    def id(self):
        return self._data.get("id")

    @property
    def pk(self):
        return self._data["id"]

    def __str__(self):
        return str(self._data.get("display", self._data.get("id")))

    def __repr__(self):
        return f"<{self._key or 'Row'} {self}>"

    def __eq__(self, other):
        return isinstance(other, Row) and other._key == self._key and other.id == self.id

    def __hash__(self):
        return hash((self._key, self.id))


class _Values(list):
    """What values() gives: a list of dicts. distinct() drops repeats and keeps the order."""

    def distinct(self):
        out = []
        for v in self:
            if v not in out:
                out.append(v)
        return _Values(out)


def _raw(v):
    if _is_choice(v):
        return v["value"]
    if isinstance(v, dict) and "id" in v:
        return v["id"]
    return v


class QuerySet:
    def __init__(self, model, where=(), order="", start=0, limit=None):
        self.model, self.where_terms, self.ordering, self.start, self.limit = model, tuple(where), order, start, limit

    def _clone(self, **changes):
        state = dict(model=self.model, where=self.where_terms, order=self.ordering, start=self.start, limit=self.limit)
        state.update(changes)
        return QuerySet(**state)

    def filter(self, *args, **kwargs):
        return self._clone(where=self.where_terms + tuple(_terms(args, kwargs)))

    def exclude(self, *args, **kwargs):
        return self._clone(where=self.where_terms + ({"$not": {"$and": _terms(args, kwargs)}},))

    def order_by(self, *names):
        return self._clone(order=",".join(names))

    def _ordered(self):
        return self if self.ordering else self.order_by("id")  # first() and [i] of an unordered set take the lowest id, as NetBox does

    def all(self):
        return self

    def distinct(self, *fields):
        return self  # rows are unique by id already

    def select_related(self, *names):
        return self  # the API already nests the related objects

    prefetch_related = select_related

    def __getitem__(self, index):
        if isinstance(index, int):
            if index < 0:
                raise ValueError("Negative indexing is not supported.")
            rows = self[index:index + 1]._rows()
            if not rows:
                raise IndexError("list index out of range")
            return rows[0]
        if not isinstance(index, slice) or index.step is not None:
            raise NotImplementedError("Only slices and whole numbers of a query set are available in scripts yet.")
        start = self.start + (index.start or 0)
        stop = index.stop if index.stop is None else self.start + index.stop
        limit = None if stop is None else max(stop - start, 0)
        if self.limit is not None:
            limit = self.limit if limit is None else min(limit, self.limit)
        return self._clone(start=start, limit=limit)

    def _rows(self, limit=None):
        out, offset = [], self.start
        while limit is None or len(out) < limit:
            size = PAGE if limit is None else min(PAGE, limit - len(out))
            if self.limit is not None:
                size = min(size, self.limit - (offset - self.start))
                if size <= 0:
                    break
            page = call("list", model=self.model._key, where=list(self.where_terms), order=self.ordering, offset=offset, limit=size)
            out.extend(self.model(row) for row in page)
            offset += len(page)
            if len(page) < size:
                break
        return out

    def __iter__(self):
        return iter(self._rows())

    def __len__(self):
        return len(self._rows())

    def __bool__(self):
        return bool(self._rows(1))

    def count(self):
        return call("count", model=self.model._key, where=list(self.where_terms))

    def exists(self):
        return bool(self._rows(1))

    def first(self):
        rows = self._ordered()._rows(1)
        return rows[0] if rows else None

    def last(self):
        if not self.ordering:
            raise NotImplementedError("last() needs order_by() in scripts yet.")
        reverse = ",".join(n[1:] if n.startswith("-") else "-" + n for n in self.ordering.split(","))
        rows = self._clone(order=reverse)._rows(1)
        return rows[0] if rows else None

    def get(self, *args, **kwargs):
        rows = self.filter(*args, **kwargs)._rows(2)
        if not rows:
            raise self.model.DoesNotExist(f"{self.model._key} matching the query does not exist.")
        if len(rows) > 1:
            raise self.model.MultipleObjectsReturned(f"get() returned more than one {self.model._key}.")
        return rows[0]

    def get_or_create(self, defaults=None, **kwargs):
        try:
            return self.get(**kwargs), False
        except self.model.DoesNotExist:
            made = self.model(**dict(kwargs, **(defaults or {})))
            made.save()
            return made, True

    def in_bulk(self, id_list=None):
        qs = self if id_list is None else self.filter(id__in=list(id_list))
        return {r.id: r for r in qs._rows()}

    def values(self, *fields):
        return _Values({f: _raw(r._data.get(f)) for f in (fields or r._data)} for r in self._rows())

    def values_list(self, *fields, flat=False):
        rows = [tuple(getattr(r, f) for f in fields) for r in self._rows()]
        return [r[0] for r in rows] if flat else rows

    def update(self, **kwargs):
        rows = self._rows()
        for r in rows:
            for k, v in kwargs.items():
                setattr(r, k, v)
            r.save()
        return len(rows)

    def delete(self):
        rows = self._rows()
        for r in rows:
            r.delete()
        return len(rows), {}

    def bulk_create(self, objs, *args, **kwargs):
        for obj in objs:
            obj.save()  # one request each, so the rules and the change log apply as for a single create
        return list(objs)


class Manager:
    def __init__(self, model):
        self.model = model

    def create(self, **kwargs):
        made = self.model(**kwargs)
        made.save()
        return made

    def __getattr__(self, name):
        if name.startswith("_"):
            raise AttributeError(name)
        return getattr(QuerySet(self.model), name)


def _model(app, name):
    key = f"{app}.{name.lower()}"
    if key not in keys():
        raise AttributeError(f"There is no model {key}.")
    if key not in _classes:
        cls = type(name, (Row,), {"_key": key})
        cls.DoesNotExist = type("DoesNotExist", (ObjectDoesNotExist,), {})
        cls.MultipleObjectsReturned = type("MultipleObjectsReturned", (MultipleObjectsReturned,), {})
        cls.objects = Manager(cls)
        _classes[key] = cls
    return _classes[key]


def _apps():
    return {k.split(".")[0] for k in keys()}


class _Finder(importlib.abc.MetaPathFinder, importlib.abc.Loader):
    """Answers for the apps the server knows, when the runtime has no module of that name (see extras/ for those it has)."""

    def find_spec(self, name, path, target=None):
        app, _, sub = name.partition(".")
        if app not in _apps() or sub not in ("", "models", "choices"):
            return None
        return importlib.util.spec_from_loader(name, self, is_package=sub == "")

    def create_module(self, spec):
        return None

    def exec_module(self, module):
        app, _, sub = module.__name__.partition(".")
        if sub == "":
            module.__path__ = []
        elif sub == "models":
            module.__getattr__ = lambda name: _model(app, name)
        else:
            module.__getattr__ = lambda name: _choice_set(app, name)


_choice_data, _choice_classes = None, {}


def _choice_set(app, name):
    """dcim.choices.DeviceStatusChoices etc.: the constants and CHOICES of NetBox's own sets (choices.json, from the source)."""
    global _choice_data
    if name.startswith("__"):  # the import system asks for these
        raise AttributeError(name)
    if _choice_data is None:
        import json
        import os

        with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "choices.json"), encoding="utf-8") as f:
            _choice_data = json.load(f)
    spec = _choice_data.get(app, {}).get(name)
    if spec is None:
        return _missing(f"{app}.choices.{name}")
    if name not in _choice_classes:
        attrs = dict(spec["values"], CHOICES=spec["choices"])
        _choice_classes[name] = type(name, (), attrs)
    return _choice_classes[name]


def _missing(what):
    raise NotImplementedError(f"{what} is not available in scripts yet.")


def install():
    import sys

    sys.meta_path.append(_Finder())
