#!/usr/bin/env python3
"""USA -> Europe map of the game's data addresses (SLUS_216.21 -> SLES_553.54).

The upstream decompilation (Megami-Decomps/p3fes-decomp, CC0) names its globals with USA addresses:
config/symbols_recovered.txt (recovered from matched-function relocations), the data lines of
config/symbol_addrs.txt, and address comments on file-scope definitions in src/ (`DatGlobal
gGlobalWork; // 00836200`). This tool finds where each one lives in the European executable.

Method (no USA executable needed):
 1. Every upstream function marker (`// FUN_xxxxxxxx`) gives a USA address and a body; the data
    symbols named in that body are what the function reaches.
 2. The function's European entry comes from config/symbol_addrs_sles55354.txt (`ref:` = USA
    address). Its body is decoded up to the next European function start, and every data address
    it forms is collected: `lui`+`addiu`/`ori`/load/store pairs (the address the instruction
    reaches, including a member displacement) and `$gp`-relative accesses ($gp = 0x007D4FF0, set by
    crt0).
 3. Each formed address A in a function that names symbol G is a vote for EUR(G) - USA(G) = A - G.
    Base addresses vote exactly; member accesses vote for delta + member offset, which scatters.
 4. A symbol's delta is accepted when one value leads with >= 2 votes from >= 2 functions, or with
    1 vote from the only function naming it, and it agrees with the data region's delta (data, like
    code, moves in runs: neighbours in USA order share a delta). Symbols with no exact vote take
    the delta of their accepted neighbours when one of their functions forms an address inside
    [EUR start, EUR start + span) for that delta (graded `neighbour_access`); otherwise they stay
    unmapped. Grades: `votes` (exact, several functions), `single` (exact, one function),
    `neighbour_access`, `interpolated` (no access seen, but between two mapped symbols with the
    same delta), `unmapped`.

Output lines: `name = 0xEUR; // type:data ref:0xUSA evidence:<grade> votes:<n>`.

usage: eur_data_map.py --upstream <p3fes-decomp> --symbols <symbol_addrs_sles55354.txt>
                       --elf <main.elf> --out <data_addrs_sles55354.txt> [--report <json>]
"""
from __future__ import annotations

import argparse
import bisect
import collections
import json
import re
import struct
import sys
from pathlib import Path

GP_EUR = 0x007D4FF0
IDENT = re.compile(r'[A-Za-z_][A-Za-z0-9_]*')


# --------------------------------------------------------------------------------------------
# Inputs

def load_usa_data_symbols(up: Path) -> dict[str, int]:
    syms: dict[str, int] = {}
    pat = re.compile(r'^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*0x([0-9A-Fa-f]+);\s*//\s*type:(\S+)')
    for f in ('config/symbols_recovered.txt', 'config/symbol_addrs.txt'):
        for line in (up / f).read_text(encoding='utf-8', errors='replace').splitlines():
            m = pat.match(line)
            if m and not m.group(3).startswith('func'):
                syms.setdefault(m.group(1), int(m.group(2), 16))
    # File-scope definitions with a trailing address comment.
    defn = re.compile(r'^(?!\s)(?!typedef|return|extern\s+\w+\s*\()([^;()]*?)([A-Za-z_][A-Za-z0-9_]*)\s*'
                      r'(?:\[[^\]]*\])*\s*(?:=[^;]*)?;\s*//\s*(?:0x)?(00[0-9a-fA-F]{6})\b')
    # ...or with the address on the comment line just above (`// 005dc050` then the definition).
    above = re.compile(r'^//\s*(?:0x)?(00[0-9a-fA-F]{6})\s*$')
    head = re.compile(r'^(?!\s)(?!typedef|return)[^;()=]*?([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[[^\]]*\])*\s*(?:=|;)')
    for p in (up / 'src').rglob('*.c'):
        lines = p.read_text(encoding='latin-1').splitlines()
        for i, line in enumerate(lines):
            m = defn.match(line)
            if m:
                a = int(m.group(3), 16)
                if 0x00100000 <= a < 0x02000000:
                    syms.setdefault(m.group(2), a)
                continue
            m = above.match(line)
            if m and i + 1 < len(lines):
                h = head.match(lines[i + 1])
                a = int(m.group(1), 16)
                if h and 0x00100000 <= a < 0x02000000:
                    syms.setdefault(h.group(1), a)
    return syms


def load_function_bodies(up: Path) -> dict[int, str]:
    """USA address -> text from its marker to the next marker (bodies of C and INCLUDE_ASM alike)."""
    marker = re.compile(r'^//\s*(?:FUN|func)_([0-9a-fA-F]{8})\b', re.M)
    out: dict[int, str] = {}
    for p in (up / 'src').rglob('*.c'):
        t = p.read_text(encoding='latin-1')
        ms = list(marker.finditer(t))
        for i, m in enumerate(ms):
            end = ms[i + 1].start() if i + 1 < len(ms) else len(t)
            body = t[m.end():end]
            if 'INCLUDE_ASM' in body.split('{', 1)[0]:
                continue  # no C: nothing named
            out[int(m.group(1), 16)] = body
    return out


