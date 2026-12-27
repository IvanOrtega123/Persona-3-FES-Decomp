#!/usr/bin/env python3
"""Converts upstream decompiled game units to host C++ (docs/native-game-code.md, "Converter design").

Input: a local clone of Megami-Decomps/p3fes-decomp (USA, CC0) and the units to convert. Output, under
--out (SRC/game/port/upstream):

  include/...        the upstream headers the units include, with every pointer that lives in guest
                     memory turned into gptr<T> and every function pointer into gfn<Sig>
  src/<unit>.cpp     each unit, compiled as C++ inside namespace p3g::game: same code, plus the
                     casts C++ needs, guest data for its globals, thunks for the functions it calls
                     that are not converted, layout checks and the adapters that bind its functions
  ported.cpp         the table of converted functions (upstream USA entry, name, adapter)
  report.json        what was converted, excluded and why

The tool works from clang's AST of each unit, compiled for the PS2's target (mipsel), so every edit is
placed by source position, and from clang's record layouts, which become static_asserts.

usage: port_units.py --upstream <p3fes-decomp> --out <dir> --data-symbols <usa list source> UNIT...
       (UNIT is a path under src/, such as Kernel/Kwln/kwlnRoot.c)
"""
from __future__ import annotations

import argparse
import collections
import json
import re
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / 'scripts'))
from eur_data_map import load_usa_data_symbols  # noqa: E402

CLANG = r'C:\Program Files\LLVM\bin\clang.exe'
CLANG_ARGS = ['-target', 'mipsel-none-elf', '-fsyntax-only', '-w', '-Wno-error=implicit-function-declaration',
              '-Wno-error=implicit-int', '-Wno-error=int-conversion', '-Wno-error=incompatible-pointer-types',
              '-Wno-error=incompatible-function-pointer-types', '-Wno-error=return-mismatch']

CXX_KEYWORDS = {
    'alignas', 'alignof', 'and', 'and_eq', 'asm', 'bitand', 'bitor', 'catch', 'char8_t', 'char16_t', 'char32_t',
    'class', 'compl', 'concept', 'consteval', 'constexpr', 'constinit', 'const_cast', 'co_await', 'co_return',
    'co_yield', 'decltype', 'delete', 'dynamic_cast', 'explicit', 'export', 'friend', 'mutable', 'namespace', 'new',
    'noexcept', 'not', 'not_eq', 'nullptr', 'operator', 'or', 'or_eq', 'private', 'protected', 'public',
    'reinterpret_cast', 'requires', 'static_assert', 'static_cast', 'template', 'this', 'thread_local', 'throw',
    'try', 'typeid', 'typename', 'using', 'virtual', 'xor', 'xor_eq',
}

# C library functions the converted code calls on the host (their arguments are host pointers).
HOST_LIBC = {
    'memcpy', 'memset', 'memmove', 'memcmp', 'strcpy', 'strncpy', 'strcat', 'strncat', 'strcmp', 'strncmp',
    'strlen', 'strchr', 'strrchr', 'strstr', 'sprintf', 'snprintf', 'vsprintf', 'abs', 'labs', 'atoi',
    'toupper', 'tolower', 'isdigit', 'isalpha', 'isspace',
}
# The math functions (sinf, sqrtf, ...) are not here: the game's own libm runs as guest code, so
# its results stay the PS2's.


# =============================================================================================
# C type strings (clang's qualType) -> type trees -> C++ text with guest pointers.

TOKEN = re.compile(r'\s*(\.\.\.|[A-Za-z_][A-Za-z0-9_]*|\d+[A-Za-z]*|0x[0-9A-Fa-f]+|[*()\[\],:<>&]|\S)')


@dataclass
class Named:
    spec: str          # specifiers as written, qualifiers included ("const struct Foo")
    def __repr__(self): return f'N({self.spec})'


@dataclass
class Pointer:
    to: object
    quals: str = ''


@dataclass
class Array:
    of: object
    n: str


@dataclass
class Function:
    ret: object
    params: list
    variadic: bool


class TypeParser:
    def __init__(self, text: str):
        # clang prints unnamed records as "struct (unnamed struct at file:l:c)"; keep them opaque.
        text = re.sub(r'\((?:unnamed|anonymous)[^()]*\)', lambda m: '@' + str(abs(hash(m.group(0))) % 10**8), text)
        text = re.sub(r'\b_N(?:onnull|ullable|ull_unspecified)\b', '', text)
        self.toks = [t for t in TOKEN.findall(text) if t]
        self.i = 0

    def peek(self, k=0):
        j = self.i + k
        return self.toks[j] if j < len(self.toks) else None

    def take(self):
        t = self.toks[self.i]
        self.i += 1
        return t

    def parse(self):
        t = self.type()
        if self.peek() is not None:
            raise ValueError(f'trailing tokens {self.toks[self.i:]}')
        return t

    def type(self):
        spec = []
        while self.peek() is not None and self.peek() not in ('*', '(', ')', '[', ']', ',', '...'):
            tok = self.take()
            if tok == '@':
                spec[-1] += ' ' + '@' + self.take()
                continue
            spec.append(tok)
        base = Named(' '.join(spec))
        decl = self.declarator()
        return decl(base)

    def declarator(self):
        ptrs = []
        while self.peek() == '*':
            self.take()
            q = []
            while self.peek() in ('const', 'volatile', 'restrict', '__restrict'):
                q.append(self.take())
            ptrs.append(' '.join(q))
        inner = None
        if self.peek() == '(' and self.peek(1) in ('*', '(', '['):
            self.take()
            inner = self.declarator()
            assert self.take() == ')'
        suffixes = []
        while self.peek() in ('[', '('):
            if self.take() == '[':
                n = []
                while self.peek() != ']':
                    n.append(self.take())
                self.take()
                suffixes.append(('a', ''.join(n)))
            else:
                params, variadic = [], False
                while self.peek() != ')':
                    if self.peek() == '...':
                        self.take()
                        variadic = True
                    else:
                        params.append(self.type())
                    if self.peek() == ',':
                        self.take()
                self.take()
                if len(params) == 1 and isinstance(params[0], Named) and params[0].spec == 'void':
                    params = []
                suffixes.append(('f', params, variadic))

        def apply(base):
            t = base
            for q in ptrs:
                t = Pointer(t, q)
            for s in reversed(suffixes):
                t = Array(t, s[1]) if s[0] == 'a' else Function(t, s[1], s[2])
            return inner(t) if inner else t
        return apply


def parse_type(text: str):
    return TypeParser(text).parse()


def canon_type(t, types) -> str:
    """A type with its typedefs resolved, to tell two declarations of one function apart
    (`u32 f(s32)` and `u32 f(int)` are the same)."""
    t = types.resolve(t)
    if isinstance(t, Named):
        sp = ' '.join(w for w in t.spec.split() if w not in ('const', 'volatile', 'signed'))
        return {'': 'int', 'unsigned': 'unsigned int', 'long int': 'long'}.get(sp, sp)
    if isinstance(t, Pointer):
        return canon_type(t.to, types) + '*'
    if isinstance(t, Array):
        return canon_type(t.of, types) + '*'
    if isinstance(t, Function):
        return canon_type(t.ret, types) + '(' + ','.join(canon_type(p, types) for p in t.params) + \
            (',...' if t.variadic else '') + ')'
    return repr(t)


class Types:
    """C++ rendering of C types, with the typedefs of the unit known (a typedef can name a
    function type or a pointer)."""

    def __init__(self):
        self.typedefs: dict[str, object] = {}

    def resolve(self, t):
        seen = 0
        while isinstance(t, Named) and seen < 20:
            name = t.spec.replace('const ', '').replace('volatile ', '').strip()
            if name in self.typedefs:
                t = self.typedefs[name]
                seen += 1
            else:
                break
        return t

    def is_function(self, t) -> bool:
        return isinstance(self.resolve(t), Function)

    def needs_rewrite(self, t, mem: bool) -> bool:
        if isinstance(t, Named):
            return False
        if isinstance(t, Pointer):
            if self.is_function(t.to):
                return True
            return mem or self.needs_rewrite(t.to, True)
        if isinstance(t, Array):
            return self.needs_rewrite(t.of, mem)
        if isinstance(t, Function):
            return self.needs_rewrite(t.ret, False) or any(self.needs_rewrite(p, False) for p in t.params)
        return False

    def contains_pointer(self, t) -> bool:
        t2 = self.resolve(t)
        if isinstance(t2, Pointer):
            return True
        if isinstance(t2, Array):
            return self.contains_pointer(t2.of)
        return False

    def is_const(self, t) -> bool:
        while isinstance(t, Array):
            t = t.of
        if isinstance(t, Pointer):
            return 'const' in t.quals.split()
        if isinstance(t, Named):
            return 'const' in t.spec.split()
        return False

    def sig(self, f: Function) -> str:
        ps = [self.render(p, False) for p in f.params]
        if f.variadic:
            ps.append('...')
        return f'{self.render(f.ret, False)}({", ".join(ps)})'

    def render(self, t, mem: bool) -> str:
        """A type-id."""
        if isinstance(t, Named):
            return t.spec
        if isinstance(t, Pointer):
            q = (t.quals + ' ') if t.quals else ''
            r = self.resolve(t.to)
            if isinstance(r, Function):
                inner = self.sig(r) if not isinstance(t.to, Named) else t.to.spec
                return f'{q}::p3g::gfn<{inner}>'
            pointee = self.render(t.to, True)
            if mem:
                return f'{q}::p3g::gptr<{pointee}>'
            if isinstance(t.to, (Array, Function)):
                return f'::p3g::ptr<{pointee}>' + (' ' + t.quals if t.quals else '')
            return f'{pointee}*' + (' ' + t.quals if t.quals else '')
        if isinstance(t, Array):
            return f'::p3g::arr<{self.render(t.of, mem)}, {t.n or 0}>'
        if isinstance(t, Function):
            return self.sig(t)
        raise TypeError(t)

    def declaration(self, t, name: str, mem: bool) -> str:
        dims = ''
        while isinstance(t, Array):
            dims += f'[{t.n}]'
            t = t.of
        return f'{self.render(t, mem)} {name}{dims}'.strip()


# =============================================================================================
# The AST.

@dataclass
class Loc:
    file: str | None
    offset: int | None
    toklen: int
    macro: bool
    spelling: 'Loc | None' = None


class LocTracker:
    """clang's JSON omits a location's file when it equals the previous printed location's; this
    replays them in output order."""

    def __init__(self):
        self.file = None

    def _plain(self, d):
        if 'file' in d:
            self.file = d['file']
        return self.file

    def resolve(self, d) -> Loc:
        if not d:
            return Loc(None, None, 0, False)
        if 'spellingLoc' in d or 'expansionLoc' in d:
            sp = d.get('spellingLoc', {})
            ex = d.get('expansionLoc', {})
            fs = self._plain(sp) if sp else None
            fe = self._plain(ex) if ex else None
            # A macro argument is spelled inside the invocation, after the expansion point: it can be
            # edited at its spelling. Text from a macro body cannot.
            if sp and ex and fs == fe and 'offset' in sp and 'offset' in ex and sp['offset'] >= ex['offset'] \
                    and not sp.get('isMacroArgExpansion') is False:
                return Loc(fs, sp['offset'], sp.get('tokLen', 0), False)
            spl = Loc(fs, sp.get('offset'), sp.get('tokLen', 0), False) if sp and 'offset' in sp else None
            return Loc(fe, ex.get('offset'), ex.get('tokLen', 0), True, spl)
        f = self._plain(d)
        return Loc(f, d.get('offset'), d.get('tokLen', 0), False)


@dataclass
class Node:
    raw: dict
    kind: str
    loc: Loc
    begin: Loc
    end: Loc
    parent: 'Node | None'
    depth: int
    children: list = field(default_factory=list)

    @property
    def name(self):
        return self.raw.get('name')

    @property
    def qual(self):
        return self.raw.get('type', {}).get('qualType', '')

    def span(self):
        b, e = self.begin, self.end
        if (b.macro or e.macro) and self.kind in ('FieldDecl', 'TypedefDecl') and b.spelling and e.spelling \
                and b.spelling.file == e.spelling.file and b.spelling.offset <= e.spelling.offset:
            # A declaration written inside a macro body: edited where it is spelled (every
            # expansion declares the same thing).
            return b.spelling.file, b.spelling.offset, e.spelling.offset + e.spelling.toklen
        if self.kind == 'VarDecl' and not b.macro and e.macro and e.offset is not None and b.offset is not None \
                and b.file == e.file and e.offset >= b.offset:
            # `T* p = NULL;`: the initializer ends in a macro, used where it is written.
            return b.file, b.offset, e.offset + e.toklen
        if b.macro or e.macro or b.offset is None or e.offset is None:
            return None
        if self.begin.file != self.end.file:
            return None
        return self.begin.file, self.begin.offset, self.end.offset + self.end.toklen


def build_tree(raw) -> Node:
    tr = LocTracker()

    def go(d, parent, depth):
        loc = tr.resolve(d.get('loc'))
        r = d.get('range') or {}
        b = tr.resolve(r.get('begin'))
        e = tr.resolve(r.get('end'))
        n = Node(d, d.get('kind', ''), loc, b, e, parent, depth)
        for c in d.get('inner', []) or []:
            n.children.append(go(c, n, depth + 1))
        return n
    return go(raw, None, 0)


def walk(n: Node):
    yield n
    for c in n.children:
        yield from walk(c)


# =============================================================================================
# Edits.

@dataclass
class Edit:
    start: int
    end: int
    text: str
    order: int  # tie-break at equal start: lower applies first (when applying from the end)


