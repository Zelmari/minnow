"""Small helpers for names and texts."""

import re

KEYWORDS = {"default", "switch", "delete", "new", "class", "public", "private", "short", "long",
            "auto", "static", "register", "union", "template", "operator", "this", "none_"}


class Mistake(Exception):
    pass


def camel(name):
    return "".join(part[:1].upper() + part[1:] for part in re.split(r"[_\-. ]", name))


def identifier(name):
    name = name.replace("-", "_")
    return name + "_" if name in KEYWORDS or not name[0].isalpha() else name


def plain(text):
    return " ".join(text.split())


# What each table in a description may contain. True: must be there.
KEYS = {
    "module": {"name": True, "summary": True, "description": False, "example": True,
               "always_real": False, "provided_by_shell": False, "field": False,
               "function": False, "event": False, "enum": False, "object": False,
               "record": False, "synonyms": False,
               # Only in ui.toml.
               "element": False, "group": False, "window": False, "window_options": False,
               "internal": False},
    "field": {"name": True, "type": True, "summary": True, "unit": False, "absent": False,
              "writable": False, "default": False, "low": False, "high": False,
              "sample": False, "samples": False, "missing": False, "synonyms": False,
              "example": False, "early": False},
    "function": {"name": True, "summary": True, "description": False, "parameters": False,
                 "options": False, "returns": False, "returns_summary": False,
                 "errors": False, "sample": False, "sample_code": False, "missing": False,
                 "example": False,
                 "custom": False, "raises": False, "changes": False,
                 "synonyms": False, "hint": False, "content": False,
                 "content_summary": False},
    "parameter": {"name": True, "type": True, "summary": True, "unit": False, "default": False,
                  "low": False, "high": False, "required": False, "synonyms": False,
                  "absent": False, "sample": False},
    "event": {"name": True, "summary": True, "parameters": False, "example": True,
              "synonyms": False},
    "enum": {"name": True, "summary": True, "value": True},
    "value": {"name": True, "summary": True},
    "object": {"name": True, "summary": True, "field": False, "function": False, "event": False,
               "samples": False, "synonyms": False},
    "record": {"name": True, "summary": True, "field": True},
    "element": {"name": True, "summary": True, "description": False, "options": False,
                "example": True, "synonyms": False},
    "group": {"name": True, "summary": True, "properties": True},
    "property": {"name": True, "summary": True, "type": False, "extra": False, "synonyms": False,
                 # Also takes a list, of which the first that works counts.
                 "list": False},
    # only_defaults: Minnow makes it itself, and a config changes it with ui.defaults.
    "window": {"name": True, "summary": True, "description": False, "options": True,
               "example": True, "only_defaults": False},
    "window_options": {"summary": True, "properties": True, "options": True},
}


def check_keys(kind, table, where):
    known = KEYS[kind]
    for key in table:
        if key not in known:
            raise Mistake(f"{where}: unknown key '{key}'. Known: {', '.join(known)}")
    for key, required in known.items():
        if required and key not in table:
            raise Mistake(f"{where}: '{key}' is missing")
    if "summary" in table and not table["summary"].rstrip().endswith((".", ":", "`")):
        raise Mistake(f"{where}: the summary must be a sentence with a full stop")