def load_eur_functions(path: Path):
    pat = re.compile(r'^\S+ = 0x([0-9A-Fa-f]+); // type:func(?: ref:0x([0-9A-Fa-f]+))?')
    starts, usa_to_eur = [], {}
    for line in path.read_text(encoding='utf-8').splitlines():
        m = pat.match(line)
        if m:
            e = int(m.group(1), 16)
            starts.append(e)
            if m.group(2):
                usa_to_eur[int(m.group(2), 16)] = e
    return sorted(set(starts)), usa_to_eur


class Elf:
    def __init__(self, data: bytes):
        self.data = data
        (phoff,) = struct.unpack_from('<I', data, 0x1C)
        phentsize, phnum = struct.unpack_from('<HH', data, 0x2A)
        self.segs = []
        for i in range(phnum):
            p_type, off, vaddr, _pa, filesz, _memsz = struct.unpack_from('<6I', data, phoff + i * phentsize)
            if p_type == 1:
                self.segs.append((vaddr, off, filesz))

    def word(self, addr: int) -> int | None:
        for vaddr, off, size in self.segs:
            if vaddr <= addr < vaddr + size - 3:
                return struct.unpack_from('<I', self.data, off + addr - vaddr)[0]
        return None


# --------------------------------------------------------------------------------------------
# Address forming

LOADSTORE = {0x20, 0x21, 0x23, 0x24, 0x25, 0x27, 0x28, 0x29, 0x2B, 0x1E, 0x1F, 0x37, 0x3F, 0x31, 0x39, 0x1A, 0x1B,
             0x22, 0x26, 0x2A, 0x2E, 0x2C, 0x2D, 0x36, 0x3E}


def s16(v: int) -> int:
    return v - 0x10000 if v & 0x8000 else v


def formed_addresses(elf: Elf, start: int, end: int) -> set[int]:
    """Addresses a function body forms from constants: linear, register hi-parts reset at calls."""
    hi: dict[int, int] = {}
    out: set[int] = set()
    pc = start
    while pc < end:
        w = elf.word(pc)
        pc += 4
        if w is None:
            break
        op, rs, rt, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
        if op == 0x0F:  # lui
            hi[rt] = imm << 16
            continue
        if op in (0x09, 0x19):  # addiu, daddiu
            if rs in hi:
                a = (hi[rs] + s16(imm)) & 0xFFFFFFFF
                out.add(a)
                if rt != rs:
                    hi.pop(rt, None)
                hi[rt] = a  # a base now held whole (a later load adds a member displacement)
            elif rs == 28:
                out.add((GP_EUR + s16(imm)) & 0xFFFFFFFF)
                hi.pop(rt, None)
            else:
                hi.pop(rt, None)
            continue
        if op == 0x0D:  # ori
            if rs in hi:
                a = hi[rs] | imm
                out.add(a)
                hi[rt] = a
            else:
                hi.pop(rt, None)
            continue
        if op in LOADSTORE:
            if rs in hi:
                out.add((hi[rs] + s16(imm)) & 0xFFFFFFFF)
            elif rs == 28:
                out.add((GP_EUR + s16(imm)) & 0xFFFFFFFF)
            # A load overwrites rt (stores keep it, but leave the tracking conservative).
            if op in (0x20, 0x21, 0x23, 0x24, 0x25, 0x27, 0x37, 0x1A, 0x1B, 0x22, 0x26):
                hi.pop(rt, None)
            continue
        if op == 0x03 or (op == 0 and (w & 0x3F) in (0x08, 0x09)):  # jal, jr, jalr
            hi.clear()
            continue
        # Any other instruction writing a register: drop tracking of that register.
        if op == 0:
            hi.pop((w >> 11) & 31, None)
        else:
            hi.pop(rt, None)
    return {a for a in out if 0x00100000 <= a < 0x02000000}


# --------------------------------------------------------------------------------------------