class FileEdits:
    def __init__(self):
        self.edits: list[Edit] = []
        self.keys: set = set()

    def add(self, start, end, text, order=0):
        k = (start, end, text, order)
        if k not in self.keys:
            self.keys.add(k)
            self.edits.append(Edit(start, end, text, order))

    def apply(self, src: str) -> str:
        reps = [e for e in self.edits if e.end > e.start]
        # An edit inside a replaced span is dropped (the replacement rewrote that text whole).
        def inside(e):
            return any(r is not e and r.start <= e.start and e.end <= r.end and
                       (r.end - r.start) > (e.end - e.start) and not (e.end == e.start and e.start in (r.start, r.end))
                       for r in reps)
        es = [e for e in self.edits if not inside(e)]
        # From the end; at one position, the replacement first, then insertions by order.
        es.sort(key=lambda e: (e.start, 1 if e.end > e.start else 0, -e.order), reverse=True)
        es.sort(key=lambda e: e.start, reverse=True)
        out = src
        for e in sorted(es, key=lambda e: (-e.start, 0 if e.end > e.start else 1, e.order)):
            out = out[:e.start] + e.text + out[e.end:]
        return out


# =============================================================================================

class Converter:
    def __init__(self, up: Path, out: Path, usa_data: dict[str, int]):
        self.up = up
        self.out = out
        self.usa_data = usa_data
        self.edits: dict[str, FileEdits] = collections.defaultdict(FileEdits)
        self.report = collections.defaultdict(list)
        self.ported: dict[str, dict] = {}      # function name -> info, across units
        self.called: dict[str, dict] = {}      # functions referenced, across units
        self.unit_files: dict[str, set] = {}   # unit -> files of the unit (the .c and textual .c includes)
        self.layouts: dict[str, list] = {}     # unit -> layout check lines
        self.unit_data: dict[str, dict] = {}
        self.all_files: set[str] = set()
        self.call_sites: dict[str, list] = {}
        self.fn_values: set[str] = set()
        self.defined: set[str] = set()
        self.strings: set = set()
        self.used_fn: set[int] = set()
        self.keep_natural: set[str] = set()
        self.defined_names: set[str] = set()  # functions with a body in the unit being converted
        self.unit_declared: dict[str, set] = {}  # unit -> functions its translation unit declares
        self.addr_taken: set = set()
        self.escaping: set = set()
        self.frame_fns: set = set()
        self.enclosing_fn_of = lambda c: None
        self.frame_needed: set = set()  # functions with locals on the guest stack
        self.asm_helpers: set = set()
        self.region_guest: dict[str, str] = {}  # functions the target region keeps as guest code
        self.called_here: dict[str, dict] = {}  # unit -> callee name -> the declaration it sees
        self.cur_unit = ''
        self.const_defined: set = set()
        self.const_defined_all: set = set()  # every requested unit's, found before converting
        self.block_fn_decls: dict[str, list] = {}  # unit -> block-scope function declarations
        self.addressless: set = set()  # AST ids of globals with no known guest address
        self.exe_data: set | None = None  # USA data addresses the executable's data map places
        self.align_candidates: dict = {}
        self.unit_callees: dict[str, set] = {}
        self.used_data: set[int] = set()
        self.aligned: list = []

    # ---------------------------------------------------------------------------------------
    def rel(self, f: str | None) -> str | None:
        if f is None:
            return None
        p = Path(f)
        if not p.is_absolute():
            p = (self.up / p)
        try:
            return p.resolve().relative_to(self.up.resolve()).as_posix()
        except ValueError:
            return None  # a host/system header: not converted

    def src_text(self, rel: str) -> str:
        return (self.up / rel).read_bytes().decode('latin-1')

    def clang_ast(self, unit: str):
        self.std = []
        args = [CLANG, *CLANG_ARGS, '-Xclang', '-ast-dump=json', '-Iinclude', '-Isrc', f'src/{unit}']
        p = subprocess.run(args, cwd=self.up, capture_output=True)
        for _attempt in range(8):
            if p.returncode == 0 or not self.drop_conflicting_externs(p.stderr.decode(errors='replace')):
                break
            p = subprocess.run(args, cwd=self.up, capture_output=True)
        if p.returncode != 0:
            raise UnitFailed(f'clang failed on {unit}:\n{p.stderr.decode(errors="replace")[:4000]}')
        return json.loads(p.stdout)

    def drop_conflicting_externs(self, err: str) -> bool:
        """Metrowerks accepts a block-scope `extern` redeclaration whose types differ from the
        header's (`extern void datSetFatigueCounter(s16, s16);` against `(s16 pcId, u16 ...)`);
        clang does not. Such a line is commented out in the normalized copy, so the call uses the
        header's prototype; the verifier checks the result. Returns whether anything changed."""
        changed = False
        for m in re.finditer(r'^(src/[^:\n]+):(\d+):\d+: error: conflicting types for \'(\w+)\'', err, re.M):
            path = self.up / m.group(1)
            lines = path.read_bytes().decode('latin-1').split('\n')
            k = int(m.group(2)) - 1
            if 0 <= k < len(lines) and re.match(r'\s*extern\b[^;{}]*\b' + m.group(3) + r'\s*\([^;{}]*\)\s*;\s*$', lines[k]):
                lines[k] = '/* p3g: conflicting redeclaration dropped: ' + lines[k].strip().replace('*/', '* /') + ' */'
                path.write_bytes('\n'.join(lines).encode('latin-1'))
                self.report['conflicting_extern_dropped'].append(f'{m.group(1)}:{m.group(2)}: {m.group(3)}')
                changed = True
        return changed

    def uninitialized_reads(self, unit: str) -> dict[str, list[tuple[int, str]]]:
        """Reads of locals clang cannot prove initialized: file -> [(offset, variable)]. In the
        original such a read sees whatever its register or stack slot held, which C++ cannot
        reproduce, so a function with one stays guest code."""
        args = [CLANG, *self.std, '-target', 'mipsel-none-elf', '-fsyntax-only', '-Wno-everything', '-Wuninitialized',
                '-Wsometimes-uninitialized', '-Wconditional-uninitialized', '-Iinclude', '-Isrc', f'src/{unit}']
        err = subprocess.run(args, cwd=self.up, capture_output=True).stderr.decode(errors='replace')
        out: dict[str, list] = collections.defaultdict(list)
        for m in re.finditer(r'^(.+?):(\d+):(\d+): warning: variable \'(\w+)\' (?:is|may be) uninitialized', err, re.M):
            f = m.group(1).replace('\\', '/')
            try:
                lines = self.src_text(f).split('\n')
            except Exception:
                continue
            off = sum(len(l) + 1 for l in lines[:int(m.group(2)) - 1]) + int(m.group(3)) - 1
            out[f].append((off, m.group(4)))
        return out

    def clang_layouts(self, unit: str) -> str:
        args = [CLANG, *self.std, *CLANG_ARGS, '-Xclang', '-fdump-record-layouts-complete', '-Iinclude', '-Isrc', f'src/{unit}']
        return subprocess.run(args, cwd=self.up, capture_output=True).stdout.decode(errors='replace')

    # ---------------------------------------------------------------------------------------
    def convert_unit(self, unit: str):
        self.cur_unit = unit
        tree = build_tree(self.clang_ast(unit))
        self.addressless = set()
        self.uninit = self.uninitialized_reads(unit)
        types = Types()
        nodes = list(walk(tree))
        self.defined_names = {n.name for n in nodes if n.kind == 'FunctionDecl' and n.name and
                              any(c.kind == 'CompoundStmt' for c in n.children)}
        self.unit_declared[unit] = {n.name for n in nodes if n.kind == 'FunctionDecl' and n.name
                                    and not n.raw.get('isImplicit')}
        # Local pointers whose address is taken: the callee (often guest code) stores a guest
        # pointer through it, so they are held as guest pointers.
        self.addr_taken = set()
        for n in nodes:
            if n.kind == 'UnaryOperator' and n.raw.get('opcode') == '&' and n.children:
                c = n.children[0]
                while c.kind in ('ParenExpr', 'ImplicitCastExpr') and c.children:
                    c = c.children[0]
                if c.kind == 'DeclRefExpr':
                    ref = c.raw.get('referencedDecl', {})
                    if ref.get('kind') == 'VarDecl':
                        self.addr_taken.add(ref.get('id'))
        # Locals whose storage other code reaches: `&x`, `&x.field[i]`, or an array decaying to a
        # pointer other than for indexing.
        self.escaping = set()
        def base_var(c):
            while c.children and c.kind in ('ParenExpr', 'ImplicitCastExpr', 'ArraySubscriptExpr') or \
                    (c.kind == 'MemberExpr' and not c.raw.get('isArrow') and c.children):
                c = c.children[0]
            if c.kind == 'DeclRefExpr':
                ref = c.raw.get('referencedDecl', {})
                if ref.get('kind') == 'VarDecl':
                    return ref.get('id')
            return None
        for n in nodes:
            if n.kind == 'UnaryOperator' and n.raw.get('opcode') == '&' and n.children:
                v = base_var(n.children[0])
                if v:
                    self.escaping.add(v)
            elif n.kind == 'ImplicitCastExpr' and n.raw.get('castKind') == 'ArrayToPointerDecay' and n.children \
                    and not (n.parent and n.parent.kind == 'ArraySubscriptExpr'):
                v = base_var(n.children[0])
                if v:
                    self.escaping.add(v)
            elif n.kind == 'ImplicitCastExpr' and n.raw.get('castKind') == 'LValueToRValue' and n.children:
                # A structure local copied whole (`pc->equipments[0] = standardRecord;`): fields
                # the C never set are copied too, and the original copies what its stack held
                # there (kwlnInitGameData). Such locals live in the original's frame.
                c = n.children[0]
                while c.kind == 'ParenExpr' and c.children:
                    c = c.children[0]
                ty = n.raw.get('type', {})
                q = ty.get('desugaredQualType') or ty.get('qualType') or ''
                if c.kind == 'DeclRefExpr' and re.match(r'(const )?(struct|union) ', q) and '*' not in q:
                    v = base_var(c)
                    if v:
                        self.escaping.add(v)
        # A whole-structure assignment (`normalized = *matrix;`, `*dst = src;`): rewritten to
        # p3g::copyAssign (memcpy). The host compiler may widen a struct copy into aligned
        # 16-byte stores trusting the record's declared alignment, but a guest instance can sit
        # at any 8-byte address (RenderWare packs matrices into frames; Metrowerks emitted lw/sw
        # for such copies - a movaps on the host crashed on one: docs/native-game-code.md).
        # (The node's `loc` has no file for expressions; the range's begin does.)
        for n in nodes:
            if n.kind != 'BinaryOperator' or n.raw.get('opcode') != '=' or len(n.children) != 2:
                continue
            f = self.rel(n.begin.file)
            if not (f and f.startswith('src/') and f.endswith('.c')):
                continue
            ty = n.raw.get('type', {})
            q = (ty.get('desugaredQualType') or ty.get('qualType') or '')
            if not re.match(r'(const )?(struct|union) ', q) or '*' in q or '[' in q:
                continue
            lhs, rhs = n.children
            sp, ls, rs = n.span(), lhs.span(), rhs.span()
            if not sp or not ls or not rs or sp[0] != ls[0] or ls[0] != rs[0]:
                continue
            if lhs.begin.macro or rhs.begin.macro or lhs.begin.offset is None or rhs.begin.offset is None:
                continue
            src = self.src_text(sp[0])
            self.ed(sp[0]).add(sp[1], sp[2],
                               f'::p3g::copyAssign({src[ls[1]:ls[2]]}, {src[rs[1]:rs[2]]})')
            self.report.setdefault('copy_assign', []).append(f'{sp[0]}:{q}')

        # A function with such a local keeps every aggregate local (array, structure) in the
        # original's frame, so each sits at the original's offset (kwlnInitGameData: the
        # preserved-flags array above the two equipment records).
        def enclosing_fn(c):
            a = c.parent
            while a is not None and a.kind != 'FunctionDecl':
                a = a.parent
            return a.raw.get('id') if a is not None else None
        self.frame_fns = set()
        for n in nodes:
            if n.kind == 'VarDecl' and n.raw.get('id') in self.escaping and n.parent and n.parent.kind == 'DeclStmt':
                q = n.raw.get('type', {})
                q = q.get('desugaredQualType') or q.get('qualType') or ''
                if '[' in q or re.match(r'(const )?(struct|union) ', q) and '*' not in q:
                    fid = enclosing_fn(n)
                    if fid:
                        self.frame_fns.add(fid)
        self.enclosing_fn_of = enclosing_fn
        # Typedefs first (a declaration's meaning depends on them).
        for n in nodes:
            if n.kind == 'TypedefDecl' and n.name:
                try:
                    types.typedefs[n.name] = parse_type(n.qual)
                except Exception:
                    pass
        unit_files = {f'src/{unit}'}
        for n in nodes:
            for l in (n.loc, n.begin, n.end):
                r = self.rel(l.file)
                if r:
                    self.all_files.add(r)
        for n in nodes:
            f = self.rel(n.loc.file)
            if f and f.startswith('src/') and f.endswith('.c'):
                unit_files.add(f)
        self.unit_files[unit] = unit_files
        data = {}
        self.unit_data[unit] = data

        decl_groups: dict[tuple, list[Node]] = collections.defaultdict(list)
        for n in nodes:
            if n.kind in ('FieldDecl', 'VarDecl', 'TypedefDecl', 'ParmVarDecl') and n.begin.offset is not None:
                sp = n.span()
                if sp is None:
                    if n.begin.macro and n.kind in ('FieldDecl', 'TypedefDecl', 'VarDecl'):
                        try:
                            t = parse_type(n.qual)
                            if types.needs_rewrite(t, n.kind != 'VarDecl'):
                                self.report['macro_decl'].append(f'{self.rel(n.begin.file)}: {n.name}: {n.qual}')
                        except Exception:
                            pass
                    continue
                f = self.rel(sp[0])
                if f is None:
                    continue
                decl_groups[(f, sp[1])].append(n)

        # Constants this translation unit defines (its header's `extern const` names the same one).
        self.const_defined = {n.name for n in nodes if n.kind == 'VarDecl' and n.parent
                              and n.parent.kind == 'TranslationUnitDecl' and self.init_child(n) is not None}
        for (f, _off), group in decl_groups.items():
            self.rewrite_group(f, group, types, unit_files, data)

        self.block_fn_decls[unit] = []
        for n in nodes:
            f = self.rel(n.begin.file) if n.begin.file else None
            if n.kind == 'FunctionDecl':
                if n.parent and n.parent.kind == 'DeclStmt' and f == f'src/{unit}' and n.parent.span():
                    self.block_fn_decls[unit].append(n)
                self.function_decl(n, types, unit_files)
            elif n.kind == 'CStyleCastExpr' and f:
                self.cast_expr(n, f, types)
            elif n.kind == 'ImplicitCastExpr' and f:
                self.implicit_cast(n, f, types)
            elif n.kind == 'DeclRefExpr' and f:
                self.decl_ref(n, f, unit, f in unit_files)
            elif n.kind == 'AlignedAttr':
                self.aligned_attr(n, nodes)
            elif n.kind == 'StringLiteral' and f in unit_files:
                self.string_literal(n, f)
            elif n.kind == 'UnaryExprOrTypeTraitExpr' and f in unit_files and n.raw.get('name') == 'sizeof':
                self.sizeof_pointer(n, f, types)

        dump = self.clang_layouts(unit)
        self.record_alignment(nodes, dump)
        self.unify_bitfields(nodes, dump)
        local = set()
        for n in nodes:  # records defined inside a function are not visible at file scope
            if n.kind == 'RecordDecl' and n.name:
                a = n.parent
                while a is not None and a.kind not in ('FunctionDecl', 'RecordDecl'):
                    a = a.parent  # inside a function, or nested in a record (C++ scopes it there)
                if a is not None:
                    local.add(n.name)
        self.layouts[unit] = self.layout_checks(dump, local)

    def record_alignment(self, nodes: list, dump: str):
        """The PS2's 16-byte alignments (types holding a 128-bit integer) as record-level alignas.

        p3g::u128 itself is not over-aligned: MSVC lets a member's own alignment win over
        `#pragma pack`, so a 16-aligned type inside a packed record would change that record's
        alignment and size. So every unpacked record clang lays out with alignment above 8 gets
        P3G_ALIGNAS(n) on its definition, except the records reachable from the fields of packed
        records (there the PS2 drops the alignment). The layout checks confirm the result."""
        aligns, fields = {}, {}
        for block in dump.split('*** Dumping AST Record Layout')[1:]:
            lines = block.strip('\n').splitlines()
            m = lines and re.match(r'\s*0 \| (?:struct|union) ([A-Za-z_]\w*)\s*$', lines[0])
            if not m:
                continue
            name = m.group(1)
            top = len(lines[0].split('|', 1)[1]) - len(lines[0].split('|', 1)[1].lstrip())
            ft = []
            for ln in lines[1:]:
                am = re.search(r'sizeof=\d+, align=(\d+)', ln)
                if am:
                    aligns[name] = int(am.group(1))
                    break
                right = ln.partition('|')[2]
                if len(right) - len(right.lstrip()) == top + 2:
                    fm = re.match(r'(?:const |volatile )*(?:struct |union )?([A-Za-z_]\w*)', right.strip())
                    if fm:
                        ft.append(fm.group(1))
            fields[name] = ft
        typedef_record = {}
        for n in nodes:
            if n.kind == 'TypedefDecl' and n.name:
                tm = re.match(r'(?:struct |union )?([A-Za-z_]\w*)$', (n.qual or '').strip())
                if tm:
                    typedef_record[n.name] = tm.group(1)
        def record_of(t):
            seen = set()
            while t in typedef_record and t not in seen and t not in fields:
                seen.add(t)
                t = typedef_record[t]
            return t if t in fields else None
        defs = {}
        packed = set()
        for n in nodes:
            if n.kind == 'RecordDecl' and n.raw.get('completeDefinition'):
                name = n.name
                if not name:  # typedef struct { ... } Name;
                    continue
                defs.setdefault(name, n)
                if any(c.kind == 'MaxFieldAlignmentAttr' for c in n.children):
                    packed.add(name)
        for n in nodes:  # anonymous records named by a typedef
            if n.kind == 'TypedefDecl' and n.name and n.name in fields and n.name not in defs:
                for c in walk(n):
                    if c.kind == 'RecordDecl' and c.raw.get('completeDefinition'):
                        defs[n.name] = c
                        if any(x.kind == 'MaxFieldAlignmentAttr' for x in c.children):
                            packed.add(n.name)
                        break
        keep_natural = set()
        stack = [record_of(t) for p in packed for t in fields.get(p, [])]
        while stack:
            r = stack.pop()
            if r is None or r in keep_natural:
                continue
            keep_natural.add(r)
            stack += [record_of(t) for t in fields.get(r, [])]
        self.keep_natural |= keep_natural | packed
        for name, a in aligns.items():
            if a <= 8 or name.startswith('__') or name in self.align_candidates:
                continue
            d = defs.get(name)
            if d is None:
                self.report['alignment_not_placed'].append(name)
                continue
            if any(c.kind == 'AlignedAttr' for c in d.children):
                continue
            self.align_candidates[name] = (d, a)

    BITFIELD_TYPES = {
        'char': (1, True), 'signed char': (1, True), 'unsigned char': (1, False),
        'short': (2, True), 'unsigned short': (2, False), 'int': (4, True), 'unsigned int': (4, False),
        'long': (4, True), 'unsigned long': (4, False),
    }
    HOST_INT = {(1, True): 'signed char', (1, False): 'unsigned char', (2, True): 'short',
                (2, False): 'unsigned short', (4, True): 'int', (4, False): 'unsigned int'}

    def unify_bitfields(self, nodes: list, dump: str):
        """Bit-fields of mixed declared types (`s8 day : 6; s16 month : 6;`) share a storage unit
        under the PS2 compiler's (GCC-style) rules but not under MSVC's, which starts a new unit at
        each type change. A run of mixed bit-fields is declared with its widest type (keeping each
        field's signedness) when MSVC's packing of that gives clang's mipsel bit positions."""
        bits: dict[str, dict[str, int]] = {}
        for block in dump.split('*** Dumping AST Record Layout')[1:]:
            lines = block.strip('\n').splitlines()
            m = lines and re.match(r'\s*0 \| (?:struct|union) ([A-Za-z_]\w*)\s*$', lines[0])
            if not m:
                continue
            top = len(lines[0].split('|', 1)[1]) - len(lines[0].split('|', 1)[1].lstrip())
            d = {}
            for ln in lines[1:]:
                left, _, right = ln.partition('|')
                if len(right) - len(right.lstrip()) != top + 2:
                    continue
                bm = re.match(r'\s*(\d+):(\d+)-(\d+)\s*$', left)
                fm = re.match(r'.*\b([A-Za-z_]\w*)\s*$', right.strip())
                if bm and fm:
                    d[fm.group(1)] = int(bm.group(1)) * 8 + int(bm.group(2))
            bits[m.group(1)] = d
        for rec in nodes:
            if rec.kind != 'RecordDecl' or not rec.raw.get('completeDefinition') or rec.raw.get('tagUsed') != 'struct':
                continue
            name = rec.name or (rec.parent.name if rec.parent and rec.parent.kind == 'TypedefDecl' else None)
            layout = bits.get(name or '')
            if not layout:
                continue
            fields = [c for c in rec.children if c.kind == 'FieldDecl']
            runs, cur = [], []
            for fd in fields:
                if fd.raw.get('isBitfield'):
                    cur.append(fd)
                else:
                    if cur:
                        runs.append(cur)
                    cur = []
            if cur:
                runs.append(cur)
            for run in runs:
                info = []
                for fd in run:
                    t = fd.raw.get('type', {})
                    k = self.BITFIELD_TYPES.get(t.get('desugaredQualType') or t.get('qualType'))
                    w = [c for c in walk(fd) if c.kind == 'IntegerLiteral']
                    if k is None or not w or fd.name not in layout:
                        info = None
                        break
                    info.append((fd, k[0], k[1], int(w[0].raw.get('value', '0'))))
                if not info or len({x[1] for x in info}) == 1:
                    continue
                unit = max(x[1] for x in info)
                pos = layout[info[0][0].name]
                if pos % (unit * 8):
                    self.report['bitfields_not_unified'].append(f'{name}: run starts mid-unit')
                    continue
                ok, used = True, unit * 8
                for fd, _sz, _sg, width in info:
                    if width == 0:
                        ok = False
                        break
                    if used + width > unit * 8:
                        start, used = (pos if fd is info[0][0] else start + unit * 8), 0
                    if layout[fd.name] != start + used:
                        ok = False
                        break
                    used += width
                if not ok:
                    self.report['bitfields_not_unified'].append(f'{name}: positions differ')
                    continue
                for fd, _sz, signed, _w in info:
                    sp = fd.span()
                    if not sp or self.rel(sp[0]) is None or fd.begin.macro:
                        ok = False
                        break
                if not ok:
                    self.report['bitfields_not_unified'].append(f'{name}: in a macro')
                    continue
                for fd, _sz, signed, _w in info:
                    sp = fd.span()
                    f = self.rel(sp[0])
                    src = self.src_text(f)
                    no = self.name_offset(fd, src)
                    if no <= sp[1]:
                        continue
                    self.ed(f).add(sp[1], no, self.HOST_INT[(unit, signed)] + ' ', 0)
                self.report['bitfields_unified'].append(name)

    def place_alignments(self):
        """After every unit: a record used inside a packed record in any converted unit keeps its
        natural host alignment everywhere (the headers are shared)."""
        for name, (d, a) in sorted(self.align_candidates.items()):
            if name not in self.keep_natural:
                self.place_record_alignas(d, a)

    # ---------------------------------------------------------------------------------------
    def rewrite_group(self, f: str, group: list[Node], types: Types, unit_files: set, data: dict):
        src = self.src_text(f)
        parsed = []
        for n in group:
            try:
                parsed.append(parse_type(n.qual))
            except Exception as ex:
                self.report['type_parse'].append(f'{f}: {n.name}: {n.qual}: {ex}')
                return
        first = group[0]
        kind = first.kind
        in_macro = first.begin.macro
        par = first.parent.kind if first.parent else ''
        file_scope = kind == 'VarDecl' and par == 'TranslationUnitDecl'
        static_local = kind == 'VarDecl' and par == 'DeclStmt' and first.raw.get('storageClass') == 'static'

        # Guest data: non-const file-scope variables, and const ones that hold pointers.
        if (file_scope or static_local) and kind == 'VarDecl':
            guest = []
            for n, t in zip(group, parsed):
                if types.is_const(t) and not types.contains_pointer(t) and \
                        (self.init_child(n) is not None or n.raw.get('storageClass') != 'extern'
                         or n.name in self.const_defined or n.name in self.const_defined_all):
                    continue  # a constant defined here: the host copy has the same values
                if f in unit_files or n.raw.get('storageClass') == 'extern' or file_scope:
                    guest.append((n, t))
            if guest:
                self.guest_data(f, src, group, parsed, guest, types, static_local, data)
                return

        if kind == 'VarDecl' and par == 'DeclStmt' and len(group) == 1 and \
                (first.raw.get('id') in self.escaping or self.enclosing_fn_of(first) in self.frame_fns) \
                and first.raw.get('storageClass') not in ('static', 'extern') and not in_macro:
            r_ = types.resolve(parsed[0])
            aggregate = isinstance(r_, Array) or (isinstance(r_, Named) and re.match(r'(const )?(struct|union) ', r_.spec))
            if aggregate and f in unit_files:
                sp_ = first.span()
                if self.init_child(first) is not None:
                    self.report['escaping_local_with_initializer'].append(f'{f}: {first.name}')
                elif sp_ and not re.search(r'@|\(unnamed|\(anonymous', types.render(parsed[0], True)) \
                        and '{' not in self.src_text(f)[sp_[1]:sp_[2]]:
                    tt = types.render(parsed[0], True)
                    nm = first.name
                    self.ed(f).add(sp_[1], sp_[2], f'::p3g::StackLocal<{tt}> {nm}_onGuestStack; auto& {nm} = *{nm}_onGuestStack')
                    self.report['locals_on_guest_stack'].append(f'{f}: {nm}')
                    a_ = first.parent
                    while a_ is not None and a_.kind != 'FunctionDecl':
                        a_ = a_.parent
                    if a_ is not None:
                        self.frame_needed.add(a_.raw.get('id'))
                    return
        mem = kind == 'FieldDecl' or kind == 'TypedefDecl' or file_scope or \
            (kind == 'VarDecl' and all(n.raw.get('id') in self.addr_taken for n in group))
        need = [types.needs_rewrite(t, mem) or (kind == 'TypedefDecl' and isinstance(t, Pointer)) for t in parsed]
        if not any(need):
            return
        spans = [n.span() for n in group]
        if any(s is None for s in spans):
            self.report['macro_decl'].append(f'{f}: {[n.name for n in group]}')
            return
        start = spans[0][1]
        if in_macro:
            # One declaration spelled in a macro body (every expansion of the macro gives one).
            if len({sp for sp in spans}) == 1:
                self.ed(f).add(spans[0][1], spans[0][2], self.decl_text(first, parsed[0], types, mem, src, spelled=True))
            return
        type_text = src[start:self.name_offset(first, src)]
        if len(group) > 1 and '{' in src[start:spans[0][2]]:
            # `typedef struct X {...} X, *PX;`: keep the definition, move the rewritten declarators out.
            stmt_end = src.index(';', max(s[2] for s in spans))
            for n, t, nd, s in zip(group, parsed, need, spans):
                if not nd or n is first:
                    continue
                comma = src.rindex(',', start, self.name_offset(n, src))
                self.ed(f).add(comma, s[2], '')
                self.ed(f).add(stmt_end + 1, stmt_end + 1, ' ' + self.decl_text(n, t, types, mem, src) + ';', 5)
            if need[0]:
                self.report['grouped_definition'].append(f'{f}: {first.name}')
            return
        end = max(s[2] for s in spans)
        init = self.init_child(first) if kind == 'VarDecl' and len(group) == 1 else None
        if init is not None and init.begin.offset is not None and self.rel(init.begin.file) == f:
            # Only the declarator changes: the initializer keeps its own edits (casts, literals).
            eq = src.rfind('=', start, init.begin.offset)
            if eq > start:
                self.ed(f).add(start, eq, self.decl_text(first, parsed[0], types, mem, src, spelled=True) + ' ')
                return
        parts = [self.decl_text(n, t, types, mem or (kind == 'TypedefDecl'), src) for n, t in zip(group, parsed)]
        prefix = ''
        if kind == 'TypedefDecl':
            pass
        sep = '; ' if kind != 'ParmVarDecl' else ', '
        self.ed(f).add(start, end, prefix + sep.join(parts))
        del type_text

    def name_offset(self, n: Node, src: str) -> int:
        if n.loc.offset is not None and not n.loc.macro and n.name and src.startswith(n.name, n.loc.offset):
            return n.loc.offset
        return n.end.offset + n.end.toklen

    def decl_text(self, n: Node, t, types: Types, mem: bool, src: str, spelled: bool = False) -> str:
        storage = n.raw.get('storageClass')
        pre = (storage + ' ') if storage in ('static', 'extern') else ''
        if n.kind == 'TypedefDecl':
            pre = 'typedef '
            t = t if not isinstance(t, Pointer) else t
        text = pre + types.declaration(t, n.name or '', mem)
        # Keep an initializer, a bit-field width, or attributes after the declarator.
        init = self.init_child(n)
        if init is not None and not spelled:
            s = init.span()
            if s:
                text += (' : ' if n.kind == 'FieldDecl' else ' = ') + src[s[1]:s[2]]
        return text

    def init_child(self, n: Node):
        if n.kind == 'VarDecl' and n.raw.get('init'):
            return n.children[-1] if n.children else None
        if n.kind == 'FieldDecl' and n.raw.get('isBitfield'):
            return n.children[-1] if n.children else None
        return None

    # ---------------------------------------------------------------------------------------
    def guest_data(self, f, src, group, parsed, guest, types: Types, static_local: bool, data: dict):
        spans = [n.span() for n in group]
        if any(s is None for s in spans) or len(guest) != len(group):
            self.report['guest_data_partial'].append(f'{f}: {[n.name for n in group]}')
            if len(group) > 1:
                return
        n, t = guest[0]
        s = spans[0]
        if s is None:
            return
        name = n.name
        usa = self.usa_data.get(name)
        if usa is None:
            m = re.fullmatch(r'(?:D|DAT)_([0-9A-Fa-f]{8})', name)
            usa = int(m.group(1), 16) if m else None
        def drop_definition():
            # Its users stay guest code (exclusion); a host copy initialized with guest pointers
            # (string literals) could not even be constructed before the guest exists.
            if self.init_child(n) is not None and n.raw.get('storageClass') != 'extern' and len(group) == 1 \
                    and types.contains_pointer(t) and not n.begin.macro:
                semi = src.index(';', s[2])
                self.ed(f).add(n.begin.offset, semi + 1,
                               f'/* {name}: not in the executable map; the functions using it stay guest code */')
        if usa is None:
            self.report['data_without_address'].append(f'{f}: {name}')
            self.addressless.add(n.raw.get('id'))
            drop_definition()
            return
        if self.exe_data is not None and usa not in self.exe_data:
            # Known upstream, but not placed in this executable (eur_data_map.py left it out).
            self.report['data_not_placed'].append(f'{name} 0x{usa:08X}')
            self.addressless.add(n.raw.get('id'))
            drop_definition()
            return
        data[name] = usa
        self.used_data.add(usa)
        tt = types.render(t, True)
        end = s[2]
        # Statement end: the ';' after the declaration.
        semi = src.index(';', end)
        dropped = ' /* initial value: the executable\'s */' if self.init_child(n) is not None else ''
        if static_local:
            text = f'{tt}& {name} = ::p3g::data<{tt}, 0x{usa:08X}u>("{name}");{dropped}'
        else:
            text = (f'#define {name} (::p3g::data<{tt}, 0x{usa:08X}u>("{name}")){dropped}\n')
        start = n.begin.offset
        # A definition starts the line; keep what precedes on that line (nothing, usually).
        self.ed(f).add(start, semi + 1, text)

    # ---------------------------------------------------------------------------------------
    def function_decl(self, n: Node, types: Types, unit_files: set):
        f = self.rel(n.loc.file)
        name = n.name
        if not name or f is None:
            return
        has_body = any(c.kind == 'CompoundStmt' for c in n.children)
        try:
            ft = parse_type(n.qual)
        except Exception as ex:
            self.report['type_parse'].append(f'{f}: {name}: {n.qual}: {ex}')
            return
        params = [c for c in n.children if c.kind == 'ParmVarDecl']
        info = {
            'name': name, 'type': ft, 'types': types, 'variadic': n.raw.get('variadic', False) or
            (isinstance(ft, Function) and ft.variadic), 'static': n.raw.get('storageClass') == 'static',
            'params': [p.qual for p in params], 'file': f, 'param_names': [p.name for p in params],
            'implicit': bool(n.raw.get('isImplicit')),
            'noproto': bool(re.search(r'\(\)\s*$', n.qual or '')),
        }
        # Return type rewrite (a function returning a pointer to pointer or a function pointer).
        if isinstance(ft, Function) and types.needs_rewrite(ft.ret, False) and not n.begin.macro:
            src = self.src_text(f)
            no = self.name_offset(n, src)
            st = n.raw.get('storageClass')
            text = src[n.begin.offset:no]
            pre = ''
            for kw in ('static', 'extern', 'inline'):
                if re.match(rf'\s*{kw}\b', text[len(pre):]):
                    pre += kw + ' '
            del st
            self.ed(f).add(n.begin.offset, no, pre + types.render(ft.ret, False) + ' ')
        if has_body and f not in unit_files and any(c.kind in ('GCCAsmStmt', 'MSAsmStmt') for c in walk(n)):
            # A header's inline helper written in EE assembly (VU0 macros): it has no address of
            # its own to call, so a converted caller fails loudly; such callers are themselves
            # excluded only when they contain assembly, so report them.
            body = next(c for c in n.children if c.kind == 'CompoundStmt')
            bs = body.span()
            if bs and name not in self.asm_helpers:
                self.asm_helpers.add(name)
                self.ed(f).add(bs[1], bs[2], '{ ::p3g::fail("' + name + ': EE assembly helper, not converted"); '
                               + ('' if isinstance(ft, Function) and types.render(ft.ret, False).strip() == 'void'
                                  else 'return {}; ') + '}')
                self.report['asm_helpers'].append(f'{f}: {name}')
            return
        if has_body and f in unit_files:
            body = next(c for c in n.children if c.kind == 'CompoundStmt')
            usa = self.marker_address(f, n)
            info['usa'] = usa
            reason = self.exclusion(n, ft, types, f)
            info['excluded'] = reason
            if usa is not None:
                self.used_fn.add(usa)
            if reason:
                bs = body.span()
                if bs:
                    if 'by value' in reason and 'calls ' not in reason:
                        # The generated guest call cannot carry it either; nothing converted calls it.
                        stub = f'::p3g::fail("{name}: kept as guest code ({reason})");'
                    else:
                        stub = self.thunk_body(info)
                    self.ed(f).add(bs[1], bs[2], '{ ' + stub + ' }  /* kept as guest code: ' + reason + ' */')
                self.report['excluded'].append(f'{name}: {reason}')
            elif usa is not None and (n.raw.get('id') in self.frame_needed or self.calls_out(n)):
                # Every converted function that calls other code reserves the original's frame:
                # a guest callee then runs at the original's $sp, and the stack bytes it leaves
                # (which later code may read unset) land where they do in the original.
                bs = body.span()
                if bs:
                    self.ed(f).add(bs[1] + 1, bs[1] + 1,
                                   f' ::p3g::Frame p3gFrame(0x{usa:08X}u, "{name}"); /* the original\'s stack frame */', -500)
            self.ported[name] = info
        elif has_body:
            self.defined.add(name)
        else:
            old = self.called.get(name)
            if old is None or old.get('lazy') or (old.get('implicit') and not info['implicit']):
                self.called[name] = info
            # Headers disagree on some prototypes (`FUN_00530da0` returns f64 in one, u32 in
            # another): each unit's thunk follows the declaration that unit sees.
            mine = self.called_here.setdefault(self.cur_unit, {})
            o2 = mine.get(name)
            if o2 is None or (o2.get('implicit') and not info['implicit']):
                mine[name] = info

    def calls_out(self, n: Node) -> bool:
        return any(c.kind == 'CallExpr' for c in walk(n))

    def marker_address(self, f: str, n: Node):
        src = self.src_text(f)
        head = src[max(0, n.begin.offset - 300):n.begin.offset]
        m = list(re.finditer(r'//\s*(?:FUN|func)_([0-9a-fA-F]{8})', head))
        return int(m[-1].group(1), 16) if m else None

    def exclusion(self, n: Node, ft, types: Types, f: str) -> str | None:
        if n.name in self.region_guest:
            return 'region: ' + self.region_guest[n.name]
        if any(c.kind in ('GCCAsmStmt', 'MSAsmStmt') for c in walk(n)):
            return 'inline assembly'
        if isinstance(ft, Function):
            for p in list(ft.params) + [ft.ret]:
                r = types.resolve(p)
                if isinstance(r, Named) and re.match(r'(const )?(struct|union) ', r.spec) and p is not ft.ret:
                    return 'structure passed by value'
                if isinstance(r, Named) and re.match(r'(const )?(struct|union) ', r.spec) and p is ft.ret:
                    return 'structure returned by value'
                if isinstance(r, Named) and r.spec in ('double', 'long double'):
                    return 'double argument'
            if ft.variadic:
                return 'variadic'
        sp = n.span()
        if sp:
            for off, var in self.uninit.get(f, []):
                if sp[1] <= off < sp[2]:
                    return f'reads {var} where it may be uninitialized'
        for c in walk(n):
            ref = c.raw.get('referencedDecl', {}) if c.kind == 'DeclRefExpr' else {}
            if ref.get('kind') == 'FunctionDecl':
                # A call into guest code passes arguments in registers; a structure by value or a
                # double (a register pair) does not fit the generated call.
                try:
                    cft = parse_type(ref.get('type', {}).get('qualType', ''))
                except Exception:
                    cft = None
                if isinstance(cft, Function):
                    for p_ in list(cft.params) + [cft.ret]:
                        r_ = types.resolve(p_)
                        if isinstance(r_, Named) and (re.match(r'(const )?(struct|union) ', r_.spec) or
                                                       r_.spec in ('double', 'long double')):
                            return f'calls {ref.get("name")}, which takes or returns {r_.spec} by value'
            if c.kind == 'DeclRefExpr' and c.raw.get('referencedDecl', {}).get('id') in self.addressless:
                # A host copy of guest state would drift from the executable's: keep the original.
                return f'global {c.raw["referencedDecl"].get("name")} has no known address'
            if c.kind == 'CStyleCastExpr' and '*' in c.qual:
                lit = [x for x in walk(c) if x.kind == 'IntegerLiteral']
                if lit and any(0x10000000 <= int(x.raw.get('value', '0')) < 0x20000000 for x in lit):
                    return 'hardware register access'
        return None

    def thunk_body(self, info) -> str:
        ft: Function = info['type']
        types: Types = info['types']
        ret = types.render(ft.ret, False)
        usa = info.get('usa')
        names = [nm or f'p{i}' for i, nm in enumerate(info.get('param_names') or [None] * len(ft.params))]
        if usa is None:
            return f'::p3g::fail("{info["name"]}: no upstream address");'
        call = f'::p3g::callGuest<{ret}>(::p3g::fnAddress<0x{usa:08X}u>("{info["name"]}"), "{info["name"]}"' + \
               ''.join(', ' + a for a in names) + ')'
        return ('return ' if ret != 'void' else '') + call + ';'

    # ---------------------------------------------------------------------------------------
    def cast_expr(self, n: Node, f: str, types: Types):
        try:
            t = parse_type(n.qual)
        except Exception:
            return
        ck = n.raw.get('castKind')
        if ck in ('IntegralToPointer', 'PointerToIntegral') and n.children:
            self.int_ptr_cast(n, f, types, t, ck)
            return
        if not types.needs_rewrite(t, False):
            return
        s = n.span()
        if not s and not n.begin.macro and n.begin.offset is not None:
            s = (n.begin.file, n.begin.offset, None)  # the operand ends in a macro: only `(T)` is edited
        if not s:
            return
        src = self.src_text(f)
        if src[s[1]] != '(':
            return
        depth, i = 0, s[1]
        while i < len(src):
            if src[i] == '(':
                depth += 1
            elif src[i] == ')':
                depth -= 1
                if depth == 0:
                    break
            i += 1
        self.ed(f).add(s[1] + 1, i, types.render(t, False))

    def int_ptr_cast(self, n: Node, f: str, types: Types, t, ck: str):
        """`(T*)integer` / `(u32)pointer` -> p3g::toPtr / toInt (guest addresses, not host ones)."""
        s = n.span()
        sub = n.children[0]
        ss = sub.span() or self.object_macro_span(sub)
        if not s or not ss or self.rel(s[0]) != f or self.rel(ss[0]) != f:
            self.report['cast_in_macro'].append(f'{f}: {ck} to {n.qual}')
            return
        src = self.src_text(f)
        if src[s[1]] != '(':
            return
        depth, i = 0, s[1]
        while i < len(src):
            if src[i] == '(':
                depth += 1
            elif src[i] == ')':
                depth -= 1
                if depth == 0:
                    break
            i += 1
        fn = 'toPtr' if ck == 'IntegralToPointer' else 'toInt'
        self.ed(f).add(s[1], i + 1, f'::p3g::{fn}<{types.render(t, False)}>', 0)
        self.ed(f).add(ss[1], ss[1], '(', 50 - n.depth)
        self.ed(f).add(ss[2], ss[2], ')', 100 + n.depth)

    def implicit_cast(self, n: Node, f: str, types: Types):
        ck = n.raw.get('castKind')
        if not n.children:
            return
        sub = n.children[0]
        target = n.qual
        insert = False
        if ck == 'BitCast':
            try:
                tt = parse_type(target)
                st = parse_type(sub.qual)
            except Exception:
                return
            if isinstance(tt, Pointer) and isinstance(tt.to, Named) and tt.to.spec in ('void', 'const void', 'volatile void', 'const volatile void'):
                insert = False
            elif isinstance(tt, Pointer) and isinstance(st, Pointer) and types.is_function(tt.to) and types.is_function(st.to):
                insert = False  # gfn converts between signatures
            else:
                insert = True
        elif ck in ('IntegralToPointer', 'PointerToIntegral'):
            insert = True
        elif ck == 'IntegralCast':
            dq = n.raw.get('type', {}).get('desugaredQualType', target)
            insert = dq.startswith('enum ') or target.startswith('enum ')
        if not insert:
            return
        s = sub.span() or self.object_macro_span(sub)
        if not s or self.rel(s[0]) != f:
            self.report['cast_in_macro'].append(f'{f}: {ck} to {target}')
            return
        try:
            tt = parse_type(target)
        except Exception:
            return
        rendered = types.render(tt, False)
        if ck in ('IntegralToPointer', 'PointerToIntegral'):
            fn = 'toPtr' if ck == 'IntegralToPointer' else 'toInt'
            if sub.kind == 'IntegerLiteral' and sub.raw.get('value') == '0':
                return  # a null pointer constant
            self.ed(f).add(s[1], s[1], f'::p3g::{fn}<{rendered}>(', 50 - n.depth)
            self.ed(f).add(s[2], s[2], ')', 100 + n.depth)
            return
        self.ed(f).add(s[1], s[1], f'({rendered})(', 50 - n.depth)
        self.ed(f).add(s[2], s[2], ')', 100 + n.depth)

    def string_literal(self, n: Node, f: str):
        """A literal a converted function passes as a pointer: the executable's copy of it, so a
        pointer the guest keeps (a task name) is the one the original code would keep."""
        p = n.parent
        if not (p and p.kind == 'ImplicitCastExpr' and p.raw.get('castKind') == 'ArrayToPointerDecay'):
            return
        fn = p
        while fn is not None and fn.kind != 'FunctionDecl':
            fn = fn.parent
        if fn is None:
            return
        usa = self.marker_address(f, fn)
        s = n.span()
        if usa is None or s is None or self.rel(s[0]) != f:
            return
        import ast
        try:
            value = ast.literal_eval('b' + n.raw.get('value', ''))
        except Exception:
            return
        src = self.src_text(f)
        self.strings.add((usa, value))
        self.ed(f).add(s[1], s[2], f'P3G_STR(0x{usa:08X}u, {src[s[1]:s[2]]})')

    def object_macro_span(self, n: Node):
        """The source range of an expression that is exactly one object-like macro invocation."""
        b, e = n.begin, n.end
        if not (b.macro and e.macro) or b.offset is None or b.offset != e.offset or b.file != e.file:
            return None
        f = self.rel(b.file)
        if f is None:
            return None
        src = self.src_text(f)
        end = b.offset + b.toklen
        if src[end:end + 64].lstrip().startswith('('):
            return None
        return b.file, b.offset, end

    def sizeof_pointer(self, n: Node, f: str, types: Types):
        """`sizeof(void*)`, `sizeof(ptr)`: a pointer is 4 bytes on the PS2, 8 on the host
        (H_ChkMem_RwMalloc stores its block address at `aligned - sizeof(void*)`). Records and
        their gptr fields already have the guest size."""
        at = n.raw.get('argType')
        if at is None and n.children:
            at = n.children[0].raw.get('type')
        q = (at or {}).get('desugaredQualType') or (at or {}).get('qualType')
        if not q:
            return
        try:
            t = types.resolve(parse_type(q))
        except Exception:
            return
        if not isinstance(t, Pointer):
            return
        s = n.span()
        if s and not n.begin.macro:
            self.ed(f).add(s[1], s[2], '((size_t)4)')
            self.report['sizeof_pointer'].append(f'{f}: {q}')

    def decl_ref(self, n: Node, f: str, unit: str, in_unit: bool):
        ref = n.raw.get('referencedDecl', {})
        if ref.get('kind') != 'FunctionDecl':
            return
        p = n.parent
        while p and p.kind == 'ParenExpr':  # `(f)(x)`
            p = p.parent
        q = p.parent if p else None
        while q and q.kind == 'ParenExpr':
            p, q = q, q.parent
        # A direct call: the callee of a CallExpr through FunctionToPointerDecay.
        if p and (p.kind == 'ImplicitCastExpr' and p.raw.get('castKind') == 'FunctionToPointerDecay' or
                  p.kind == 'ParenExpr') and \
                p.parent and p.parent.kind == 'CallExpr' and p.parent.children and p.parent.children[0] is p:
            name = ref.get('name')
            if name:
                self.called.setdefault(name, {'name': name, 'lazy': True, 'qual': ref.get('type', {}).get('qualType')})
                self.call_sites.setdefault(name, []).append((f, n))
                self.unit_callees.setdefault(unit, set()).add(name)
            return
        if not in_unit:
            return
        s = n.span()
        name = ref.get('name')
        if not s or not name:
            return
        self.ed(f).add(s[1], s[2], f'P3G_FN({name})')
        self.fn_values.add(name)
        self.unit_callees.setdefault(unit, set()).add(name)

    # ---------------------------------------------------------------------------------------
    def aligned_attr(self, n: Node, nodes):
        vals = [c.raw.get('value') for c in walk(n) if c.raw.get('value') is not None]
        if not vals:
            return
        a = int(vals[0])
        d = n.parent
        if d is None:
            return
        target = None
        if d.kind == 'RecordDecl':
            target = d
        elif d.kind == 'TypedefDecl':
            ids = [c.raw.get('decl', {}).get('id') for c in walk(d) if c.raw.get('decl')]
            for rid in ids:
                for x in nodes:
                    if x.kind == 'RecordDecl' and x.raw.get('id') == rid and x.raw.get('completeDefinition'):
                        target = x
                        break
                if target:
                    break
            if target is None:
                for x in nodes:  # the definition may be a different declaration of the record
                    if x.kind == 'RecordDecl' and x.raw.get('completeDefinition') and x.name and \
                            any(x.name == (c.raw.get('decl', {}).get('name')) for c in walk(d) if c.raw.get('decl')):
                        target = x
                        break
        elif d.kind == 'FieldDecl':
            s = d.span()
            if s and self.rel(s[0]):
                self.ed(self.rel(s[0])).add(s[1], s[1], f'P3G_ALIGNAS({a}) ', 1)
            return
        if target is None:
            return
        self.place_record_alignas(target, a)

    def place_record_alignas(self, target: Node, a: int):
        s = target.span() if not target.begin.macro else None
        if s is None or self.rel(s[0]) is None:
            self.report['alignment_not_placed'].append(f'{target.name}')
            return
        f = self.rel(s[0])
        src = self.src_text(f)
        m = re.match(r'(struct|union)\b', src[s[1]:s[1] + 6])
        if m:
            p = s[1] + len(m.group(1))
            self.ed(f).add(p, p, f' P3G_ALIGNAS({a})', 1)
        else:
            m = re.search(r'\b(struct|union)\b', src[s[1]:s[2]])
            if m:
                p = s[1] + m.end()
                self.ed(f).add(p, p, f' P3G_ALIGNAS({a})', 1)

    # ---------------------------------------------------------------------------------------
    def layout_checks(self, dump: str, skip: set = frozenset()) -> list[str]:
        out = []
        for block in dump.split('*** Dumping AST Record Layout')[1:]:
            lines = block.strip('\n').splitlines()
            if not lines:
                continue
            m = re.match(r'\s*0 \| (struct|union) ([A-Za-z_][A-Za-z0-9_]*)\s*$', lines[0])
            if not m:
                continue
            kind, name = m.groups()
            if name.startswith('__') or name in skip:
                continue
            base_indent = lines[0].index('|') + 1 + (len(lines[0]) - len(lines[0].lstrip()) if False else 0)
            top = len(lines[0].split('|', 1)[1]) - len(lines[0].split('|', 1)[1].lstrip())
            size = None
            for ln in lines[1:]:
                if '[sizeof=' in ln:
                    size = int(re.search(r'sizeof=(\d+)', ln).group(1))
                    break
                left, _, right = ln.partition('|')
                ind = len(right) - len(right.lstrip())
                if ind != top + 2:
                    continue
                off = left.strip()
                if ':' in off:
                    continue  # bit-field
                fm = re.match(r'(.*\S)\s+([A-Za-z_][A-Za-z0-9_]*)\s*$', right.strip())
                if not fm:
                    continue
                member = fm.group(2) + ('_' if fm.group(2) in CXX_KEYWORDS else '')
                out.append(f'static_assert(offsetof({kind} {name}, {member}) == {int(off)}, "{name}.{member}");')
            del base_indent
            if size is not None:
                out.append(f'static_assert(sizeof({kind} {name}) == {size}, "sizeof {name}");')
        return out

    # ---------------------------------------------------------------------------------------
    def ed(self, f: str) -> FileEdits:
        return self.edits[f]


