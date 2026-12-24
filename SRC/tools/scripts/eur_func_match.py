#!/usr/bin/env python3
"""Place unmapped reference functions onto a target build by call-graph fingerprints.

The function map (`p3fes-funcmap`) places functions by JAL-target delta voting and by discovery,
but a stretch where the target inserted code (the PAL 1.143f screen-y multiplies add `lwc1`+`mul.s`
per site) has no matching spans, and the converter's `call_site` rule needs a unique call between
two neighbours -- a 65-function stretch with 99 target starts stays unplaced.

This tool aligns such a stretch monotonically (reference functions in address order map to target
starts in address order) and scores every candidate pair by the overlap of the *already mapped*
callers and callees on both sides:

  USA graph: every function body of the upstream decompilation (Megami-Decomps/p3fes-decomp, CC0),
  parsed for called names; names resolved to addresses through its symbol tables and `// FUN_`
  markers.
  EUR graph: every `jal` of the European executable (SLES-55354), attributed to the enclosing
  discovered function start; starts from the discovery manifest.

The best global alignment (Needleman-Wunsch with gap penalty) is printed with its evidence: the
matched mapped callees and callers per pair. A pair is strong when it shares rare callees; weak
pairs share nothing (score 0) and only ride the alignment.

usage: eur_func_match.py --upstream <p3fes-decomp> --elf <main.elf> --symbols <symbol_addrs_sles55354.txt>
                        --discovery <functions.json> [--json <out.json>] <usalo> <usahi>

Addresses in hex (0x...). The stretch must lie between two mapped neighbours.
"""
from __future__ import annotations
import argparse
import bisect
import json
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from eur_data_map import Elf, load_eur_functions  # noqa: E402


def load_usa_functions(up: Path) -> dict[str, int]:
    """Name -> USA address: the symbol tables, then file-scope definitions under // FUN_ markers."""
    out: dict[str, int] = {}
    pat = re.compile(r'^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*0x([0-9A-Fa-f]+);\s*//\s*type:func')
    for cfg in ('config/symbol_addrs.txt', 'config/symbols_recovered.txt'):
        if (up / cfg).exists():
            for line in (up / cfg).read_text(encoding='utf-8', errors='replace').splitlines():
                m = pat.match(line)
                if m:
                    out.setdefault(m.group(1), int(m.group(2), 16))
    for p in (up / 'src').rglob('*.c'):
        t = p.read_text(encoding='latin-1')
        for m in re.finditer(r'^//\s*(?:FUN|func)_([0-9a-fA-F]{8})[^\n]*\n(?:#[^\n]*\n)?[^\n(]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(', t, re.M):
            out.setdefault(m.group(2), int(m.group(1), 16))
    return out


def load_usa_callgraph(up: Path, names: dict[str, int]) -> dict[int, set[int]]:
    """USA address -> set of called USA addresses (only names that resolve)."""
    out: dict[int, set[int]] = {}
    marker = re.compile(r'^//\s*(?:FUN|func)_([0-9a-fA-F]{8})\b', re.M)
    call = re.compile(r'\b([A-Za-z_][A-Za-z0-9_]*)\s*\(')
    for p in (up / 'src').rglob('*.c'):
        t = p.read_text(encoding='latin-1')
        ms = list(marker.finditer(t))
        for i, m in enumerate(ms):
            start = int(m.group(1), 16)
            body = t[m.end():ms[i + 1].start() if i + 1 < len(ms) else len(t)]
            callees = set()
            for c in call.findall(body):
                a = names.get(c)
                if a is not None and a != start:
                    callees.add(a)
            out.setdefault(start, set()).update(callees)
    return out


