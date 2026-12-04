# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""One ASN.1 module as read from its file.

A Schema keeps the type assignments as asn1tools parsed them (raw dicts, unmodified schema) plus
the classes and object sets read from the text (asn1text.py). Nothing is resolved yet:
Schema.select(roots, bounds) resolves what some root types reach (resolve.py). How a module is
generated (C prefix, list bounds, profile) is not part of the schema: that is the module
configuration, read by the command line (cli.py).
"""

from __future__ import annotations

import hashlib
from dataclasses import dataclass
from pathlib import Path
from typing import Mapping, Union

import asn1tools

from . import asn1text
from .model import GenError, ObjectClass, ObjectSet, RawType, Types
from .resolve import Resolver


@dataclass(eq=False)
class Schema:
    """Every assignment of one ASN.1 module."""

    name: str  # ASN.1 module name, e.g. ESDPExtensions
    path: Path  # the .asn file
    sha256: str  # of the schema file
    types: dict[str, RawType]  # type name -> definition, as asn1tools parsed it
    classes: dict[str, ObjectClass]
    object_sets: dict[str, ObjectSet]

    def kind_of(self, tname: str) -> str:
        """the ASN.1 type of an assignment (SEQUENCE, ENUMERATED, ...)"""
        if tname not in self.types:
            raise GenError(f"{self.name}: unknown type {tname}")
        ty: str = self.types[tname]["type"]
        return ty

    def select(self, roots: list[str], bounds: Mapping[str, int]) -> Types:
        """Resolves the types reachable from the root type names, depth-first in the given order.
        Every list reached needs a local bound, bounds["Owner.component"]; bounds of lists not
        reached are an error too."""
        r = Resolver(self, bounds)
        for tname in roots:
            r.ref_field(tname)
        unused = set(bounds) - r.used_bounds
        if unused:
            raise GenError(f"{self.name}: unused bounds {sorted(unused)}")
        return Types(r.enums, r.seqs)


def load_schema(path: Union[str, Path], name: str) -> Schema:
    """The ASN.1 module `name` of the schema file at path."""
    path = Path(path)
    raw = path.read_bytes()
    spec = asn1tools.parse_files([str(path)])
    if name not in spec:
        raise GenError(f"{path}: no ASN.1 module {name} (found: {', '.join(spec)})")
    plain = asn1text.strip_comments(raw.decode("utf-8"))
    classes = asn1text.classes(plain)
    types = {k: v for k, v in spec[name]["types"].items() if v is not None}
    return Schema(name, path, hashlib.sha256(raw).hexdigest(), types, classes, asn1text.object_sets(plain, classes))
