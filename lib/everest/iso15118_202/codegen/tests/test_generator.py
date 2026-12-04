# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Tests for oer202-gen: IR, options, backends, CLI, and that the checked-in output is current."""

from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

import pytest
import yaml

from oer202_codegen import cli, ir, options
from oer202_codegen.backends import get
from oer202_codegen.cli import load_modules
from oer202_codegen.backends.c import names
from oer202_codegen.backends.cpp import CppNames

ROOT = Path(__file__).resolve().parents[2]
MODULES = ROOT / "codegen" / "bounds.yaml"


@pytest.fixture(scope="module")
def modules():
    return load_modules(MODULES)


def render(modules, backend, **opts):
    b = get(backend)
    return b.render(modules, options.resolve(b.name, b.options, opts))


def test_type_annotations():
    """the generator's type annotations hold: mypy --strict, configured in pyproject.toml"""
    mypy = pytest.importorskip("mypy.api", reason="mypy not installed (pip install -e 'codegen[test]')")
    config = ROOT / "codegen" / "pyproject.toml"
    out, err, rc = mypy.run(["--config-file", str(config), "--cache-dir", str(ROOT / "build" / "mypy_cache"),
                             str(ROOT / "codegen" / "src" / "oer202_codegen")])
    assert rc == 0, out + err


#
# IR
#


def test_ir_shape(modules):
    esdp, enp = modules
    assert (esdp.name, len(esdp.ext202.exts), enp.name, len(enp.ext202.exts)) == ("ESDPExtensions", 10, "ENPExtensions", 6)
    assert esdp.ext202.exts[0].uuid.hex().upper() == "3EAE3DCBE9554A1D84C6B4EEF86460F3"
    assert [e.slot for e in esdp.ext202.exts[:2]] == ["charging_interface", "electrical_charging_system"]
    seq_names = list(esdp.seqs)
    assert seq_names.index("ChargingServiceTuple") < seq_names.index("ChargingServiceExtension")  # children first
    plan = esdp.plan()
    assert [tt.kind for tt in plan.types[:2]] == [ir.SEQ, ir.SEQ]
    assert len(plan.roots) == 10


def write_config(tmp_path, bounds):
    cfg = {"modules": {"ESDPExtensions": {"schema": str(ROOT / "schemas" / "ESDPExtensions.asn"),
                                          "prefix": "esdp", "profile": "ext202", "bounds": bounds}}}
    path = tmp_path / "bounds.yaml"
    path.write_text(yaml.safe_dump(cfg))
    return path


def test_ir_bound_errors(tmp_path):
    good = yaml.safe_load(MODULES.read_text())["modules"]["ESDPExtensions"]["bounds"]
    missing = dict(good)
    missing.pop("IPv6SocketTuple.securityProfileList")
    with pytest.raises(ir.GenError, match="missing bound"):
        load_modules(write_config(tmp_path, missing))
    with pytest.raises(ir.GenError, match="unused bounds"):
        load_modules(write_config(tmp_path, {**good, "Nope.list": 3}))


def test_ir_is_generic(modules):
    """the IR holds the whole schema: the class, the object set and the list type with its open type"""
    s = modules[0].schema
    assert s.classes["EXTENSION"].syntax == ("&id", "&Type")
    oset = s.object_sets["ExtensionSet"]
    assert (oset.cls, len(oset.objects)) == ("EXTENSION", 10)
    key, value = s.select(["ESDPExtension"], {}).seqs["ESDPExtension"].fields
    assert (key.kind, key.arg) == (ir.FIXED, 16)
    assert (value.kind, value.ref) == (ir.OPEN, "ExtensionSet")


RELATIONS = """R DEFINITIONS AUTOMATIC TAGS ::= BEGIN
C ::= CLASS {{ &id INTEGER (0..255) UNIQUE, &crit INTEGER (0..1), &Type }} WITH SYNTAX {{ &id &crit &Type }}
S C ::= {{
  {{ 1 0 Inner }} | {{ 2 1 Inner }}
}}
T C ::= {{
  {{ 1 0 Inner }}
}}
Inner ::= SEQUENCE {{ a INTEGER (0..255) }}
Top ::= SEQUENCE {{
  hid    C.&id ({{S}}),
  plain  INTEGER (0..255),
  other  C.&id ({{T}}),
  {member}
}}
END
"""


