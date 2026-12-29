"""Elements, their properties and windows: what is special about minnow.ui.

src/ui/props.def says which properties exist, what they accept and for which elements. ui.toml
explains them. Both must name the same ones. src/ui/defaults.toml has the value of each one that a
config does not mention.
"""

from pathlib import Path
import re

from api.defaults import Defaults, shown
from api.words import Mistake, check_keys, identifier

ROOT = Path(__file__).resolve().parents[2]

# How values of each kind are written in a config: for people, and for the Lua language server.
KINDS = {
    "number": ("number", "number"),
    "percent": ('`"50%"`', "string"),
    "automatic": ('`"auto"`', "string"),
    "boolean": ("true or false", "boolean"),
    "color": ("color", "string"),
    "text": ("string", "string"),
    "edges": ("`{ 4, 8 }`, `{ x = 8 }`", "number[]|table"),
    "corners": ("list of 4", "number[]|table"),
    "gradient": ("gradient", "table"),
    "shadows": ("table", "table"),
    "transitions": ("table", "table"),
    "numbers": ("list of numbers", "number[]"),
    "parts": ("list of parts", "table"),
    "part_style": ("table of options", "table"),
    "inputs": ("table with numbers and colors", "table<string, number|boolean|string>"),
    "style": ("table of options", "table"),
    "callback": ("function that returns an element", "table"),
    "object": ("object of a module", "userdata"),
}


def without_underscore(name):
    return name.removesuffix("_")


def arguments(text):
    """Splits at commas that are not inside brackets."""
    parts, depth, start = [], 0, 0
    for position, letter in enumerate(text):
        depth += (letter in "({") - (letter in ")}")
        if letter == "," and depth == 0:
            parts.append(text[start:position].strip())
            start = position + 1
    return [*parts, text[start:].strip()]


class Definitions:
    """The tables in src/ui/props.def."""

    def __init__(self):
        text = re.sub(r"//[^\n]*", "", (ROOT / "src/ui/props.def").read_text())
        text = re.sub(r"^#.*$", "", text, flags=re.MULTILINE)
        self.choices, self.identifiers = {}, {}  # with and without a trailing underscore
        self.elements, self.windows, self.properties = [], [], {}
        for match in re.finditer(r"\b(CHOICES|ELEMENT|WINDOW|PROPERTY)\(", text):
            depth, end = 1, match.end()
            while depth:
                depth += {"(": 1, ")": -1}.get(text[end], 0)
                end += 1
            parts = arguments(text[match.end():end - 1])
            if match[1] == "CHOICES":
                self.identifiers[parts[0]] = parts[1:]
                self.choices[parts[0]] = [without_underscore(word) for word in parts[1:]]
            elif match[1] == "ELEMENT":
                self.elements.append(without_underscore(parts[0]))
            elif match[1] == "WINDOW":
                self.windows.append(parts[0])
            else:
                name, kinds, _, elements, low, high, choices = parts
                self.properties[without_underscore(name)] = {
                    "kinds": [kind.strip() for kind in kinds.split("|")],
                    "elements": elements, "low": low, "high": high, "choices": choices}
        self.groups = {"all": set(self.elements)}
        source = (ROOT / "src/ui/props.cpp").read_text()
        source = source[source.index("namespace elements {"):source.index("} // namespace elements")]
        for name, value in re.findall(r"constexpr std::uint32_t (\w+)\s*=\s*([^;]+);", source):
            if name != "all":
                self.groups[name] = self.which(value)
        for name, row in self.properties.items():
            row["elements"] = self.which(row["elements"])
        # Those that say what one element shows or does, so they have no default.
        source = (ROOT / "src/ui/props.cpp").read_text()
        source = source[source.index("bool is_common("):]
        self.single = {without_underscore(name) for name in
                       re.findall(r"case Prop::(\w+):", source[:source.index("return false")])}
        self.single |= {name for name, row in self.properties.items()
                        if row["kinds"] in (["callback"], ["style"], ["object"])}

    def which(self, expression):
        """The elements meant by "bars | of(Type::ring)"."""
        found = set()
        for part in re.split(r"\s*\|\s*", expression.strip()):
            if match := re.fullmatch(r"of\((.*)\)", part, re.DOTALL):
                found |= {without_underscore(name) for name in re.findall(r"Type::(\w+)", match[1])}
            elif part in self.groups:
                found |= self.groups[part]
            else:
                raise Mistake(f"props.def: cannot read '{part}'")
        return found


