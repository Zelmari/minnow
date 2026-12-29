"""The descriptions in api/, read and checked."""

from pathlib import Path
import re
import tomllib

from api.properties import Interface
from api.words import Mistake, camel, check_keys, identifier

ROOT = Path(__file__).resolve().parents[2]
class Type:
    """A type as written in a description, such as "string", "window[]" or "number?"."""

    BASIC = {"boolean": ("bool", "true or false"), "number": ("double", "number"),
             "integer": ("std::int64_t", "whole number"), "string": ("std::string", "string"),
             "data": ("Data", "any value"),
             "password": ("Password", "a password from `ui.entry`, or a string"),
             # For windows, see src/api/values.hpp.
             "edges": ("Edges", "number, `{ 4, 8 }` or `{ x = 8 }`"),
             "length": ("Length", 'number or `"fill"`'),
             "monitor_choice": ("MonitorChoice", '`"all"`, `"focused"`, a name such as `"DP-1"`, '
                                                 'or a list of names'),
             "monitor_name": ("MonitorName", 'a monitor, or its name such as `"DP-1"`')}

    def __init__(self, api, text, where):
        self.api, self.text, self.where = api, text.strip(), where
        self.optional = self.text.endswith("?")
        text = self.text.removesuffix("?")
        self.item = self.arguments = None
        if text.endswith("[]"):
            self.kind, self.item = "list", Type(api, text[:-2], where)
        elif match := re.fullmatch(r"function\((.*)\)", text):
            self.kind, self.arguments = "function", []
            for part in filter(None, (part.strip() for part in match[1].split(","))):
                name, _, kind = part.partition(":")
                self.arguments.append((name.strip(), Type(api, kind, where)))
        elif text in self.BASIC:
            self.kind = "basic"
        elif text in api.names:
            self.kind = api.names[text][0]
        else:
            known = ", ".join([*self.BASIC, *api.names])
            raise Mistake(f"{where}: unknown type '{text}'. Known: {known}")
        self.base = text

    def present(self):
        """The same without the question mark."""
        return Type(self.api, self.base, self.where)

    def value(self):
        """The C++ type of a stored or returned value."""
        if self.kind == "list":
            result = f"std::vector<{self.item.value()}>"
        elif self.kind == "function":
            inner = ", ".join(kind.parameter() for _, kind in self.arguments)
            result = f"std::function<void({inner})>"
        elif self.kind == "basic":
            result = self.BASIC[self.base][0]
        elif self.kind == "object":
            return camel(self.base) + " *"  # Null if there is none.
        else:
            result = camel(self.base)
        return f"std::optional<{result}>" if self.optional else result

    def parameter(self):
        """The C++ type of a parameter."""
        if self.base == "string":
            return "std::optional<std::string_view>" if self.optional else "std::string_view"
        if self.base == "monitor_name":
            return "std::string_view"
        value = self.value()
        if self.kind in ("list", "record") or self.base in ("data", "monitor_choice"):
            return f"const {value} &"
        return value

    def hint(self):
        """The type for the Lua language server."""
        if self.kind == "list":
            result = self.item.hint() + "[]"
        elif self.kind == "function":
            result = "fun(" + ", ".join(f"{name}: {kind.hint()}"
                                        for name, kind in self.arguments) + ")"
        elif self.kind == "basic":
            result = {"data": "any", "password": "string|userdata", "edges": "number|number[]|table",
                      "length": 'number|"fill"', "monitor_choice": "string|string[]",
                      "monitor_name": "string|table"}.get(self.base, self.base)
        else:
            result = "minnow." + self.base
        return result + "?" if self.optional else result

    def words(self):
        """The type in the documentation."""
        if self.kind == "list":
            return f"list of {self.item.words()}"
        if self.kind == "function":
            return "`function(" + ", ".join(name for name, _ in self.arguments) + ")`"
        if self.kind == "basic":
            return self.BASIC[self.base][1]
        if self.kind == "enum":
            return "string: " + ", ".join(f'`"{value["name"]}"`'
                                          for value in self.api.names[self.base][1]["value"])
        return f"[{self.base}](#{self.base})" if self.kind in ("object", "record") else self.base


class Member:
    """A field, function or event of a module or an object."""

    def __init__(self, api, kind, table, where):
        self.api, self.kind, self.table = api, kind, table
        self.where = f"{where}.{table.get('name', '?')}"
        check_keys(kind, table, self.where)
        self.name = table["name"]
        self.cpp = identifier(self.name)
        self.parameters = []
        self.options = None

    def resolve(self, prefix):
        table = self.table
        if self.kind == "field":
            self.type = Type(self.api, table["type"], self.where)
            if self.type.optional != ("absent" in table) and self.type.kind != "object":
                raise Mistake(f"{self.where}: a type ends with '?' if and only if 'absent' says "
                              "when there is no value")
            if "default" in table and not (
                    table.get("writable") and not self.type.optional and
                    (self.type.kind == "enum" or
                     self.type.base in ("number", "integer", "boolean"))):
                raise Mistake(f"{self.where}: only a number, a boolean or a word that can be "
                              "written has a default")
            return
        if "options" in table and "parameters" in table:
            raise Mistake(f"{self.where}: use either parameters or options")
        for entry in table.get("parameters", []):
            self.parameters.append(Parameter(self.api, entry, self.where))
        if "options" in table:
            self.options = Record(self.api, camel(prefix) + camel(self.name) + "Options",
                                  [Parameter(self.api, entry, self.where, option=True)
                                   for entry in table["options"]])
        self.returns = (Type(self.api, table["returns"], self.where)
                        if "returns" in table else None)

    @property
    def custom(self):
        return self.table.get("custom", False)