# =============================================================================================
# Text passes after the AST edits.

def rename_keywords(text: str) -> str:
    out = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if text.startswith('//', i):
            j = text.find('\n', i)
            j = n if j < 0 else j
            out.append(text[i:j]); i = j; continue
        if text.startswith('/*', i):
            j = text.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append(text[i:j]); i = j; continue
        if c in '"\'':
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == '\\' else 1
            out.append(text[i:j + 1]); i = j + 1; continue
        if c.isalpha() or c == '_':
            j = i
            while j < n and (text[j].isalnum() or text[j] == '_'):
                j += 1
            w = text[i:j]
            out.append(w + '_' if w in CXX_KEYWORDS else w)
            i = j
            continue
        out.append(c)
        i += 1
    return ''.join(out)


def cxx_fixups(text: str) -> str:
    # System headers: the host's are included by the prelude, outside the namespace.
    text = re.sub(r'^\s*#\s*include\s*<[^>]*>.*$', r'// (system include: provided by the host prelude)', text, flags=re.M)
    # GNU attributes MSVC does not know. Layout-relevant ones are caught by the layout checks.
    text = re.sub(r'__attribute__\s*\(\(\s*mode\s*\(\s*TI\s*\)\s*\)\)', '', text)
    text = re.sub(r'typedef\s+unsigned\s+int\s+u_long128\s*;', 'typedef ::p3g::u128 u_long128;', text)
    text = re.sub(r'typedef\s+int\s+long128\s*;', 'typedef ::p3g::u128 long128;', text)
    # Alignment was placed as alignas() from the AST; the attributes themselves go.
    text = re.sub(r'__attribute__\s*\(\([^()]*(\([^()]*\))?[^()]*\)\)', '', text)
    text = re.sub(r'\b_N(?:onnull|ullable|ull_unspecified)\b', '', text)
    # `(void*)(x)` in a macro body (RwRenderStateSet) casts integers and pointers alike: as guest values.
    text = re.sub(r'^(\s*#\s*define\b.*)$',
                  lambda m: re.sub(r'\(\s*void\s*\*\s*\)\s*\(', '::p3g::toPtr<void*>(', m.group(1)), text, flags=re.M)
    # Metrowerks code-generation pragmas mean nothing to the host compiler.
    text = re.sub(r'^\s*#\s*pragma\s+(opt_\w+|optimization_level|auto_inline|dont_inline|inline_depth|'
                  r'global_optimizer|scheduling|peephole|ipa|use_lmw_stmw|readonly_strings)\b.*$', '', text, flags=re.M)
    # C's bool / true / false spellings.
    # Upstream's `bool` is a typedef that differs by unit (`typedef int bool;` in g_data.c,
    # `typedef u8 bool;` in mw_harvest_compat.h): it keeps its C type under the name cbool.
    text = re.sub(r'\bbool\b', 'cbool', text)
    text = re.sub(r'^\s*#\s*define\s+(true|false|cbool|NULL)\b.*$', '', text, flags=re.M)
    text = re.sub(r'^\s*#\s*define\s+offsetof\b.*$', '', text, flags=re.M)
    text = re.sub(r'^\s*typedef\s+[a-z0-9_ ]+\s+(size_t|ptrdiff_t|intptr_t|uintptr_t)\s*;\s*$', '', text, flags=re.M)
    return text