NAMED = """N DEFINITIONS AUTOMATIC TAGS ::= BEGIN
Port ::= INTEGER (0..65535)
Loop ::= SEQUENCE (SIZE (1..2)) OF Loop
T ::= SEQUENCE {{ {member} }}
END
"""


@pytest.mark.parametrize("member, error", [
    ("p Port", None),
    ("p Port (0..255)", "T.p: a constraint on the reference to Port is not supported"),
    ("x Loop", "recursive type Loop"),
])
def test_named_types(tmp_path, member, error):
    """a reference to a type that is neither SEQUENCE nor ENUMERATED is resolved in place"""
    (tmp_path / "n.asn").write_text(NAMED.format(member=member))
    schema = ir.load_schema(tmp_path / "n.asn", "N")
    if error is None:
        (f,) = schema.select(["T"], {}).seqs["T"].fields
        assert (f.kind, f.arg, f.ref) == (ir.U16, 0, None)
    else:
        with pytest.raises(ir.GenError, match=error):
            schema.select(["T"], {"T.x": 2})


def test_list_of_lists_is_rejected(tmp_path):
    (tmp_path / "l.asn").write_text("L DEFINITIONS AUTOMATIC TAGS ::= BEGIN\n"
                                    "T ::= SEQUENCE { m SEQUENCE (SIZE (1..2)) OF\n"
                                    "  SEQUENCE (SIZE (1..2)) OF INTEGER (0..1) }\n"
                                    "END\n")
    schema = ir.load_schema(tmp_path / "l.asn", "L")
    with pytest.raises(ir.GenError, match="T.m: a list of lists is not supported"):
        schema.select(["T"], {"T.m": 2, "T.m[]": 2})


@pytest.mark.parametrize("member, error", [
    ("v C.&Type ({S}{@.hid})", None),
    ("v C.&crit ({S}{@.hid})", None),  # a value field: only the reference is checked
    ("v C.&Type ({S}{@hid})", r"only a sibling component \{@.name\} is supported, not \{@hid\}"),
    ("v C.&Type ({S}{@..hid})", r"not \{@..hid\}"),
    ("v C.&Type ({S}{@.hid, @.other})", "several components"),
    ("v C.&Type ({S}{@.nope})", r"\{@.nope\} is not another component of Top"),
    ("v C.&Type ({S}{@.v})", r"\{@.v\} is not another component of Top"),
    ("v C.&Type ({S}{@.plain})", r"\{@.plain\} must be a value field of a class, constrained by \(\{S\}\)"),
    ("v C.&Type ({S}{@.other})", r"constrained by \(\{S\}\)"),
    ("v C.&Type ({S})", r"an open type needs a table constraint"),
])
def test_component_references(tmp_path, member, error):
    """X.682 component references: only {@.key}, a sibling constrained by the same object set"""
    (tmp_path / "r.asn").write_text(RELATIONS.format(member=member))
    schema = ir.load_schema(tmp_path / "r.asn", "R")
    if error is None:
        v = schema.select(["Top"], {}).seqs["Top"].fields[-1]
        assert (v.kind, v.ref) == ((ir.OPEN, "S") if "&Type" in member else (ir.U8, None))
    else:
        with pytest.raises(ir.GenError, match=error):
            schema.select(["Top"], {})


#
# Profile ext202
#

MINI_202 = """M DEFINITIONS AUTOMATIC TAGS ::= BEGIN
MExtensions ::= SEQUENCE {{ mExtensionsList SEQUENCE (SIZE (1..MAX)) OF MExtension, ... }}
MExtension ::= SEQUENCE {{
  extensionID EXTENSION.&id ({{ExtensionSet}}),
  extensionValue EXTENSION.&Type ({{ExtensionSet}}{{@.extensionID}}), ... }}
EXTENSION ::= CLASS {{ &id OCTET STRING (SIZE ({size})) UNIQUE, &Type }} WITH SYNTAX {{&id &Type}}
ExtensionSet EXTENSION ::= {{
{objects},
  ...
}}
Flag ::= ENUMERATED {{ off, on }}
{types}
END
"""


