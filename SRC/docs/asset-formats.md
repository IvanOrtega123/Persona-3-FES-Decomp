# Asset format inventory (Persona 3 FES, European disc SLES-55354)

Covers AGENTS.md section 5.2 stage C and section 17, item 5.

Status legend:
* **verified**: parsed by code in this repository and covered by tests.
* **observed**: seen in the bytes of the local disc, not yet parsed by project code.
* **reported**: described by community research (mostly on the USA disc); not yet checked here.
* **unknown**: no reliable information.

The counts below come from an inspection of the local disc (2026-12-06). `manifest/formats.json`
regenerates them reproducibly on every extraction.

## Disc level

| Item | Status | Notes |
| --- | --- | --- |
| ISO 9660 volume | **verified** | 2,244,256 blocks x 2048. Descriptors at sectors 16-17 are PVD + terminator; sectors 18-19 hold `BEA01`/`NSR02`, i.e. a UDF bridge that the extractor does not need. |
| `SYSTEM.CNF` | **verified** | `BOOT2=cdrom0:\SLES_553.54;1`, `VER=1.00`, `VMODE=PAL`. |
| `SLES_553.54` | observed | Boot ELF, see `docs/executable-analysis.md`. |
| `LIB31/*.IRX` | observed | 20 IOP modules (ELF magic): CRI_ADXI, DBCMAN, LIBSD, MC2_S1, MODHSYN, MODMIDI, MODMSIN, MODSESQ, MSIFRPC, PADMAN, SDRDRV, SIO2D, SIO2MAN, SKHSYNTH, SKMIDI, SKMSIN, SKSESQ, SKSOUND. The executable loads them by `cdrom0:\LIB31\<name>;1`. |
| `LIB31/IOPRP310.IMG` | observed | IOP replacement image (name suggests SDK 3.1 IOPRP). Not parsed. |
| `LIB31/CVS/*` | observed | Leftover CVS metadata files from the developer's tree (tiny text files). |

## CRI CVM archives

| Item | Status | Notes |
| --- | --- | --- |
| `BTL.CVM` (936,583,168 B) | **verified** | 4,355 files, 24 directories. Battle data, models (`MODEL/`), skills, cut-ins. |
| `BGM.CVM` (258,899,968 B) | **verified** | 223 files, no subdirectories. Music (`.ADX`). |
| `DATA.CVM` (3,369,351,168 B) | **verified** | 7,442 files, 122 directories. Everything else. |
| CVM header | partial | `CVMH` magic; u64 BE header length 0x7F4 at 0x04; u64 BE total size at 0x1C (equals the file size, verified); 7-byte date at 0x24; builder string at 0x34 (`ROFSROFSBLD Ver.1.52 2003-06-09`); a `ZONE` sector at 0x800 (meaning **unknown**); plain ISO 9660 image at 0x1800 whose block count exactly fills the rest of the file. Other header bytes **unknown** and not interpreted. |
| Encryption / scrambling | observed: none | The embedded directories are readable as plain ISO 9660 on this disc. Some CRI CVMs elsewhere scramble the TOC; the parser rejects such images instead of guessing. |

## Formats inside the CVMs (inventory)

Count, total size and leading bytes are **observed** on this disc. The "community notes" column
is **reported** information (fes-pc-recomp `docs/formats.md`, USA disc) to be re-verified.

