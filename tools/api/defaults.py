"""What Minnow does if a config says nothing: src/ui/defaults.toml."""

from pathlib import Path
import re
import tomllib

from api.words import Mistake

ROOT = Path(__file__).resolve().parents[2]

# Tables that are neither for elements nor for windows, but for parts of a value.
VALUES = {
    "shadow": "the entries of `shadow`",
    "gradient": "the entries of a gradient",
    "change": "the entries of `transition`",
    "gpu": "how Minnow uses the graphics card",
    "window_pictures": "how Minnow takes still pictures of windows",
}


def shown(value):
    """As in a config."""
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, str):
        return f'"{value}"'
    if isinstance(value, list):
        return "{ " + ", ".join(shown(entry) for entry in value) + " }"
    if isinstance(value, dict):
        return "{ " + ", ".join(f"{key} = {shown(entry)}" for key, entry in value.items()) + " }"
    return f"{value:g}"


def real(number):
    text = repr(float(number))
    return text + "F"


def color(text):
    if not re.fullmatch(r"#[0-9a-f]{6}([0-9a-f]{2})?", text):
        return None
    parts = [int(text[at:at + 2], 16) for at in range(1, len(text), 2)]
    return "{" + ", ".join(str(part) for part in [*parts, 255][:4]) + "}"


def easing(name):
    if name not in ("linear", "ease", "ease_in", "ease_out", "ease_in_out"):
        raise Mistake(f"defaults.toml: unknown easing '{name}'")
    return f"easing::{name}"