def mini_202(tmp_path, n=2, size=16, ids=None, tnames=None):
    """a module with profile ext202 and n extensions (tnames: their type names, default Flag<i>Extension)"""
    ids = ids or [f"{i:032X}" for i in range(len(tnames) if tnames else n)]
    tnames = tnames or [f"Flag{i}Extension" for i in range(len(ids))]
    objects = " |\n".join(f"  {{ '{h}'H {t} }}" for h, t in zip(ids, tnames))
    types = "\n".join(f"{t} ::= SEQUENCE {{ flag Flag, ... }}" for t in tnames)
    (tmp_path / "m.asn").write_text(MINI_202.format(size=size, objects=objects, types=types))
    cfg = {"modules": {"M": {"schema": "m.asn", "prefix": "m", "profile": "ext202"}}}
    (tmp_path / "bounds.yaml").write_text(yaml.safe_dump(cfg))
    return tmp_path / "bounds.yaml"


def test_ext202_finds_the_list(tmp_path):
    (mod,) = load_modules(mini_202(tmp_path, n=3))
    x = mod.ext202
    assert [e.uuid for e in x.exts] == [bytes(15) + bytes([i]) for i in range(3)]
    assert [e.slot for e in x.exts] == ["flag0", "flag1", "flag2"]
    assert list(mod.seqs) == ["Flag0Extension", "Flag1Extension", "Flag2Extension"]  # not the list types


def test_ext202_checks(tmp_path):
    with pytest.raises(ir.GenError, match="more than 16 extensions"):
        load_modules(mini_202(tmp_path, n=17))
    with pytest.raises(ir.GenError, match="SIZE \\(16\\)"):
        load_modules(mini_202(tmp_path, size=8, ids=["00" * 8]))
    with pytest.raises(ir.GenError, match="used twice"):
        load_modules(mini_202(tmp_path, ids=["00" * 16, "00" * 16]))
    (tmp_path / "m.asn").write_text("M DEFINITIONS AUTOMATIC TAGS ::= BEGIN\nT ::= SEQUENCE { a INTEGER (0..7) }\nEND\n")
    with pytest.raises(ir.GenError, match="exactly one extension list"):
        load_modules(tmp_path / "bounds.yaml")


def test_ext202_reserved_slot_names(tmp_path):
    """<prefix>_encode_<slot> must not collide with <prefix>_encode_begin / _present / _end"""
    with pytest.raises(ir.GenError, match="slot name.*end clash"):
        load_modules(mini_202(tmp_path, tnames=["EndExtension"]))


def test_unknown_profile(tmp_path):
    path = mini_202(tmp_path)
    cfg = yaml.safe_load(path.read_text())
    cfg["modules"]["M"]["profile"] = "nope"
    path.write_text(yaml.safe_dump(cfg))
    with pytest.raises(ir.GenError, match="profile 'nope'"):
        load_modules(path)


@pytest.mark.parametrize("change, error", [
    ({"prefix": "e-sdp"}, "`prefix` must be a C identifier"),
    ({"schema": None}, "`schema`"),
    ({"bounds": {"A.b": 256}}, r"bound A.b: 256 is not a number of elements 1..255"),
    ({"bounds": {"A.b": "4"}}, "is not a number of elements"),
    ({"roots": "Flag0Extension"}, "`roots` is a list of type names"),
    ({"reason_as_sequence": "yes"}, "reason_as_sequence is true or false"),
    ({"bogus": 1}, "unknown key.*profile ext202: bogus"),
    ({"profile": None, "roots": ["Flag0Extension"], "bogus": 1}, "unknown key.*bogus"),
])
def test_module_config_checks(tmp_path, change, error):
    path = mini_202(tmp_path)
    cfg = yaml.safe_load(path.read_text())
    cfg["modules"]["M"].update(change)
    path.write_text(yaml.safe_dump(cfg))
    with pytest.raises(ir.GenError, match=error):
        load_modules(path)


