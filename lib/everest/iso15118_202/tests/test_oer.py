# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Golden-vector and differential tests: C codec vs. pycrate vs. asn1tools.

Requires the CLIs oer_cli and oer_cli_inplace of the C/C++ tests, found in $OER_BUILD/tests/: OER_BUILD is
lib/everest/iso15118_202 in the EVerest build directory. Number of random cases per module: OER_EXAMPLES
(default 2000).
"""

import json
import os
import random
import subprocess
import sys

import pytest
from hypothesis import HealthCheck, given, settings, strategies as st

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, 'codegen', 'src'))
sys.path.insert(0, os.path.join(HERE, 'oracle'))
sys.path.insert(0, os.path.join(HERE, 'vectors'))

from oer202_codegen import ir  # noqa: E402
from oer202_codegen.cli import load_modules  # noqa: E402
import oracle  # noqa: E402
from values import VECTORS, load_hex  # noqa: E402

EXAMPLES = int(os.environ.get('OER_EXAMPLES', '2000'))
MODULES = {m.name: m for m in load_modules(os.path.join(ROOT, 'codegen', 'bounds.yaml'))}
CLI_NAME = {'ESDPExtensions': 'esdp', 'ENPExtensions': 'enp'}
LIST_KEY = {'ESDPExtensions': 'esdpExtensionsList', 'ENPExtensions': 'enpExtensionsList'}


class Cli:
    def __init__(self, path):
        self.p = subprocess.Popen([path], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)

    def run(self, module, data):
        self.p.stdin.write(f'{CLI_NAME[module]} {data.hex()}\n')
        self.p.stdin.flush()
        rc, present, oversized, reenc, dump = self.p.stdout.readline().rstrip('\n').split(' ', 4)
        return int(rc), int(present), int(oversized), (None if reenc == '-' else bytes.fromhex(reenc)), json.loads(dump)


def _start_cli(name):
    build = os.environ.get('OER_BUILD')
    if not build:
        pytest.skip('OER_BUILD not set (lib/everest/iso15118_202 in the EVerest build directory)')
    path = os.path.join(build, 'tests', name)
    if not os.path.exists(path):
        pytest.skip(f'{path} not built')
    return Cli(path)


@pytest.fixture(scope='session', params=['oer_cli', 'oer_cli_inplace'])
def cli(request):
    """scan + extract (and re-encode), and scan + read in place"""
    c = _start_cli(request.param)
    c.inplace = request.param == 'oer_cli_inplace'
    yield c
    c.p.stdin.close()
    c.p.wait()


#
# Model helpers
#

def ext_entries(mod):
    """(type name, uuid, Field) in slot order"""
    out = []
    for uuid, f in mod.ext202.exts:
        out.append((f.ref, uuid, f))
    return out


def to_pos(mod, f, v):
    """pycrate value -> positional form produced by oer_cli"""
    if f.kind == ir.SEQ:
        fields = mod.seqs[f.ref][0]
        return [to_pos(mod, sf, v[sf.name]) if sf.name in v else None for sf in fields]
    if f.kind == ir.SEQOF:
        return [to_pos(mod, f.elem, e) for e in v]
    if f.kind == ir.ENUM:
        return dict(mod.enums[f.ref])[v]
    if f.kind in (ir.U8, ir.U16):
        return v
    return (v.encode('utf-8') if isinstance(v, str) else v).hex()


def expected_dump(mod, value):
    first = {}
    for e in value[LIST_KEY[mod.name]]:
        first.setdefault(e['extensionID'], e['extensionValue'][1])
    return [to_pos(mod, f, first[uuid]) if uuid in first else None for _t, uuid, f in ext_entries(mod)]


def a1t_full_encode(mod, value):
    """asn1tools cannot do the open type: encode the inner values, then the list with OCTET STRING values"""
    lst = [{'extensionID': e['extensionID'],
            'extensionValue': oracle.a1t_encode(e['extensionValue'][0], e['extensionValue'][1])}
           for e in value[LIST_KEY[mod.name]]]
    return oracle.a1t_encode(mod.name, {LIST_KEY[mod.name]: lst})


#
# Strategies
#

def strategy(mod, f):
    if f.kind == ir.SEQ:
        fields = mod.seqs[f.ref][0]
        req = {sf.name: strategy(mod, sf) for sf in fields if not sf.optional}
        opt = {sf.name: strategy(mod, sf) for sf in fields if sf.optional}
        return st.fixed_dictionaries(req, optional=opt)
    if f.kind == ir.SEQOF:
        return st.lists(strategy(mod, f.elem), min_size=max(f.min_count, 1), max_size=f.max_count)
    if f.kind == ir.ENUM:
        return st.sampled_from([name for name, _v in mod.enums[f.ref]])
    if f.kind == ir.U8:
        return st.integers(f.arg, 255)
    if f.kind == ir.U16:
        return st.integers(f.arg, 65535)
    if f.kind == ir.FIXED:
        return st.binary(min_size=f.arg, max_size=f.arg)
    lo, hi = f.size
    hi = lo if hi == lo else min(lo + 40, 200)
    if f.utf8:
        return st.text(st.characters(blacklist_categories=('Cs',)), min_size=lo, max_size=hi)
    return st.binary(min_size=lo, max_size=hi)


def message_strategy(mod):
    entries = ext_entries(mod)

    @st.composite
    def msg(draw):
        chosen = draw(st.lists(st.sampled_from(range(len(entries))), min_size=1, max_size=len(entries), unique=True))
        lst = []
        for i in sorted(chosen):  # ExtensionSet order = canonical order of the C encoder
            tname, uuid, f = entries[i]
            lst.append({'extensionID': uuid, 'extensionValue': (tname, draw(strategy(mod, f)))})
        return {LIST_KEY[mod.name]: lst}
    return msg()


#
# Golden vectors
#

@pytest.mark.parametrize('name', sorted(VECTORS))
def test_golden_vs_oracles(name):
    module, value = VECTORS[name]
    data = load_hex(os.path.join(HERE, 'vectors', name + '.hex'))
    assert oracle.pyc_encode(module, module, value).hex() == data.hex()
    assert oracle.pyc_decode(module, module, data) == value
    assert a1t_full_encode(MODULES[module], value).hex() == data.hex()


@pytest.mark.parametrize('name', sorted(VECTORS))
def test_golden_vs_c(cli, name):
    module, value = VECTORS[name]
    data = load_hex(os.path.join(HERE, 'vectors', name + '.hex'))
    rc, _present, oversized, reenc, dump = cli.run(module, data)
    assert (rc, oversized) == (0, 0)
    assert dump == expected_dump(MODULES[module], value)
    if not cli.inplace:
        assert reenc.hex() == data.hex()


#
# Differential
#

def _differential(cli, module, value):
    mod = MODULES[module]
    data = oracle.pyc_encode(module, module, value)
    assert a1t_full_encode(mod, value) == data, 'oracles disagree'
    rc, _present, oversized, reenc, dump = cli.run(module, data)
    assert (rc, oversized) == (0, 0), data.hex()
    assert dump == expected_dump(mod, value), data.hex()
    if not cli.inplace:
        assert reenc == data, data.hex()  # canonical round trip


@pytest.mark.parametrize('module', sorted(MODULES))
def test_differential(cli, module):
    @settings(max_examples=EXAMPLES, deadline=None, database=None,
              suppress_health_check=[HealthCheck.too_slow, HealthCheck.data_too_large])
    @given(message_strategy(MODULES[module]))
    def run(value):
        _differential(cli, module, value)
    run()


@pytest.mark.parametrize('module', sorted(MODULES))
def test_any_order_unknown_and_duplicate(cli, module):
    """Decoder accepts any order, skips unknown IDs and keeps the first occurrence (V2G202-0043/0047)."""
    mod = MODULES[module]
    rnd = random.Random(1)

    @settings(max_examples=max(EXAMPLES // 4, 50), deadline=None, database=None,
              suppress_health_check=[HealthCheck.too_slow, HealthCheck.data_too_large])
    @given(message_strategy(mod), message_strategy(mod))
    def run(a, b):
        lst = list(a[LIST_KEY[module]])
        rnd.shuffle(lst)
        unknown = {'extensionID': bytes(rnd.getrandbits(8) for _ in range(16)),
                   'extensionValue': lst[0]['extensionValue']}  # any open type content
        merged = {LIST_KEY[module]: lst + [unknown] + b[LIST_KEY[module]]}
        data = oracle.pyc_encode(module, module, merged)
        rc, _p, oversized, _reenc, dump = cli.run(module, data)
        assert (rc, oversized) == (0, 0)
        expected = expected_dump(mod, {LIST_KEY[module]: lst + b[LIST_KEY[module]]})
        assert dump == expected
    run()


def test_extract_vs_inplace_on_mutations():
    """Both step-2 APIs share the scan: they agree on accept/reject for arbitrary inputs, and on every
    value. Oversized extensions (a list longer than its local bound) can't be extracted but are read
    completely in place."""
    a, b = _start_cli('oer_cli'), _start_cli('oer_cli_inplace')
    rnd = random.Random(202)
    seeds = [(VECTORS[n][0], load_hex(os.path.join(HERE, 'vectors', n + '.hex'))) for n in sorted(VECTORS)]
    n_cases = max(EXAMPLES * 10, 2000)
    accepted = 0
    oversized = 0
    for _ in range(n_cases):
        module, seed = rnd.choice(seeds)
        data = bytearray(seed)
        for _m in range(rnd.randint(1, 4)):
            op = rnd.randrange(4)
            pos = rnd.randrange(len(data)) if data else 0
            if op == 0 and data:
                data[pos] ^= 1 << rnd.randrange(8)
            elif op == 1 and data:
                data[pos] = rnd.choice([0x00, 0x01, 0x7F, 0x80, 0x81, 0x82, 0xFF, rnd.randrange(256)])
            elif op == 2:
                del data[pos:pos + rnd.randint(1, 3)]
            else:
                data[pos:pos] = bytes([rnd.randrange(256)])
        rx, px, dx, _r, jx = a.run(module, bytes(data))
        ri, pi, di, _r2, ji = b.run(module, bytes(data))
        assert rx == ri, data.hex()  # one scan decides for both
        if ri == 0:
            assert dx == di and px == pi & ~di, data.hex()  # extracted = scanned minus oversized
            assert [x for i, x in enumerate(jx) if not (di >> i) & 1] == \
                   [x for i, x in enumerate(ji) if not (di >> i) & 1], data.hex()
            accepted += 1
            oversized += di != 0
        else:
            assert px == pi == dx == di == 0, data.hex()  # rejected: nothing reported
    for c in (a, b):
        c.p.stdin.close()
        c.p.wait()
    assert accepted > n_cases // 50, 'mutations should still produce some valid messages'
    print(f'{n_cases} mutations: {accepted} accepted by both, {oversized} of them with oversized extensions')