def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--upstream', type=Path, required=True)
    ap.add_argument('--symbols', type=Path, required=True)
    ap.add_argument('--elf', type=Path, required=True)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--report', type=Path)
    args = ap.parse_args()

    syms = load_usa_data_symbols(args.upstream)
    bodies = load_function_bodies(args.upstream)
    eur_starts, usa_to_eur = load_eur_functions(args.symbols)
    elf = Elf(args.elf.read_bytes())

    # Which functions name which symbols.
    named: dict[str, list[int]] = collections.defaultdict(list)
    for usa, body in bodies.items():
        if usa not in usa_to_eur:
            continue
        for tok in set(IDENT.findall(body)):
            if tok in syms:
                named[tok].append(usa)

    formed_cache: dict[int, set[int]] = {}

    def formed(usa_fn: int) -> set[int]:
        if usa_fn not in formed_cache:
            e = usa_to_eur[usa_fn]
            i = bisect.bisect_right(eur_starts, e)
            end = eur_starts[i] if i < len(eur_starts) else e + 0x4000
            formed_cache[usa_fn] = formed_addresses(elf, e, min(end, e + 0x10000))
        return formed_cache[usa_fn]

    # Exact votes.
    votes: dict[str, collections.Counter] = {}
    fn_votes: dict[str, dict[int, set[int]]] = {}
    for name, fns in named.items():
        g = syms[name]
        c: collections.Counter = collections.Counter()
        per: dict[int, set[int]] = collections.defaultdict(set)
        for f in fns:
            for a in formed(f):
                d = a - g
                if -0x40000 <= d <= 0x40000:
                    c[d] += 1
                    per[d].add(f)
        votes[name] = c
        fn_votes[name] = per

    # The data-region delta, from symbols whose base was formed by several functions.
    strong: list[tuple[int, int]] = []
    for name, c in votes.items():
        if not c:
            continue
        d, n = c.most_common(1)[0]
        if len(fn_votes[name][d]) >= 3 and (len(c) == 1 or c.most_common(2)[1][1] < n):
            strong.append((syms[name], d))
    strong.sort()
    strong_addrs = [a for a, _ in strong]

    def region_delta(g: int) -> list[int]:
        """Deltas of the data around g: those of the six nearest strong symbols, commonest first.
        (Near the boundary of two runs the commonest is not always g's: gRwAllocatedBytes, at the
        start of a +0x2380 run, was first mapped with the +0x2388 of the run before it.)"""
        i = bisect.bisect_left(strong_addrs, g)
        window = [strong[j][1] for j in range(max(0, i - 3), min(len(strong), i + 3))]
        return [d for d, _n in collections.Counter(window).most_common()]

    usa_sorted = sorted(set(syms.values()))

    def span(g: int) -> int:
        i = bisect.bisect_right(usa_sorted, g)
        return min((usa_sorted[i] - g) if i < len(usa_sorted) else 0x100, 0x10000)

    results = []
    grades = collections.Counter()
    for name, g in sorted(syms.items(), key=lambda kv: kv[1]):
        c = votes.get(name, collections.Counter())
        fns = named.get(name, [])
        region = region_delta(g)
        grade, delta, nvotes = 'unmapped', None, 0
        if c:
            # The first region delta (commonest first) that g's own accesses show: a member offset
            # of a structure (g + 0x6c8) also shows up as a "delta", but not as the region's.
            in_region = [dd for dd in region if dd in c]
            if in_region:
                pick = in_region[0]
                nf = len(fn_votes[name][pick])
                if nf >= 2:
                    grade, delta, nvotes = 'votes', pick, nf
                elif len(fns) == 1:
                    grade, delta, nvotes = 'single', pick, 1
            elif not region:
                d, n = c.most_common(1)[0]
                nf = len(fn_votes[name][d])
                if nf >= 3 and (len(c) == 1 or c.most_common(2)[1][1] < n):
                    grade, delta, nvotes = 'votes', d, nf
        if delta is None and region and fns:
            sp = span(g)
            for d in region:
                lo = g + d
                hits = [f for f in fns if any(lo <= a < lo + sp for a in formed(f))]
                if hits:
                    grade, delta, nvotes = 'neighbour_access', d, len(hits)
                    break
        grades[grade] += 1
        results.append((name, g, delta, grade, nvotes, len(fns)))

    # Interpolation: an unmapped symbol between two mapped ones with the same delta takes it.
    mapped = [(g, d) for _n, g, d, _gr, _nv, _nf in results if d is not None]
    mapped_addrs = [g for g, _ in mapped]
    for k, (name, g, delta, grade, nv, nf) in enumerate(results):
        if delta is not None:
            continue
        i = bisect.bisect_left(mapped_addrs, g)
        if 0 < i < len(mapped) and mapped[i - 1][1] == mapped[i][1]:
            results[k] = (name, g, mapped[i][1], 'interpolated', 0, nf)
            grades['unmapped'] -= 1
            grades['interpolated'] += 1

    lines = ['// USA -> Europe data addresses (generated by tools/scripts/eur_data_map.py; do not hand-edit).',
             '// Format: name = 0xEUR; // type:data ref:<USA address> evidence:<grade> votes:<functions>']
    for name, g, delta, grade, nv, nf in results:
        if delta is None:
            continue
        lines.append(f'{name} = 0x{g + delta:08X}; // type:data ref:0x{g:08X} evidence:{grade} votes:{nv}/{nf}')
    args.out.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    print(f'{len(syms)} USA data symbols, {len(named)} named by mapped functions')
    for k in ('votes', 'single', 'neighbour_access', 'interpolated', 'unmapped'):
        print(f'  {k:17} {grades[k]}')
    if args.report:
        args.report.write_text(json.dumps([
            {'name': n, 'usa': f'0x{g:08X}', 'eur': None if d is None else f'0x{g + d:08X}', 'grade': gr,
             'votes': nv, 'functions': nf} for n, g, d, gr, nv, nf in results], indent=1), encoding='utf-8')
    return 0


if __name__ == '__main__':
    sys.exit(main())
