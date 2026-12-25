# Connection to netbox-cxx, and the models of its apps (dcim.models, ipam.models, ...) made from the server's catalog.
# Every object is read through the server with the rights of the user who runs the script.
import copy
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
COMPUTED = {"config_context", "link_peers", "connected_endpoints"}  # read only: the server would drop a change without a word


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
    """A value as the server takes it: an object is its id, an object inside a JSON value is its data."""
    if isinstance(v, Row):
        if v.id is not None:
            return v.id
        if v._key is None:
            return v._data
        raise ValueError(f"This {v._key} object is not saved yet: save it before another object can refer to it.")
    if isinstance(v, dict):
        return {k: _plain(x) for k, x in v.items()}
    if isinstance(v, (list, tuple)):
        return [_plain(x) for x in v]
    return v


def _image(value):
    """A value as text, to see whether it was changed in place."""
    return json.dumps(json.loads(json.dumps(_plain(value), default=str)), sort_keys=True)  # twice: keys become text before sorting


_KEEP = object()  # leave this custom field out of the save


def _edited_inside(value):
    """Whether an object read through another one was changed: a related object, or an object of a JSON value."""
    if isinstance(value, Row) and value._key is None:
        return bool(value._changes) or any(_image(v) != was or _edited_inside(v) for v, was, _ in value._held.values())
    return isinstance(value, (list, tuple)) and any(map(_edited_inside, value))


