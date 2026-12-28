"""The reference for people, the single file for AI agents, and hints for editors."""

import re

from api.defaults import VALUES
from api.words import plain


def sentence(text):
    return plain(text)


def code(text):
    return "```lua\n" + text.strip() + "\n```"


def number(value):
    return f"{value:g}" if isinstance(value, float) else str(value)


def literal(value):
    if isinstance(value, bool):
        return "true" if value else "false"
    return f'"{value}"' if isinstance(value, str) else number(value)


class Writer:
    """Describes one module after another. short: for the single file."""

    def __init__(self, api, short=False):
        self.api, self.short = api, short

    # ------------------------------------------------------------------- Types

    def words(self, kind, module):
        """A type in words. Types of other modules link to their page."""
        if kind.kind == "list":
            return "list of " + self.words(kind.item, module)
        if kind.kind == "function":
            return "`function(" + ", ".join(name for name, _ in kind.arguments) + ")`"
        if kind.kind == "enum":
            return "one of " + ", ".join(f'`"{value["name"]}"`'
                                         for value in self.api.names[kind.base][1]["value"])
        if kind.kind in ("object", "record"):
            owner = self.api.names[kind.base][2]
            if self.short:
                return f"`{kind.base}`" + ("" if owner is module else f" of {owner.full}")
            page = "" if owner is module else f"{owner.name}.md"
            return f"[{kind.base}]({page}#{kind.base})"
        return kind.words()

    def notes(self, entry, kind, module):
        """What it accepts: "number, 0 to 100, or nil"."""
        parts = [self.words(kind, module)]
        low, high = entry.get("low"), entry.get("high")
        if low is not None and high is not None:
            parts.append(f"{number(low)} to {number(high)}")
        elif low is not None:
            parts.append(f"{number(low)} or more")
        elif entry.get("unit") == "percent":
            parts.append("0 to 100")
        if entry.get("unit") not in (None, "percent"):
            parts.append(entry["unit"])
        return ", ".join(parts)

    def default(self, entry, option=False):
        """What happens without a parameter or option. Most options can be left out."""
        if entry.default not in (None, ""):
            return f"Default: `{literal(entry.default)}`."
        if option:
            return "**Must be there.**" if entry.required else ""
        return "" if entry.required else "Can be left out."

    # ----------------------------------------------------------------- Members

    def field(self, member, module, name=None):
        table = member.table
        text = f"- `{name or member.name}`: {self.notes(table, member.type, module)}"
        if member.type.optional:
            text += " or `nil`"
        text += ". " + sentence(table["summary"])
        if "absent" in table:
            text += f" `nil`: {sentence(table['absent'])}"
        if table.get("writable"):
            text += " **Can be set.**"
        if "default" in table:
            text += f" Default: `{literal(table['default'])}`."
        return text + "\n"

    def parameters(self, entries, module, option=False):
        text = ""
        for entry in entries:
            default = self.default(entry, option)
            text += (f"- `{entry.name}`: {self.notes(entry.table, entry.type, module)}. "
                     f"{sentence(entry.table['summary'])}{' ' + default if default else ''}\n")
        return text

    def signature(self, member):
        if member.options:
            return " { ... }"
        parts = [entry.name for entry in member.parameters]
        optional = [entry.name for entry in member.parameters if not entry.required]
        return "(" + ", ".join(f"[{name}]" if name in optional else name for name in parts) + ")"

    def function(self, member, module, prefix, level):
        table = member.table
        text = f"{'#' * level} `{prefix}{member.name}{self.signature(member)}`\n\n"
        text += sentence(table["summary"]) + "\n"
        entries = member.options.fields if member.options else member.parameters
        if entries:
            text += "\n" + self.parameters(entries, module, bool(member.options))
        if "content" in table:
            text += (f"- without a name: `{table['content']}`. "
                     f"{sentence(table['content_summary'])}\n")
        if member.returns:
            words = self.words(member.returns, module)
            or_nil = " or `nil`" if member.returns.optional else ""
            text += f"\nReturns {words}{or_nil}. {sentence(table.get('returns_summary', ''))}\n"
        if "errors" in table:
            errors = table["errors"]
            text += "\nFails if: " + sentence(" ".join(errors) if isinstance(errors, list)
                                              else errors) + "\n"
        if "description" in table:
            text += "\n" + table["description"].strip() + "\n"
        if "example" in table:
            text += "\n" + self.example(table["example"]) + "\n"
        return text + "\n"

    def example(self, text):
        if self.short:
            # The first lines are the same everywhere.
            text = re.sub(r'(local \w+ = require\("minnow[\w.]*"\)\n)+\n*', "", text.strip())
        return code(text)

    def event(self, member, module, prefix, level):
        table = member.table
        names = ", ".join(entry.name for entry in member.parameters)
        text = f"{'#' * level} `{prefix}{member.name}(function({names}) ... end)`\n\n"
        text += sentence(table["summary"]) + "\n"
        if member.parameters:
            text += "\n" + self.parameters(member.parameters, module)
        return text + "\n" + self.example(table["example"]) + "\n\n"

    def members(self, owner, module, prefix, level):
        """prefix: "battery." or "window:"."""
        text = ""
        fields = [member for member in owner.members if member.kind == "field"]
        if fields:
            text += "".join(self.field(member, module) for member in fields) + "\n"
        for member in fields:
            if "example" in member.table and not self.short:
                text += f"`{prefix.replace(':', '.')}{member.name}`:\n\n"
                text += self.example(member.table["example"]) + "\n\n"
        for member in owner.members:
            if member.kind == "function" and not hasattr(member, "call"):
                text += self.function(member, module, prefix, level)
            elif member.kind == "event":
                text += self.event(member, module, prefix, level)
        return text

    # ----------------------------------------------------------------- Modules

    def module(self, module, level):
        """The page of a module. level: of its heading."""
        table, mark = module.table, "#" * level
        text = f"{mark} {module.full}\n\n{sentence(table['summary'])}\n\n"
        text += table.get("description", "").strip() + "\n\n"
        text += code(table["example"]) + "\n\n"
        if module.interface:
            text += self.interface(module, level + 1)
        body = self.members(module, module, module.name + ".", level + 1)
        if body and not body.startswith("#"):
            body = f"{mark}# Values of {module.full}\n\n" + body
        text += body
        for owner in module.objects:
            text += f"{mark}# {owner.name}\n\n{sentence(owner.table['summary'])}"
            if module.full != "minnow":  # a timer has "running"
                text += " `exists` is false once it is gone."
            text += "\n\n"
            text += self.members(owner, module, owner.name + ":", level + 2)
        for record in module.table.get("record", []):
            text += f"{mark}# {record['name']}\n\n{sentence(record['summary'])}\n\n"
            for entry in next(one for one in module.records if one.name == record["name"]).fields:
                text += (f"- `{entry.name}`: {self.notes(entry.table, entry.type, module)}. "
                         f"{sentence(entry.table['summary'])}\n")
            text += "\n"
        for enum in module.enums:
            if self.short and all(len(value["summary"]) < 25 for value in enum["value"]):
                continue  # The words say enough.
            text += f"{mark}# {enum['name']}\n\n{sentence(enum['summary'])}\n\n"
            text += "".join(f'- `"{value["name"]}"`: {sentence(value["summary"])}\n'
                            for value in enum["value"]) + "\n"
        if self.short:
            # There are no other pages to go to.
            text = re.sub(r"\[([^\]\n]+)\]\(\w+\.md\)", r"\1", text)
        if self.short:
            text = without_links(text)
        return re.sub(r"\n{3,}", "\n\n", text).strip() + "\n"

    # -------------------------------------------------- Elements and windows

    def elements(self, entry, interface):
        """The elements that have an option, if not all do."""
        elements = [name for name in interface.definitions.elements
                    if entry.elements is None or name in entry.elements]
        missing = [name for name in interface.definitions.elements if name not in elements]
        if len(missing) > 4:
            return " For " + ", ".join(f"`{name}`" for name in elements) + "."
        return " Not for " + ", ".join(f"`{name}`" for name in missing) + "." if missing else ""

    def property(self, entry, interface, common):
        words = entry.words(interface.definitions.choices)
        limits = entry.range()
        text = f"- `{entry.name}`: {words}" + (f", {limits}" if limits else "")
        default = entry.default(interface.defaults)
        text += f", default {default}" if default else ""
        text += ". " + sentence(entry.summary)
        elements = self.elements(entry, interface)
        text += "" if elements == common else elements
        return text + "\n"

    def interface(self, module, level):
        interface, mark = module.interface, "#" * level
        text = f"{mark} Windows\n\n"
        table = module.table["window_options"]
        for window in interface.windows:
            title = f"`{window.name}` in ui.defaults" if window.only_defaults else f"ui.{window.name}"
            text += f"{mark}# {title}\n\n{sentence(window.table['summary'])}\n\n"
            text += window.table.get("description", "").strip() + "\n\n"
            text += code(window.table["example"]) + "\n\n"
            shared = {entry["name"] for entry in table["options"]}
            text += "".join(f"- `{entry.name}`: {self.option(entry, module)}"
                            for entry in window.options if entry.name not in shared) + "\n"
        text += f"{mark}# Options of all windows\n\n{table['summary'].strip()}\n\n"
        for entry in table["options"]:
            kind = {"function(monitor: monitor)": "`function(monitor)`",
                    "function()": "`function()`", "boolean": "true, false or a function",
                    "string": "string"}[entry["type"]]
            text += f"- `{entry['name']}`: {kind}. {sentence(entry['summary'])}\n"
        text += f"\n{mark} Elements\n\n"
        for element in interface.elements:
            text += f"{mark}# ui.{element['name']}\n\n{sentence(element['summary'])}\n\n"
            text += element.get("description", "").strip() + "\n\n"
            if "options" in element:
                text += "".join(f"- `{entry['name']}`: `{entry['type']}`. "
                                f"{sentence(entry['summary'])}\n"
                                for entry in element["options"]) + "\n"
            own = [entry.name for entry in interface.of(element["name"])
                   if self.elements(entry, interface).startswith(" For")]
            if own:
                text += "Options that not all elements have: "
                text += ", ".join(f"`{name}`" for name in own) + ".\n\n"
            text += code(element["example"]) + "\n\n"
        text += f"{mark} Options of elements\n\n"
        text += ("Every option can be a function that returns the value, except handlers, states "
                 "and `id`. If an option is not for all elements, its line ends with the ones "
                 "that have it.\n\n")
        for group in interface.groups:
            entries = [interface.properties[entry["name"]] for entry in group["properties"]]
            elements = {self.elements(entry, interface) for entry in entries}
            common = elements.pop() if len(elements) == 1 else None
            text += f"{mark}# {group['name']}\n\n{group['summary'].strip()}{common or ''}\n\n"
            text += "".join(self.property(entry, interface, common) for entry in entries) + "\n"
        return text + f"{mark} Functions\n\n"

    def option(self, entry, module):
        default = self.default(entry, option=True)
        return (f"{self.notes(entry.table, entry.type, module)}. "
                f"{sentence(entry.table['summary'])}{' ' + default if default else ''}\n")