# =============================================================================================

class UnitFailed(Exception):
    pass


def normalize_source(text: str) -> str:
    """Upstream text as clang and MSVC should read it: Metrowerks' `#pragma push`/`pop` save the
    pragma state (in practice the `pack` setting); clang and MSVC spell that pack(push)/pack(pop)."""
    text = re.sub(r'^(\s*)#\s*pragma\s+push\s*$', r'\1#pragma pack(push)', text, flags=re.M)
    # `typedef int code(...)` (no named parameter): Metrowerks accepts it; C17 spells it `()`.
    text = re.sub(r'^(?!\s*#)(.*)$', lambda m: re.sub(r'([\w)]\s*)\(\s*\.\.\.\s*\)', r'\1()', m.group(1)), text, flags=re.M)
    text = re.sub(r'^(\s*)#\s*pragma\s+pop\s*$', r'\1#pragma pack(pop)', text, flags=re.M)
    # VU0 register clobbers (`"$vf2"`) in inline assembly: clang's MIPS target does not know them.
    # Such functions stay guest code (inline assembly); clang only has to parse them.
    vu = r'"\$?(?:v[fi]\d+|Q|ACC|I|R|P)"'
    text = re.sub(r',\s*' + vu, '', text)
    text = re.sub(vu + r'\s*,\s*', '', text)
    text = re.sub(r':\s*' + vu + r'\s*\)', ':)', text)
    # `extern const void x[];` (an address only): Metrowerks accepts arrays of void; read as bytes.
    text = re.sub(r'\b(extern\s+(?:const\s+)?)void(\s+[A-Za-z_]\w*\s*\[\s*\])', r'\1unsigned char\2', text)
    # `struct X { ... } __attribute__((aligned(N)));` (no declarator): GCC and Metrowerks appertain
    # the trailing attribute to the record -- sizeof includes the alignment padding -- while clang
    # applies it to no declarator and keeps the natural size. Moved to the tag, clang reads the
    # record the way the PS2 build laid it out (h_cdvd.c's quadword position record).
    text = move_trailing_record_aligned(text)
    return hoist_block_externs(knr_to_prototypes(text))


