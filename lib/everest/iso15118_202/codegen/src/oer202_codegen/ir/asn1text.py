# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""What asn1tools does not provide, read from the schema text: information object classes and sets.

asn1tools keeps neither the objects of an object set nor the type constraints of a class's value
fields (e.g. &id OCTET STRING (SIZE (16))). Both are read here with regular expressions, for the
forms the schemas use:

  EXTENSION ::= CLASS { &id OCTET STRING (SIZE (16)) UNIQUE, &Type } WITH SYNTAX { &id &Type }
  ExtensionSet EXTENSION ::= { { '3EAE...F3'H ChargingInterfaceExtension } | ..., ... }

Objects must be written in WITH SYNTAX order (or class field order), one token per field: a hex
string or number for a value field, a type name for a type field. The closing brace of an object
set starts a line. Comments are removed first.
"""

from __future__ import annotations

import re
from typing import Optional, Union

import asn1tools

from .model import GenError, ObjectClass, ObjectSet, ObjectValue, RawType

_CLASS_RE = re.compile(r"\b([A-Z][\w-]*)\s*::=\s*CLASS\s*\{(.*?)\}\s*(?:WITH\s+SYNTAX\s*\{(.*?)\})?", re.S)
_COMMENT_RE = re.compile(r"--.*?(?:--|$)", re.M)


def strip_comments(text: str) -> str:
    return _COMMENT_RE.sub("", text)


def parse_type(text: str) -> RawType:
    """asn1tools definition of a single type expression, e.g. 'OCTET STRING (SIZE (16))'"""
    spec = asn1tools.parse_string(f"X DEFINITIONS AUTOMATIC TAGS ::= BEGIN T ::= {text} END")
    t: RawType = spec["X"]["types"]["T"]
    return t


def classes(text: str) -> dict[str, ObjectClass]:
    """class name -> ObjectClass, for every CLASS assignment in text (comments removed)"""
    out = {}
    for name, body, syntax in _CLASS_RE.findall(text):
        fields: dict[str, Optional[RawType]] = {}
        for part in body.split(","):
            part = part.strip()
            # UNIQUE is accepted but not kept: a profile checks the keys it relies on (ext202: unique IDs)
            m = re.fullmatch(r"(&[\w-]+)\s*(.*?)\s*(?:UNIQUE)?", part, re.S)
            if not m:
                raise GenError(f"class {name}: cannot read field {part!r}")
            fname, ftype = m.groups()
            fields[fname] = parse_type(ftype) if ftype else None  # &Type: a type field
        order = tuple(re.findall(r"&[\w-]+", syntax)) if syntax else tuple(fields)
        out[name] = ObjectClass(name, fields, order)
    return out


def _value(text: str) -> Union[bytes, int]:
    m = re.fullmatch(r"'([0-9A-Fa-f]*)'H", text)
    if m:
        return bytes.fromhex(m.group(1))
    if re.fullmatch(r"-?\d+", text):
        return int(text)
    raise GenError(f"unsupported value {text!r} in an object set")


def object_sets(text: str, classes: dict[str, ObjectClass]) -> dict[str, ObjectSet]:
    """set name -> ObjectSet, for every object set of one of the classes in text (comments removed)"""
    out = {}
    for cls in classes.values():
        for m in re.finditer(rf"\b([A-Za-z][\w-]*)\s+{re.escape(cls.name)}\s*::=\s*\{{(.*?)\n\}}", text, re.S):
            name, body = m.groups()
            objects: list[dict[str, ObjectValue]] = []
            for obj in re.findall(r"\{([^{}]*)\}", body):
                tokens = obj.split()
                if len(tokens) != len(cls.syntax):
                    raise GenError(f"object set {name}: object {{{obj.strip()}}} does not match {cls.name} syntax")
                objects.append({f: (tok if cls.fields[f] is None else _value(tok)) for f, tok in zip(cls.syntax, tokens)})
            if not objects:
                raise GenError(f"object set {name} is empty")
            out[name] = ObjectSet(name, cls.name, objects)  # an extension marker "..." needs no handling
    return out
