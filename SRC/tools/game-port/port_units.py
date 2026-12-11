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
    'toupper', 'tolower', 'isdigit', 'isalpha', 'isspace', 'sqrtf', 'sinf', 'cosf', 'tanf', 'atan2f', 'acosf',
    'asinf', 'atanf', 'fabsf', 'floorf', 'ceilf', 'powf', 'fmodf', 'expf', 'logf',
}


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
        args = [CLANG, *CLANG_ARGS, '-Xclang', '-ast-dump=json', '-Iinclude', '-Isrc', f'src/{unit}']
        p = subprocess.run(args, cwd=self.up, capture_output=True)
        if p.returncode != 0:
            raise SystemExit(f'clang failed on {unit}:\n{p.stderr.decode(errors="replace")[:4000]}')
        return json.loads(p.stdout)

    def uninitialized_reads(self, unit: str) -> dict[str, list[tuple[int, str]]]:
        """Reads of locals clang cannot prove initialized: file -> [(offset, variable)]. In the
        original such a read sees whatever its register or stack slot held, which C++ cannot
        reproduce, so a function with one stays guest code."""
        args = [CLANG, '-target', 'mipsel-none-elf', '-fsyntax-only', '-Wno-everything', '-Wuninitialized',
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
        args = [CLANG, *CLANG_ARGS, '-Xclang', '-fdump-record-layouts-complete', '-Iinclude', '-Isrc', f'src/{unit}']
        return subprocess.run(args, cwd=self.up, capture_output=True).stdout.decode(errors='replace')

    # ---------------------------------------------------------------------------------------
    def convert_unit(self, unit: str):
        tree = build_tree(self.clang_ast(unit))
        self.addressless = set()
        self.uninit = self.uninitialized_reads(unit)
        types = Types()
        nodes = list(walk(tree))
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

        for (f, _off), group in decl_groups.items():
            self.rewrite_group(f, group, types, unit_files, data)

        for n in nodes:
            f = self.rel(n.begin.file) if n.begin.file else None
            if n.kind == 'FunctionDecl':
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

        dump = self.clang_layouts(unit)
        self.record_alignment(nodes, dump)
        self.layouts[unit] = self.layout_checks(dump)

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
                if types.is_const(t) and not types.contains_pointer(t):
                    continue
                if f in unit_files or n.raw.get('storageClass') == 'extern' or file_scope:
                    guest.append((n, t))
            if guest:
                self.guest_data(f, src, group, parsed, guest, types, static_local, data)
                return

        mem = kind == 'FieldDecl' or kind == 'TypedefDecl' or file_scope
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
        if usa is None:
            self.report['data_without_address'].append(f'{f}: {name}')
            self.addressless.add(n.raw.get('id'))
            return
        if self.exe_data is not None and usa not in self.exe_data:
            # Known upstream, but not placed in this executable (eur_data_map.py left it out).
            self.report['data_not_placed'].append(f'{name} 0x{usa:08X}')
            self.addressless.add(n.raw.get('id'))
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
                    self.ed(f).add(bs[1], bs[2], '{ ' + self.thunk_body(info) + ' }  /* kept as guest code: ' + reason + ' */')
                self.report['excluded'].append(f'{name}: {reason}')
            self.ported[name] = info
        elif has_body:
            self.defined.add(name)
        else:
            old = self.called.get(name)
            if old is None or old.get('lazy') or (old.get('implicit') and not info['implicit']):
                self.called[name] = info

    def marker_address(self, f: str, n: Node):
        src = self.src_text(f)
        head = src[max(0, n.begin.offset - 300):n.begin.offset]
        m = list(re.finditer(r'//\s*(?:FUN|func)_([0-9a-fA-F]{8})', head))
        return int(m[-1].group(1), 16) if m else None

    def exclusion(self, n: Node, ft, types: Types, f: str) -> str | None:
        if any(c.kind in ('GCCAsmStmt', 'MSAsmStmt') for c in walk(n)):
            return 'inline assembly'
        if isinstance(ft, Function):
            if ft.variadic:
                return 'variadic'
            for p in list(ft.params) + [ft.ret]:
                r = types.resolve(p)
                if isinstance(r, Named) and re.match(r'(const )?(struct|union) ', r.spec) and p is not ft.ret:
                    return 'structure passed by value'
                if isinstance(r, Named) and re.match(r'(const )?(struct|union) ', r.spec) and p is ft.ret:
                    return 'structure returned by value'
                if isinstance(r, Named) and r.spec in ('double', 'long double'):
                    return 'double argument'
        sp = n.span()
        if sp:
            for off, var in self.uninit.get(f, []):
                if sp[1] <= off < sp[2]:
                    return f'reads {var} where it may be uninitialized'
        for c in walk(n):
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

    def decl_ref(self, n: Node, f: str, unit: str, in_unit: bool):
        ref = n.raw.get('referencedDecl', {})
        if ref.get('kind') != 'FunctionDecl':
            return
        p = n.parent
        # A direct call: the callee of a CallExpr through FunctionToPointerDecay.
        if p and p.kind == 'ImplicitCastExpr' and p.raw.get('castKind') == 'FunctionToPointerDecay' and \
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
    def layout_checks(self, dump: str) -> list[str]:
        out = []
        for block in dump.split('*** Dumping AST Record Layout')[1:]:
            lines = block.strip('\n').splitlines()
            if not lines:
                continue
            m = re.match(r'\s*0 \| (struct|union) ([A-Za-z_][A-Za-z0-9_]*)\s*$', lines[0])
            if not m:
                continue
            kind, name = m.groups()
            if name.startswith('__'):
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
    text = re.sub(r'^\s*typedef\s+[a-z0-9_ ]+\s+bool\s*;\s*$', '', text, flags=re.M)
    text = re.sub(r'^\s*#\s*define\s+(true|false|bool|NULL)\b.*$', '', text, flags=re.M)
    text = re.sub(r'^\s*#\s*define\s+offsetof\b.*$', '', text, flags=re.M)
    text = re.sub(r'^\s*typedef\s+[a-z0-9_ ]+\s+(size_t|ptrdiff_t|intptr_t|uintptr_t)\s*;\s*$', '', text, flags=re.M)
    return text


# =============================================================================================

def normalize_source(text: str) -> str:
    """Upstream text as clang and MSVC should read it: Metrowerks' `#pragma push`/`pop` save the
    pragma state (in practice the `pack` setting); clang and MSVC spell that pack(push)/pack(pop)."""
    text = re.sub(r'^(\s*)#\s*pragma\s+push\s*$', r'\1#pragma pack(push)', text, flags=re.M)
    return re.sub(r'^(\s*)#\s*pragma\s+pop\s*$', r'\1#pragma pack(pop)', text, flags=re.M)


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
    ap.add_argument('--work', type=Path, help='scratch directory for the normalized upstream copy '
                    '(default: <out>/../.port-work)')
    ap.add_argument('units', nargs='+')
    args = ap.parse_args()

    usa_data = load_usa_data_symbols(args.upstream)
    work = prepare_mirror(args.upstream, args.work or (args.out.parent / '.port-work'))
    conv = Converter(work, args.out, usa_data)
    conv.config_root = args.upstream
    if args.eur_data:
        conv.exe_data = set(load_data_map(args.eur_data))
    for u in args.units:
        print(f'converting {u}')
        conv.convert_unit(u)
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
    for name, sites in conv.call_sites.items():
        info = conv.ported.get(name)
        if info and not info.get('excluded'):
            continue
        cinfo = conv.called.get(name, {})
        if name in HOST_LIBC:
            continue
        if cinfo.get('variadic') or (info and info.get('variadic')):
            variadic_thunks.add(name)
            for f, n in sites:
                s = n.span()
                if s:
                    conv.ed(f).add(s[1], s[2], f'{name}_vthunk')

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
        text = conv.src_text(main)
        if main in conv.edits:
            text = conv.edits[main].apply(text)
        text = cxx_fixups(text)
        body = rename_keywords(text)
        stem = re.sub(r'\W', '_', unit.rsplit('.', 1)[0])
        # Functions upstream calls without a declaration (C's implicit int f()): declared here.
        for name, cinfo in conv.called.items():
            if cinfo.get('lazy') and cinfo.get('type') is None and cinfo.get('qual') and name not in conv.defined:
                try:
                    cinfo['type'] = parse_type(cinfo['qual'])
                    cinfo['types'] = Types()
                    cinfo['implicit'] = True
                except Exception:
                    pass
        implicit_decls = []
        for name, cinfo in sorted(conv.called.items()):
            if cinfo.get('implicit') and cinfo.get('type') is not None and name in conv.unit_callees.get(unit, set()) \
                    and name not in conv.defined and name not in HOST_LIBC:
                t = cinfo['types']
                ps = ', '.join(t.render(p, False) for p in cinfo['type'].params)
                implicit_decls.append(f'{t.render(cinfo["type"].ret, False)} {name}({ps});  // implicit in the C')
                conv.report.setdefault('implicit_declaration', []).append(name)
        lines = [
            f'// Converted from Megami-Decomps/p3fes-decomp (CC0) src/{unit} by tools/game-port/port_units.py.',
            '// Generated: edit the converter or the upstream source, not this file (docs/native-game-code.md).',
            '#include "p3fes/game/port/p3g_prelude.hpp"',
            '',
            'namespace p3g::game {',
            '',
            *implicit_decls,
            body,
            '',
            '// ---- calls into functions that have no C++ version yet (they run on the interpreter) ----',
        ]
        thunks = []
        for name, cinfo in sorted(conv.called.items()):
            if name in conv.ported and not conv.ported[name].get('excluded'):
                continue
            if name in conv.ported:
                continue  # excluded: its own body became a thunk
            if name in conv.defined or name in HOST_LIBC or cinfo.get('lazy') and name not in conv.call_sites:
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
            if name in variadic_thunks:
                tp = decl_params + (', ' if decl_params else '') + 'V... v'
                thunks.append(f'template <typename... V> {ret} {name}_vthunk({tp}) {{ {rkw}::p3g::callGuest<{ret}>({addr}, "{name}"{args_}, v...); }}')
            else:
                thunks.append(f'{st}{ret} {name}({decl_params}) {{ {rkw}{call}; }}')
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
            entries.append(f'    {{0x{info["usa"]:08X}u, "{name}", {"true" if ret != "void" else "false"}, &enter_{name}}},')
        lines.append(f'extern const ::p3g::PortedFunction kPorted_{stem}[] = {{')
        lines += entries or ['    {0, nullptr, false, nullptr},']
        lines.append('};')
        lines.append(f'extern const std::size_t kPortedCount_{stem} = {len(entries)};')
        lines += ['', '} // namespace p3g::game', '']
        dst = out / f'src/{unit.rsplit(".", 1)[0]}.cpp'
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(rename_keywords_safe('\n'.join(lines)).encode('latin-1'))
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
    placed = []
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
