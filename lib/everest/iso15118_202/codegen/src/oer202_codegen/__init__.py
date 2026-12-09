# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Code generator for the ISO 15118-202 ESDP/ENP Canonical-OER codec.

The unmodified ISO ASN.1 schemas are read once into an intermediate representation
(:mod:`oer202_codegen.ir`); backends (:mod:`oer202_codegen.backends`) render it with Jinja templates.
"""

__version__ = "0.1.0"
