# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""The plan of the descriptor tables of oer.c (oer_field_t[], oer_type_t[]), independent of
the target language: which entries exist, in which order, and how they refer to each other.

  fields[]  one entry per SEQUENCE component (a SEQUENCE's components are contiguous) and one per
            list element
  types[]   one entry per SEQUENCE type, and one per SEQUENCE OF component (its bound and element
            layout belong to the owning struct)

Types are numbered depth-first from the roots. The backends render each entry; the struct offsets
come from the target language (offsetof), so the plan only names the parent of each field.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Optional, TypeVar

from .model import OPEN, SEQ, SEQOF, Field, GenError, Kind, Types


@dataclass(eq=False)
class TableField:
    """One oer_field_t entry."""

    field: Field
    parent: Optional[str]  # owning SEQUENCE; None for a root or a list element (offset 0)
    type_index: Optional[int]  # SEQ / SEQOF: index into TablePlan.types
    comment: str


@dataclass(eq=False)
class TableType:
    """One oer_type_t entry: a SEQUENCE, or a SEQUENCE OF field of an owning SEQUENCE."""

    kind: Kind  # SEQ or SEQOF
    first: int  # SEQ: index of its first field; SEQOF: index of the element field
    comment: str
    seq: Optional[str] = None  # SEQ: type name
    owner: Optional[str] = None  # SEQOF: owning SEQUENCE
    list_field: Optional[Field] = None  # SEQOF: the list field in the owner


@dataclass(eq=False)
class TablePlan:
    fields: list[TableField]
    types: list[TableType]
    roots: list[TableField]  # one per root field, in the given order


T = TypeVar("T")


def _filled(slots: list[Optional[T]]) -> list[T]:
    """the reserved slots, all filled by now"""
    out = [x for x in slots if x is not None]
    assert len(out) == len(slots)
    return out


def table_plan(types: Types, roots: list[Field]) -> TablePlan:
    """Order and cross-references of the descriptor tables. roots are Fields (SEQ / ENUM) that are
    decoded and encoded on their own, each from its own struct (offset 0)."""
    # slots are reserved before they are filled: a SEQUENCE's fields stay contiguous although its
    # components add further entries while they are planned
    fields: list[Optional[TableField]] = []
    tables: list[Optional[TableType]] = []
    seq_idx: dict[str, int] = {}  # SEQUENCE name -> its index in tables

    def entry(f: Field, parent: Optional[str], comment: str) -> TableField:
        if f.kind == OPEN:
            raise GenError(f"{comment}: open types have no descriptor table entry")
        ti: Optional[int] = None
        if f.kind == SEQ:
            assert f.ref is not None  # a SEQ field names its type
            ti = seq_type(f.ref)
        elif f.kind == SEQOF:
            assert parent is not None  # a list is a SEQUENCE component (resolve.py rejects lists of lists)
            ti = seqof_type(f, parent)
        return TableField(f, parent, ti, comment)

    def seq_type(tname: str) -> int:
        if tname in seq_idx:
            return seq_idx[tname]
        sfields, _ext = types.seqs[tname]
        idx = len(tables)
        seq_idx[tname] = idx
        tables.append(None)
        first = len(fields)
        fields.extend([None] * len(sfields))
        for k, f in enumerate(sfields):
            fields[first + k] = entry(f, tname, f"{tname}.{f.name}")
        tables[idx] = TableType(SEQ, first, tname, seq=tname)
        return idx

    def seqof_type(f: Field, owner: str) -> int:
        assert f.elem is not None and f.bound_key is not None  # set for every SEQOF field
        idx = len(tables)
        tables.append(None)
        efirst = len(fields)
        fields.append(None)
        fields[efirst] = entry(f.elem, None, f"{f.bound_key} element")
        tables[idx] = TableType(SEQOF, efirst, f.bound_key, owner=owner, list_field=f)
        return idx

    root_entries = [entry(f, None, "") for f in roots]
    return TablePlan(_filled(fields), _filled(tables), root_entries)