def _custom_value(name, value, before):
    """A changed custom field as the server takes it: the objects and choices that were read go back as ids and values."""
    many = isinstance(value, list)
    items = value if many else [value]
    if not any(isinstance(x, dict) for x in items):
        return _plain(value)
    try:  # only the field's type tells an object or a choice from a dict of a JSON field
        found = call("list", model="extras.customfield", where=[{"name": name}], limit=1)
    except NbxError:
        found = []  # not to be seen by this user
        if _image(value) == _image(before):
            return _KEEP  # handed back as it was read
    kind = _wrap(found[0]["type"]) if found else ""
    if kind in ("object", "multiobject"):
        old = {x["id"]: x for x in (before if isinstance(before, list) else [before]) if isinstance(x, dict) and "id" in x}
        for x in items:
            if isinstance(x, dict) and x.get("id") in old and _image(x) != _image(old[x["id"]]):
                raise NotImplementedError(f"custom field {name}: an object inside it was changed in place, which save() does not store. Change that object by its own model.")
        items = [x.get("id", x) if isinstance(x, dict) else x for x in items]
    elif kind in ("select", "multiselect"):
        items = [x.get("value", x) if isinstance(x, dict) else x for x in items]
    return _plain(items if many else items[0])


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
        self.__dict__["_changes"] = {}  # what was set
        # What can be changed in place: name -> (the value the script holds, its image when the server last had it, whether it
        # is this object's own copy of the stored value rather than what the script set)
        self.__dict__["_held"] = {}
        self.__dict__["_whole"] = False  # custom_fields was set as custom_field_data: the names left out are emptied
        for name, value in changes.items():
            setattr(self, name, value)

    def __getattr__(self, name):
        if name.startswith("_"):
            raise AttributeError(name)
        if name == "custom_field_data":
            name = "custom_fields"
        if name in self.__dict__["_changes"]:
            return self.__dict__["_changes"][name]
        if name in self.__dict__["_held"]:
            return self.__dict__["_held"][name][0]
        data = self.__dict__["_data"]
        if name.startswith("get_") and name.endswith("_display"):
            return lambda: self._label(name[4:-8])  # a method, as in NetBox
        if name in data:
            raw = data[name]
            if not isinstance(raw, (dict, list)) or _is_choice(raw):
                return _wrap(raw)
            value = copy.deepcopy(raw) if name in RAW else _wrap(raw)
            self.__dict__["_held"][name] = (value, _image(value), True)
            return value
        if name == "custom_fields" and "id" not in data:  # a new object: empty, to be filled, as in NetBox
            return self.__dict__["_held"].setdefault(name, ({}, "{}", True))[0]
        raise NotImplementedError(f"{self._key or 'object'}.{name} is not in the API representation, so scripts cannot read it yet.")

    def _label(self, field):
        raw = self.__dict__["_data"].get(field)
        if _is_choice(raw):
            return raw["label"]
        raise AttributeError(f"{self._key or 'object'} has no choice field {field}.")

    def __setattr__(self, name, value):
        if name.startswith("_"):
            raise AttributeError(f"{name} cannot be set")
        whole = name == "custom_field_data"
        if whole:
            name = "custom_fields"
        held = self._held.get(name)
        if held and held[0] is value and name not in self._changes:
            return  # assigned back to itself (tags += [tag]): still the value that was read
        if name == "custom_fields":
            self.__dict__["_whole"] = whole
        self._held.pop(name, None)
        self._changes[name] = value

    def _own(self):
        if self._key is None:
            raise NotImplementedError("This object was read through another one and cannot be saved from there: get it by its own model and save that.")

    def _pending(self):
        """What save() has to send: what was set, and what was read or set before and then changed in place."""
        out = {}
        for name in dict.fromkeys([*self._held, *self._changes]):
            assigned = name in self._changes
            value, was, _ = (self._changes[name], None, False) if assigned else self._held[name]
            if _edited_inside(value):
                raise NotImplementedError(f"{self._key}.{name}: an object or value read through this one was changed in place, which save() does not store. "
                                          f"Change a related object by its own model, or assign a new value to {name}.")
            if name == "custom_fields" and isinstance(value, dict):  # only the names that changed
                before = (self._data.get(name) or {}) if assigned else json.loads(was)
                # what was set is sent as given; of a value changed in place, only the names that differ
                changed = {k: _custom_value(k, v, before.get(k)) for k, v in value.items() if assigned or k not in before or _image(v) != _image(before[k])}
                changed = {k: v for k, v in changed.items() if v is not _KEEP}
                if not assigned or self._whole:
                    changed.update({k: None for k, v in before.items() if k not in value and v is not None})
                if changed or assigned:
                    out[name] = changed
            elif assigned:
                out[name] = _plain(value)
            elif _image(value) != was:
                if name in COMPUTED:
                    raise NotImplementedError(f"{self._key}.{name} is worked out by the server and cannot be changed.")
                out[name] = _plain(value)
        return out

    def _saved(self, assigned):
        """After a save: a value the script holds stays the one this object uses. Its own copies take what is stored now."""
        for name, value in assigned.items():
            if isinstance(value, (dict, list)) and (name != "custom_fields" or self._whole):
                self._held[name] = (value, None, False)
            else:
                self._held.pop(name, None)
        for name, (value, _, own) in list(self._held.items()):
            new = self._data.get(name)
            if isinstance(value, Row):  # a related object
                if not (isinstance(new, dict) and new.get("id") == value.id):
                    del self._held[name]
                    continue
                value._data.update(new)
            elif own and isinstance(value, dict) and isinstance(new, dict):
                value.clear()
                value.update(copy.deepcopy(new))
            elif own and isinstance(value, list) and isinstance(new, list):
                value[:] = _wrap(new)
            self._held[name] = (value, _image(value), own)

    def save(self):
        self._own()
        changes = self._pending()
        if "id" in self._data:
            if changes:
                call("update", model=self._key, pk=self.id, data=changes)
        else:
            self.__dict__["_data"] = _fetch(self._key, call("create", model=self._key, data=changes))
        assigned = self._changes
        self.__dict__["_changes"] = {}
        self.__dict__["_data"] = _fetch(self._key, self.id)
        self._saved(assigned)

    def delete(self):
        self._own()
        call("delete", model=self._key, pk=self.id)
        self.__dict__["_data"] = {}
        self.__dict__["_held"] = {}

    def full_clean(self):
        """The same rules as the web forms: a dry save that the server undoes at once. Raises ValidationError by field."""
        self._own()
        errors = call("check", model=self._key, pk=self.id, data=self._pending())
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

    sliced = False

    def distinct(self, *fields):
        if self.sliced:
            raise TypeError("Cannot create distinct fields once a slice has been taken.")
        _no_distinct_on(fields)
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


def _no_distinct_on(fields):
    if fields:  # the answer of Django where the database cannot do it
        raise NotImplementedError("DISTINCT ON fields is not supported by this database backend: distinct() takes no field names in scripts.")