TRAILING_ALIGNED = re.compile(r'\}\s*(__attribute__\s*\(\(\s*(?:__)?aligned(?:__)?\s*\(\s*(\d+)\s*\)\s*\)\))\s*;')


def move_trailing_record_aligned(text: str) -> str:
    """`struct X\n{ ... }\n__attribute__((aligned(N)));` becomes `struct __attribute__((aligned(N))) X\n{ ... };`.
    Only the record definition without a declarator matches (a `typedef`/variable name between the
    `}` and the attribute applies to that name instead; those keep their spelling)."""
    out, i = [], 0
    while True:
        m = TRAILING_ALIGNED.search(text, i)
        if not m:
            out.append(text[i:])
            break
        # The '{' matching the '}' at m.start().
        depth, k = 1, m.start() - 1
        while k >= 0 and depth:
            if text[k] == '}':
                depth += 1
            elif text[k] == '{':
                depth -= 1
            k -= 1
        if depth or k < 0:
            out.append(text[i:m.end()])
            i = m.end()
            continue
        open_brace = k + 1
        # The record head: `struct`/`union` and the tag, straight before the '{'.
        k = open_brace - 1
        while k >= 0 and text[k] in ' \t\r\n':
            k -= 1
        name_end = k + 1
        while k >= 0 and (text[k].isalnum() or text[k] == '_'):
            k -= 1
        name_start = k + 1
        kw_end = k + 1
        while k >= 0 and text[k] in ' \t\r\n':
            k -= 1
        kw = text[max(0, k - 5):k + 1]
        if name_start == name_end or kw not in ('struct', 'union'):
            out.append(text[i:m.end()])
            i = m.end()
            continue
        name = text[name_start:name_end]
        kw_start = k + 1 - len(kw)
        out.append(text[i:kw_start])
        out.append(f'{kw} __attribute__((aligned({m.group(2)}))) {name}')
        out.append(text[name_end:m.start() + 1])  # the '{', body and '}'
        out.append(';')
        i = m.end()
    return ''.join(out)


