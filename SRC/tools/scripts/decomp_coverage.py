#!/usr/bin/env python3
"""Coverage of a p3fes-run pad-script run for the native C++ port (docs/native-game-code.md).

Reads the functions a run entered (the `enter` lines of boot-run.log), optionally the sampled
profile (`p3fes-run --profile`), and reports per upstream source unit and code family:
functions entered, functions already bound as C++ (game/sles55354/src/sles55354_decomp.cpp), and
the share of executed instructions.

Units and families come from a local clone of Megami-Decomps/p3fes-decomp (USA, CC0): a European
function's USA address (`ref:` in config/symbol_addrs_sles55354.txt) gives its upstream name, and
the upstream source file that defines it (or INCLUDE_ASMs it) gives its unit. Family rules follow
upstream tools/provenance.py (path based): src/cri -> CRI, src/rw -> RenderWare, src/sce and
libcdvd.c -> Sony SDK, libc_core.c / libm.c -> C runtime, crt0.c / code2.c -> startup, the rest of
src -> Atlus game code. Functions upstream does not place in any file are "unplaced".

usage: decomp_coverage.py --log <boot-run.log> --symbols <symbol_addrs_sles55354.txt>
                          --upstream <p3fes-decomp clone> --bindings <sles55354_decomp.cpp>
                          [--profile <profile.csv>] [--csv <out.csv>] [--top <n>]
"""
from __future__ import annotations

import argparse
import bisect
import collections
import csv
import re
import sys
from pathlib import Path

FAMILIES = ('Atlus game code', 'RenderWare', 'CRI middleware', 'Sony SDK', 'C runtime', 'startup', 'unplaced')


def load_eur_symbols(path: Path):
    out = []
    pat = re.compile(r'(\S+) = 0x([0-9A-Fa-f]+); // type:func(?: ref:0x([0-9A-Fa-f]+))?')
    for line in path.read_text(encoding='utf-8').splitlines():
        m = pat.match(line)
        if m:
            out.append((int(m.group(2), 16), m.group(1), int(m.group(3), 16) if m.group(3) else None))
    out.sort()
    return out


def load_upstream(root: Path):
    usa_name = {}
    pat = re.compile(r'(\S+) = 0x([0-9A-Fa-f]+); // type:func')
    for line in (root / 'config' / 'symbol_addrs.txt').read_text(encoding='utf-8').splitlines():
        m = pat.match(line)
        if m:
            usa_name[int(m.group(2), 16)] = m.group(1)
    unit_of = {}
    inc = re.compile(r'\s*INCLUDE_ASM\("[^"]*",\s*(\w+)\)')
    defn = re.compile(r'^(?:static\s+)?(?!typedef\b|extern\b)[A-Za-z_][\w\s\*]*?\b([A-Za-z_]\w*)\s*\([^;]*$')
    for c in sorted((root / 'src').rglob('*.c')):
        rel = c.relative_to(root / 'src').as_posix()
        for line in c.read_text(encoding='utf-8', errors='replace').splitlines():
            m = inc.match(line)
            if not m and line[:1] not in ('', ' ', '\t', '#', '/', '}', '{'):
                m = defn.match(line)
            if m and m.group(1) not in ('if', 'while', 'for', 'switch', 'return', 'sizeof'):
                unit_of.setdefault(m.group(1), rel)
    return usa_name, unit_of


def unit_for(unit_of, name):
    u = unit_of.get(name)
    if u is None and name.lower().startswith(('func_', 'fun_')):
        h = name.split('_', 1)[1]
        for cand in ('FUN_' + h.lower(), 'FUN_' + h.upper(), 'func_' + h.lower()):
            u = unit_of.get(cand)
            if u:
                break
    return u


