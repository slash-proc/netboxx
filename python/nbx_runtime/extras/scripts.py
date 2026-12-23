# Stand-in for NetBox's extras.scripts: the base class of custom scripts, its log methods and the variables of its form.
import nbx

import base64
import datetime
import decimal

__all__ = ["Script", "ScriptVariable", "StringVar", "TextVar", "IntegerVar", "DecimalVar", "BooleanVar", "DateVar", "DateTimeVar", "ChoiceVar", "ObjectVar", "MultiObjectVar", "MultiChoiceVar", "IPAddressWithMaskVar", "IPNetworkVar", "FileVar"]


class Script:
    description = ""
    _test = None  # the test method of a report that is running: its messages count there

    class Meta:
        pass

    def log_debug(self, message, obj=None):
        nbx.log("debug", message, obj, self._test or "")

    def log_info(self, message, obj=None):
        nbx.log("info", message, obj, self._test or "")

    def log_success(self, message, obj=None):
        nbx.log("success", message, obj, self._test or "")

    def log_warning(self, message, obj=None):
        nbx.log("warning", message, obj, self._test or "")

    def log_failure(self, message, obj=None):
        nbx.log("failure", message, obj, self._test or "")


class ScriptVariable:
    """A variable of the form. Its value is what the server passed in, or the default; the form's own checks are not made here."""

    default = None

    def __init__(self, description="", default=None, required=True, label="", **options):
        self.description, self.label, self.required, self.options = description, label, required, options
        if default is not None:
            self.default = default


class StringVar(ScriptVariable):
    pass


class TextVar(ScriptVariable):
    pass


class IntegerVar(ScriptVariable):
    pass


class DecimalVar(ScriptVariable):
    """The script gets a decimal.Decimal; the options min_value, max_value, max_digits and decimal_places are checked by the form."""


class FileVar(ScriptVariable):
    """The script gets an UploadedFile: name, size and read() (its bytes). The form takes a file of 1 MB at most."""


class UploadedFile:
    def __init__(self, name, size, content):
        self.name, self.size, self._content = name, size, content

    def read(self):
        return self._content


class DateVar(ScriptVariable):
    """The script gets a datetime.date."""


class DateTimeVar(ScriptVariable):
    """The script gets a datetime.datetime."""


class IPAddressWithMaskVar(ScriptVariable):
    """The value is text such as 10.0.0.1/24."""


class IPNetworkVar(ScriptVariable):
    """The value is text such as 10.0.0.0/24, with the host bits zero; min_prefix_length and max_prefix_length are checked by the form."""


class BooleanVar(ScriptVariable):
    default = False


class ChoiceVar(ScriptVariable):
    pass


class ObjectVar(ScriptVariable):
    """The value is an object of model, given by its id; the script gets the object."""

    def __init__(self, model=None, **kwargs):
        super().__init__(**kwargs)
        self.model = model


class MultiObjectVar(ObjectVar):
    pass


class MultiChoiceVar(ChoiceVar):
    pass


def prepare(cls, data):
    """The values the run method gets: every variable of the class, with objects in place of their ids."""
    values = {}
    for name in dir(cls):
        var = getattr(cls, name)
        if not isinstance(var, ScriptVariable):
            continue
        value = data.get(name, var.default)
        if isinstance(var, (MultiObjectVar, MultiChoiceVar)) and value not in (None, "", []) and not isinstance(value, list):
            value = [value]  # a single value of a multiple variable is a list of one
        if isinstance(var, ObjectVar) and value not in (None, "", []):
            if isinstance(var, MultiObjectVar):
                value = [var.model.objects.get(id=pk) for pk in value]
            else:
                value = var.model.objects.get(id=value)
        if value not in (None, ""):
            if isinstance(var, DecimalVar):
                value = decimal.Decimal(str(value))
            elif isinstance(var, DateTimeVar):
                value = datetime.datetime.fromisoformat(value)
            elif isinstance(var, DateVar):
                value = datetime.date.fromisoformat(value)
            elif isinstance(var, FileVar):
                value = UploadedFile(value["name"], value["size"], base64.b64decode(value["content"]))
        values[name] = value
    return {**data, **values}
