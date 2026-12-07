# Reverse-engineering notes

Every entry is tagged: **Fact** (confirmed by project code or tests), **Observed** (seen in bytes of
the local disc, not yet under test), **Hypothesis**, **Unknown**, **Decision**.

## Disc (SLES-55354, Europe)

* Fact: ISO 9660 PVD + terminator at sectors 16-17; block size 2048; 2,244,256 blocks = image size.
* Observed: `BEA01` and `NSR02` descriptors at sectors 18-19 (UDF bridge). Not used.
* Fact: boot file `SLES_553.54` per `SYSTEM.CNF`, `VMODE=PAL`.
* Observed: `LIB31/CVS/` contains CVS metadata left by the developers.
* Unknown: role of `DATA.CVM/IRX_NEW` and `DATA.CVM/FTP_IRX` IOP modules.

## CVM archives

* Fact: `CVMH` magic; u64 BE at 0x1C equals the CVM file size; plain ISO 9660 image at 0x1800 whose
  block count fills the file exactly (all three archives).
* Observed: u64 BE 0x7F4 at 0x04 (header length after 0x0C); date bytes at 0x24
  (`6A 0B 01 0D 25 04 24`, ISO 9660 style: 2006-11-01 13:37:04, offset byte 0x24); builder
  string `ROFSROFSBLD Ver.1.52 2003-06-09` at 0x34; `ZONE` at 0x800.
* Unknown: meaning of the `ZONE` sector and of the bytes near 0x80-0x8F (`00 00 00 01 ... 00 00 00 03`).
* Decision: the extractor validates only the fields it uses and rejects archives whose embedded image
  is not plain ISO 9660.

## Boot ELF

* Observed: one RWX `main` section with code and data; no symbols; empty `.relmain`; gp = 0x007D4FF0;
  CodeWarrior 2.4.1.01; CRI middleware built Feb-Mar 2005.
* Hypothesis: the zero region 0x007D0200-0x009AF000 inside PT_LOAD is BSS. To be confirmed by
  observing how the startup code clears memory.
* Observed: the game code is the same build as USA SLUS_216.21 with small insertions; function order is
  identical and the EUR offset grows from 0 to +0x2240 in 44 steps (`docs/eur-function-map.md`).
  Evidence is structural (call targets, equal span lengths, link order), not byte comparison.
* Observed: control-flow discovery finds 14,618 functions in 0x00100000-0x005A33A4; functions are
  padded to 16-byte alignment with zero words; switch statements use one fixed idiom with absolute
  32-bit target tables (546 resolved); `j` is used for tail calls (296 functions reached only that
  way); 22 `jr reg` outside switches (**hypothesis**: calls through function pointers in tail position,
  as reported for the USA build). `docs/function-discovery.md`.
* Observed: one hand-written routine (0x004FFC98) is followed by an inline constant table
  (`0x00FF00FF` words at 0x004FFD40) that its control flow runs into.
* Unknown: the content of the inserted code; the data layout difference; which `gap` functions are
  live (called through run-time pointers) and which are dead code.

## Boot sequence (p3fes-run, docs/boot-harness.md)

* Observed: crt0 clears 0x007D0200-0x009AF000 before `main`, confirming the BSS hypothesis above.
* Observed: the SDK `_InitSys` installs kernel patches through SetSyscall/Copy/GetEntryAddress/
  FindAddress (alarm patch, TLB patch) and creates thread 2 (entry 0x005060A0). `docs/kernel-hle.md`.