def without_links(text):
    """Links to other pages, for a text without these pages next to it."""
    def words(match):
        text, guide, page, heading = match.groups()
        name = (heading or page).replace("-", " ")
        return f'{text} (`minnow doc "{name}"`)' if guide else text
    return re.sub(r"\[([^]]+)\]\((\.\./)?([\w-]+)\.md(?:#([\w-]+))?\)", words, text)


def files(api, folder):
    """Everything that is written into the repository, as (path, text)."""
    writer = Writer(api)
    note = "<!-- Generated by tools/generate-api from api/. Do not edit. -->\n\n"
    index = note + "# Reference\n\n"
    for module in api.modules:
        yield f"docs/reference/{module.name}.md", note + writer.module(module, 1)
        path = "minnow" if module.name == "minnow" else "minnow/" + module.name
        yield f"share/minnow/library/{path}.lua", hints(api, module)
        index += f"- [{module.full}]({module.name}.md): {sentence(module.table['summary'])}\n"
    yield "docs/reference/README.md", index
    agents = (folder / "share/minnow/AGENTS.md").read_text()
    agents = re.sub(r"(<!-- modules -->\n).*(<!-- /modules -->)",
                    lambda match: match[1] + module_list(api) + match[2], agents, flags=re.DOTALL)
    yield "share/minnow/AGENTS.md", agents
    short = Writer(api, short=True)
    text = note + "# Minnow reference\n\n" + between(agents, "guide") + "\n\n# Modules\n\n"
    text += module_list(api) + "\n"
    yield "share/minnow/reference.md", text + "\n".join(short.module(module, 1)
                                                       for module in api.modules)