class QuerySet:
    def __init__(self, model, where=(), order="", start=0, stop=None):
        # start and stop: the window of a slice in the whole answer; stop None means to the end
        self.model, self.where_terms, self.ordering, self.start, self.stop = model, tuple(where), order, start, stop

    def _clone(self, **changes):
        state = dict(model=self.model, where=self.where_terms, order=self.ordering, start=self.start, stop=self.stop)
        state.update(changes)
        return QuerySet(**state)

    def _window(self, low, high):
        """A slice of this slice, as Django's set_limits: the one place where bounds meet. Nothing leaves the window there is."""
        start, stop = self.start, self.stop
        if high is not None:
            stop = start + high if stop is None else min(stop, start + high)
        if low is not None:
            start = start + low if stop is None else min(stop, start + low)
        return self._clone(start=start, stop=stop)

    @property
    def _sliced(self):
        return self.start > 0 or self.stop is not None

    def _refuse_sliced(self, message):
        """What Django refuses on a slice, refused here before anything is read or written."""
        if self._sliced:
            raise TypeError(message)

    def filter(self, *args, **kwargs):
        if args or kwargs:
            self._refuse_sliced("Cannot filter a query once a slice has been taken.")
        return self._clone(where=self.where_terms + tuple(_terms(args, kwargs)))

    def exclude(self, *args, **kwargs):
        if args or kwargs:
            self._refuse_sliced("Cannot filter a query once a slice has been taken.")
        return self._clone(where=self.where_terms + ({"$not": {"$and": _terms(args, kwargs)}},))

    def order_by(self, *names):
        self._refuse_sliced("Cannot reorder a query once a slice has been taken.")
        return self._clone(order=",".join(names))

    def _ordered(self):
        # first() of an unordered set takes the lowest id, as NetBox does; a slice keeps the rows it has
        return self if self.ordering or self._sliced else self.order_by("id")

    def all(self):
        return self

    def distinct(self, *fields):
        self._refuse_sliced("Cannot create distinct fields once a slice has been taken.")
        _no_distinct_on(fields)
        return self  # rows are unique by id already

    def select_related(self, *names):
        return self  # the API already nests the related objects

    prefetch_related = select_related

    def __getitem__(self, index):
        if isinstance(index, int):
            if index < 0:
                raise ValueError("Negative indexing is not supported.")
            rows = self._window(index, index + 1)._rows()
            if not rows:
                raise IndexError("list index out of range")
            return rows[0]
        if not isinstance(index, slice) or index.step is not None:
            raise NotImplementedError("Only slices and whole numbers of a query set are available in scripts yet.")
        if (index.start is not None and index.start < 0) or (index.stop is not None and index.stop < 0):
            raise ValueError("Negative indexing is not supported.")
        return self._window(index.start, index.stop)

    def _rows(self, limit=None):
        if self.stop is not None:
            limit = self.stop - self.start if limit is None else min(limit, self.stop - self.start)
        out = []
        while limit is None or len(out) < limit:
            size = PAGE if limit is None else min(PAGE, limit - len(out))
            page = call("list", model=self.model._key, where=list(self.where_terms), order=self.ordering, offset=self.start + len(out), limit=size)
            out.extend(self.model(row) for row in page)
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
        n = call("count", model=self.model._key, where=list(self.where_terms))
        return max((n if self.stop is None else min(n, self.stop)) - self.start, 0)

    def exists(self):
        return bool(self._rows(1))

    def first(self):
        rows = self._ordered()._rows(1)
        return rows[0] if rows else None

    def last(self):
        self._refuse_sliced("Cannot reverse a query once a slice has been taken.")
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
        self._refuse_sliced("Cannot use 'limit' or 'offset' with in_bulk().")
        qs = self if id_list is None else self.filter(id__in=list(id_list))
        return {r.id: r for r in qs._rows()}

    def _column(self, row, name):
        """One value of a row for values(): a name the row does not have is an error, not None."""
        key = "id" if name == "pk" else "custom_fields" if name == "custom_field_data" else name
        if key not in row._data:
            raise NotImplementedError(f"{self.model._key}.{name} is not in the API representation, so scripts cannot read it yet.")
        return _raw(row._data[key])

    def values(self, *fields):
        out = _Values({f: self._column(r, f) for f in (fields or r._data)} for r in self._rows())
        out.sliced = self._sliced
        return out

    def values_list(self, *fields, flat=False):
        if flat and len(fields) > 1:
            raise TypeError("'flat' is not valid when values_list is called with more than one field.")
        if fields:
            rows = [tuple(getattr(r, f) for f in fields) for r in self._rows()]
        else:  # every column; flat: the id, as Django
            rows = [tuple(_raw(v) for k, v in r._data.items() if not flat or k == "id") for r in self._rows()]
        return [r[0] for r in rows] if flat else rows

    def update(self, **kwargs):
        self._refuse_sliced("Cannot update a query once a slice has been taken.")
        rows = self._rows()
        # A name the server does not know would be dropped there without a word; these few it takes without showing them.
        unknown = [k for k in kwargs if rows and k not in rows[0]._data and k not in ("password", "add_tags", "remove_tags", "changelog_message")]
        if unknown:
            raise NotImplementedError(f"update(): {self.model._key} has no field {', '.join(unknown)} that scripts can write.")
        for r in rows:
            for k, v in kwargs.items():
                setattr(r, k, v)
            r.save()
        return len(rows)

    def delete(self):
        self._refuse_sliced("Cannot use 'limit' or 'offset' with delete().")
        rows = self._rows()
        for r in rows:
            r.delete()
        return len(rows), {}

    def bulk_create(self, objs, batch_size=None, ignore_conflicts=False, update_conflicts=False, update_fields=None, unique_fields=None):
        if ignore_conflicts or update_conflicts:
            raise NotImplementedError("bulk_create(): ignore_conflicts and update_conflicts are not available in scripts yet.")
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