KNR_DEF = re.compile(r'^([A-Za-z_][^;{}()\r\n]*?\b[A-Za-z_]\w*)[ \t]*\([ \t]*([A-Za-z_]\w*(?:[ \t]*,[ \t]*[A-Za-z_]\w*)*)[ \t]*\)[ \t]*\r?\n'
                     r'((?:[ \t]*[A-Za-z_][^;{}()\r\n]*;[ \t]*\r?\n)+)[ \t]*\{', re.M)


def knr_to_prototypes(text: str) -> str:
    """Old-style definitions (`f(a, b) int a; char* b; {`), which C++ does not have, written as
    prototypes with the same parameter types. Only the definition's own spelling changes."""
    def one(m):
        head, names, decls = m.group(1), [x.strip() for x in m.group(2).split(',')], m.group(3)
        if re.search(r'\b(void|return|if|while|for|switch|else)\s*$', head) or head.split()[-1] in ('if', 'while', 'for', 'switch', 'return'):
            return m.group(0)
        typed = {}
        for d in decls.split(';'):
            d = d.strip()
            if not d:
                continue
            parts = [x.strip() for x in d.split(',')]
            fm = re.match(r'^(.*?)(\**)\s*([A-Za-z_]\w*)\s*((?:\[[^\]]*\])*)$', parts[0])
            if not fm or not fm.group(1).strip():
                return m.group(0)
            base = fm.group(1).strip()
            typed[fm.group(3)] = f'{base} {fm.group(2)}{fm.group(3)}{fm.group(4)}'
            for x in parts[1:]:
                xm = re.match(r'^(\**)\s*([A-Za-z_]\w*)\s*((?:\[[^\]]*\])*)$', x)
                if not xm:
                    return m.group(0)
                typed[xm.group(2)] = f'{base} {xm.group(1)}{xm.group(2)}{xm.group(3)}'
        if set(typed) - set(names):
            return m.group(0)
        # An old-style parameter arrives promoted (a u8 as an int) and the body narrows it: the
        # prototype takes the promoted type and the body declares the narrow one from it.
        narrow = ('u8', 's8', 'u16', 's16', 'char', 'short', 'signed char', 'unsigned char',
                  'unsigned short', 'short int', 'unsigned short int')
        params, locals_ = [], []
        for n in names:
            d = typed.get(n, f'int {n}')
            base = d[:-len(n)].strip()
            if base in narrow:
                params.append(f'int {n}_promoted')
                locals_.append(f'{base} {n} = ({base}){n}_promoted;')
            elif base in ('float', 'f32'):
                return m.group(0)  # promoted to double: not handled
            else:
                params.append(d)
        eol = '\r\n' if '\r\n' in m.group(0) else '\n'
        nl = decls.count('\n') + 1  # keep the line count (clang's line numbers stay upstream's)
        return f'{head}({", ".join(params)})' + eol * nl + '{ ' + ' '.join(locals_)
    return KNR_DEF.sub(one, text)


def rename_clashing_tags(work: Path) -> list[str]:
    """C keeps structure tags apart from typedef names; C++ does not. Where upstream has a
    `struct X { ... }` and also a typedef `X` naming another type (MtScene: a 0xC-byte twin layout
    and the 0xB0-byte scene), the tag becomes `X_tag` in the working copy."""
    files = [p for p in list(work.glob('include/**/*.h')) + list(work.glob('src/**/*.[ch]'))]
    texts = {p: p.read_bytes().decode('latin-1') for p in files}
    tags, tdefs = set(), {}
    for t in texts.values():
        tags.update(m.group(1) for m in re.finditer(r'(?<!typedef )\bstruct\s+([A-Za-z_]\w*)\s*\{', t))
        for m in re.finditer(r'typedef\s+struct\s*([A-Za-z_]\w*)?\s*\{', t):
            i, d, j = m.end() - 1, 0, m.end() - 1
            for j in range(i, len(t)):
                if t[j] == '{':
                    d += 1
                elif t[j] == '}':
                    d -= 1
                    if d == 0:
                        break
            n = re.match(r'\s*([A-Za-z_]\w*)', t[j + 1:])
            if n:
                tdefs.setdefault(n.group(1), set()).add(m.group(1))
        for m in re.finditer(r'typedef\s+struct\s+([A-Za-z_]\w*)\s+([A-Za-z_]\w*)\s*;', t):
            tdefs.setdefault(m.group(2), set()).add(m.group(1))
    clash = sorted(x for x in tags if x in tdefs and any(tg != x for tg in tdefs[x]))
    for x in clash:
        pat = re.compile(rf'\bstruct\s+{x}\b')
        for p, t in texts.items():
            if pat.search(t):
                texts[p] = pat.sub(f'struct {x}_tag', t)
                p.write_bytes(texts[p].encode('latin-1'))
    return clash


def hoist_block_externs(text: str) -> str:
    """A block-scope `extern s16 DAT_0095b730[];` names guest data, which the converter maps at
    file scope only: the declaration moves to the start of the enclosing function's first line
    (the line count stays, so clang's locations still match the upstream file)."""
    lines = text.split('\n')
    pat = re.compile(r'^([ \t]+)(extern\s+[^();{}=]+;)[ \t]*(\r?)$')
    for i, line in enumerate(lines):
        m = pat.match(line)
        if not m:
            continue
        k = i - 1
        while k >= 0 and lines[k].rstrip('\r') != '{':
            k -= 1
        k -= 1
        while k > 0 and lines[k][:1] in (' ', '\t'):
            k -= 1
        if k < 0 or not re.match(r'[A-Za-z_]', lines[k]):
            continue
        lines[i] = m.group(1) + m.group(3)
        lines[k] = m.group(2) + ' ' + lines[k]
    return '\n'.join(lines)


def apply_region_patches(work: Path, path: Path):
    """The target executable's own code where it differs from the USA code upstream matches.
    Every patch must match its text exactly once, or the conversion stops; a patch with
    "all": true replaces every occurrence (same difference in several branches)."""
    spec = json.loads(path.read_text(encoding='utf-8'))
    for p in spec['patches']:
        f = work / p['file']
        text = f.read_bytes().decode('latin-1')
        if p.get('all'):
            if text.count(p['find']) < 1:
                if text.count(p['replace']) >= 1:
                    continue  # applied (the mirror kept it)
                raise SystemExit(f"region patch for {p['function']}: text found 0 times in {p['file']}")
            f.write_bytes(text.replace(p['find'], p['replace']).encode('latin-1'))
            continue
        if text.count(p['find']) != 1:
            if text.count(p['replace']) == 1:
                continue  # applied (the mirror kept it)
            raise SystemExit(f"region patch for {p['function']}: text found {text.count(p['find'])} times in {p['file']}")
        f.write_bytes(text.replace(p['find'], p['replace']).encode('latin-1'))


def prepare_mirror(up: Path, work: Path) -> Path:
    """A normalized copy of the upstream include/ and src/ trees (config/ is read from upstream)."""
    for sub, pats in (('include', ('*.h',)), ('src', ('*.c', '*.h', '*.inc'))):
        for pat in pats:
            for p in (up / sub).rglob(pat):
                rel = p.relative_to(up)
                dst = work / rel
                raw = p.read_bytes()
                text = normalize_source(raw.decode('latin-1')).encode('latin-1')
                if dst.exists() and dst.read_bytes() == text:
                    continue
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(text)
    return work


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--upstream', type=Path, required=True)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--elf', type=Path, help='executable whose string addresses to tabulate')
    ap.add_argument('--eur-symbols', type=Path, help='its function map (symbol_addrs_sles55354.txt)')
    ap.add_argument('--strings-out', type=Path, help='where to write the string table (.inc); the address tables go beside it')
    ap.add_argument('--eur-data', type=Path, help='its data map (data_addrs_sles55354.txt)')
    ap.add_argument('--region-patches', type=Path,
                    help='region differences to apply (region_sles55354.json): where the target executable differs from upstream')
    ap.add_argument('--work', type=Path, help='scratch directory for the normalized upstream copy '
                    '(default: <out>/../.port-work)')
    ap.add_argument('--extra-placements', type=Path,
                    help='reviewed function placements supplementing the map (func_placements_sles55354.json): '
                         'functions the map does not know (upstream defines them only in src/), placed by '
                         'tools/scripts/eur_func_match.py and hand-reviewed')
    ap.add_argument('units', nargs='+')
    args = ap.parse_args()

    usa_data = load_usa_data_symbols(args.upstream)
    work = prepare_mirror(args.upstream, args.work or (args.out.parent / '.port-work'))
    renamed_tags = rename_clashing_tags(work)
    if args.region_patches:
        apply_region_patches(work, args.region_patches)
    conv = Converter(work, args.out, usa_data)
    if args.region_patches:
        for g in json.loads(args.region_patches.read_text(encoding='utf-8')).get('keep_as_guest', []):
            conv.region_guest[g['function']] = g['reason']
    conv.config_root = args.upstream
    if args.eur_data:
        conv.exe_data = set(load_data_map(args.eur_data))
    # Constants the converted units define: a header's `extern const` of one of them keeps naming
    # the host definition (a shared header is edited once, for every unit).
    for u in args.units:
        srcs = [work / 'src' / u]
        try:
            first = srcs[0].read_text(encoding='latin-1')
        except OSError:
            continue
        for inc in re.findall(r'^\s*#\s*include\s+"([^"]+\.c)"', first, re.M):
            srcs.append((srcs[0].parent / inc))
        for p_ in srcs:
            try:
                t_ = p_.read_text(encoding='latin-1')
            except OSError:
                continue
            for m in re.finditer(r'^(?:static\s+)?const\s+[\w\s\*]+?\b([A-Za-z_]\w*)\s*(?:\[[^\]]*\]\s*)*=', t_, re.M):
                conv.const_defined_all.add(m.group(1))
    failed = []
    for u in args.units:
        print(f'converting {u}')
        try:
            conv.convert_unit(u)
        except UnitFailed as ex:
            print(str(ex)[:2000])
            failed.append(u)
    args.units = [u for u in args.units if u not in failed]
    conv.report['units_failed'] = failed
    conv.place_alignments()
    write_outputs(conv, args)
    return 0