def between(text, name):
    """The part of a file between <!-- name --> and <!-- /name -->."""
    return re.search(rf"<!-- {name} -->\n(.*?)<!-- /{name} -->", text, re.DOTALL)[1].strip()


def module_list(api):
    return "".join(f"- `{module.full}`: {sentence(module.table['summary'])}\n"
                   for module in api.modules)


# ---------------------------------------------------------- Hints for editors

def comment(text, indent=""):
    return "".join(f"{indent}---{line}\n" for line in text.strip().splitlines())


def field_line(name, hint, summary):
    # With a function at the end, the question mark would belong to its result.
    if hint.endswith("?"):
        name, hint = name + "?", hint[:-1]
    return f"---@field {name} {hint} {sentence(summary)}\n"


def function_hint(member, owner, module, method):
    """A function with everything an editor can show about it."""
    table = member.table
    text = comment(sentence(table["summary"]) + "\n\n" + table.get("description", ""))
    names = [entry.name for entry in member.parameters]
    if "hint" in table:
        if "T" in re.findall(r"\bT\b", table["hint"]):
            text = text + "---@generic T\n"
        return text + f"---@type {table['hint']}\n{owner}.{member.name} = nil\n\n"
    if member.options or "options" in table:
        names = ["options"]
        text += f"---@param options {class_name(module, member)}\n"
    for entry in member.parameters:
        mark = "" if entry.required else "?"
        text += (f"---@param {entry.name}{mark} {entry.type.present().hint()} "
                 f"{sentence(entry.table['summary'])}\n")
    if member.returns:
        text += f"---@return {member.returns.hint()} # {sentence(table.get('returns_summary', ''))}\n"
    joint = ":" if method else "."
    return text + f"function {owner}{joint}{member.name}({', '.join(names)}) end\n\n"


