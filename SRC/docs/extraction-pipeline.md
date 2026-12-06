# Extraction pipeline

Covers AGENTS.md section 5 and section 17, item 4. Status of each stage is marked
**implemented**, **partial** or **planned**.

## Goals and rules

* Input: a disc image the user legally owns. It is opened read-only and never modified.
* Output: a self-contained development package; the runtime will never read the ISO.
* Every output file keeps its provenance: container, original identifier, LBA, absolute image offset,
  size and SHA-256 (`manifest/files.json`).
* Nothing is converted silently. Raw bytes are stored as they are; conversions (PNG, WAV...) go to
  separate, clearly named folders and record their source hash.
* Existing extracted files are never overwritten. A rerun verifies identical files and stops on a
  difference (protects hand-edited or modded copies).
* Unknown or unsupported structures stop the run with a clear error instead of being guessed.

## Stages

### Stage A: disc inspection (implemented)

`p3fes-extract inspect <image>` parses the ISO 9660 volume, reads `SYSTEM.CNF`, identifies the boot
ELF, serial and region, opens each CVM archive and lists its tree. It reads only directory data and
takes well under a second.

### Stage B: executable extraction (partial)

Implemented: the boot ELF is copied byte-for-byte to `executable/main.elf` and also kept at its disc
path under `disc/`; its SHA-256 is in `manifest/game.json`.

Planned (`tools/elf-analyzer`, next task): `executable/metadata/elf.json` with header, program and
section headers, `.reginfo` (gp), `.comment`, entry point, and `executable/segments/` raw dumps.
Code/data separation is **not** attempted at extraction time; it belongs to function analysis
(see `docs/executable-analysis.md`).

### Stage C: resource extraction (partial)

Implemented: unpacking of the three CRI CVM archives (`BTL`, `BGM`, `DATA`) into `cvm/<NAME>/`.

Planned, one format at a time, each with documentation, parser, validation tests, extractor and
(when justified) converter/repacker: inner containers (`.PAC/.PAK/.BIN/.CPK`), `AFS`, `TMX`, `BMD`,
`BF`, `ADX`, `SE`/`HD`/`BD`/`SQ`, `RMD`, `SFD`, `SPR`, `FNT`, field data. Priorities are in
`docs/development-plan.md`.

### Stage D: output package (implemented for stages A-B-C so far)

```
P3FES-Extracted/
  manifest/
    game.json        serial, region, title (if identified), SYSTEM.CNF, volume, containers, ELF hash
    files.json       one record per file (container, path, raw name, LBA, offset, size, sha256, first 16 bytes, output)
    checksums.json   path -> sha256, plus the whole-image hash with --hash-image
    formats.json     observed statistics per extension (count, bytes, most common leading bytes, folders)
  disc/              files of the outer ISO 9660 volume (SYSTEM.CNF, SLES_553.54, LIB31/...)
  cvm/BTL/ cvm/BGM/ cvm/DATA/   CVM contents, original folder structure
  executable/main.elf
  (planned) executable/{segments,code,data,metadata}/, assets/, scripts/, dialogue/, localization/, reports/
```

The `.CVM` containers themselves are not copied by default (they would double the package size);
`--keep-cvm` stores them under `disc/` as well. With `--hash-image` their SHA-256 is still recorded.

## First real run (2026-12-06, Release build)

`p3fes-extract extract <Europe ISO> E:\Decomps\Ports\PS2\P3FES\P3FES-Extracted --hash-image`
finished in 272 s: 12,048 files recorded (3 CVM containers hashed, 12,045 files written,
4,570,375,082 bytes), plus `executable/main.elf`. Spot checks of recorded SHA-256 values against the
written files matched; no `.partial` files remained.

## Command reference

```
p3fes-extract inspect  <image> [--list]
p3fes-extract manifest <image> <out-dir> [--hash-image]      hash everything, write manifests only
p3fes-extract extract  <image> <out-dir> [--hash-image] [--keep-cvm] [--no-cvm]
```

## Path safety

Disc identifiers are turned into file names by `normalizeIdentifier`: the `;1` version suffix and the
ECMA-119 trailing dot are removed; names with separators, `..`, control characters, characters that
Windows forbids, trailing spaces or reserved device names (`CON`, `NUL`, ...) are rejected, as are two
names in one directory that differ only by case. Output files are written to `<name>.partial` and
renamed when complete.

## Parser limits (malformed input never causes out-of-range access)

All reads go through bounded `ByteSource` objects. The ISO parser checks both-endian fields agree,
record lengths, identifier lengths, records not crossing sectors, extents inside the volume, image
not truncated, directory loops, nesting depth (32), directory size (16 MiB) and total entries (1M).
Multi-extent, interleaved and extended-attribute files are rejected as unsupported (none occur on
this disc).
