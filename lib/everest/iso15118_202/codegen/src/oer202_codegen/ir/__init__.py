# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Intermediate representation (IR) of ASN.1 schemas for Canonical OER.

Generic: nothing in this package knows about ISO 15118-202. What to select and how to present it
is decided by the backends; a protocol layer such as the ISO 15118-202 extension list
(backends/ext202.py) picks its roots from the schema.

From the schema file to the descriptor tables, one module per step:

  schema.py    load_schema(.asn) -> Schema       every assignment as asn1tools parsed it, plus
  asn1text.py                                    classes and object sets read from the text
  resolve.py   Schema.select(roots, bounds)      the supported ASN.1 subset turned into Fields
                 -> Types
  tables.py    table_plan(Types, roots)          order and cross-references of the runtime's
                 -> TablePlan                    descriptor tables

model.py holds the data the backends read (Kind, Field, SeqType, Types, ObjectClass, ObjectSet).
Everything a backend or test needs is importable from this package.
"""

from .model import (
    ENUM,
    FIXED,
    OPEN,
    SEQ,
    SEQOF,
    U8,
    U16,
    VIEW,
    EnumValues,
    Field,
    GenError,
    Kind,
    ObjectClass,
    ObjectSet,
    ObjectValue,
    RawType,
    SeqType,
    Types,
    snake,
)
from .schema import Schema, load_schema
from .tables import TableField, TablePlan, TableType, table_plan

__all__ = [
    "ENUM", "FIXED", "OPEN", "SEQ", "SEQOF", "U8", "U16", "VIEW",
    "EnumValues", "Field", "GenError", "Kind", "ObjectClass", "ObjectSet", "ObjectValue", "RawType", "SeqType",
    "Types", "snake",
    "Schema", "load_schema",
    "TableField", "TablePlan", "TableType", "table_plan",
]