class Property:
    def __init__(self, table, group, row):
        self.table, self.group, self.row = table, group, row
        self.name, self.summary = table["name"], table["summary"]
        self.extra = table.get("extra", False)
        self.handler = bool(row) and row["kinds"] == ["callback"]
        self.elements = row["elements"] if row else None  # None: all

    def words(self, choices):
        """What it accepts, in the documentation."""
        if "type" in self.table:
            return self.table["type"] if self.extra else f"`{self.table['type']}`"
        result = []
        for kind in self.row["kinds"]:
            if kind == "choice":
                result += [f'`"{word}"`' for word in choices[self.row["choices"]]]
            else:
                result.append(KINDS[kind][0])
        if self.table.get("list"):
            result.append(f"list of {result[-1]}s")
        return ", ".join(result)

    def range(self):
        """"0 to 1" if there is a limit people should know."""
        row = self.row
        if not row or not {"number"} & set(row["kinds"]) or row["low"] == row["high"]:
            return None
        low, high = (float(row[key].rstrip("f")) for key in ("low", "high"))
        if abs(high) in (32768, 1e9, 10000, 1e7, 65536) or (low, high) == (0.001, 1000):
            return None
        return f"{low:g} to {high:g}"

    def default(self, defaults):
        """What it is without the option, such as "`4`, and `1` for `graph`"."""
        if not self.row:
            return None
        usual = defaults.tables["all"].get(self.name)
        usual = shown(usual) if usual not in (None, 0, False, "auto", "none") else None
        others = [f"`{value}` for " + ", ".join(f"`{name}`" for name in names)
                  for value, names in defaults.exceptions(self.name).items()]
        return ", ".join(([f"`{usual}`"] if usual else []) + others) or None

    def hint(self, choices):
        """The type for the Lua language server."""
        if self.extra:
            return "table"
        if self.handler:
            inner = self.table["type"].removeprefix("function(").removesuffix(")")
            name, _, kind = inner.partition(": ")
            kind = {"value": "any", "string": "string"}.get(kind, "minnow." + kind)
            result = "" if self.name not in ("on_key", "on_scroll") else ": boolean?"
            return f"fun({name}: {kind}){result}" if inner else "fun()"
        kinds = []
        for kind in self.row["kinds"]:
            if kind == "choice":
                kinds += [f'"{word}"' for word in choices[self.row["choices"]]]
            else:
                kinds.append(KINDS[kind][1])
        if self.table.get("list"):
            kinds.append(f"{kinds[-1]}[]")
        kinds = list(dict.fromkeys(kinds))
        if self.row["kinds"] == ["style"]:
            return "minnow.style"
        return "|".join(kinds) + "|fun(): any"


class Call:
    """ui.row or ui.bar, as a function of the module."""

    kind = "function"
    custom = True
    options = returns = None
    parameters = ()

    def __init__(self, table, where, call):
        self.table, self.name, self.where, self.call = table, table["name"], where, call
        self.cpp = identifier(self.name)

    def resolve(self, prefix):
        pass


class Window:
    def __init__(self, table):
        self.table, self.name = table, table["name"]
        self.options = []
        self.only_defaults = table.get("only_defaults", False)


def window_options(table):
    """The names of the options that belong to each kind of window itself, from ui.toml."""
    shared = [entry["name"] for entry in table["window_options"]["options"]]
    return {window["name"]: [*(entry["name"] for entry in window["options"]), *shared]
            for window in table["window"]}


class Interface:
    def __init__(self, module):
        table, where = module.table, module.where
        self.module, self.definitions = module, Definitions()
        self.defaults = Defaults(self.definitions, window_options(table))
        self.members, self.properties, self.windows = [], {}, []
        for element in table["element"]:
            check_keys("element", element, f"{where}: {element.get('name')}")
            self.members.append(Call(element, f"{where}: {element['name']}",
                                     f"make_element(state, ui::Type::{identifier(element['name'])})"))
        self.elements = table["element"]
        for group in table["group"]:
            check_keys("group", group, f"{where}: {group.get('name')}")
            for entry in group["properties"]:
                check_keys("property", entry, f"{where}: {entry.get('name')}")
                row = self.definitions.properties.get(entry["name"])
                self.properties[entry["name"]] = Property(entry, group["name"], row)
        self.groups = table["group"]
        self.compare()
        check_keys("window_options", table["window_options"], f"{where}: window_options")
        for window in table["window"]:
            check_keys("window", window, f"{where}: {window.get('name')}")
            if not window.get("only_defaults"):
                self.members.append(Call(window, f"{where}: {window['name']}",
                                         f"make_window(state, WindowKind::{window['name']})"))
            self.windows.append(Window(window))
        self.window_properties = table["window_options"]["properties"]
        for name in self.window_properties:
            if name not in self.properties:
                raise Mistake(f"{where}: window_options names '{name}', which is no property")

    def compare(self):
        internal = set(self.module.table["internal"]["properties"])
        described = {name for name, entry in self.properties.items() if not entry.extra}
        defined = set(self.definitions.properties)
        problems = [f"'{name}' is in props.def, but ui.toml does not describe it"
                    for name in sorted(defined - described - internal)]
        problems += [f"'{name}' is in ui.toml, but not in props.def"
                     for name in sorted((described | internal) - defined)]
        named = [entry["name"] for entry in self.elements]
        problems += [f"ui.toml does not describe ui.{name}"
                     for name in self.definitions.elements if name not in named]
        problems += [f"there is no element '{name}' in props.def"
                     for name in named if name not in self.definitions.elements]
        for name, entry in self.properties.items():
            if entry.handler != ("type" in entry.table and not entry.extra):
                problems.append(f"'{name}' needs a type if and only if it is a handler")
        if problems:
            raise Mistake("ui.toml: " + "; ".join(problems))

    def resolve(self, parameter):
        """parameter: the class for one option. Passed in because it needs this file."""
        def read(entry, owner):
            where = f"{self.module.where}: {owner}"
            if "default" in entry:
                raise Mistake(f"{where}: the default of '{entry['name']}' belongs into "
                              "src/ui/defaults.toml")
            value = self.defaults.tables[owner].get(entry["name"])
            return parameter(self.module.api, entry if value is None else {**entry, "default": value},
                             where, option=True)

        # The others are handled by hand in src/script/window.cpp.
        shared = [entry for entry in self.module.table["window_options"]["options"]
                  if entry["name"] == "blur"]
        for window in self.windows:
            window.options = [read(entry, window.name)
                              for entry in [*window.table["options"], *shared]]

    def synonyms(self):
        return "|".join(f"{word}={entry.name}" for entry in self.properties.values()
                        for word in entry.table.get("synonyms", []))

    def of(self, element):
        """The properties an element accepts."""
        return [entry for entry in self.properties.values()
                if entry.elements is None or element in entry.elements]
