# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""oer202-gen: render code for one or more targets.

  oer202-gen                                   every target in codegen/targets.yaml
  oer202-gen --target cpp                      only the named target(s)
  oer202-gen --check                           compare with the files on disk instead of writing
  oer202-gen --config codegen/bounds.yaml --backend c --out build/gen --option api=extract,inplace
  oer202-gen --config codegen/bounds.yaml --backend c --out build/gen -o modules=esdp   (only ESDP)
  oer202-gen --config codegen/bounds.yaml --backend c --out build/src --include-out build/include
  oer202-gen --list-options                    backends and their options

A target = backend + output directory + options; with `include_out` the headers go to a directory of
their own. The module configuration (bounds.yaml) lists the
ASN.1 modules and how each is generated (ModuleConfig). Paths in targets.yaml and bounds.yaml are
relative to the file they are written in. Generated files a target no longer produces (e.g. of a
module switched off with `modules`) are removed from its output directory; --check reports them.
"""

from __future__ import annotations

import argparse
import os
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Optional, Union

import yaml

from . import __version__, ir, options
from .backends import GENERATED_MARK, Module, backends, get, prepare

#: a list's element count is a uint8_t in the C structs and in oer_type_t
MAX_BOUND = 255


#
# Module configuration (bounds.yaml)
#


@dataclass(frozen=True)
class ModuleConfig:
    """One entry of the module configuration, checked when it is read: `schema` and `prefix` are
    required, `bounds`, `roots` and `profile` optional. Further keys belong to the profile, which
    checks them itself (profile_options)."""

    name: str  # ASN.1 module name: the entry's key, e.g. ESDPExtensions
    schema: Path  # the .asn file (written relative to the configuration file)
    prefix: str  # C prefix, e.g. esdp
    bounds: dict[str, int]  # "Owner.component" -> local bound of that list (1..MAX_BOUND)
    roots: Optional[list[str]]  # without profile: the types that get decode / encode
    profile: Optional[str]  # e.g. ext202: the protocol layer around the types (backends/)
    profile_options: dict[str, Any]  # all other keys, checked by the profile


def _module_config(name: str, entry: Any, base: Path) -> ModuleConfig:
    """the checked entry `name` of a configuration file in directory base"""
    if not isinstance(entry, dict):
        raise ir.GenError(f"{name}: a module entry is a mapping (schema, prefix, ...)")
    entry = dict(entry)
    schema, prefix = entry.pop("schema", None), entry.pop("prefix", None)
    if not isinstance(schema, str):
        raise ir.GenError(f"{name}: `schema` (path of the .asn file) is missing")
    if not isinstance(prefix, str) or not re.fullmatch(r"[A-Za-z_]\w*", prefix):
        raise ir.GenError(f"{name}: `prefix` must be a C identifier, got {prefix!r}")

    bounds = entry.pop("bounds", None) or {}
    if not isinstance(bounds, dict):
        raise ir.GenError(f"{name}: `bounds` is a mapping Owner.component -> bound")
    for key, bound in bounds.items():
        if not isinstance(bound, int) or isinstance(bound, bool) or not 1 <= bound <= MAX_BOUND:
            raise ir.GenError(f"{name}: bound {key}: {bound!r} is not a number of elements 1..{MAX_BOUND}")

    roots = entry.pop("roots", None)
    if roots is not None and not (isinstance(roots, list) and all(isinstance(r, str) for r in roots)):
        raise ir.GenError(f"{name}: `roots` is a list of type names")
    profile = entry.pop("profile", None)
    if profile is not None and not isinstance(profile, str):
        raise ir.GenError(f"{name}: `profile` is a name, got {profile!r}")
    return ModuleConfig(name, (base / schema).resolve(), prefix, {str(k): v for k, v in bounds.items()}, roots,
                        profile, entry)


def load_module_config(path: Union[str, Path]) -> list[ModuleConfig]:
    """The entries of a module configuration file (bounds.yaml), in file order."""
    path = Path(path)
    cfg = yaml.safe_load(path.read_text())
    if not isinstance(cfg, dict) or not isinstance(cfg.get("modules"), dict):
        raise ir.GenError(f"{path}: needs a mapping `modules`")
    return [_module_config(name, entry, path.parent) for name, entry in cfg["modules"].items()]


def load_modules(path: Union[str, Path]) -> list[Module]:
    """One Module per entry of the module configuration: its schema read and prepared for rendering."""
    return [prepare(ir.load_schema(c.schema, c.name), c) for c in load_module_config(path)]


#
# Targets (targets.yaml)
#

TARGET_KEYS = {"backend", "out", "include_out", "options"}
HEADER_SUFFIXES = (".h", ".hpp")


@dataclass
class Target:
    name: str
    backend: str
    out: Path
    config: Path  # module configuration (bounds.yaml)
    options: dict[str, Any] = field(default_factory=dict)  # as written in the targets file
    include_out: Optional[Path] = None  # where the headers go; None: next to the sources in `out`

    def dirs(self) -> list[Path]:
        """the directories this target writes to"""
        return [self.out] if self.include_out is None else [self.out, self.include_out]

    def path(self, name: str) -> Path:
        """where the rendered file `name` goes"""
        if self.include_out is not None and name.endswith(HEADER_SUFFIXES):
            return self.include_out / name
        return self.out / name


def _rel(config_file: Path, p: str) -> Path:
    """a path written in config_file, relative to that file"""
    return Path(os.path.normpath(config_file.parent / p))


def load_targets(path: Union[str, Path]) -> dict[str, Target]:
    """{name: Target} from a targets file."""
    path = Path(path)
    if not path.is_file():
        raise ir.GenError(f"{path}: targets file not found (run from lib/everest/iso15118_202, or pass --targets)")
    cfg = yaml.safe_load(path.read_text()) or {}
    if "config" not in cfg or not cfg.get("targets"):
        raise ir.GenError(f"{path}: needs 'config' (the module configuration) and 'targets'")
    config = _rel(path, cfg["config"])
    targets = {}
    for name, t in cfg["targets"].items():
        unknown = set(t) - TARGET_KEYS
        if unknown or "backend" not in t or "out" not in t:
            raise ir.GenError(f"{path}: target {name} needs 'backend' and 'out' (unknown keys: {sorted(unknown)})")
        include_out = _rel(path, t["include_out"]) if "include_out" in t else None
        targets[name] = Target(name, t["backend"], _rel(path, t["out"]), config, dict(t.get("options") or {}),
                               include_out)
    return targets


def render(target: Target, modules: Optional[list[Module]] = None) -> dict[Path, str]:
    """{output path: text} for one target; options are validated first."""
    backend = get(target.backend)
    opts = options.resolve(backend.name, backend.options, target.options)
    if modules is None:
        modules = load_modules(target.config)
    modules = options.apply_common(modules, opts)
    return {target.path(name): text for name, text in backend.render(modules, opts).items()}


def stale_files(target: Target, rendered: dict[Path, str]) -> list[Path]:
    """Files in the target's output directories that oer202-gen wrote earlier but no longer renders,
    e.g. those of a module that was switched off. Only files generated by the target's backend count,
    so targets can share a directory (e.g. one include directory) with each other and with
    hand-written files."""
    mark = re.compile(re.escape(f"{GENERATED_MARK} (backend {target.backend}") + "[,)]")  # not cpp for c
    stale = []
    for d in target.dirs():
        if not d.is_dir():
            continue
        for path in sorted(d.iterdir()):
            if path.is_file() and path not in rendered:
                with open(path, errors="replace") as f:
                    if mark.search(f.read(400)):
                        stale.append(path)
    return stale


def _print_options() -> None:
    for b in backends().values():
        print(f"{b.name}: {b.help}")
        for o in options.COMMON + b.options:
            print(f"    {o.describe()}")


def _write(files: dict[Path, str], stale: list[Path], check: bool) -> bool:
    """Writes changed files and removes stale ones (or only reports them with --check).
    True if anything differed."""
    drift = False
    for path, text in sorted(files.items()):
        old = path.read_text() if path.is_file() else None
        if old == text:
            continue
        drift = True
        if check:
            print(f"differs: {path}" if old is not None else f"missing: {path}")
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text)
            print(f"wrote {path}")
    for path in stale:
        drift = True
        if check:
            print(f"stale: {path}")
        else:
            path.unlink()
            print(f"removed {path}")
    return drift


def main(argv: Optional[list[str]] = None) -> None:
    ap = argparse.ArgumentParser(prog="oer202-gen", description=__doc__.splitlines()[0],
                                 epilog=__doc__.split("\n", 2)[2], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--version", action="version", version=f"%(prog)s {__version__}")
    ap.add_argument("--targets", default="codegen/targets.yaml", help="targets file (default: %(default)s)")
    ap.add_argument("--target", action="append", default=[], metavar="NAME", help="render only this target")
    ap.add_argument("--backend", help="ad-hoc target: backend name (with --config and --out)")
    ap.add_argument("--config", help="ad-hoc target: module configuration (bounds.yaml)")
    ap.add_argument("--out", help="ad-hoc target: output directory")
    ap.add_argument("--include-out", help="ad-hoc target: output directory of the headers (default: --out)")
    ap.add_argument("-o", "--option", action="append", default=[], metavar="KEY=VALUE", help="ad-hoc target option")
    ap.add_argument("--check", action="store_true", help="don't write; exit 1 if any file would change")
    ap.add_argument("--list-options", action="store_true", help="list backends and their options")
    args = ap.parse_args(argv)

    try:
        if args.list_options:
            _print_options()
            return
        if args.backend:
            if not args.config or not args.out:
                raise ir.GenError("--backend needs --config and --out")
            targets = [Target("ad-hoc", args.backend, Path(args.out), Path(args.config),
                              options.parse_assignments(args.option),
                              Path(args.include_out) if args.include_out else None)]
        else:
            if args.option or args.config or args.out or args.include_out:
                raise ir.GenError("--option, --config, --out and --include-out are for ad-hoc targets (--backend)")
            all_targets = load_targets(args.targets)
            unknown = [t for t in args.target if t not in all_targets]
            if unknown:
                raise ir.GenError(f"unknown target(s) {', '.join(unknown)} (available: {', '.join(all_targets)})")
            targets = [all_targets[t] for t in (args.target or all_targets)]

        cache: dict[Path, list[Module]] = {}  # module configuration -> its modules, loaded once
        files: dict[Path, str] = {}
        for t in targets:
            key = t.config.resolve()
            if key not in cache:
                cache[key] = load_modules(t.config)
            files.update(render(t, cache[key]))
        stale = sorted({p for t in targets for p in stale_files(t, files)})
        drift = _write(files, stale, args.check)
    except ir.GenError as e:
        sys.exit(f"oer202-gen: {e}")
    if args.check and drift:
        sys.exit(1)