def write_outputs(conv: Converter, args):
    up, out = conv.up, args.out
    out.mkdir(parents=True, exist_ok=True)
    touched = set(conv.edits)
    for units in conv.unit_files.values():
        touched |= units
    # Headers reached by the units are copied even without edits, so the tree is complete.
    # The whole include tree: headers that declare nothing the AST shows (macros only) are needed too.
    include_files = {p.relative_to(up).as_posix() for p in (up / 'include').rglob('*.h')}
    include_files |= {f for f in conv.all_files | touched if f.startswith('include/')}
    usa_of_fn = {}
    for name, info in conv.ported.items():
        if info.get('usa') is not None:
            usa_of_fn[name] = info['usa']
    sym_fn = load_usa_functions(getattr(conv, 'config_root', up))

    def fn_usa(name):
        a = usa_of_fn.get(name) or sym_fn.get(name)
        if a is None:  # FUN_0017e480: Ghidra's names carry the USA address
            m = re.fullmatch(r'(?:FUN|func)_([0-9A-Fa-f]{8})', name)
            a = int(m.group(1), 16) if m else None
        return a

    # Function references as values.
    for f, fe in conv.edits.items():
        for e in fe.edits:
            m = re.fullmatch(r'P3G_FN\((\w+)\)', e.text)
            if m:
                a = fn_usa(m.group(1))
                e.text = f'(::p3g::FnRef{{0x{a:08X}u, "{m.group(1)}"}})' if a else f'P3G_NO_ADDRESS_{m.group(1)}'
                if a:
                    conv.used_fn.add(a)
                if not a:
                    conv.report['function_value_without_address'].append(m.group(1))

    # Variadic thunks: call sites renamed to the template.
    variadic_thunks = set()
    # A unit declares a function variadic (upstream's lazy `f(int, ...)`) while the defining
    # unit's declaration - and the conversion - has fixed parameters: C++ mangles the two
    # apart, so that unit's calls cannot be direct. They go through a per-unit template thunk
    # (this unit's fixed parameters, then the rest) calling the guest entry point, which is
    # bound to the converted function, so it still runs as C++ when bound.
    per_unit_variadic: dict[str, set] = {}

    def rename_unit_sites(name, sites, units):
        for u in units:
            ufiles = conv.unit_files.get(u, set())
            hit = False
            for f, n in sites:
                if f in ufiles:
                    s = n.span()
                    if s:
                        conv.ed(f).add(s[1], s[2], f'{name}_vthunk')
                        hit = True
            if hit:
                per_unit_variadic.setdefault(u, set()).add(name)

    for name, sites in conv.call_sites.items():
        info = conv.ported.get(name)
        cinfo = conv.called.get(name, {})
        if name in HOST_LIBC:
            continue
        var_units = [u for u, d in conv.called_here.items() if d.get(name, {}).get('variadic')]
        if info and not info.get('excluded'):
            # Converted: only the units that declare it variadic need the template thunk.
            if var_units:
                rename_unit_sites(name, sites, var_units)
            continue
        if cinfo.get('variadic') or (info and info.get('variadic')):
            variadic_thunks.add(name)
            for f, n in sites:
                s = n.span()
                if s:
                    conv.ed(f).add(s[1], s[2], f'{name}_vthunk')
        elif var_units:
            # Excluded or guest, with a fixed global declaration, but some unit declares it
            # variadic: that unit still needs its own template thunk.
            rename_unit_sites(name, sites, var_units)

    for f in sorted(include_files | set().union(*conv.unit_files.values()) | set(conv.edits)):
        text = conv.src_text(f)
        if f in conv.edits:
            text = conv.edits[f].apply(text)
        text = cxx_fixups(text)
        text = rename_keywords(text)
        dst = out / f
        if f.startswith('src/') and any(f == f'src/{u}' for u in conv.unit_files):
            continue  # unit main files are written below
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(text.encode('latin-1'))


    registry = []
    for unit, files in conv.unit_files.items():
        main = f'src/{unit}'
        stem = re.sub(r'\W', '_', unit.rsplit('.', 1)[0])
        # Functions upstream calls without a declaration (C's implicit int f()): declared here.
        for name, cinfo in conv.called.items():
            if cinfo.get('lazy') and cinfo.get('type') is None and cinfo.get('qual') and name not in conv.defined:
                try:
                    cinfo['type'] = parse_type(cinfo['qual'])
                    cinfo['types'] = Types()
                    cinfo['implicit'] = True
                    cinfo['noproto'] = bool(re.search(r'\(\)\s*$', cinfo['qual']))
                except Exception:
                    pass
        implicit_decls = []
        for name, cinfo in sorted(conv.called.items()):
            pinfo = conv.ported.get(name)
            if pinfo and not pinfo.get('excluded') and name in conv.unit_callees.get(unit, set()) \
                    and name not in conv.unit_declared.get(unit, set()) and pinfo['file'] not in files:
                # Defined by another converted unit, called here without a declaration.
                cinfo = {'type': pinfo['type'], 'types': pinfo['types']}
            elif pinfo and pinfo['file'] in files and name in conv.unit_callees.get(unit, set()) \
                    and conv.called_here.get(unit, {}).get(name, {}).get('noproto'):
                # Defined in this unit and declared `f();` by a header: C++ needs the prototype
                # before the calls that come ahead of the definition.
                cinfo = {'type': pinfo['type'], 'types': pinfo['types']}
            elif not (cinfo.get('implicit') and cinfo.get('type') is not None and name in conv.unit_callees.get(unit, set())
                      and name not in conv.defined and name not in HOST_LIBC and not cinfo.get('noproto')):
                continue
            if True:
                t = cinfo['types']
                ps = ', '.join(t.render(p, False) for p in cinfo['type'].params)
                decl = f'{t.render(cinfo["type"].ret, False)} {name}({ps});  // implicit in the C'
                conv.report.setdefault('implicit_declaration', []).append(name)
                # Right before the first function that calls it: its types may be the unit's own.
                at = None
                for sf, sn in conv.call_sites.get(name, []):
                    if sf != main:
                        continue
                    a = sn.parent
                    while a is not None and a.kind != 'FunctionDecl':
                        a = a.parent
                    if a is not None and a.begin.offset is not None and not a.begin.macro:
                        at = a.begin.offset if at is None else min(at, a.begin.offset)
                if at is None:
                    implicit_decls.append(decl)
                else:
                    src_ = conv.src_text(main)
                    at = src_.rfind('\n', 0, at) + 1  # line start (before a `static`)
                    conv.ed(main).add(at, at, decl + '\n', -1000)
        # A block-scope `extern void f(...);` names a non-inline function in C++, and the thunk
        # defined later is inline: the declaration moves before the function, spelled to match.
        for n in conv.block_fn_decls.get(unit, []):
            a = n.parent
            while a is not None and a.kind != 'FunctionDecl':
                a = a.parent
            if a is None or (conv.ported.get(a.name) or {}).get('excluded') or a.begin.macro or a.begin.offset is None:
                continue
            name = n.name
            pinfo = conv.ported.get(name)
            if (pinfo and not pinfo.get('excluded')) or name in conv.defined:
                prefix = ''
            else:
                prefix = 'static ' if (conv.called.get(name) or {}).get('static') else 'inline '
            try:
                ft_ = parse_type(n.qual)
            except Exception:
                continue
            ti = (conv.called.get(name) or pinfo or {}).get('types') or Types()
            if not isinstance(ft_, Function):
                continue
            ps_ = ', '.join(ti.render(x, False) for x in ft_.params)
            decl = f'{prefix}{ti.render(ft_.ret, False)} {name}({ps_});  // declared inside a function in the C'
            ds = n.parent.span()
            src_ = conv.src_text(main)
            if ds is None or src_[ds[1]:ds[2]].count(';') > 1 or len([c for c in n.parent.children]) != 1:
                continue
            conv.ed(main).add(ds[1], ds[2] + (1 if src_[ds[2]:ds[2] + 1] == ';' else 0), '/* declaration moved before the function */')
            at = src_.rfind('\n', 0, a.begin.offset) + 1
            conv.ed(main).add(at, at, decl + '\n', -1000)
        text = conv.src_text(main)
        if main in conv.edits:
            text = conv.edits[main].apply(text)
        text = cxx_fixups(text)
        body = rename_keywords(text)

        def after_includes(text, decls):
            if not decls:
                return text
            # After the includes that precede the first function body (some units include data
            # tables further down).
            first_body = re.search(r'^\{', text, re.M)
            limit = first_body.start() if first_body else len(text)
            incs = [m for m in re.finditer(r'^\s*#\s*include\b.*$', text, re.M) if m.start() < limit]
            at = incs[-1].end() + 1 if incs else 0
            return text[:at] + '\n'.join(decls) + '\n' + text[at:]
        body = after_includes(body, implicit_decls)
        lines = [
            f'// Converted from Megami-Decomps/p3fes-decomp (CC0) src/{unit} by tools/game-port/port_units.py.',
            '// Generated: edit the converter or the upstream source, not this file (docs/native-game-code.md).',
            '#include "p3fes/game/port/p3g_prelude.hpp"',
            '',
            'namespace p3g::game {',
            '',
            body,
            '',
            '// ---- calls into functions that have no C++ version yet (they run on the interpreter) ----',
        ]
        thunks = []
        early_thunks = []  # needed before the body (templates the body calls)
        candidates = dict(conv.called)
        for name in variadic_thunks:  # an excluded variadic function: its callers use the template
            if name in conv.ported:
                candidates[name] = conv.ported[name]
        for name in list(candidates):
            here = conv.called_here.get(unit, {}).get(name)
            if here is not None and here.get('type') is not None and not here.get('lazy'):
                candidates[name] = here
        for name, cinfo in sorted(candidates.items()):
            # Declared here as `f();` without a prototype: in C++ that names a zero-argument f, and
            # the parameter types may not be visible in this unit, so the call goes through the
            # guest entry point (bound to the converted function, so it still runs as C++).
            here_ = conv.called_here.get(unit, {}).get(name, {})
            elsewhere = name in conv.ported and conv.ported[name]['file'] not in files
            noproto_here = bool(here_.get('noproto')) and elsewhere
            # An excluded function's guest-call stub lives in its own unit's C++, so a call from
            # another unit resolves only if this unit sees a declaration of it (a header); an
            # implicit call (no declaration anywhere in this unit) needs this unit's own thunk.
            excluded_undeclared = bool(elsewhere and conv.ported[name].get('excluded')
                                      and name not in conv.unit_declared.get(unit, set())
                                      and conv.ported[name]['file'] not in files)
            # Declared here with other types than its definition (headers disagree: `func_003bd890`
            # returns a CalendarDateTable* in one, a ComuTableRef* in another). The call keeps
            # this unit's types and goes through the guest entry point. MSVC names the two
            # functions apart by their types; on other compilers this needs a distinct name.
            mismatch_here = False
            if elsewhere and not noproto_here and here_.get('type') is not None and not conv.ported[name].get('excluded'):
                try:
                    mismatch_here = canon_type(here_['type'], here_['types']) != \
                        canon_type(conv.ported[name]['type'], conv.ported[name]['types'])
                except Exception:
                    mismatch_here = False
            if name in conv.ported and not conv.ported[name].get('excluded') and not noproto_here and not mismatch_here \
                    and name not in per_unit_variadic.get(unit, set()):
                continue
            if name in conv.ported and name not in variadic_thunks and not noproto_here and not mismatch_here \
                    and name not in per_unit_variadic.get(unit, set()) and not excluded_undeclared:
                continue  # excluded: its own body became a thunk
            if name in HOST_LIBC or cinfo.get('lazy') and name not in conv.call_sites:
                continue
            if name in conv.defined and name not in variadic_thunks and not mismatch_here \
                    and name not in per_unit_variadic.get(unit, set()) and not excluded_undeclared:
                continue
            if name not in conv.unit_callees.get(unit, set()):
                continue
            ft = cinfo.get('type')
            if ft is None:
                continue
            types = cinfo['types']
            usa = fn_usa(name)
            ret = types.render(ft.ret, False)
            ps = [types.render(p, False) for p in ft.params]
            decl_params = ', '.join(f'{p} p{i}' for i, p in enumerate(ps))
            args_ = ''.join(f', p{i}' for i in range(len(ps)))
            addr = f'::p3g::fnAddress<0x{usa:08X}u>("{name}")' if usa else f'(::p3g::fail("{name}: no upstream address"), 0u)'
            if usa:
                conv.used_fn.add(usa)
            call = f'::p3g::callGuest<{ret}>({addr}, "{name}"{args_})'
            rkw = 'return ' if ret != 'void' else ''
            st = 'static ' if cinfo.get('static') else 'inline '
            by_value = [x for x in list(ft.params) + [ft.ret] if isinstance(types.resolve(x), Named) and
                        re.match(r'(const )?(struct|union) ', types.resolve(x).spec)]
            if by_value:
                continue  # its callers stay guest code (exclusion), so no call is generated
            if name not in conv.unit_declared.get(unit, set()) and name not in variadic_thunks:
                # Called here without a prototype (C's implicit `int f()`): any arguments, int result.
                ret, rkw = 'int', 'return '
            if cinfo.get('noproto') or (name not in conv.unit_declared.get(unit, set()) and name not in variadic_thunks):
                # `int f();` in C takes any arguments; C++ reads it as no arguments.
                if not noproto_here:  # a converted f() of its own exists: the template covers f()
                    thunks.append(f'{st}{ret} {name}() {{ {rkw}::p3g::callGuest<{ret}>({addr}, "{name}"); }}')
                early_thunks.append(f'template <typename... V> {ret} {name}(V... v) {{ {rkw}::p3g::callGuest<{ret}>({addr}, "{name}", v...); }}')
            elif name in variadic_thunks or name in per_unit_variadic.get(unit, set()):
                tp = decl_params + (', ' if decl_params else '') + 'V... v'
                early_thunks.append(f'template <typename... V> {ret} {name}_vthunk({tp}) {{ {rkw}::p3g::callGuest<{ret}>({addr}, "{name}"{args_}, v...); }}')
            else:
                thunks.append(f'{st}{ret} {name}({decl_params}) {{ {rkw}{call}; }}')
        if early_thunks:
            k = lines.index(body)
            lines[k] = after_includes(body, early_thunks)
        lines += thunks
        lines += ['', '// ---- layout checks: the PS2 layout of every structure (clang, mipsel) ----']
        lines += conv.layouts.get(unit, [])
        lines += ['', '// ---- entries from guest code ----']
        entries = []
        for name, info in sorted(conv.ported.items(), key=lambda kv: kv[1].get('usa') or 0):
            if info['file'] not in files or info.get('excluded') or info.get('usa') is None:
                continue
            ft: Function = info['type']
            types = info['types']
            ret = types.render(ft.ret, False)
            body_ = ['::p3g::GuestScope scope(g);', '::p3g::Adapter a{g};']
            argn = []
            for i, p in enumerate(ft.params):
                body_.append(f'auto x{i} = a.arg<{types.render(p, False)}>();')
                argn.append(f'x{i}')
            call = f'{name}({", ".join(argn)})'
            body_.append(f'a.ret({call});' if ret != 'void' else f'{call};')
            lines.append(f'static void enter_{name}(p3fes::hle::Guest& g) {{ ' + ' '.join(body_) + ' }')
            rr = types.resolve(ft.ret)
            is_float = isinstance(rr, Named) and rr.spec in ('float', 'const float')  # a float result is in $f0
            entries.append(f'    {{0x{info["usa"]:08X}u, "{name}", {"true" if ret != "void" else "false"}, &enter_{name}'
                           f'{", true" if is_float else ""}}},')
        lines.append(f'extern const ::p3g::PortedFunction kPorted_{stem}[] = {{')
        lines += entries or ['    {0, nullptr, false, nullptr},']
        lines.append('};')
        lines.append(f'extern const std::size_t kPortedCount_{stem} = {len(entries)};')
        lines += ['', '} // namespace p3g::game', '']
        dst = out / f'src/{unit.rsplit(".", 1)[0]}.cpp'
        dst.parent.mkdir(parents=True, exist_ok=True)
        out_text = re.sub(r'\bbool\b', 'cbool', '\n'.join(lines))  # the generated parts too (cxx_fixups)
        dst.write_bytes(rename_keywords_safe(out_text).encode('latin-1'))
        registry.append(stem)

    reg = ['// Generated by tools/game-port/port_units.py: the converted units and their functions.',
           '#include "p3fes/game/port/p3g.hpp"', '#include "p3fes/game/port/ported.hpp"', '',
           'namespace p3g::game {']
    for s in registry:
        reg.append(f'extern const ::p3g::PortedFunction kPorted_{s}[];')
        reg.append(f'extern const std::size_t kPortedCount_{s};')
    reg += ['}', '', 'namespace p3g {', '', 'std::vector<PortedUnit> portedUnits()', '{', '    return {']
    for s, u in zip(registry, conv.unit_files):
        reg.append(f'        {{"{u}", game::kPorted_{s}, game::kPortedCount_{s}}},')
    reg += ['    };', '}', '', '} // namespace p3g', '']
    (out / 'ported.cpp').write_text('\n'.join(reg), encoding='utf-8')

    if args.elf and args.eur_symbols:
        write_string_table(conv, args)
        write_address_tables(conv, args)

    rep = {k: v for k, v in conv.report.items()}
    rep['ported'] = sorted(n for n, i in conv.ported.items() if not i.get('excluded'))
    rep['units'] = list(conv.unit_files)
    (out / 'report.json').write_text(json.dumps(rep, indent=1), encoding='utf-8')
    for k, v in conv.report.items():
        print(f'  {k}: {len(v)}')
    print(f'  ported functions: {len(rep["ported"])}')


