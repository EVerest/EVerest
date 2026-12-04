# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""From asn1tools type definitions to Fields: the supported ASN.1 subset.

  type assignment                        Field
  SEQUENCE { ... }                       SEQ    (members in order; "..." makes it extensible)
  ENUMERATED { ... }                     ENUM   (values 0..127)

  type written in a SEQUENCE             Field  (a component's type, a list's element type, ...)
  SEQUENCE (SIZE (lo..)) OF T            SEQOF  (needs a local bound, see Schema.select)
  INTEGER (lo..hi), 0 <= lo              U8 if hi <= 255, U16 if hi <= 65535
  OCTET STRING (SIZE (n))                FIXED
  OCTET STRING (SIZE (lo..hi))           VIEW
  UTF8String (SIZE (...))                VIEW (utf8)
  CLASS.&field ({Set})                   the type of the class's value field
  CLASS.&field ({Set}{@.key})            the same; that the value matches the selected object is
                                         not checked
  CLASS.&Type ({Set}{@.key})             OPEN
  name of a SEQUENCE / ENUMERATED type   SEQ / ENUM of that assignment (a named C type)
  name of any other type                 resolved as if its definition were written here, e.g.
                                         Port ::= INTEGER (0..65535) -> U16; the bound of a named
                                         SEQUENCE OF is the component's ("Owner.component")

Of the X.682 component references only {@.key} is supported: a sibling in the same SEQUENCE that is
itself constrained by the same object set ({Set}), through a value field of the set's class. That
value field is the column the selected object is looked up in. References to an outer level
(@..key), from the outermost type (@key) and to several components are rejected.

Anything else (DEFAULT, CHOICE, BOOLEAN, lists of lists, negative or unconstrained INTEGER,
recursion, ...) raises GenError naming where the type is written.

