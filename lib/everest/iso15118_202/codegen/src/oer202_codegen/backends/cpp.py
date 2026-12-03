# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""C++ backend: C++17 value types (std::string, std::vector, std::optional, enum class).

The C++ types are real values, not views. encode()/decode() convert to and from the C structs of
the C backend and let the runtime do the encoding, so C and C++ share one codec and produce the
same bytes. Only the C++ files are rendered: they build on the output of a C target whose `api`
includes extract (the generated .cpp stops with #error otherwise), so a program linking both has
one copy of the C code. decode() extracts and encode() adds one extension at a time, so only one
extension's C struct exists at any moment.
"""

from __future__ import annotations

import re

from ..ir import ENUM, FIXED, SEQ, SEQOF, U8, U16, VIEW, Field, GenError, snake
from ..options import Option, Options
from . import Backend, Module, environment, module_context
from .c import CNames, names

CPP_KEYWORDS = frozenset("""
    alignas alignof and and_eq asm auto bitand bitor bool break case catch char char8_t char16_t char32_t class
    compl concept const consteval constexpr constinit const_cast continue co_await co_return co_yield decltype
    default delete do double dynamic_cast else enum explicit export extern false float for friend goto if inline
    int long mutable namespace new noexcept not not_eq nullptr operator or or_eq private protected public register
    reinterpret_cast requires return short signed sizeof static static_assert static_cast struct switch template
    this thread_local throw true try typedef typeid typename union unsigned using virtual void volatile wchar_t
    while xor xor_eq
""".split())


RUNTIME_NS = "iso15118_202"  # oer.hpp: iso15118_202::oer::Result, ...


class CppNames:
    """C++ names, types and conversion statements for one module, used by the C++ templates."""

    def __init__(self, c: CNames, ns: str):
        self.c = c  # the C names of the same module
        # the runtime's namespace (oer.hpp), as the generated code inside `ns` spells it
        self.oer = "oer" if ns == RUNTIME_NS or ns.startswith(RUNTIME_NS + "::") else f"::{RUNTIME_NS}::oer"

    @staticmethod
    def ident(name: str) -> str:
        return name + "_" if name in CPP_KEYWORDS else name

    @staticmethod
    def type(tname: str) -> str:
        """ASN.1 type name -> CamelCase (IPv6SocketTuple -> Ipv6SocketTuple, HLCProtocol -> HlcProtocol)"""
        return "".join(part.capitalize() for part in snake(tname).split("_"))

    def enumerator(self, ident: str) -> str:
        return self.ident(snake(ident))

    def member(self, f: Field) -> str:
        assert f.cname is not None  # only SEQUENCE components are members
        return self.ident(f.cname)

    #
    # Value types
    #

    def value_type(self, f: Field) -> str:
        if f.kind in (SEQ, ENUM):
            assert f.ref is not None  # names its type
            return self.type(f.ref)
        if f.kind == SEQOF:
            assert f.elem is not None  # never a list itself (resolve.py rejects lists of lists)
            return f"std::vector<{self.value_type(f.elem)}>"
        if f.kind == FIXED:
            return f"std::array<std::uint8_t, {f.arg}>"
        if f.kind == VIEW:
            return "std::string" if f.utf8 else "std::vector<std::uint8_t>"
        return {U8: "std::uint8_t", U16: "std::uint16_t"}[f.kind]

    def uses_array(self) -> bool:
        """a fixed-size octet string (std::array) anywhere in the module"""
        mod = self.c.mod
        fields = [f for st in mod.seqs.values() for f in st.fields] + list(mod.roots)
        return any(f.kind == FIXED or (f.elem is not None and f.elem.kind == FIXED) for f in fields)

    def member_decl(self, f: Field) -> str:
        """Every member gets {}: zero values by default, and Type{first, second} with fewer values than
        members compiles without -Wmissing-field-initializers."""
        t = self.value_type(f)
        if f.optional:
            t = f"std::optional<{t}>"
        return f"{t} {self.member(f)}{{}};"

    def member_note(self, f: Field) -> str:
        if f.kind == SEQOF:
            return f" // at most {f.max_count} ({self.c.macro(f)})"
        return ""

    #
    # C struct -> value
    #

    def from_wire(self, f: Field, src: str) -> str:
        """expression converting the C value `src` of leaf/SEQUENCE f"""
        if f.kind == ENUM:
            assert f.ref is not None  # names its type
            return f"static_cast<{self.type(f.ref)}>({src})"
        if f.kind in (U8, U16):
            return src
        if f.kind == FIXED:
            return f"{self.oer}::detail::to_array<{f.arg}>({src})"
        if f.kind == VIEW:
            return f"{self.oer}::detail::{'to_string' if f.utf8 else 'to_bytes'}({src})"
        return f"from_wire({src})"

    def read_lines(self, f: Field, dst: str, src: str) -> list[str]:
        """statements filling the value `dst` from the C value `src`"""
        if f.kind == SEQOF:
            assert f.elem is not None
            return [f"{dst}.reserve({src}.count);",
                    f"for (std::size_t i = 0; i < {src}.count; ++i) {{",
                    f"    {dst}.push_back({self.from_wire(f.elem, src + '.items[i]')});",
                    "}"]
        return [f"{dst} = {self.from_wire(f, src)};"]

    #
    # Value -> C struct (strings and byte arrays are referenced, not copied)
    #

    def write_lines(self, f: Field, val: str, dst: str) -> list[str]:
        """statements filling the C value `dst` from the value `val`; `return false` if not encodable"""
        fail = ["    return false;", "}"]
        if f.kind == SEQOF:
            assert f.elem is not None
            body = ["    " + line for line in self.write_lines(f.elem, f"{val}[i]", f"{dst}.items[i]")]
            return [f"if ({val}.size() > {self.c.macro(f)}) {{", *fail,
                    f"{dst}.count = static_cast<std::uint8_t>({val}.size());",
                    f"for (std::size_t i = 0; i < {val}.size(); ++i) {{", *body, "}"]
        if f.kind == ENUM:
            return [f"{dst} = static_cast<{self.c.decl(f)}>({val});"]
        if f.kind in (U8, U16):
            return [f"{dst} = {val};"]
        if f.kind == FIXED:
            return [f"{dst} = {val}.data();"]
        if f.kind == VIEW:
            return [f"if (!{self.oer}::detail::to_view({val}, {dst})) {{", *fail]
        return [f"if (!to_wire({val}, {dst})) {{", *fail]


class CppBackend(Backend):
    name = "cpp"
    help = "C++17 value types (std::string, std::vector, std::optional) on top of a C target with api: extract"
    options = (
        Option("namespace", "outer C++ namespace; the module prefix is nested inside it", "iso15118_202"),
    )

    def render(self, modules: list[Module], opts: Options) -> dict[str, str]:
        ns = opts["namespace"]
        if not re.fullmatch(r"[A-Za-z_]\w*(::[A-Za-z_]\w*)*", ns):
            raise GenError(f"backend cpp: namespace={ns!r} is not a C++ namespace name")
        out: dict[str, str] = {}
        env = environment()
        for mod in modules:
            c = names(mod)
            ctx = module_context(mod, f"backend cpp, namespace={ns}")
            ctx.update(c=c, n=CppNames(c, ns), ns=ns)
            base = f"{mod.prefix}_oer"
            out[base + ".hpp"] = env.get_template("cpp/module.hpp.j2").render(**ctx)
            out[base + ".cpp"] = env.get_template("cpp/module.cpp.j2").render(**ctx)
        return out