class Defaults:
    def __init__(self, definitions, window_options):
        """window_options: the names that belong to a window itself, for each kind of window."""
        self.definitions, self.window_options = definitions, window_options
        self.path = ROOT / "src/ui/defaults.toml"
        with open(self.path, "rb") as file:
            self.tables = tomllib.load(file)
        self.notes = self.tables.pop("notes")
        self.check()

    def check(self):
        known = ["all", *self.definitions.elements, *self.definitions.windows, *VALUES]
        for name in self.tables:
            if name not in known:
                raise Mistake(f"defaults.toml: there is nothing called '{name}'")
        for name in self.notes:
            if name not in self.definitions.properties:
                raise Mistake(f"defaults.toml: [notes] names '{name}', which is no option")
        for name in ["all", *self.definitions.elements, *self.definitions.windows]:
            for option, value in self.of(name).items():
                self.cpp(name, option, value)
                row = self.definitions.properties[option]
                if name in self.definitions.elements and name not in row["elements"]:
                    raise Mistake(f"defaults.toml: {name} has no option '{option}'")

        for option, row in self.definitions.properties.items():
            if option in self.notes or option in self.definitions.single:
                continue
            for name in row["elements"]:
                if self.element(name, option) is None:
                    raise Mistake(f"defaults.toml: say what '{option}' of {name} is if a config "
                                  "does not set it, or explain it in [notes]")

    def of(self, name):
        """The options of elements in a table, without those of the window itself."""
        own = self.window_options.get(name, ())
        return {option: value for option, value in self.tables.get(name, {}).items()
                if option not in own}

    def element(self, name, option):
        """What an element does without an option, or None."""
        return self.of(name).get(option, self.tables["all"].get(option))

    def exceptions(self, option):
        """{"1": ["separator", "graph"]} for elements that differ from the others."""
        result = {}
        for name in self.definitions.elements:
            if option in self.of(name):
                result.setdefault(shown(self.of(name)[option]), []).append(name)
        return result

    # --------------------------------------------------------------------- C++

    def cpp(self, table, option, value):
        """The C++ expression for a value."""
        row = self.definitions.properties.get(option)
        if not row:
            raise Mistake(f"defaults.toml: [{table}] has an unknown option '{option}'")
        kinds = row["kinds"]
        if isinstance(value, bool) and "boolean" in kinds:
            return f"Value::boolean({shown(value)})"
        if isinstance(value, (int, float)) and not isinstance(value, bool) and "number" in kinds:
            return f"Value::number({real(value)})"
        if isinstance(value, str):
            if value == "auto" and "automatic" in kinds:
                return "Value::automatic()"
            if value.endswith("%") and "percent" in kinds:
                return f"Value::percent({real(value[:-1])})"
            if "color" in kinds and color(value):
                return f"Value::color({color(value)})"
            if "choice" in kinds and value in self.definitions.choices[row["choices"]]:
                words = self.definitions.identifiers[row["choices"]]
                word = words[self.definitions.choices[row["choices"]].index(value)]
                return f"Value::choice({row['choices']}::{word})"
            if "text" in kinds:
                return f'Value::text("{value}")'
        if isinstance(value, list) and "edges" in kinds and len(value) in (2, 4):
            sides = value if len(value) == 4 else [*value, *value]
            return "Value::edges({" + ", ".join(real(side) for side in sides) + "})"
        if isinstance(value, dict) and "transitions" in kinds:
            return (f"Value::transitions(std::array{{Transition{{.duration = {real(value['duration'])}, "
                    f".delay = 0, .easing = {easing(value['easing'])}}}}})")
        raise Mistake(f"defaults.toml: [{table}] has a wrong value for '{option}': {shown(value)}")

    def source(self):
        """Tables for src/ui/defaults.cpp."""
        plain, shared = ["Value()"], []

        def numbers(name, base):
            row = []
            for option in self.definitions.properties:
                value = self.of(name).get(option, base.get(option))
                text = "Value()" if value is None else self.cpp(name, option, value)
                entries = shared if re.match(r"Value::(text|edges|transitions)", text) else plain
                if text not in entries:
                    entries.append(text)
                row.append((entries is shared, entries.index(text)))
            return row

        elements = [numbers(name, self.tables["all"]) for name in self.definitions.elements]
        windows = [numbers(name, {}) for name in self.definitions.windows]
        if len(plain) + len(shared) > 255:
            raise Mistake("defaults.toml: too many different values")

        def rows(table):
            return "".join("    {" + ", ".join(str(number + (len(plain) if is_shared else 0))
                                               for is_shared, number in row) + "},\n"
                           for row in table)

        text = "// Generated by tools/generate-api from src/ui/defaults.toml. Do not edit.\n"
        text += "constinit const Value plain_values[] = {\n"
        text += "".join(f"    {entry},\n" for entry in plain) + "};\n"
        text += "const Value &shared_value(std::size_t number) {\n"
        text += "    static const Value values[] = {\n"
        text += "".join(f"        {entry},\n" for entry in shared) + "    };\n"
        text += "    return values[number];\n}\n"
        text += "constexpr std::uint8_t element_values[type_count][prop_count] = {\n"
        text += rows(elements) + "};\n"
        text += "constexpr std::uint8_t window_values[surface_count][prop_count] = {\n"
        text += rows(windows) + "};\n"
        shadow, gradient, change, gpu, window_pictures = (self.tables[name] for name in VALUES)
        text += "constexpr Parts initial_parts{\n    .shadow = {"
        text += ", ".join(f".{name} = {real(shadow[name])}" for name in ("x", "y", "blur", "spread"))
        text += f", .color = {color(shadow['color'])}, .inside = {shown(shadow['inside'])}}},\n"
        text += f"    .gradient = paint::Fill::Kind::{gradient['kind']},\n"
        text += f"    .angle = {real(gradient['angle'])},\n"
        text += f"    .delay = {real(change['delay'])},\n    .easing = {easing(change['easing'])},\n"
        text += "    .gpu = {" + ", ".join(
            f".{name} = {shown(value) if isinstance(value, bool) else real(value)}"
            for name, value in gpu.items()) + "},\n"
        text += "    .window_pictures = {" + ", ".join(
            f".{name} = {real(value)}" for name, value in window_pictures.items()) + "}};\n"
        return text

    # -------------------------------------------------------------------- Docs

    def page(self):
        """The tables in docs/styling.md."""
        text = "#### Every element: `all`\n\n" + self.rows(self.tables["all"], everything=True)
        others = {"tooltip": "Tooltips", "mistakes": "The message about mistakes in a config"}
        for name in [*self.definitions.elements, *self.definitions.windows]:
            if self.tables.get(name):
                what = others.get(name, f"`ui.{name}`")
                text += f"\n#### {what}: `{name}`\n\n" + self.rows(self.tables[name])
        for name, what in VALUES.items():
            text += (f"\n#### {what[0].upper()}{what[1:]}: `{name}`\n\n" +
                     self.rows(self.tables[name]))
        return text

    def rows(self, table, everything=False):
        text = "| Option | If you say nothing |\n| --- | --- |\n"
        entries = {option: f"`{shown(value)}`" for option, value in table.items()}
        if everything:
            entries |= self.notes
            order = list(self.definitions.properties)
            entries = {option: entries[option] for option in order
                       if option in entries and option not in self.definitions.single}
        return text + "".join(f"| `{option}` | {value} |\n" for option, value in entries.items())