def load_eur_callgraph(elf: Elf, starts: list[int]) -> dict[int, set[int]]:
    """EUR start -> set of `jal` targets inside it (up to the next start; generous cap)."""
    out: dict[int, set[int]] = {}
    for i, s in enumerate(starts):
        end = starts[i + 1] if i + 1 < len(starts) else s + 0x4000
        end = min(end, s + 0x10000)
        callees = set()
        for a in range(s, end, 4):
            w = elf.word(a)
            if w is None:
                break
            if w >> 26 == 3:  # jal
                callees.add(((w & 0x3FFFFFF) << 2) & 0xFFFFFFFF)
        out[s] = callees
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--upstream', type=Path, required=True)
    ap.add_argument('--elf', type=Path, required=True)
    ap.add_argument('--symbols', type=Path, required=True)
    ap.add_argument('--discovery', type=Path, required=True)
    ap.add_argument('--json', type=Path)
    ap.add_argument('usalo', type=lambda x: int(x, 0))
    ap.add_argument('usahi', type=lambda x: int(x, 0))
    args = ap.parse_args()

    usa_names = load_usa_functions(args.upstream)
    usa_calls = load_usa_callgraph(args.upstream, usa_names)
    eur_starts, _ = load_eur_functions(args.symbols)
    disc = json.load(args.discovery.open(encoding='utf-8'))
    starts = sorted(int(f['start'], 16) for f in disc['functions'])
    elf = Elf(args.elf.read_bytes())
    eur_calls = load_eur_callgraph(elf, starts)

    # The current map: USA address -> EUR address (only type:func with ref).
    usa_to_eur: dict[int, int] = {}
    eur_to_usa: dict[int, int] = {}
    pat = re.compile(r'^(\S+) = 0x([0-9A-Fa-f]+); // type:func ref:0x([0-9A-Fa-f]+)')
    for line in args.symbols.read_text(encoding='utf-8').splitlines():
        m = pat.match(line)
        if m:
            e, u = int(m.group(2), 16), int(m.group(3), 16)
            usa_to_eur[u] = e
            eur_to_usa[e] = u

    # The stretch: reference functions strictly between the two mapped neighbours.
    mapped_sorted = sorted(usa_to_eur)
    li = max(i for i, u in enumerate(mapped_sorted) if u < args.usalo)
    ri = min(i for i, u in enumerate(mapped_sorted) if u > args.usahi)
    left_usa, right_usa = mapped_sorted[li], mapped_sorted[ri]
    left_eur, right_eur = usa_to_eur[left_usa], usa_to_eur[right_usa]
    usa_fns = sorted(u for u in usa_calls if left_usa < u < right_usa)
    usa_fns = [u for u in usa_fns if u not in usa_to_eur]
    eur_fns = [s for s in starts if left_eur < s < right_eur]
    print(f'stretch USA {left_usa + 4:08X}..{right_usa:08X} ({left_eur + 4:08X}..{right_eur:08X}): '
          f'{len(usa_fns)} reference functions, {len(eur_fns)} target starts')

    # Fingerprint scores: mapped callees shared (rare callee worth more), then mapped callers.
    # USA callee -> EUR start; EUR callee -> USA address; only mapped ones count.
    def eur_callee_usa(eur_c: int) -> int | None:
        return eur_to_usa.get(eur_c)

    # Rarity weight of a mapped USA callee: 1 / (number of stretch-relevant functions calling it).
    callee_use: dict[int, int] = {}
    for u in usa_fns:
        for c in usa_calls.get(u, ()):  # c is a USA address
            if c in usa_to_eur:
                callee_use[c] = callee_use.get(c, 0) + 1
    caller_use: dict[int, int] = {}
    usa_callers: dict[int, set[int]] = {}
    for u, cs in usa_calls.items():
        for c in cs:
            usa_callers.setdefault(c, set()).add(u)
    for u in usa_fns:
        for cr in usa_callers.get(u, ()):
            if cr in usa_to_eur:
                caller_use[cr] = caller_use.get(cr, 0) + 1

    def score(u: int, s: int) -> tuple[float, list[str]]:
        sc = 0.0
        ev = []
        ucs = {c for c in usa_calls.get(u, ()) if c in usa_to_eur}
        ecs = {eur_to_usa[c] for c in eur_calls.get(s, ()) if c in eur_to_usa}
        for c in ucs & ecs:
            w = 1.0 / max(1, callee_use.get(c, 1))
            sc += 1.0 + w
            ev.append(f'callee {hex(c)}')
        ucr = {cr for cr in usa_callers.get(u, ()) if cr in usa_to_eur}
        ecr = {eur_to_usa[c2] for c2, cs2 in eur_calls.items() if s in cs2 and c2 in eur_to_usa}
        for cr in ucr & ecr:
            w = 1.0 / max(1, caller_use.get(cr, 1))
            sc += 0.5 + w
            ev.append(f'caller {hex(cr)}')
        return sc, ev

    # Monotonic global alignment (Needleman-Wunsch): rows = reference functions, cols = target
    # starts; matching preserves order; skipping a target start is a gap (inserted/unnamed
    # function); a reference function cannot be skipped (every one must be placed, so the DP
    # forces each row to be matched by some column).
    n, m = len(usa_fns), len(eur_fns)
    GAP = -0.05  # skipping a target start is nearly free but not rewarded
    NEG = -1e9
    dp = [[NEG] * (m + 1) for _ in range(n + 1)]
    bt = [[0] * (m + 1) for _ in range(n + 1)]  # 1 = match, 2 = skip target start
    dp[0][0] = 0.0
    for j in range(1, m + 1):
        dp[0][j] = dp[0][j - 1] + GAP
        bt[0][j] = 2
    for i in range(1, n + 1):
        for j in range(1, m + 1):
            s, _ = score(usa_fns[i - 1], eur_fns[j - 1])
            a = dp[i - 1][j - 1] + s  # match
            b = dp[i][j - 1] + GAP    # skip this target start
            if a >= b:
                dp[i][j], bt[i][j] = a, 1
            else:
                dp[i][j], bt[i][j] = b, 2
    # Walk back.
    pairs: list[tuple[int, int, float, list[str]]] = []
    i, j = n, m
    while i > 0 or j > 0:
        if i > 0 and j > 0 and bt[i][j] == 1:
            s, ev = score(usa_fns[i - 1], eur_fns[j - 1])
            pairs.append((usa_fns[i - 1], eur_fns[j - 1], s, ev))
            i, j = i - 1, j - 1
        elif j > 0:
            j -= 1
        else:
            i -= 1
    pairs.reverse()
    skipped = [s for s in eur_fns if s not in {p[1] for p in pairs}]
    total = sum(p[2] for p in pairs)
    print(f'alignment score {total:.1f}; {len(skipped)} target starts unmatched')
    report = []
    for u, s, sc, ev in pairs:
        print(f'  {u:08X} -> {s:08X}  score {sc:5.1f}  ({"; ".join(ev[:4]) if ev else "no shared mapped calls"})')
        report.append({'usa': f'0x{u:08X}', 'eur': f'0x{s:08X}', 'score': round(sc, 2), 'evidence': ev})
    if args.json:
        args.json.write_text(json.dumps({'stretch_usa': [hex(args.usalo), hex(args.usahi)],
                                         'alignment_score': total, 'pairs': report,
                                         'unmatched_target_starts': [hex(s) for s in skipped]}, indent=1),
                             encoding='utf-8')
    return 0


if __name__ == '__main__':
    sys.exit(main())