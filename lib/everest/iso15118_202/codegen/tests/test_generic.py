# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""The generic path of oer202-gen (a module without profile): generate C and C++ for a non-202 schema,
compile both with the runtime (ASan / UBSan), and compare with asn1tools in a round trip.

asn1tools encodes random values; the generated code must decode each one and encode it to the same
octets again (Canonical OER has one encoding per value), lists of any length included. Truncated
input, trailing octets and a list longer than its SIZE constraint must be rejected.
"""

from __future__ import annotations

import random
import shutil
import subprocess
from pathlib import Path
from typing import Optional

import asn1tools
import pytest

from oer202_codegen import options
from oer202_codegen.backends import get
from oer202_codegen.cli import load_modules

ROOT = Path(__file__).resolve().parents[2]
INCLUDE = ROOT / "include" / "everest" / "iso15118_202"  # the public C++ headers (oer.hpp)
HERE = Path(__file__).resolve().parent / "generic"
CONFIG = HERE / "modules.yaml"
CASES = 300

OK, TRUNCATED, INVALID, SPACE, VALUE = 0, 1, 2, 3, 4
KINDS = ["red", "green", "blue"]
CFLAGS = ["-std=c99", "-Wall", "-Wextra", "-Wconversion", "-Wpedantic", "-Werror"]
CXXFLAGS = ["-std=c++17", "-Wall", "-Wextra", "-Wconversion", "-Wpedantic", "-Werror"]
SANITIZE = ["-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]


class Driver:
    def __init__(self, path: Path):
        self.p = subprocess.Popen([str(path)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)

    def run(self, root: str, data: bytes = b"") -> tuple:
        self.p.stdin.write(f"{root} {data.hex()}\n")
        self.p.stdin.flush()
        rc, out = self.p.stdout.readline().split()
        return int(rc), (None if out == "-" else bytes.fromhex(out))

    def close(self):
        self.p.stdin.close()
        self.p.wait()


def _compile(cmd: list):
    r = subprocess.run(cmd, capture_output=True, text=True)
    assert r.returncode == 0, f"{' '.join(cmd)}\n{r.stderr}"


@pytest.fixture(scope="module")
def build(tmp_path_factory):
    cc, cxx = shutil.which("cc"), shutil.which("c++")
    if cc is None or cxx is None:
        pytest.skip("no C / C++ compiler")
    out = tmp_path_factory.mktemp("generic")
    modules = load_modules(CONFIG)
    for b in (get("c"), get("cpp")):  # the C++ part builds on the C part
        for name, text in b.render(modules, options.resolve(b.name, b.options, {})).items():
            (out / name).write_text(text)
    inc = ["-I", str(out), "-I", str(INCLUDE), "-I", str(ROOT / "src")]
    c_srcs = [ROOT / "src" / "oer.c", out / "gen_oer.c"]
    _compile([cc, *CFLAGS, *SANITIZE, *inc, *map(str, c_srcs), str(HERE / "driver.c"), "-o", str(out / "driver_c")])
    objs = []
    for src in c_srcs:
        objs.append(str(out / (src.stem + ".o")))
        _compile([cc, *CFLAGS, *SANITIZE, *inc, "-c", str(src), "-o", objs[-1]])
    _compile([cxx, *CXXFLAGS, *SANITIZE, *inc, str(out / "gen_oer.cpp"), str(HERE / "driver.cpp"), *objs,
              "-o", str(out / "driver_cpp")])
    return out


@pytest.fixture(scope="module", params=["driver_c", "driver_cpp"])
def driver(request, build):
    d = Driver(build / request.param)
    yield d
    d.close()


@pytest.fixture(scope="module")
def spec():
    return asn1tools.compile_files(str(HERE / "Generic.asn"), "oer")


#
# Random values
#


def _text(rng: random.Random, lo: int, hi: int) -> str:
    alphabet = "abcXYZ019 äöü€\U0001F600"
    return "".join(rng.choice(alphabet) for _ in range(rng.randint(lo, hi)))


def _item(rng: random.Random) -> dict:
    v = {"tag": rng.randbytes(rng.randint(0, 16))}
    if rng.random() < 0.5:
        v["flags"] = [rng.choice(KINDS) for _ in range(rng.randint(1, 4))]
    if rng.random() < 0.5:
        v["inner"] = {"a": rng.randint(0, 255), "b": rng.choice(KINDS)}
    return v


def message(rng: random.Random, n_items: Optional[int] = None) -> dict:
    v = {
        "id": rng.choice([0, 65535, rng.randint(0, 65535)]),
        "kind": rng.choice(KINDS),
        "digest": rng.randbytes(8),
        "items": [_item(rng) for _ in range(rng.randint(0, 4) if n_items is None else n_items)],
        "level": rng.choice([1, 200, rng.randint(1, 200)]),
    }
    if rng.random() < 0.5:
        v["name"] = _text(rng, 1, 32)
    return v


def status(rng: random.Random) -> dict:
    v = {"code": rng.randint(0, 10), "text": _text(rng, 0, rng.choice([5, 200])), "port": rng.randint(0, 65535)}
    if rng.random() < 0.5:
        v["ports"] = [rng.randint(0, 65535) for _ in range(rng.randint(1, 3))]
    if rng.random() < 0.5:
        v["label"] = _text(rng, 1, 8)
    return v


def cases(spec) -> list:
    rng = random.Random(202)
    out = [("m", spec.encode("Message", message(rng))) for _ in range(CASES)]
    out += [("s", spec.encode("Status", status(rng))) for _ in range(CASES // 3)]
    return out


#
# Tests
#


def test_round_trip(driver, spec):
    for root, data in cases(spec):
        assert driver.run(root, data) == (OK, data), f"{root} {data.hex()}"


def test_truncated_and_trailing_input(driver, spec):
    for root, data in cases(spec)[:40]:
        for n in range(len(data)):
            rc, _ = driver.run(root, data[:n])
            assert rc != OK, f"{root} prefix {n} of {data.hex()} was accepted"
        rc, _ = driver.run(root, data + b"\x00")
        assert rc != OK, f"{root} {data.hex()} with a trailing octet was accepted"


def test_long_lists(driver, spec):
    """a list of any length round-trips"""
    data = spec.encode("Message", message(random.Random(1), n_items=300))
    assert driver.run("m", data) == (OK, data)


def test_list_longer_than_its_size_constraint(driver, spec):
    """Status.ports is SIZE (1..3); asn1tools encodes 4 when it doesn't check constraints"""
    data = spec.encode("Status", {"code": 0, "text": "", "port": 1, "ports": [1, 2, 3, 4]})
    assert driver.run("s", data) == (INVALID, None)


def test_cpp_encode_rejects_a_list_over_its_size(build):
    d = Driver(build / "driver_cpp")
    try:
        assert d.run("x") == (VALUE, None)
    finally:
        d.close()
