# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""ISO 15118-202 extension lists: the protocol knowledge both backends share, kept out of the IR.

A 202 module (profile ext202 in the module configuration) has one list type of the shape

    <Module>Extensions ::= SEQUENCE { list SEQUENCE (SIZE (1..MAX)) OF <Module>Extension, ... }
    <Module>Extension  ::= SEQUENCE { extensionID CLASS.&id ({Set}),
                                      extensionValue CLASS.&Type ({Set}{@.extensionID}), ... }

analyse() finds it in the generic IR, checks what ext202.c relies on (16-octet IDs, at most
16 extensions) and returns the extensions in object set order (= bit order) with their slot names.
The backends render the API around them; ext202.c applies the receive rules
(first occurrence only, V2G202-0043; unknown IDs skipped, V2G202-0047).
"""

from __future__ import annotations

from typing import Any, NamedTuple

from ..ir import ENUM, FIXED, OPEN, SEQ, Field, GenError, RawType, Schema, snake

PROFILE = "ext202"

#: the bit masks (present, oversized) are 16 bits wide
MAX_EXTENSIONS = 16

#: <prefix>_encode_<slot> must not collide with the other encoder functions
RESERVED_SLOTS = frozenset({"begin", "present", "end"})


class Extension(NamedTuple):
    uuid: bytes
    field: Field  # root field: SEQ, or ENUM for the bare-enum ENP extensions; cname is the slot

    @property
    def slot(self) -> str:
        """snake_case name of the extension (struct member, bit name): IPv6SocketExtension -> ipv6_socket"""
        assert self.field.cname is not None  # set by analyse()
        return self.field.cname


class Ext202Options(NamedTuple):
    """keys of a module entry that only this profile knows"""

    # ENP: the schema file maps the stop/derating IDs to bare ENUMERATED types, the PDF tables to
    # *Extension SEQUENCE wrappers; true uses the wrappers (see bounds.yaml)
    reason_as_sequence: bool = False


class Ext202(NamedTuple):
    exts: list[Extension]  # in object set order (= bit order)

    @property
    def roots(self) -> list[Field]:
        return [e.field for e in self.exts]

    @property
    def root_types(self) -> list[str]:
        """the extension value types, for Schema.select"""
        return [e.field.ref for e in self.exts if e.field.ref is not None]


def _members(schema: Schema, tname: str) -> list[RawType]:
    d = schema.types[tname]
    return [m for m in d.get("members") or () if m is not None] if d["type"] == "SEQUENCE" else []


def _is_element(schema: Schema, tname: str) -> bool:
    """tname is SEQUENCE { key, open type selected by key }"""
    members = _members(schema, tname)
    if len(members) != 2:
        return False
    table = members[1].get("table")
    return (isinstance(table, list) and len(table) == 2 and table[1] == ["." + members[0]["name"]]
            and "&" in members[1]["type"])


def _options(schema: Schema, profile_options: dict[str, Any]) -> Ext202Options:
    given = dict(profile_options)
    reason_as_sequence = given.pop("reason_as_sequence", False)
    if not isinstance(reason_as_sequence, bool):
        raise GenError(f"{schema.name}: reason_as_sequence is true or false, got {reason_as_sequence!r}")
    if given:
        raise GenError(f"{schema.name}: unknown key(s) for profile {PROFILE}: {', '.join(sorted(given))}")
    return Ext202Options(reason_as_sequence)


def _find_element(schema: Schema) -> str:
    """the element type of the one SEQUENCE whose only component is a list of {key, open type}"""
    found: list[tuple[str, str]] = []  # (list type, element type)
    for tname in schema.types:
        members = _members(schema, tname)
        if len(members) == 1 and members[0]["type"] == "SEQUENCE OF":
            elem: str = members[0]["element"]["type"]
            if elem in schema.types and _is_element(schema, elem):
                found.append((tname, elem))
    if len(found) != 1:
        raise GenError(f"{schema.name}: profile {PROFILE} needs exactly one extension list type "
                       f"(SEQUENCE {{ SEQUENCE OF {{key, open type}} }}), found {[f[0] for f in found] or 'none'}")
    return found[0][1]


def slot_name(tname: str) -> str:
    """IPv6SocketExtension -> ipv6_socket"""
    return snake(tname).removesuffix("_extension")


def analyse(schema: Schema, profile_options: dict[str, Any]) -> Ext202:
    """profile_options: the keys of the module entry only this profile knows (Ext202Options)"""
    options = _options(schema, profile_options)
    elem = _find_element(schema)
    key, value = schema.select([elem], {}).seqs[elem].fields  # {key, open type}: no lists
    if key.kind != FIXED or key.arg != 16:
        raise GenError(f"{schema.name}: {elem}.{key.name} must be OCTET STRING (SIZE (16)) for {PROFILE}")
    if value.kind != OPEN:
        raise GenError(f"{schema.name}: {elem}.{value.name} must be an open type")

    assert value.ref is not None  # an OPEN field names its object set
    oset = schema.object_sets[value.ref]
    cls = schema.classes[oset.cls]
    id_name = next(f for f in cls.syntax if cls.fields[f] is not None)  # &id
    type_name = next(f for f in cls.syntax if cls.fields[f] is None)  # &Type
    if len(oset.objects) > MAX_EXTENSIONS:
        raise GenError(f"{schema.name}: more than {MAX_EXTENSIONS} extensions in {oset.name}")

    exts: list[Extension] = []
    for obj in oset.objects:
        uuid, tname = obj[id_name], obj[type_name]
        assert isinstance(tname, str)  # a type field holds a type name
        if not isinstance(uuid, bytes) or len(uuid) != 16:
            raise GenError(f"{schema.name}: {oset.name}: extension ID {uuid!r} is not 16 octets")
        # ENP: the PDF tables name the *Extension SEQUENCE wrappers, the schema file the bare enums
        if (options.reason_as_sequence and schema.kind_of(tname) == "ENUMERATED"
                and tname + "Extension" in schema.types):
            tname += "Extension"
        kind = {"SEQUENCE": SEQ, "ENUMERATED": ENUM}.get(schema.kind_of(tname))
        if kind is None:
            raise GenError(f"{schema.name}: extension type {tname} must be a SEQUENCE or ENUMERATED")
        exts.append(Extension(uuid, Field(kind, ref=tname, cname=slot_name(tname))))
    if len({e.uuid for e in exts}) != len(exts):
        raise GenError(f"{schema.name}: {oset.name}: an extension ID is used twice")
    if len({e.slot for e in exts}) != len(exts):
        raise GenError(f"{schema.name}: two extensions have the same slot name")
    reserved = sorted({e.slot for e in exts} & RESERVED_SLOTS)
    if reserved:
        raise GenError(f"{schema.name}: extension slot name(s) {', '.join(reserved)} clash with the generated "
                       f"<prefix>_encode_begin / _present / _end")
    return Ext202(exts)