def test_roots_without_profile(tmp_path):
    path = mini_202(tmp_path)
    cfg = yaml.safe_load(path.read_text())
    m = cfg["modules"]["M"]

    def load(**changes):
        m.update(changes)
        path.write_text(yaml.safe_dump(cfg))
        return load_modules(path)

    (mod,) = load(profile=None, roots=["Flag1Extension", "Flag0Extension"])
    assert mod.ext202 is None
    assert [f.ref for f in mod.roots] == ["Flag1Extension", "Flag0Extension"]
    assert list(mod.seqs) == ["Flag1Extension", "Flag0Extension"]  # only what the roots reach
    del m["profile"]
    with pytest.raises(ir.GenError, match="needs `roots`"):
        load(roots=[])
    with pytest.raises(ir.GenError, match="root Flag must be a SEQUENCE"):
        load(roots=["Flag"])
    with pytest.raises(ir.GenError, match="`roots` is not used with profile ext202"):
        load(profile="ext202", roots=["Flag0Extension"])


#
# Options
#


def test_option_validation():
    c = get("c")
    assert options.resolve("c", c.options, {}) == {"api": ("extract",), "modules": None}
    assert options.resolve("c", c.options, {"api": ["inplace", "extract"]})["api"] == ("extract", "inplace")
    assert options.resolve("c", c.options, {"api": "inplace,extract"})["api"] == ("extract", "inplace")
    assert options.resolve("c", c.options, {"modules": "esdp"})["modules"] == ("esdp",)
    with pytest.raises(ir.GenError, match="unknown option"):
        options.resolve("c", c.options, {"apy": "inplace"})
    for bad in ("both", "", ["extract", "extract"], []):
        with pytest.raises(ir.GenError, match="distinct values"):
            options.resolve("c", c.options, {"api": bad})
    assert options.parse_assignments(["api=extract,inplace", "namespace=a::b"]) == \
        {"api": "extract,inplace", "namespace": "a::b"}
    with pytest.raises(ir.GenError, match="key=value"):
        options.parse_assignments(["api"])
    with pytest.raises(ir.GenError, match="unknown backend"):
        get("rust")


def test_cpp_namespace_option(modules):
    out = render(modules, "cpp", namespace="acme::v2g")
    assert "namespace acme::v2g::esdp {" in out["esdp_oer.hpp"]
    assert "::iso15118_202::oer::Result decode(" in out["esdp_oer.hpp"]  # the runtime stays in iso15118_202
    assert "\noer::Result decode(" in render(modules, "cpp")["esdp_oer.hpp"]
    with pytest.raises(ir.GenError, match="namespace"):
        render(modules, "cpp", namespace="1bad")


#
# C backend
#


def test_c_api_variants(modules):
    ex, ip, both = (render(modules, "c", api=a) for a in (["extract"], ["inplace"], ["extract", "inplace"]))
    for out in (ex, ip, both):
        assert "oer_result_t esdp_scan(" in out["esdp_oer.h"]  # step 1 always
    assert "esdp_extract_tls12_info" in ex["esdp_oer.h"] and "esdp_msg_charging_interface" not in ex["esdp_oer.h"]
    assert "esdp_msg_charging_interface" in ip["esdp_oer.h"] and "esdp_extract_" not in ip["esdp_oer.h"]
    assert "esdp_extract_tls12_info" in both["esdp_oer.h"] and "esdp_msg_charging_interface" in both["esdp_oer.h"]


PROGRAM = {
    "extract": r"""
    esdp_charging_interface_extension_t ci;
    if (esdp_extract_charging_interface(&m, &ci) != OER_OK) return 1;
    return ci.charging_interface == 13 ? 0 : 1;
""",
    "inplace": r"""
    esdp_charging_interface_extension_ref_t ci = esdp_msg_charging_interface(&m);
    return esdp_charging_interface_charging_interface(&ci) == 13 ? 0 : 1;
""",
}


