# Testing

Covers AGENTS.md section 12 and section 17, item 8 (first extraction tests).

## Running

```powershell
./scripts/build.ps1                     # builds and runs ctest (Debug)
$env:P3FES_ISO = "path\to\your.iso"     # optional: also run the read-only real-disc check
```

`p3fes_extraction_tests.exe <filter>` runs only the cases whose name contains `<filter>`.

## Current tests (all pass, 2026-12-06)

Test programs: `p3fes_extraction_tests`, `p3fes_analysis_tests`, `p3fes_compiler_tests`, and the optional
`p3fes_real_disc_test`.

Synthetic images are generated in memory by `tests/support/iso_builder.cpp`; they contain only test
bytes, so the suite needs no game data and can run in CI.

| Area | Cases |
| --- | --- |
| SHA-256 | FIPS 180-4 vectors (`""`, `abc`, 448-bit message); one million `a` in uneven chunks. |
| Byte sources | Overflow-safe range checks; out-of-range reads on memory and sub-range sources; sub-range creation past the parent; bounds-checked endian loads. |
| JSON writer | Escaping (quotes, backslash, control and non-ASCII bytes); nesting; misuse detection. |
| Identifier normalization | `;1` and trailing-dot removal; rejection of empty, `..`, separators, drive colons, reserved device names, bad version suffix, control characters, trailing space. |
| ISO 9660 | Well-formed image parsed in pre-order with correct sizes and contents; case-insensitive lookup; reads past a file's end rejected. Rejections: too small, missing `CD001`, truncated volume, both-endian mismatch, extent outside the volume, file size past the end, record overrunning its directory, record shorter than its header, identifier overrunning its record, directory loop, path traversal / reserved names, case-insensitive duplicates, multi-extent, interleaved, nesting limit. |
| CVM | Embedded image opened through the header; bad magic, declared-size mismatch, scrambled (non-ISO) image, header-only file all rejected. |
| SYSTEM.CNF | Boot file, version, video mode, serial, region by prefix, known-release lookup; missing BOOT2, non-`cdrom0:` device, subdirectory boot path, empty name rejected. |
| Extractor | Inspect writes nothing; full extraction writes disc files, CVM contents, `executable/main.elf` and the four manifests, recorded hashes match the written files, the input image is unchanged, no `.partial` files remain; rerun verifies and keeps identical files; a modified output file stops the next run; manifest-only mode writes no assets and its whole-image hash is correct. |
| ELF32 | Headers, sections, `.comment`, `.reginfo`, load image with zero fill; rejection of bad magic, class, machine, segment outside file, filesz > memsz, section table outside file, bad name-table index, bad name offset, truncated file; XOR word CRC. |
| Function mapper | splat symbol parsing and malformed lines; JAL target collection; following an insertion with span/interpolated grading; CallOnly when neighbours disagree; short runs not trusted; runs breaking link order dropped; vote threshold. Placement by discovered starts: equal counts (size/order grades), extra target starts with one exact span pairing, ambiguous and too-few stretches left unmapped, unsorted input rejected. |
| R5900 decoder | One vector per operation (351, enforced by a coverage test) with expected disassembly text, anchored by literal words from real code; undefined encodings (COP3, LL/SC, DMULT/DDIV, D/L FPU formats, unused MMI/COP/VU codes); non-canonical fields; branch/jump targets incl. the 256 MiB region rule; block ends; a 4-million-word structured sweep plus 100,000 pseudo-random words decode and format without faults. |
| Function discovery | Synthetic image with every kind of start evidence (entry, call, tail jump, address constant, data pointer, gap), exact extents, a switch table in the compiler's idiom; weaker evidence switchable off; undefined words never accepted as code; unclean callee reported; bad entry point rejected. |
| Guest memory (`p3fes_memory_tests`) | Translation of every window and edge (kuseg, uncached mirrors, scratchpad, hardware, kseg0/kseg1, unmapped gaps); 8-128-bit little-endian round trips; aliasing of all RDRAM views; misaligned/unmapped faults with no side effects; bulk range rejection; MMIO stub logging and device mapping/overlap checks; segment and ELF loading with zero fill and all-or-nothing validation. See docs/guest-memory.md. |
| Real main.elf (optional, `P3FES_MAIN_ELF`) | Loads the developer's ELF into guest memory: entry in RDRAM, image above the kernel MiB, bytes read back via kseg0 equal the file. |
| Real disc (optional) | `PLAYSTATION` system id, recognized region and release, volume size equals image size, every CVM has files, boot file has the ELF magic. |

## Next tests to add

* Each new format parser: synthetic minimal files, malformed variants, and (with `P3FES_ISO` or an
  extracted package path) a whole-disc "every file of this type parses" check that reports counts.
* Round-trip tests for any repacker (unpack -> repack -> byte-identical).
* Interpreter: semantics tests per instruction (P2-4), then interpreter-vs-JIT differential tests
  (Phase 3).
* A whole-executable decoder comparison against an independent disassembler (binutils for R5900).
* Move from the in-tree harness to a pinned framework (Catch2 v3 or doctest) once fetching
  dependencies at configure time is acceptable.
