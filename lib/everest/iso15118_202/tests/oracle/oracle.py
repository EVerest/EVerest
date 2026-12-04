# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Reference OER codecs for ISO 15118-202, built from the unmodified ISO schema files.

Two independent implementations are provided:

* pycrate  - compiles the full schema including the EXTENSION information object
             class, so it encodes complete ESDPExtensions/ENPExtensions values.
* asn1tools - cannot compile the open type, so the two class fields are mapped
             in memory to OCTET STRING (SIZE (16)) / OCTET STRING, which is
             wire-identical in OER. Used to cross-check the extension contents.

Neither touches the files on disk (ISO licence: original format only).
"""

import os
import re
import sys
import tempfile
from functools import lru_cache

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SCHEMAS = [os.path.join(ROOT, 'schemas', f) for f in ('ESDPExtensions.asn', 'ENPExtensions.asn')]


def _read(path):
    with open(path) as f:
        return f.read()


@lru_cache(maxsize=None)
def pycrate_modules():
    from pycrate_asn1c.asnproc import compile_text, generate_modules, PycrateGenerator
    # pycrate does not accept whitespace between "EXTENSION." and "&id" (X.681 does)
    text = '\n'.join(re.sub(r'\.\s+&', '.&', _read(p)) for p in SCHEMAS)
    compile_text(text)
    out_dir = tempfile.mkdtemp(prefix='pyc202_')
    generate_modules(PycrateGenerator, os.path.join(out_dir, 'iso15118_202_pyc.py'))
    sys.path.insert(0, out_dir)
    import iso15118_202_pyc
    return iso15118_202_pyc


@lru_cache(maxsize=None)
def asn1tools_spec():
    import asn1tools
    text = ''
    for p in SCHEMAS:
        t = _read(p)
        t = re.sub(r'EXTENSION\.\s*&id\s*\(\{ExtensionSet\}\)', 'OCTET STRING (SIZE (16))', t)
        t = re.sub(r'EXTENSION\.\s*&Type\s*\(\{ExtensionSet\}\{@\.extensionID\}\)', 'OCTET STRING', t)
        # asn1tools 0.169.0 bug: it encodes UTF8String (SIZE (n)) without a length determinant. X.696
        # omits the length only for fixed-size known-multiplier character strings; UTF8String is not
        # one, so it is always length-prefixed (pycrate and the C codec do this). Relaxing the
        # constraint makes asn1tools emit the correct encoding.
        t = re.sub(r'UTF8String\s*\(SIZE\s*\(\d+\)\)', 'UTF8String (SIZE (1..MAX))', t)
        text += t + '\n'
    return asn1tools.compile_string(text, 'oer')


def _pyc_type(module, type_name):
    mods = pycrate_modules()
    return getattr(getattr(mods, module), type_name.replace('-', '_'))


def pyc_encode(module, type_name, value):
    t = _pyc_type(module, type_name)
    t.set_val(value)
    return t.to_oer()


def pyc_decode(module, type_name, data):
    t = _pyc_type(module, type_name)
    t.from_oer(data)
    return t.get_val()


def a1t_encode(type_name, value):
    return asn1tools_spec().encode(type_name, value)