* Observed: the game prints `jpx235` through Deci2 before SIF init.
* Observed IOP order: sceSifInitRpc, iopheap, sceCdInit, CDVD S-commands, IOP reset with
  `rom0:UDNL cdrom0:\LIB31\IOPRP310.IMG;1`, then 14 module loads from `cdrom0:\LIB31\`, libpad
  (new protocol, 0x80000100), libdbc (0x80001300), then server 0x8000131C. `docs/iop-hle.md`.
* Fact (game code): libdbc requires a DBCMAN version with bits 4-15 = 0x32 (check at 0x0051E6B4) and
  prints itself as 3.20; the RPC function number for the version is 0x80001363 (0x0051E5A0).
* Hypothesis: 0x8000131C belongs to the same Sony DBC family, used by libmc2 (strings `libmc2`,
  `MC2SOCKET`, `sceDbc*` at 0x7C0800-0x7C0C00).
* Observed: libmc2 (`PsIIlibmc2  3100`) runs the card file system on the EE and reaches MC2_S1.IRX
  through DBCMAN socket commands; it is replaced natively (decision 2026-12-07,
  `docs/libmc2-replacement.md`), so 0x8000131C/0x80001301 traffic no longer happens.
* Observed: after libmc2 init, graphics initialisation resets VIF1, VIF0 and the GIF, then writes a
  VU control register with `ctc2` (0x004D8D74): the current stop.
* Unknown: the protocol of every DBCMAN/MC2 RPC function beyond the version call, the sound driver
  RPCs (SDRDRV, SKSOUND, CRI ADXI), and whether CRI CVFS reads CVM directory sectors directly.

## Community research (reported, USA disc, not yet verified here)

* fes-pc-recomp `docs/formats.md`: container (PAC/BIN/CPK) layout, TMX, BMD (MSG1), AFS, ADX, RMD
  chunk layout, SE banks, BED, BF (FLW0) sections.
* P3FES-Decompilation: about 14,500 functions in SLUS-21621.
* Megami-Decomps/p3fes-decomp (commit 1406445): 12,873 function symbols for SLUS_216.21, 1,645 named;
  Atlus code mwccps2 3.0.1 b210, RenderWare 3.7, CRI ee-gcc 2.96, SDK 3.0.2.

## SDK functions matched against HAB3X/ps2-decomp-library (2026-12-07)

The community library [HAB3X/ps2-decomp-library](https://github.com/HAB3X/ps2-decomp-library)
holds matching C for Sony SDK, CRI and libc functions and, in `data/crossmatch/matches.tsv`, a
SHA-1 signature of each compiled function with relocated fields zeroed. It has no VU/GS emulation
code; it is used here only as a naming reference, and none of its C is copied into this project.

Method: each SLES-55354 function (bounds from `config/symbol_addrs_sles55354.txt`) is hashed the
same way, with relocations guessed because the ELF has none: `j`/`jal` targets, every `lui`
immediate and the immediate of a load/store/`addiu`/`ori` whose base register was set by a `lui`
or is `$gp`. 435 functions match a signature; 122 match one or two names. **Observed** (exact
signature match of the masked words; a guessed mask can hide a difference in an address only):

| Address | Library name |
|---|---|
| 0x004FC6F8 | sceGsSyncVCallback (libgraph) |
| 0x004FD100 | sceDmaSync (libdma) |
| 0x004FD138 | sceDmaWatch (libdma) |
| 0x004FB7E0 | sceGszbufaddr (libgraph; one other unnamed candidate) |
| 0x00502ED0 | sceMpegAddCallback (libmpeg) |
| 0x00512178, 0x00512388, 0x00512428 | sceCdSearchFile, sceCdSync, sceCdSyncS |
| 0x0050D860, 0x0050D8D0 | sceSifAllocIopHeap, sceSifAllocSysMemory |
| 0x00508350, 0x00508738 | isceSifSetDma, _sceSifSendCmd |
| 0x00588350 | scePadGetFrameCount |
| 0x00523490, 0x00523540 | memcpy, memmove |

**Unknown:** the symbol map carries a few RenderWare-style names (`RpUserDataArray*`), but two of
them hash as small libc helpers here, so whether the game links RenderWare is not established.
Short functions (syscall stubs) match dozens of names and are not listed. The script is not in the
repository yet (scratch tool); the names are not written to the generated symbol file.