class Parameter:
    """A parameter of a function, or one entry of an options table or a record."""

    def __init__(self, api, table, where, option=False):
        where = f"{where}({table.get('name', '?')})"
        check_keys("parameter", table, where)
        self.table, self.name, self.cpp = table, table["name"], identifier(table["name"])
        self.type = Type(api, table["type"], where)
        self.default = table.get("default")
        may_be_missing = self.default is not None or self.type.optional
        self.required = table.get("required", not option and not may_be_missing)
        if option and not self.required and not may_be_missing and self.type.base in (
                "number", "integer", "boolean") and self.type.kind == "basic":
            raise Mistake(f"{where}: say required = true, give it a default, or let its type end "
                          "with '?'")


class Record:
    def __init__(self, api, cpp, fields, name=None, summary=None):
        self.api, self.cpp, self.fields, self.name, self.summary = api, cpp, fields, name, summary


class Module:
    def __init__(self, api, path):
        self.api, self.path = api, path
        with open(path, "rb") as file:
            try:
                self.table = tomllib.load(file)
            except tomllib.TOMLDecodeError as error:
                raise Mistake(f"{path.name}: {error}") from None
        check_keys("module", self.table, path.name)
        self.full = self.table["name"]
        self.name = self.full.removeprefix("minnow.")
        if path.stem != self.name:
            raise Mistake(f"{path.name}: the file for {self.full} must be called {self.name}.toml")
        self.cpp = camel(self.name)
        self.where = path.name
        self.members = self.read_members(self.table, self.where)
        self.objects = []
        for table in self.table.get("object", []):
            check_keys("object", table, self.where)
            api.add_name(table["name"], "object", table, self)
            self.objects.append(Object(self, table))
        for table in self.table.get("enum", []):
            check_keys("enum", table, self.where)
            for value in table["value"]:
                check_keys("value", value, f"{self.where}: {table['name']}")
            api.add_name(table["name"], "enum", table, self)
        for table in self.table.get("record", []):
            check_keys("record", table, self.where)
            api.add_name(table["name"], "record", table, self)
        self.enums = self.table.get("enum", [])
        self.interface = None
        if "element" in self.table:
            self.interface = Interface(self)
            self.members += self.interface.members

    @property
    def custom(self):
        """Whether all of its functions are written by hand, so it needs no interface."""
        return all(member.custom for member in self.members)

    def uses(self, base):
        """Whether a function takes this type."""
        return any(parameter.type.base == base for owner in [self, *self.objects]
                   for member in owner.members
                   for parameter in [*member.parameters,
                                     *(member.options.fields if member.options else [])])

    def read_members(self, table, where):
        return [Member(self.api, kind, entry, where)
                for kind in ("field", "function", "event") for entry in table.get(kind, [])]

    def resolve(self):
        self.records = []
        for member in self.members:
            member.resolve(self.name)
            if member.kind == "function" and "example" not in member.table:
                raise Mistake(f"{member.where}: 'example' is missing")
        for owner in self.objects:
            for member in owner.members:
                member.resolve(owner.name)
        for table in self.table.get("record", []):
            fields = [Parameter(self.api, field, f"{self.where}: {table['name']}")
                      for field in table["field"]]
            self.records.append(Record(self.api, camel(table["name"]), fields, table["name"],
                                       table["summary"]))
        for owner in [self, *self.objects]:
            self.records += [member.options for member in owner.members
                             if member.options and not member.custom]
        if self.interface:
            self.interface.resolve(Parameter)
        self.check_missing()
        self.check_examples()

    def check_missing(self):
        """With available = false, no field may still look as if everything was there."""
        fields = [member for member in self.members if member.kind == "field"]
        if not any(field.name == "available" for field in fields):
            return
        for field in fields:
            plain = (field.name != "available" and not field.type.optional
                     and field.type.kind != "list" and "default" not in field.table)
            if plain != ("missing" in field.table):
                raise Mistake(f"{field.where}: 'missing' says what this is if the module is not "
                              "available. A field needs it if it is always there, is no list and "
                              "has no default")

    def check_examples(self):
        """Everything must be used in an example of its own module."""
        text = "\n".join(self.examples().values())
        for owner in [self, *self.objects]:
            for member in owner.members:
                if not re.search(rf"[.:]{member.name}\b", text):
                    raise Mistake(f"{member.where}: no example in {self.path.name} uses it")

    def examples(self):
        result = {self.full: self.table["example"]}
        for owner in [self, *self.objects]:
            for member in owner.members:
                if "example" in member.table:
                    joint = ":" if owner is not self else "."
                    result[owner.name + joint + member.name] = member.table["example"]
        return result


class Object:
    def __init__(self, module, table):
        self.module, self.table, self.name = module, table, table["name"]
        self.cpp = camel(self.name)
        self.samples = table.get("samples", 2)
        self.members = module.read_members(table, f"{module.where}: {self.name}")


class Api:
    def __init__(self, folder):
        self.names, self.modules = {}, []
        for path in sorted(Path(folder).glob("*.toml")):
            self.modules.append(Module(self, path))
        self.modules.sort(key=lambda module: (module.full != "minnow",
                                              module.full != "minnow.ui", module.full))
        for module in self.modules:
            module.resolve()

    def add_name(self, name, kind, table, module):
        if name in self.names or name in Type.BASIC:
            raise Mistake(f"{module.where}: there are two types called '{name}'")
        self.names[name] = (kind, table, module)