def write_string_table(conv: Converter, args):
    """(function USA entry, literal) -> the executable's address of that literal: an address the
    European function forms that holds exactly those bytes and a terminating zero."""
    import bisect
    from eur_data_map import Elf, formed_addresses, load_eur_functions
    elf = Elf(args.elf.read_bytes())
    starts, usa_to_eur = load_eur_functions(args.eur_symbols)
    rows, missing = [], []
    for usa, value in sorted(conv.strings):
        e = usa_to_eur.get(usa)
        found = None
        if e is not None:
            i = bisect.bisect_right(starts, e)
            end = starts[i] if i < len(starts) else e + 0x4000
            for a in sorted(formed_addresses(elf, e, min(end, e + 0x10000))):
                ok = True
                for k, ch in enumerate(value + b'\0'):
                    w = elf.word((a + k) & ~3)
                    if w is None or (w >> (8 * ((a + k) & 3))) & 0xFF != ch:
                        ok = False
                        break
                if ok:
                    found = a
                    break
        if found is None:
            missing.append(f'0x{usa:08X} {value!r}')
            continue
        lit = ''.join(chr(c) if 32 <= c < 127 and c not in (34, 92) else f'\\{c:03o}' for c in value)
        rows.append(f'{{0x{usa:08X}u, 0x{found:08X}u, "{lit}"}},')
    args.strings_out.parent.mkdir(parents=True, exist_ok=True)
    args.strings_out.write_text('// Generated by tools/game-port/port_units.py: string literals of converted functions\n'
                                '// {function (USA entry), address in this executable, text}.\n' +
                                '\n'.join(['{0x00000000u, 0x00000000u, ""},  // (keeps the table non-empty)'] + rows) + '\n',
                                encoding='utf-8')
    conv.report['string_not_found'] = missing


def load_data_map(path: Path) -> dict[int, int]:
    """USA -> executable data addresses from data_addrs_<exe>.txt (eur_data_map.py)."""
    out = {}
    pat = re.compile(r'^\S+ = 0x([0-9A-Fa-f]+); // type:data ref:0x([0-9A-Fa-f]+)')
    for line in path.read_text(encoding='utf-8').splitlines():
        m = pat.match(line)
        if m:
            out[int(m.group(2), 16)] = int(m.group(1), 16)
    return out


def write_address_tables(conv: Converter, args):
    """USA -> executable addresses of the functions and data the converted code names."""
    from eur_data_map import load_eur_functions
    _starts, usa_to_eur = load_eur_functions(args.eur_symbols)
    data_map = load_data_map(args.eur_data)
    out_dir = args.strings_out.parent
    usa_to_eur = dict(usa_to_eur)
    place_unmapped_functions(conv, args, usa_to_eur)
    fn_rows = [f'{{0x{u:08X}u, 0x{usa_to_eur[u]:08X}u}},' for u in sorted(conv.used_fn) if u in usa_to_eur]
    data_rows = [f'{{0x{u:08X}u, 0x{data_map[u]:08X}u}},' for u in sorted(conv.used_data) if u in data_map]
    conv.report['function_not_in_executable_map'] = [f'0x{u:08X}' for u in sorted(conv.used_fn) if u not in usa_to_eur]
    conv.report['data_not_in_executable_map'] = [f'0x{u:08X}' for u in sorted(conv.used_data) if u not in data_map]
    head = '// Generated by tools/game-port/port_units.py: {USA address, address in this executable}.\n'
    sentinel = '{0x00000000u, 0x00000000u},  // (keeps the table non-empty)'
    (out_dir / 'port_functions.inc').write_text(head + '\n'.join([sentinel] + fn_rows) + '\n', encoding='utf-8')
    (out_dir / 'port_data.inc').write_text(head + '\n'.join([sentinel] + data_rows) + '\n', encoding='utf-8')


def place_unmapped_functions(conv: Converter, args, usa_to_eur: dict):
    """Functions the converted code names that the function map leaves unplaced (near insertions):
    between two mapped neighbours with the same offset, the function takes it ('interpolated');
    otherwise, when the converted callers' European code calls exactly one address between the
    neighbours' European entries, that address ('call_site')."""
    import bisect
    from eur_data_map import Elf, load_eur_functions
    elf = Elf(args.elf.read_bytes())
    starts, _ = load_eur_functions(args.eur_symbols)
    placed = []
    # Reviewed alignments from tools/scripts/eur_func_match.py (stretches the map cannot place:
    # the map only knows upstream's symbol_addrs.txt functions; the stretch between two mapped
    # neighbours can hold more of them than the map knows, and insertions break the span rules).
    if getattr(args, 'extra_placements', None) and args.extra_placements and args.extra_placements.exists():
        for p in json.loads(args.extra_placements.read_text(encoding='utf-8'))['placements']:
            u, e = int(p['usa'], 16), int(p['eur'], 16)
            if u in usa_to_eur:
                continue  # the map is stronger evidence than the alignment
            usa_to_eur[u] = e
            placed.append(f"{p['usa']} -> {p['eur']} aligned: {p['evidence'][:72]}")
    mapped = sorted(usa_to_eur)
    callers = [i['usa'] for i in conv.ported.values() if i.get('usa') in usa_to_eur]
    targets = set()
    for u in callers:
        e = usa_to_eur[u]
        j = bisect.bisect_right(starts, e)
        end = starts[j] if j < len(starts) else e + 0x4000
        for a in range(e, min(end, e + 0x10000), 4):
            w = elf.word(a)
            if w is not None and w >> 26 == 3:
                targets.add((w & 0x3FFFFFF) << 2)
    for u in sorted(conv.used_fn):
        if u in usa_to_eur:
            continue
        i = bisect.bisect_left(mapped, u)
        if i == 0 or i == len(mapped):
            continue
        lo, hi = mapped[i - 1], mapped[i]
        dl, dh = usa_to_eur[lo] - lo, usa_to_eur[hi] - hi
        if dl == dh:
            usa_to_eur[u] = u + dl
            placed.append(f'0x{u:08X} -> 0x{u + dl:08X} interpolated')
            continue
        cands = sorted(t for t in targets if usa_to_eur[lo] < t < usa_to_eur[hi])
        if len(cands) == 1:
            usa_to_eur[u] = cands[0]
            placed.append(f'0x{u:08X} -> 0x{cands[0]:08X} call_site')
    conv.report['functions_placed'] = placed


def rename_keywords_safe(text: str) -> str:
    return text  # unit bodies were renamed already; generated lines use no C++ keywords as names


def load_usa_functions(up: Path) -> dict[str, int]:
    out = {}
    pat = re.compile(r'^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*0x([0-9A-Fa-f]+);\s*//\s*type:func')
    # symbol_addrs.txt first; then the names upstream recovered from references (symbols_recovered.txt,
    # e.g. scePadGetState, which the C declares but the symbol table does not name).
    for cfg in ('config/symbol_addrs.txt', 'config/symbols_recovered.txt'):
        if not (up / cfg).exists():
            continue
        for line in (up / cfg).read_text(encoding='utf-8', errors='replace').splitlines():
            m = pat.match(line)
            if m:
                out.setdefault(m.group(1), int(m.group(2), 16))
    for p in (up / 'src').rglob('*.c'):
        t = p.read_text(encoding='latin-1')
        for m in re.finditer(r'^//\s*(?:FUN|func)_([0-9a-fA-F]{8})[^\n]*\n(?:#[^\n]*\n)?[^\n(]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(', t, re.M):
            out.setdefault(m.group(2), int(m.group(1), 16))
    for name in list(out):
        pass
    return out


def copy_reached_headers(conv: Converter, out: Path):
    # Headers with no edit are still needed: re-run the include scan from the unit ASTs' files.
    for f in conv.all_files:
        if not f.startswith('include/') or f in conv.edits:
            continue
        dst = out / f
        if dst.exists():
            continue
        text = rename_keywords(cxx_fixups(conv.src_text(f)))
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(text.encode('latin-1'))


if __name__ == '__main__':
    sys.exit(main())