def class_name(module, member):
    return f"minnow.{module.name}.{member.name}_options"


def hints(api, module):
    """One file for the Lua language server."""
    local = module.name.replace("-", "_")
    text = f"---@meta {module.full}\n-- Generated by tools/generate-api from api/. Do not edit.\n\n"
    for enum in module.enums:
        text += f"---@alias minnow.{enum['name']}\n"
        text += "".join(f"---| '\"{value['name']}\"' # {sentence(value['summary'])}\n"
                        for value in enum["value"]) + "\n"
    for record in module.records:
        if record.name:
            text += comment(record.summary) + f"---@class minnow.{record.name}\n"
            text += "".join(field_line(entry.name, entry.type.hint(), entry.table["summary"])
                            for entry in record.fields) + "\n"
    if module.interface:
        text += interface_hints(module.interface)
    for owner in [*module.objects, module]:
        name = "minnow." + owner.name if owner is not module else module.full
        members = [member for member in owner.members if not hasattr(member, "call")]
        for member in members:
            if member.kind == "function" and member.options:
                text += f"---@class {class_name(module, member)}\n"
                text += "".join(field_line(entry.name,
                                           entry.type.present().hint() +
                                           ("" if entry.required else "?"),
                                           entry.table["summary"])
                                for entry in member.options.fields) + "\n"
        text += comment(owner.table["summary"]) + f"---@class {name}\n"
        for member in members:
            if member.kind == "field":
                text += field_line(member.name, member.type.hint(), member.table["summary"])
        if owner is not module:
            text += "---@field exists boolean Whether it is still there.\n"
        variable = local if owner is module else owner.name
        text += f"local {variable} = {{}}\n\n"
        for member in members:
            if member.kind == "function":
                text += function_hint(member, variable, module, owner is not module)
            elif member.kind == "event":
                inner = ", ".join(f"{entry.name}: {entry.type.hint()}"
                                  for entry in member.parameters)
                text += comment(member.table["summary"])
                text += f"---@param run fun({inner})\n"
                joint = ":" if owner is not module else "."
                text += f"function {variable}{joint}{member.name}(run) end\n\n"
    if module.interface:
        text += element_functions(module.interface, local)
    return text + f"return {local}\n"


