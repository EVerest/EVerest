# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""The IR data model: what the backends read.

A value is described by a Field. Its Kind says how it is encoded and what the other members mean:

  Kind   ASN.1                                  Field members used
  SEQ    a SEQUENCE type                         ref = type name (its SeqType is in Types.seqs)
  SEQOF  SEQUENCE (SIZE (lo..MAX)) OF ...        elem, min_count = lo, max_count = local bound,
                                                 bound_key = "Owner.component", its key in the bounds
  ENUM   an ENUMERATED type                      ref = type name (its values are in Types.enums)
  U8     INTEGER (lo..hi), hi <= 255             arg = lo
  U16    INTEGER (lo..hi), hi <= 65535           arg = lo
  FIXED  OCTET STRING (SIZE (n))                 arg = n
  VIEW   OCTET STRING / UTF8String (SIZE (lo..)) arg = lo, utf8
  OPEN   CLASS.&Type ({Set}{@.key})              ref = object set name (resolve.py checks the key)

A Field of a SEQUENCE component also carries its name, C member name and OPTIONAL flag. Types
collects the SEQUENCE and ENUMERATED types reached from some roots. ObjectClass and ObjectSet hold
information object classes and sets as read from the schema text.
"""

from __future__ import annotations

import re
from dataclasses import dataclass
from enum import Enum
from typing import Any, NamedTuple, Optional, Union

RawType = dict[str, Any]
"""a type as asn1tools parses it, e.g. {"type": "OCTET STRING", "size": [16]}"""

EnumValues = list[tuple[str, int]]
"""the values of an ENUMERATED type: [(identifier, number)], in declaration order"""

ObjectValue = Union[bytes, int, str]
"""a field of an information object: a value (bytes for '...'H, int) or, for a type field, a type name"""


class GenError(Exception):
    """A schema, configuration or option the generator cannot handle."""


class Kind(str, Enum):
    """How a value is encoded; mirrors OER_K_* in oer.h (OPEN has no table kind)."""

    SEQ = "SEQ"      # SEQUENCE
    SEQOF = "SEQOF"  # SEQUENCE OF with a local bound
    ENUM = "ENUM"    # ENUMERATED, values 0..127
    U8 = "U8"        # INTEGER (lb..255)
    U16 = "U16"      # INTEGER (lb..65535)
    FIXED = "FIXED"  # OCTET STRING (SIZE (n))
    VIEW = "VIEW"    # UTF8String / OCTET STRING (SIZE (lb..MAX))
    OPEN = "OPEN"    # open type: CLASS.&Type ({ObjectSet}{@.key}), the type is chosen by a sibling


SEQ, SEQOF, ENUM, U8, U16, FIXED, VIEW, OPEN = Kind


def snake(name: str) -> str:
    """ASN.1 identifier -> snake_case (IPv6SocketTuple -> ipv6_socket_tuple)."""
    name = name.replace("IPv6", "Ipv6")
    name = re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "_", name)
    name = re.sub(r"(?<=[A-Z])(?=[A-Z][a-z])", "_", name)
    return name.replace("-", "_").lower()


@dataclass(eq=False)
class Field:
    kind: Kind
    ref: Optional[str] = None  # SEQ / ENUM: type name; OPEN: object set name
    arg: int = 0  # U8/U16: lower bound; FIXED: size; VIEW: minimum length
    elem: Optional[Field] = None  # SEQOF: element
    min_count: int = 0  # SEQOF: SIZE lower bound
    max_count: int = 0  # SEQOF: local bound (bounds given to Schema.select)
    bound_key: Optional[str] = None  # SEQOF: "Owner.component", its key in the bounds
    # FIXED / VIEW: (lo, hi) of the SIZE constraint, hi may be "MAX" (used by tests/test_oer.py)
    size: Optional[tuple[int, Union[int, str]]] = None
    utf8: bool = False  # VIEW: UTF8String (else OCTET STRING)
    name: Optional[str] = None  # ASN.1 component name; None for list elements and roots
    cname: Optional[str] = None  # snake_case member name (roots: set by whoever selects them)
    optional: bool = False


class SeqType(NamedTuple):
    fields: list[Field]  # the components, in order
    extensible: bool  # has an extension marker "..."


class Types(NamedTuple):
    """The types reachable from some roots, in rendering order."""

    enums: dict[str, EnumValues]  # type name -> values, in first-use order
    seqs: dict[str, SeqType]  # type name -> components, in dependency order (children first)

    def lists(self) -> list[tuple[str, Field]]:
        """(owner SEQUENCE name, SEQOF field) for every list, in seqs order."""
        return [(t, f) for t, s in self.seqs.items() for f in s.fields if f.kind == SEQOF]


class ObjectClass(NamedTuple):
    """An information object class with value fields and type fields (e.g. EXTENSION: &id, &Type)."""

    name: str
    fields: dict[str, Optional[RawType]]  # '&id' -> its type (value field); '&Type' -> None (type field)
    syntax: tuple[str, ...]  # WITH SYNTAX order of the fields, e.g. ('&id', '&Type')


class ObjectSet(NamedTuple):
    """An object set: one dict per object, field name -> value (bytes / int) or type name."""

    name: str
    cls: str  # ObjectClass name
    objects: list[dict[str, ObjectValue]]  # one dict per object: class field name -> value or type name
