# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Generation-time options.

Every backend declares the options it understands; values come from targets.yaml or from
``--option key=value`` on the command line and are validated here before anything is rendered.

Options that apply to every backend belong in COMMON and are applied before a backend sees the
modules (today only `modules`, which picks the modules to render). Encoder or decoder only is not a
generator option but a compile-time switch of the runtime (OER_ENABLE_ENCODE / OER_ENABLE_DECODE).
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import TYPE_CHECKING, Any, Union

from .ir import GenError

if TYPE_CHECKING:
    from .backends import Module

OptionValue = Union[str, tuple[str, ...], None]
"""a validated value: str, or for a list option a tuple of str, or None meaning all"""

Options = dict[str, Any]
"""option name -> validated value (OptionValue; a backend knows the shape of its own options)"""


@dataclass(frozen=True)
class Option:
    name: str
    help: str
    default: OptionValue
    choices: tuple[str, ...] = ()  # empty: any string
    multiple: bool = False  # a list of choices: YAML list, or "a,b" on the command line

    def describe(self) -> str:
        values = "|".join(self.choices) if self.choices else "<string>"
        if self.multiple:
            default = "all" if self.default is None else ",".join(self.default)  # a tuple here
            return f"{self.name}=list of {values} (default {default}): {self.help}"
        return f"{self.name}={values} (default {self.default}): {self.help}"

    def check(self, backend_name: str, value: Any) -> OptionValue:
        """the validated value: str, or for a list option a tuple of str (in the order of `choices` if there
        are any), or None meaning all"""
        if not self.multiple:
            text = str(value)
            if self.choices and text not in self.choices:
                raise GenError(f"backend {backend_name}: {self.name}={text} is not one of {', '.join(self.choices)}")
            return text
        if value is None:
            return None
        items = value.split(",") if isinstance(value, str) else list(value)
        items = [str(v).strip() for v in items if str(v).strip()]
        bad = [v for v in items if self.choices and v not in self.choices]
        if bad or not items or len(set(items)) != len(items):
            of = f" of {', '.join(self.choices)}" if self.choices else ""
            raise GenError(f"backend {backend_name}: {self.name} needs one or more distinct values{of}, got {value!r}")
        return tuple(c for c in self.choices if c in items) if self.choices else tuple(items)


#: options every backend accepts; apply_common() applies them to the IR before a backend sees it
COMMON: tuple[Option, ...] = (
    Option("modules", "modules to generate, by their prefix in modules.yaml (e.g. esdp, enp)", None, multiple=True),
)


def apply_common(modules: list[Module], opts: Options) -> list[Module]:
    """The modules the backend renders, after the COMMON options."""
    wanted = opts.get("modules")
    if wanted is None:
        return list(modules)
    known = [m.prefix for m in modules]
    unknown = [w for w in wanted if w not in known]
    if unknown:
        raise GenError(f"modules: unknown module(s) {', '.join(unknown)} (available: {', '.join(known)})")
    return [m for m in modules if m.prefix in wanted]


def resolve(backend_name: str, declared: tuple[Option, ...], given: dict[str, Any]) -> Options:
    """Validates `given` against the declared options and fills in the defaults."""
    known = {o.name: o for o in COMMON + declared}
    unknown = sorted(set(given) - set(known))
    if unknown:
        valid = ", ".join(sorted(known)) or "none"
        raise GenError(f"backend {backend_name}: unknown option(s) {', '.join(unknown)} (valid: {valid})")
    return {name: opt.check(backend_name, given.get(name, opt.default)) for name, opt in known.items()}


def parse_assignments(items: list[str]) -> dict[str, str]:
    """['namespace=acme::v2g', ...] from the command line -> {'namespace': 'acme::v2g'}"""
    out = {}
    for item in items:
        key, sep, value = item.partition("=")
        if not sep or not key:
            raise GenError(f"--option expects key=value, got {item!r}")
        out[key.strip()] = value.strip()
    return out
