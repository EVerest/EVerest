# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""C backend: plain C99 structs, const descriptor tables for the runtime, and the C API.

Decoding validates the input once and then reads values in place through typed accessors (one ref
type per SEQUENCE). Encoding takes the structs, whose lists are {const T* items; uint16_t count}.

Profile ext202: <prefix>_scan validates an extension list, <prefix>_msg_<extension> starts reading
one extension; encoding adds one extension at a time (<prefix>_encode_begin / _<extension> / _end).
Without a profile, each root type gets <prefix>_<type>_decode (validate, then read) and _encode.
"""

from __future__ import annotations

from ..ir import ENUM, FIXED, SEQ, SEQOF, U8, U16, VIEW, Field, TableField, TableType, snake
from ..options import Options
from . import Backend, Module, environment, module_context
from .ext202 import slot_name

KIND_C = {SEQ: "OER_K_SEQ", SEQOF: "OER_K_SEQOF", ENUM: "OER_K_ENUM", U8: "OER_K_U8", U16: "OER_K_U16",
          FIXED: "OER_K_FIXED", VIEW: "OER_K_VIEW"}


class CNames:
    """C names and expressions for one module, used by the C templates and by the C++ backend."""

    def __init__(self, mod: Module):
        self.mod = mod
        self.p = mod.prefix
        self.P = mod.prefix.upper()

    #
    # Types
    #

    def ctype(self, tname: str) -> str:
        return f"{self.p}_{snake(tname)}_t"

    def root_fn(self, tname: str) -> str:
        """prefix of the decode / encode functions of a root type: esdp_message -> esdp_message_decode"""
        return f"{self.p}_{snake(tname)}"

    def decl(self, f: Field) -> str:
        """C type of a struct member holding f; for a leaf also what its in-place accessor returns"""
        if f.kind in (SEQ, ENUM):
            assert f.ref is not None  # names its type
            return self.ctype(f.ref)
        return {U8: "uint8_t", U16: "uint16_t", FIXED: "const uint8_t*", VIEW: "oer_view_t"}[f.kind]

    def items_decl(self, elem: Field) -> str:
        """type of the `items` member of a list of elem: a pointer to the caller's elements"""
        if elem.kind == FIXED:
            return "const uint8_t* const*"
        return f"const {self.decl(elem)}*"

    def enum_const(self, tname: str, ident: str) -> str:
        return f"{self.P}_{snake(tname).upper()}_{snake(ident).upper()}"

    #
    # Descriptor tables
    #

    def field_init(self, tf: TableField) -> str:
        f = tf.field
        pt = None if tf.parent is None else self.ctype(tf.parent)
        if pt is None:
            off, opt = "0u", "0u"
        else:
            off = f"(uint16_t)offsetof({pt}, {f.cname})"
            opt = f"(uint8_t)(offsetof({pt}, has_{f.cname}) + 1u)" if f.optional else "0u"
        arg = f"{tf.type_index}u" if f.kind in (SEQ, SEQOF) else f"{f.arg}u"
        return f"{{{KIND_C[f.kind]}, {opt}, {off}, {arg}}}"

    def type_init(self, tt: TableType) -> str:
        if tt.kind == SEQ:
            assert tt.seq is not None
            fields, ext = self.mod.seqs[tt.seq]
            flags = "OER_F_EXTENSIBLE" if ext else "0u"
            return f"{{OER_K_SEQ, {flags}, {len(fields)}u, {tt.first}u, 0u, 0u}}"
        assert tt.owner is not None and tt.list_field is not None  # set for every SEQOF entry
        pt, f = self.ctype(tt.owner), tt.list_field
        count_off = f"(uint16_t)(offsetof({pt}, {f.cname}.count) - offsetof({pt}, {f.cname}))"
        elem_size = f"(uint16_t)sizeof((({pt}*)0)->{f.cname}.items[0])"
        return f"{{OER_K_SEQOF, {f.min_count}u, {f.max_count}u, {tt.first}u, {count_off}, {elem_size}}}"

    #
    # Reading in place (typed accessors)
    #

    def module_ref(self) -> str:
        """the module's type tables (oer_module_t), as the accessors refer to them"""
        return f"{self.p}_tables.module"

    def ref_type(self, tname: str) -> str:
        return f"{self.p}_{snake(tname)}_ref_t"

    def acc_prefix(self, tname: str) -> str:
        """in-place accessors of tname: gen_item_... for Item"""
        return f"{self.p}_{snake(tname)}"

    def read_expr(self, f: Field, ref: str) -> str:
        """expression reading leaf f from the oer_ref_t variable ref"""
        if f.kind == ENUM:
            assert f.ref is not None  # names its type
            return f"({self.ctype(f.ref)})oer_ref_uint(&{ref})"
        if f.kind == U8:
            return f"(uint8_t)oer_ref_uint(&{ref})"
        if f.kind == U16:
            return f"(uint16_t)oer_ref_uint(&{ref})"
        if f.kind == FIXED:
            return f"{ref}.p"
        return f"oer_ref_view(&{ref})"


class C202Names(CNames):
    """Names of the ISO 15118-202 API around the extension list (profile ext202)."""

    def ext_type(self) -> str:
        return f"{self.p}_extensions_t"

    def ext_bit(self, slot: str) -> str:
        return f"{self.P}_EXT_{slot.upper()}"

    @staticmethod
    def uuid_init(uuid: bytes) -> str:
        return ", ".join(f"0x{b:02X}" for b in uuid)

    def module_ref(self) -> str:
        return f"{self.p}_extension_set.module"

    def acc_prefix(self, tname: str) -> str:
        """in-place accessors of tname: esdp_ipv6_socket_... for IPv6SocketExtension"""
        return f"{self.p}_{slot_name(tname)}"


def names(mod: Module) -> CNames:
    return C202Names(mod) if mod.ext202 is not None else CNames(mod)


class CBackend(Backend):
    name = "c"
    help = "C99 structs + descriptor tables for oer.c (MCU, no heap)"

    def render(self, modules: list[Module], opts: Options) -> dict[str, str]:
        env = environment()
        out: dict[str, str] = {}
        for mod in modules:
            ctx = module_context(mod, "backend c")
            ctx.update(c=names(mod), plan=mod.plan())
            base = f"{mod.prefix}_oer"
            out[base + ".h"] = env.get_template("c/module.h.j2").render(**ctx)
            out[base + ".c"] = env.get_template("c/module.c.j2").render(**ctx)
        return out
