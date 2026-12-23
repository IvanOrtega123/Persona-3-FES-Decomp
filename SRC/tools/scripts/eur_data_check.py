#!/usr/bin/env python3
"""Check the interpolated USA -> EUR data addresses against the European code's own loads.

docs/native-game-code.md ("Next"): "Check the interpolated data addresses that converted units read
against the European code's own loads (as for gSceneCurveStep)." That entry had been interpolated
(votes:0/2) to 0x007CD3B8, which holds 0.35f, while the European function that names it loads
$gp-0x7C08 = 0x007CD3E8, 0.05f (its curve step count); a hand correction cites that load.

For every entry of config/data_addrs_sles55354.txt graded `interpolated` (its address was taken
from mapped neighbours; no load was seen), this tool collects the addresses the European code forms
(`lui`+`addiu`/`ori` and loads/stores of constants, `$gp`-relative accesses; $gp = 0x007D4FF0) and
reports, per entry:

  confirmed    the interpolated address is formed by a function whose upstream body names the
               symbol: its own code reaches it (first sites);
  accessed     no naming function forms it, but other European code does (first sites);
  unconfirmed  nothing forms it. The addresses its naming functions do form within +/-0x40000 of
               the USA reference are listed (delta, loads, first site): the candidates for its
               true address, as for gSceneCurveStep.

usage: eur_data_check.py --upstream <p3fes-decomp> --symbols <symbol_addrs_sles55354.txt>
                        --elf <main.elf> --data <data_addrs_sles55354.txt>
                        [--json <report.json>] [--all] [name ...]

With names, only those entries are checked; with --all, entries of every grade are checked
(not only interpolated ones). Exit status is 0 even with unconfirmed entries (their corrections
want evidence, not a failing build).
"""
from __future__ import annotations

import argparse
import bisect
import collections
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from eur_data_map import Elf, GP_EUR, s16, load_eur_functions, load_function_bodies, load_usa_data_symbols  # noqa: E402

DATA_LINE = re.compile(r'^(\S+) = 0x([0-9A-Fa-f]+); // type:data ref:0x([0-9A-Fa-f]+) evidence:(\S+)')
FN_LINE = re.compile(r'^(\S+) = 0x([0-9A-Fa-f]+); // type:func')

# The load/store opcodes whose address is the formed one (see eur_data_map.formed_addresses).
LOADSTORE = {0x20, 0x21, 0x23, 0x24, 0x25, 0x27, 0x28, 0x29, 0x2B, 0x1E, 0x1F, 0x37, 0x3F, 0x31, 0x39, 0x1A, 0x1B,
              0x22, 0x26, 0x2A, 0x2E, 0x2C, 0x2D, 0x36, 0x3E}