@pytest.mark.skipif(shutil.which("gcc") is None, reason="needs gcc")
@pytest.mark.parametrize("api", ["extract", "inplace"])
def test_c_each_api_builds_and_runs(modules, tmp_path, api):
    """Each step-2 API alone compiles warning-free against the runtime and decodes a message."""
    for name, text in render(modules, "c", api=[api]).items():
        (tmp_path / name).write_text(text)
    (tmp_path / "main.c").write_text("""#include <string.h>
#include "esdp_oer.h"
int main(void) {
    esdp_charging_interface_extension_t value;
    esdp_encoder_t enc;
    esdp_msg_t m;
    uint8_t buf[64];
    size_t n = 0;
    memset(&value, 0, sizeof(value));
    value.charging_interface = ESDP_CHARGING_INTERFACE_IEC_62196_3_FF;
    (void)esdp_encode_begin(&enc, buf, sizeof(buf));
    (void)esdp_encode_charging_interface(&enc, &value);
    if (esdp_encode_end(&enc, &n) != OER_OK) return 1;
    if (esdp_scan(buf, n, &m) != OER_OK) return 1;
""" + PROGRAM[api] + "}\n")
    sources = [str(ROOT / "src" / "oer.c"), str(ROOT / "src" / "ext202.c"), str(tmp_path / "esdp_oer.c"),
               str(tmp_path / "main.c")]
    cmd = ["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror", f"-I{tmp_path}", f"-I{ROOT / 'src'}"]
    subprocess.run(cmd + sources + ["-o", str(tmp_path / "prog")], check=True)
    subprocess.run([str(tmp_path / "prog")], check=True)


def test_bound_macro_names(tmp_path):
    """<PREFIX>_<component without List>_MAX_COUNT; the owner is added when two lists share a name"""
    (tmp_path / "b.asn").write_text("B DEFINITIONS AUTOMATIC TAGS ::= BEGIN\n"
                                    "A ::= SEQUENCE { items SEQUENCE (SIZE (1..2)) OF INTEGER (0..1),\n"
                                    "                 flagsList SEQUENCE (SIZE (1..2)) OF INTEGER (0..1) }\n"
                                    "C ::= SEQUENCE { itemsList SEQUENCE (SIZE (1..2)) OF INTEGER (0..1) }\n"
                                    "END\n")
    cfg = {"modules": {"B": {"schema": "b.asn", "prefix": "b", "roots": ["A", "C"],
                             "bounds": {"A.items": 2, "A.flagsList": 2, "C.itemsList": 2}}}}
    (tmp_path / "m.yaml").write_text(yaml.safe_dump(cfg))
    (mod,) = load_modules(tmp_path / "m.yaml")
    c = names(mod)
    assert sorted(c.macro(f) for _owner, f in mod.lists()) == [
        "B_A_ITEMS_MAX_COUNT", "B_C_ITEMS_MAX_COUNT", "B_FLAGS_MAX_COUNT"]


#
# C++ backend
#


def test_cpp_names(modules):
    n = CppNames(names(modules[0]), "iso15118_202")
    assert n.type("IPv6SocketTuple") == "Ipv6SocketTuple"
    assert n.type("HLCProtocol") == "HlcProtocol"
    assert n.enumerator("iec-62196-3-ff") == "iec_62196_3_ff"
    assert n.ident("delete") == "delete_" and n.ident("model") == "model"


def test_cpp_builds_on_a_c_target(modules):
    out = render(modules, "cpp")
    assert set(out) == {"esdp_oer.hpp", "esdp_oer.cpp", "enp_oer.hpp", "enp_oer.cpp"}  # no C part of its own
    assert "#ifndef ESDP_OER_EXTRACT" in out["esdp_oer.cpp"]  # stops unless the C target has api: extract
    assert "#define ESDP_OER_EXTRACT" in render(modules, "c", api=["extract"])["esdp_oer.h"]
    assert "ESDP_OER_EXTRACT" not in render(modules, "c", api=["inplace"])["esdp_oer.h"]
    assert "std::optional<std::string> firmware_version{};" in out["esdp_oer.hpp"]