| Ext | Files | MB | Leading bytes seen | Where | Community notes / next step |
| --- | ---: | ---: | --- | --- | --- |
| SFD | 43 | 2070 | `00 00 01 BA` (MPEG PS pack) | DATA/SFD, SOUND | CRI Sofdec video (MPEG-1/2 + ADX audio). Phase 5 video. |
| RMD | 3234 | 572 | `F0 00 F0 F0` chunk, or `16 00 00 00` | BTL/MODEL, DATA/FIELD | RenderWare-based models with game chunks; geometry documented, skeleton partly. |
| AFS | 366 | 426 | `AFS\0` | DATA/SOUND | CRI AFS archives (voice). Simple TOC; good first container parser. |
| ADX | 601 | 328 | `80 00 ...` | BGM, DATA/SOUND, SOUND2 | CRI ADX ADPCM audio; format well documented publicly. |
| PAC | 964 | 324 | varies (name-first entries) | BTL/MODEL, DATA/FIELD | Simple "name, size, data" container series. |
| FPC | 401 | 323 | `.rws` at +8 often | DATA/FIELD | Field packages holding RenderWare streams. |
| BIN | 853 | 249 | many | BTL/BATTLE, DATA/BUSTUP, CAMP, ... | Mostly the same name/size/data container; contents vary. |
| TMX | 645 | 72 | `02 00 00 00 ?? ?? ?? ?? TMX0` | many | Atlus texture format (indexed 4/8-bit and 32-bit, CLUT). |
| CPK | 344 | 49 | name-first entries | BTL/BATTLE, DATA/CUTIN | Same container family as PAC (not CRI CPK). |
| PM1 / PM2 / PM3 | 1048 / 1058 / 1042 | 37 / 6 / 0.1 | `PMD1`/`PMD2`/`PMD3` at +8 | DATA/EVENT | Event data. Unknown structure. |
| BED | 581 | 34 | `BED4` | BTL/BATTLE, SKILL | Effect element trees; parameters not decoded. |
| PAK | 89 | 26 | varies | several | Container. |
| SE | 465 | 22 | 256-byte header entries | BTL/SKILL, DATA/SOUND | Container of `.hd` / `.bd` / `.sq` (Sony SCEI sound banks). |
| FNT | 6 | 2.5 | varies | DATA/FONT | Fonts. Unknown. |
| SPR | 31 | 2.0 | `SPR0` at +8 | several | Sprite sets. |
| BF | 40 | 1.9 | `FLW0` at +8 | DATA/FIELD, SCRIPT | Atlus "flow" script bytecode (also embeds BMD). |
| BD / HD / SQ | 4 / 4 / 4 | 1.7 / 0.1 / <0.1 | `IECS` for HD/SQ | DATA/SOUND | Sony sound bank parts. |
| TBL | 13 | 1.6 | varies | BTL/BATTLE | Battle tables (AI, enemies, skills). Key for game-data modding. |
| IRX | 30 | 1.0 | `\x7fELF` | DATA/FTP_IRX, IRX_NEW | More IOP modules (purpose of these folders **unknown**). |
| IMG | 1 | 0.3 | `RESE` | DATA/IRX_NEW | Probably another IOPRP image. |
| EPL | 41 | 0.4 | varies | BTL, DATA/FIELD, ICON | Effect placement. Unknown. |
| MAP | 54 | 0.2 | `G\0\x01\0` etc. | DATA/FIELD | Field maps. Unknown. |
| CIN | 10 | 0.2 | `CIN\0` | BTL/BATTLE | Unknown. |
| BMD | 11 | 0.2 | `MSG1` at +8 | BTL, CAMP, FACILITY, HELP | Atlus message (dialogue) format. Most text is embedded in BF/PM files. |
| BVP, ANM, SEQ, TXT, BAT, INI, FLD, (no ext) | few | <1 | varies | various | Small/misc; BAT and INI look like leftover developer text files. |

## Priority for parsers (Phase 1 continuation)

1. Inner name/size/data containers (PAC/BIN/CPK/PAK): unlock most other formats.
2. AFS: trivial, well documented, gives voice files.
3. TMX: needed for any texture override or renderer test.
4. BMD and BF: dialogue/script; needed for localization and modding.
5. TBL: gameplay tables; needed for the modding data API.
6. ADX (decode to WAV for verification only), SE banks.
7. RMD/FPC: models and fields (large effort).
8. SFD: video (later, Phase 5).

Every one of these needs, per AGENTS.md 5.2: format document, parser, validation tests, extractor,
optional converter, repacker when justified.