def interface_hints(interface):
    choices = interface.definitions.choices
    everything = [entry for entry in interface.properties.values()
                  if entry.elements is None or
                  set(entry.elements) >= set(interface.definitions.elements)]

    def lines(entries):
        return "".join(field_line(entry.name, f"{entry.hint(choices)}?" if "fun(" not in
                                  entry.hint(choices) else f"({entry.hint(choices)})?",
                                  entry.summary) for entry in entries)

    text = "---An element, made by one of the functions of minnow.ui.\n---@class minnow.node\n\n"
    text += "---Options that every element has.\n---@class minnow.style\n" + lines(everything) + "\n"
    for element in interface.elements:
        own = [entry for entry in interface.of(element["name"]) if entry not in everything]
        text += f"---@class minnow.{element['name']}_options: minnow.style\n" + lines(own)
        text += "".join(field_line(entry["name"], "table|fun(): any", entry["summary"])
                        for entry in element.get("options", [])) + "\n"
    shared = [interface.properties[name] for name in interface.window_properties]
    options = interface.module.table["window_options"]["options"]
    text += "---Options that every window has.\n---@class minnow.shared_window_options\n"
    text += lines(shared)
    for entry in options:
        hint = {"function(monitor: monitor)": "fun(monitor: any): minnow.node?",
                "function()": "fun()", "boolean": "boolean|fun(): any"}.get(entry["type"],
                                                                         entry["type"])
        text += field_line(entry["name"] + "?", f"({hint})" if "fun(" in hint else hint,
                           entry["summary"])
    named = {entry["name"] for entry in options}
    for window in interface.windows:
        text += f"\n---@class minnow.{window.name}_options: minnow.shared_window_options\n"
        for entry in window.options:
            if entry.name not in named:
                text += field_line(entry.name + "?",
                                   f"({entry.type.present().hint()}|fun(): any)",
                                   entry.table["summary"])
    text += "\n---What ui.defaults takes.\n---@class minnow.defaults\n"
    text += field_line("all?", "minnow.style", "For every element.")
    for kind in [*interface.elements, *(window.table for window in interface.windows)]:
        text += field_line(kind["name"] + "?", f"minnow.{kind['name']}_options",
                           kind["summary"] if kind.get("only_defaults") else
                           f"For every `ui.{kind['name']}`.")
    text += field_line("tooltip?", "minnow.style",
                       "The box of tooltips, and their `delay`, `side` and `distance`.")
    for name, what in VALUES.items():
        text += field_line(name + "?", "table", f"For {what}.")
    return text + "\n"


def element_functions(interface, local):
    text = ""
    for element in interface.elements:
        text += comment(sentence(element["summary"]))
        text += f"---@param options? minnow.{element['name']}_options|string\n"
        text += f"---@return minnow.node\nfunction {local}.{element['name']}(options) end\n\n"
    for window in interface.windows:
        if window.only_defaults:
            continue
        text += comment(sentence(window.table["summary"]))
        text += f"---@param options minnow.{window.name}_options\n"
        text += f"---@return minnow.window_handle\nfunction {local}.{window.name}(options) end\n\n"
    return text