def formed_sites(elf: Elf, start: int, end: int) -> dict[int, list[tuple[int, bool]]]:
    """Addresses a function body forms from constants: address -> [(pc, gp-relative)], in order.

    The register tracking of eur_data_map.formed_addresses (hi parts reset at calls), but every
    formed address keeps the pc that formed it and whether it came from a `$gp`-relative access."""
    hi: dict[int, int] = {}
    out: dict[int, list[tuple[int, bool]]] = collections.defaultdict(list)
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
                out[a].append((pc - 4, False))
                if rt != rs:
                    hi.pop(rt, None)
                hi[rt] = a
            elif rs == 28:
                out[(GP_EUR + s16(imm)) & 0xFFFFFFFF].append((pc - 4, True))
                hi.pop(rt, None)
            else:
                hi.pop(rt, None)
            continue
        if op == 0x0D:  # ori
            if rs in hi:
                a = hi[rs] | imm
                out[a].append((pc - 4, False))
                hi[rt] = a
            else:
                hi.pop(rt, None)
            continue
        if op in LOADSTORE:
            if rs in hi:
                out[(hi[rs] + s16(imm)) & 0xFFFFFFFF].append((pc - 4, False))
            elif rs == 28:
                out[(GP_EUR + s16(imm)) & 0xFFFFFFFF].append((pc - 4, True))
            if op in (0x20, 0x21, 0x23, 0x24, 0x25, 0x27, 0x37, 0x1A, 0x1B, 0x22, 0x26):
                hi.pop(rt, None)
            continue
        if op == 0x03 or (op == 0 and (w & 0x3F) in (0x08, 0x09)):  # jal, jr, jalr
            hi.clear()
            continue
        if op == 0:
            hi.pop((w >> 11) & 31, None)
        else:
            hi.pop(rt, None)
    return {a: sites for a, sites in out.items() if 0x00100000 <= a < 0x02000000}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--upstream', type=Path, required=True)
    ap.add_argument('--symbols', type=Path, required=True)
    ap.add_argument('--elf', type=Path, required=True)
    ap.add_argument('--data', type=Path, required=True)
    ap.add_argument('--json', type=Path)
    ap.add_argument('--all', dest='all_grades', action='store_true',
                    help='check entries of every evidence grade, not only interpolated')
    ap.add_argument('names', nargs='*')
    args = ap.parse_args()

    entries = []
    for line in args.data.read_text(encoding='utf-8').splitlines():
        m = DATA_LINE.match(line)
        if m:
            entries.append((m.group(1), int(m.group(2), 16), int(m.group(3), 16), m.group(4)))
    wanted = set(args.names)
    interpolated = [e for e in entries if e[3] == 'interpolated' and (not wanted or e[0] in wanted)]
    if args.all_grades:
        interpolated = [e for e in entries if not wanted or e[0] in wanted]
    print(f'{len(entries)} data entries, {sum(1 for e in entries if e[3] == "interpolated")} interpolated'
          + (f', checking {len(interpolated)} named' if wanted else
             (f', checking all {len(interpolated)} (--all)' if args.all_grades else '')))

    syms = load_usa_data_symbols(args.upstream)
    bodies = load_function_bodies(args.upstream)
    eur_starts, usa_to_eur = load_eur_functions(args.symbols)
    elf = Elf(args.elf.read_bytes())

    fn_name = {}
    for line in args.symbols.read_text(encoding='utf-8').splitlines():
        m = FN_LINE.match(line)
        if m:
            fn_name.setdefault(int(m.group(2), 16), m.group(1))

    def eur_fn_of(usa: int) -> tuple[int, int] | None:
        e = usa_to_eur.get(usa)
        if e is None:
            return None
        i = bisect.bisect_right(eur_starts, e)
        end = eur_starts[i] if i < len(eur_starts) else e + 0x4000
        return e, min(end, e + 0x10000)

    # Every address any mapped European function forms, with the site (pc, function, gp-relative).
    # One pass over the mapped functions; the same decode eur_data_map does per function.
    all_sites: dict[int, list[tuple[int, int, bool]]] = collections.defaultdict(list)
    for usa in bodies:
        r = eur_fn_of(usa)
        if r is None:
            continue
        for a, sites in formed_sites(elf, *r).items():
            all_sites[a].extend((pc, r[0], gp) for pc, gp in sites)

    # name -> USA functions whose body names it (only mapped ones can be scanned).
    naming: dict[str, list[int]] = collections.defaultdict(list)
    for usa, body in bodies.items():
        if usa not in usa_to_eur:
            continue
        for tok in set(re.findall(r'[A-Za-z_][A-Za-z0-9_]*', body)):
            if tok in syms:
                naming[tok].append(usa)

    def show(sites: list[tuple[int, int, bool]], limit: int = 3) -> str:
        seen, out = [], []
        for pc, fn, gp in sites:
            s = f'0x{pc:08X} in {fn_name.get(fn, hex(fn))}' + (' (gp-relative)' if gp else '')
            if s not in seen:
                seen.append(s)
                out.append(s)
                if len(out) >= limit:
                    break
        return '; '.join(out)

    grades = collections.Counter()
    report = []
    for name, eur, usa, _grade in interpolated:
        fns = [u for u in naming.get(name, []) if eur_fn_of(u) is not None]
        own: dict[int, list[tuple[int, int, bool]]] = collections.defaultdict(list)
        for u in fns:
            for a, sites in formed_sites(elf, *eur_fn_of(u)).items():
                own[a].extend((pc, eur_fn_of(u)[0], gp) for pc, gp in sites)
        if eur in own:
            grade = 'confirmed'
        elif eur in all_sites:
            grade = 'accessed'
        else:
            grade = 'unconfirmed'
        grades[grade] += 1
        row = {'name': name, 'eur': f'0x{eur:08X}', 'usa': f'0x{usa:08X}', 'grade': grade,
               'naming_functions': len(fns)}
        if grade in ('confirmed', 'accessed'):
            row['sites'] = show((own if grade == 'confirmed' else all_sites)[eur])
        if grade == 'unconfirmed' and fns:
            deltas: collections.Counter = collections.Counter()
            first: dict[int, tuple[int, int, bool]] = {}
            for a, sites in own.items():
                d = a - usa
                if -0x40000 <= d <= 0x40000:
                    deltas[d] += len(sites)
                    first.setdefault(a, sites[0])
            row['candidates'] = [
                {'delta': f'{d:+#x}', 'eur': f'0x{usa + d:08X}', 'loads': n,
                 'first': f'0x{first[usa + d][0]:08X} in {fn_name.get(first[usa + d][1], hex(first[usa + d][1]))}'}
                for d, n in deltas.most_common(8) if usa + d in first]
        report.append(row)
        print(f'{grade:12} {name} = {row["eur"]} (USA {row["usa"]}, {len(fns)} naming function(s))')
        if 'sites' in row:
            print(f'             at {row["sites"]}')
        for c in row.get('candidates', []):
            print(f'             candidate {c["eur"]} (delta {c["delta"]}, {c["loads"]} loads, first at {c["first"]})')
    print(f'{dict(grades)}')
    if args.json:
        args.json.write_text(json.dumps(report, indent=1), encoding='utf-8')
    return 0


if __name__ == '__main__':
    sys.exit(main())