def family(unit):
    if unit is None:
        return 'unplaced'
    if unit.startswith('cri/'):
        return 'CRI middleware'
    if unit.startswith('rw/'):
        return 'RenderWare'
    if unit.startswith('sce/') or unit == 'libcdvd.c':
        return 'Sony SDK'
    if unit in ('libc_core.c', 'libm.c'):
        return 'C runtime'
    if unit in ('crt0.c', 'code2.c'):
        return 'startup'
    return 'Atlus game code'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--log', type=Path, required=True)
    ap.add_argument('--symbols', type=Path, required=True)
    ap.add_argument('--upstream', type=Path, required=True)
    ap.add_argument('--bindings', type=Path, required=True)
    ap.add_argument('--profile', type=Path)
    ap.add_argument('--csv', type=Path, help='per-function rows')
    ap.add_argument('--top', type=int, default=25, help='units to list')
    a = ap.parse_args()

    eur = load_eur_symbols(a.symbols)
    starts = [e[0] for e in eur]
    by_addr = {e[0]: e for e in eur}
    usa_name, unit_of = load_upstream(a.upstream)

    native = set(int(x, 16) for x in re.findall(r'add\(fns,\s*0x([0-9A-Fa-f]+)', a.bindings.read_text(encoding='utf-8')))

    entered = set()
    for line in a.log.read_text(encoding='utf-8', errors='replace').splitlines():
        m = re.match(r'enter 0x([0-9A-Fa-f]{8}) ', line)
        if m:
            entered.add(int(m.group(1), 16))

    instr = collections.Counter()
    total = 0
    if a.profile:
        with a.profile.open() as f:
            for row in csv.DictReader(f):
                pc, n = int(row['pc'], 16), int(row['instructions'])
                total += n
                i = bisect.bisect_right(starts, pc) - 1
                instr[starts[i] if i >= 0 else 0] += n

    def describe(addr):
        e = by_addr.get(addr)
        if e is None:
            return f'func_{addr:08X}', None
        name = usa_name.get(e[2], e[1]) if e[2] is not None else e[1]
        return name, unit_for(unit_of, name)

    rows = []
    for addr in sorted(entered | set(k for k in instr if k)):
        name, unit = describe(addr)
        rows.append({'eur': f'0x{addr:08X}', 'name': name, 'unit': unit or '', 'family': family(unit),
                     'entered': int(addr in entered), 'native': int(addr in native), 'instructions': instr.get(addr, 0)})

    fam = {f: [0, 0, 0] for f in FAMILIES}
    units = collections.defaultdict(lambda: [0, 0, 0])
    for r in rows:
        if r['entered']:
            fam[r['family']][0] += 1
            fam[r['family']][1] += r['native']
            units[(r['family'], r['unit'] or '?')][0] += 1
            units[(r['family'], r['unit'] or '?')][1] += r['native']
        fam[r['family']][2] += r['instructions']
        units[(r['family'], r['unit'] or '?')][2] += r['instructions']

    pct = (lambda n: f'{n / total * 100:5.1f}%') if total else (lambda n: '    -')
    print(f'{len(entered)} functions entered, {sum(1 for r in rows if r["native"] and r["entered"])} of them bound as C++')
    print(f'{"family":18} {"entered":>8} {"C++":>6} {"executed":>9}')
    for f in FAMILIES:
        e, n, i = fam[f]
        if e or i:
            print(f'{f:18} {e:8} {n:6} {pct(i):>9}')
    print()
    key = (lambda kv: -kv[1][2]) if total else (lambda kv: -kv[1][0])
    print(f'units by {"executed instructions" if total else "functions entered"}:')
    for (f, u), (e, n, i) in sorted(units.items(), key=key)[:a.top]:
        print(f'  {pct(i):>6} {e:5} entered {n:4} C++  {f:16} {u}')

    if a.csv:
        with a.csv.open('w', newline='') as f:
            w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
            w.writeheader()
            w.writerows(sorted(rows, key=lambda r: -r['instructions']))
    return 0


if __name__ == '__main__':
    sys.exit(main())