`where` is the place a type is written, as text: "Owner.component", plus "[]" for a list element
("IPv6SocketTuple.securityProfileList[]"). It names the place in errors and, for a list, is its
bound key. Type names contain no ".", so the owner is the part before the first one.
"""

from __future__ import annotations

import re
from dataclasses import replace
from typing import TYPE_CHECKING, Mapping, Optional, Union

from .model import (ENUM, FIXED, OPEN, SEQ, SEQOF, U8, U16, VIEW, EnumValues, Field, GenError, ObjectClass, RawType,
                    SeqType, snake)

if TYPE_CHECKING:
    from .schema import Schema

#: keys asn1tools uses for constraints written on a component
_CONSTRAINT_KEYS = ("size", "restricted-to", "from", "with-components")


class Resolver:
    """Resolves the types reachable from some roots of one schema (Schema.select)."""

    def __init__(self, schema: Schema, bounds: Mapping[str, int]):
        self.s = schema
        self.bounds = bounds  # "Owner.component" -> local bound of that list
        self.used_bounds: set[str] = set()  # bound keys ("Owner.component") of the lists reached
        self.enums: dict[str, EnumValues] = {}
        self.seqs: dict[str, SeqType] = {}
        self._visiting: set[str] = set()  # SEQUENCEs being resolved, to detect recursion

    #
    # Type assignments
    #

    def ref_field(self, tname: str) -> Field:
        d = self.s.types.get(tname)
        if d is None:
            raise GenError(f"{self.s.name}: unknown type {tname}")
        if d["type"] == "ENUMERATED":
            self.add_enum(tname, d)
            return Field(ENUM, ref=tname)
        if d["type"] == "SEQUENCE":
            self.add_seq(tname, d)
            return Field(SEQ, ref=tname)
        raise GenError(f'{tname}: unsupported type assignment {d["type"]}')

    def add_enum(self, tname: str, d: RawType) -> None:
        if tname in self.enums:
            return
        values = [(str(ident), int(val)) for ident, val in (v for v in d["values"] if v is not None)]
        for ident, val in values:
            if not 0 <= val <= 127:
                raise GenError(f"{tname}.{ident} = {val}: only values 0..127 supported")
        self.enums[tname] = values

    def add_seq(self, tname: str, d: RawType) -> None:
        if tname in self.seqs:
            return
        if tname in self._visiting:
            raise GenError(f"recursive type {tname}")
        self._visiting.add(tname)
        fields = [self.component(tname, m) for m in d["members"] if m is not None]  # None: "..."
        self._visiting.discard(tname)
        self.seqs[tname] = SeqType(fields, None in d["members"])

    def component(self, owner: str, m: RawType) -> Field:
        """a SEQUENCE component: the Field of its type, with its name, C name and OPTIONAL flag"""
        name = m["name"]
        where = f"{owner}.{name}"
        if "default" in m:
            raise GenError(f"{where}: DEFAULT not supported")
        return replace(self.field_of(where, m), name=name, cname=snake(name), optional=bool(m.get("optional")))

    #
    # Types written in a SEQUENCE
    #

    @staticmethod
    def _size(t: RawType, where: str) -> tuple[int, Union[int, str]]:
        """(lo, hi) of a single SIZE constraint; hi may be 'MAX'"""
        size = t.get("size")
        if not size or len(size) != 1:
            raise GenError(f"{where}: unsupported SIZE constraint {size}")
        s = size[0]
        return (s, s) if isinstance(s, int) else (s[0], s[1])

    def field_of(self, where: str, t: RawType) -> Field:
        """The Field of type t written at `where`. t is a component, a list's element type, a named
        type's definition or a class field's type: only its type and constraints are used here (name
        and OPTIONAL: see component)."""
        ty = t["type"]
        if "." in ty and "&" in ty:
            return self.class_field(where, t)
        if ty == "SEQUENCE OF":
            lo, _hi = self._size(t, where)
            if where not in self.bounds:
                raise GenError(f"{where}: missing bound in the module configuration")
            self.used_bounds.add(where)
            elem = self.field_of(where + "[]", t["element"])
            if elem.kind == SEQOF:
                raise GenError(f"{where}: a list of lists is not supported")
            return Field(SEQOF, elem=elem, min_count=lo, max_count=int(self.bounds[where]), bound_key=where)
        if ty == "OCTET STRING":
            lo, hi = self._size(t, where)
            return Field(FIXED if lo == hi else VIEW, arg=lo, size=(lo, hi))
        if ty == "UTF8String":
            # not a known-multiplier type: always length-prefixed, SIZE counts characters (>= octets lower bound)
            lo, hi = self._size(t, where)
            return Field(VIEW, arg=lo, size=(lo, hi), utf8=True)
        if ty == "INTEGER":
            r = t.get("restricted-to")
            if not r or not isinstance(r[0], (list, tuple)):
                raise GenError(f"{where}: unconstrained INTEGER not supported")
            lo, hi = r[0]
            if lo < 0:
                raise GenError(f"{where}: negative INTEGER not supported")
            if hi <= 255:
                return Field(U8, arg=lo)
            if hi <= 65535:
                return Field(U16, arg=lo)
            raise GenError(f"{where}: INTEGER range {lo}..{hi} not supported")
        if ty in self.s.types:
            return self.named_field(where, t)
        raise GenError(f"{where}: unsupported type {ty}")

    def named_field(self, where: str, t: RawType) -> Field:
        """a reference to a type assignment: SEQUENCE and ENUMERATED stay named types, any other
        type is resolved as if its definition were written at the reference"""
        ty = t["type"]
        d = self.s.types[ty]
        if d["type"] in ("SEQUENCE", "ENUMERATED"):
            return self.ref_field(ty)
        extra = [k for k in _CONSTRAINT_KEYS if k in t]
        if extra:  # e.g. Port (0..255): would change the encoding of a named INTEGER (0..65535)
            raise GenError(f"{where}: a constraint on the reference to {ty} is not supported")
        if ty in self._visiting:
            raise GenError(f"recursive type {ty}")
        self._visiting.add(ty)
        f = self.field_of(where, d)
        self._visiting.discard(ty)
        return f

    def class_field(self, where: str, t: RawType) -> Field:
        """CLASS.&field: a value field has the class field's type, a type field is an open type"""
        cls, fname = self._class_field_of(t["type"])
        if cls is None or fname not in cls.fields:
            raise GenError(f"{where}: unknown class field {t['type']}")
        set_name, refs = self._table(t, where)
        key = self._relation_key(where, set_name, refs) if refs else None
        raw = cls.fields[fname]
        if raw is not None:
            return self.field_of(where, raw)
        if key is None:
            raise GenError(f"{where}: an open type needs a table constraint {{Set}}{{@.key}}")
        return Field(OPEN, ref=set_name)

    def _class_field_of(self, ty: str) -> tuple[Optional[ObjectClass], str]:
        """'EXTENSION.&id' -> (ObjectClass, '&id'); the class is None if ty is not a class's field"""
        cname, _, fname = ty.partition(".")
        return self.s.classes.get(cname), fname

    def _table(self, t: RawType, where: str) -> tuple[Optional[str], list[str]]:
        """(object set name or None, [component references]) of a table constraint"""
        table = t.get("table")
        if table is None:
            return None, []
        if isinstance(table, dict):  # ({Set})
            set_name, refs = table["type"], []
        else:  # ({Set}{@.key, ...})
            set_name, refs = table[0], list(table[1]) if len(table) > 1 else []
        if set_name not in self.s.object_sets:
            raise GenError(f"{where}: unknown object set {set_name}")
        return set_name, refs

    def _relation_key(self, where: str, set_name: Optional[str], refs: list[str]) -> str:
        """the sibling named by {@.key}, checked to be constrained by the same object set"""
        refs_text = ", ".join("@" + r for r in refs)
        if len(refs) != 1:
            raise GenError(f"{where}: a table constraint on several components {{{refs_text}}} is not supported")
        m = re.fullmatch(r"\.([A-Za-z][\w-]*)", refs[0])
        if m is None:
            raise GenError(f"{where}: only a sibling component {{@.name}} is supported, not {{{refs_text}}}")
        if where.endswith("[]"):
            raise GenError(f"{where}: a table constraint on a list element is not supported")
        key, owner = m.group(1), where.partition(".")[0]
        sibling = next((x for x in self.s.types[owner]["members"] if x is not None and x["name"] == key), None)
        if sibling is None or where == f"{owner}.{key}":
            raise GenError(f"{where}: {{@.{key}}} is not another component of {owner}")
        scls, sfield = self._class_field_of(sibling["type"])
        if (scls is None or scls.fields.get(sfield) is None
                or self._table(sibling, f"{owner}.{key}")[0] != set_name):
            raise GenError(f"{where}: {{@.{key}}} must be a value field of a class, constrained by ({{{set_name}}})")
        return key