#
# CLI
#


def test_cli_check_and_adhoc(tmp_path, monkeypatch, capsys):
    monkeypatch.chdir(ROOT)
    cli.main(["--check"])  # up to date: returns normally
    with pytest.raises(SystemExit, match="--config and --out"):
        cli.main(["--backend", "c"])
    with pytest.raises(SystemExit, match="unknown target"):
        cli.main(["--target", "rust"])
    cli.main(["--backend", "c", "--config", str(MODULES), "--out", str(tmp_path), "-o", "api=inplace"])
    assert "esdp_msg_charging_interface" in (tmp_path / "esdp_oer.h").read_text()
    with pytest.raises(SystemExit) as e:
        cli.main(["--backend", "c", "--config", str(MODULES), "--out", str(tmp_path), "-o", "api=extract", "--check"])
    assert e.value.code == 1  # the files in tmp_path are api=inplace
    capsys.readouterr()


#
# Modules option
#


def test_modules_option(tmp_path):
    def files(backend, opts):
        return {p.name for p in cli.render(cli.Target("t", backend, tmp_path, MODULES, opts))}

    assert files("c", {"modules": ["esdp"]}) == {"esdp_oer.h", "esdp_oer.c"}
    assert files("c", {"modules": "enp"}) == {"enp_oer.h", "enp_oer.c"}
    assert files("c", {}) == {"esdp_oer.h", "esdp_oer.c", "enp_oer.h", "enp_oer.c"}
    assert files("cpp", {"modules": ["enp"]}) == {"enp_oer.hpp", "enp_oer.cpp"}
    with pytest.raises(ir.GenError, match="unknown module"):
        files("c", {"modules": ["esdp", "elp"]})


def test_switched_off_module_files_are_removed(tmp_path, capsys):
    base = ["--backend", "c", "--config", str(MODULES), "--out", str(tmp_path)]
    cli.main(base)  # both modules
    (tmp_path / "notes.txt").write_text("not generated: never touched\n")
    with pytest.raises(SystemExit) as e:
        cli.main(base + ["-o", "modules=esdp", "--check"])
    assert e.value.code == 1 and f"stale: {tmp_path / 'enp_oer.c'}" in capsys.readouterr().out
    cli.main(base + ["-o", "modules=esdp"])
    assert not (tmp_path / "enp_oer.c").exists() and not (tmp_path / "enp_oer.h").exists()
    assert (tmp_path / "esdp_oer.c").exists() and (tmp_path / "notes.txt").exists()
    cli.main(base + ["-o", "modules=esdp", "--check"])  # nothing stale any more


def test_include_out_and_shared_directories(tmp_path, capsys):
    """Headers go to include_out; targets sharing it only remove their own backend's stale files."""
    src, inc = tmp_path / "src", tmp_path / "include"
    targets = tmp_path / "targets.yaml"
    targets.write_text(yaml.safe_dump({"config": str(MODULES), "targets": {
        "c": {"backend": "c", "out": "src", "include_out": "include"},
        "cpp": {"backend": "cpp", "out": "src", "include_out": "include"}}}))
    cli.main(["--targets", str(targets)])
    assert {p.name for p in inc.iterdir()} == {"esdp_oer.h", "enp_oer.h", "esdp_oer.hpp", "enp_oer.hpp"}
    assert {p.name for p in src.iterdir()} == {"esdp_oer.c", "enp_oer.c", "esdp_oer.cpp", "enp_oer.cpp"}
    capsys.readouterr()
    cli.main(["--targets", str(targets), "--target", "cpp", "--check"])  # the c files are not stale for cpp
    (inc / "old_oer.h").write_text((inc / "esdp_oer.h").read_text())  # a header c no longer renders
    cli.main(["--targets", str(targets), "--target", "cpp", "--check"])  # not cpp's: left alone
    with pytest.raises(SystemExit):
        cli.main(["--targets", str(targets), "--target", "c", "--check"])
    assert f"stale: {inc / 'old_oer.h'}" in capsys.readouterr().out
