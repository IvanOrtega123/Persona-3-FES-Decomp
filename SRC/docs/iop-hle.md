# IOP high-level emulation (`compatibility/iop`)

Workstream W4 of [continuation-plan.md](continuation-plan.md). No IOP (R3000) CPU is emulated and
no IRX module code runs. The game's own EE-side SIF libraries (sifcmd, sifrpc, libcdvd, libpad,
libdbc, ...) run unchanged on the EE; this layer answers them as the IOP would.

Labels follow AGENTS.md §15: **Fact** (documented or read from the game's code), **Observed**
(seen in a `p3fes-run` boot), **Hypothesis**, **Unknown**, **Decision**.

## 1. Layers

| Piece | File | Role |
|---|---|---|
| `Sif` | `sif.hpp/.cpp` | SIF registers, SIF1 (EE→IOP) transfers, SIF commands, SIF0 (IOP→EE) packet queue |
| `RpcServer` | `sif.hpp` | Interface of one HLE RPC server, registered by server id |
| `VirtualDisc` | `virtual_disc.hpp/.cpp` | `cdrom0:\PATH;1` → file in the extracted disc tree |
| servers | `servers.hpp/.cpp`, `pad.hpp/.cpp` | iopheap, LOADFILE, CDVD, DBCMAN, pad manager |

The kernel HLE reaches `Sif` through `kernel::SifBackend` (syscalls 0x6B, 0x76–0x7A).

## 2. SIF transport

**Fact** (ps2sdk `sifcmd.h`, Play! `SifDefs.h`): SIF commands are packets with a 16-byte header
(size, dest, command id, optional) sent by `sceSifSetDma` to the IOP command buffer whose address
the EE reads from SMCOM.

* `sceSifSetDma` records: each `{src, dst, size, attr}` is handled at once. A destination equal to
  the IOP command buffer (`kIopCmdBuffer` = 0x1F000, an HLE choice) is a command; the RPC argument
  address handed out at bind time (`kRpcArgsAddr`) marks the argument block of the next CALL; any
  other destination is copied into a 2 MiB HLE IOP RAM.
* Commands handled: INIT (EE receive buffer, RPC init → SETSREG 0 = 1), RPC BIND, RPC CALL,
  RPC OTHERDATA, RESET, and 0x80000004 (below). Anything else stops the run (`blocked()`).
* 0x80000004: **Fact** (SLES-55354 0x005082C8 → 0x00508200, packet at .data 0x007BFFC0): once
  SIF commands are initialised (0x00781728 set by the command-layer init at 0x00508390), the
  game's SIF DMA wrapper appends a 16-byte header-only command 0x80000004 (attr 0x44) to every
  transfer list. **Unknown:** what the IOP does with it. **Observed:** the Play! emulator ignores it
  ("no clue what this is used for"). **Decision:** accepted without effect (counted in
  `dmaNotifies()`): the native IOP side reacts to data when it lands (`setDataListener`). A
  0x80000004 packet with a payload stops the run.
* Replies are SIF0 packets queued and written to the EE receive buffer one at a time; each
  completes DMA channel 5, which raises the EE's DMAC interrupt. The next packet waits until the
  EE's SIF0 handler re-arms the channel with `isceSifSetDChain` (**Fact**, hardware flow).
* `sceSifDmaStat` always reports "finished" (negative): transfers complete inside `setDma`.
  **Decision:** acceptable while no game code depends on in-flight SIF1 timing; revisit if observed.
* Bind reply: server = `sid ^ 0xACACACAC`, buffer = `kRpcArgsAddr` (values only need to be unique
  and non-zero; the EE treats them as opaque IOP pointers).
* SIF system registers 0x80000000–0x80000002 (SUBADDR, MAINADDR, RPCINIT) are stored and returned
  as the real kernel does. RPCINIT starts at 1 (Play! HLE value). **Observed:** the game resends
  the reset request to the stored SUBADDR, so these must be stored, not constant.

### IOP reboot

**Observed:** after binding iopheap, CDVD init and S-commands, the game sends RESET with
`rom0:UDNL cdrom0:\LIB31\IOPRP310.IMG;1`, clears SMFLG CMDINIT/BOOTEND and polls for them.
**Decision:** the HLE sets CMDINIT | BOOTEND again `kIopRebootPumps` (100 000) executed EE
instructions later. The real duration is **Unknown** and depends on the IOPRP image; the value is a
placeholder that only has to be later than the EE's clears. Servers survive the reboot (they are
host objects), which matches what the rebooted IOP provides once its modules are loaded.

## 3. Modules

**Decision:** `LOADFILE` MOD_LOAD succeeds (module id, start result 0 = RESIDENT_END) for every
module that exists on the extracted disc or is a `rom0:` BIOS module, and answers KE_NOFILE (-203)
otherwise, like the real loader. The module is recorded (`iop_modules` in `boot-run.json`) but not
executed. Its services are provided only by HLE servers; a bind to a server with no HLE stops the
run with the server id. This deviates from the plan's first idea ("succeed only for modules with an
HLE replacement"): **Observed:** a failed module load makes the game retry forever, while a bind
names the exact service that is missing.

**Observed** load order (SLES-55354, after the IOP reboot): SIO2MAN, SIO2D, PADMAN, DBCMAN, MC2_S1,
LIBSD, CRI_ADXI, SDRDRV, MODHSYN, MODMSIN, MODSESQ, SKSOUND, SKHSYNTH (twice), SKSESQ.

## 4. Servers

| Id | Name | Implemented | Basis |
|---|---|---|---|
| 0x80000003 | iopheap | 1 alloc, 2 free, 3 load file into IOP memory, 4 `sceSifAllocSysMemory` mode 0 (lowest address; modes 1/2 stop) | ps2sdk `iopheap.c`; 4 is not in ps2sdk: layout {size, mode, addr} read from the game's call 0x0050D8D0 (sound code, `h_sndcom.c`), freed with 2 |
| 0x80000006 | LOADFILE | 0 MOD_LOAD, 2 SET_ADDR, 3 GET_ADDR, 6 MOD_BUF_LOAD, 0xFF GET_VERSION | ps2sdk `loadfile-common.h`, Play! `Iop_Loadcore` |
| 0x80000592 | CDVD init | 0 sceCdInit → {1, 0, 0, 0} | ps2sdk `libcdvd.c` |
| 0x80000593 | CDVD S-commands | 1 ReadClock, 3 GetDiskType, 4 GetError, 5 TrayReq, 12 Status, 34 Mmode | ps2sdk `scmd.c` |
| 0x8000059A | CDVD disk ready | 0 → 2 (SCECdComplete) | ps2sdk `libcdvd.c` |
| 0x80000100/101 | padman | 0x01 open, 0x06 set main mode, 0x09/0x0A button mask/info, 0x0C/0x0D port/slot max, 0x0E close, 0x0F end, 0x10 init, 0x12 module version | ps2sdk `libpad.c`, Play! `Iop_PadMan` |
| 0x80001300 | DBCMAN | 0x80001304 SetWorkAddr, 0x80001363 GetVersion → 0x320, unlisted numbers echo the buffer | DBCMAN.IRX code (see below) |
| 0x8000131C/1E/1F | DBCMAN extra | bind only | DBCMAN.IRX registers them (0x1E2C...) |

Values that are not known from the game and were taken from elsewhere (open items):

* iopheap range 0x100000–0x1F0000: **Decision**, nothing else occupies HLE IOP RAM.
* LOADFILE GET_VERSION → `"...."` (0x2E2E2E2E), Play!'s default. **Unknown** for IOPRP310.
* CDVD init versions 0 (pre-2.0 IOP per ps2sdk). **Unknown** for IOPRP310.
* CDVD Status 0x0A (SCECdStatPause, spun up and idle): **Hypothesis**.
* ReadClock uses the host clock in JST (UTC+9): **Fact** that the console RTC holds JST.
* padman module version 0x400 (Play! value): **Unknown** for the game's PADMAN.IRX.
* DBCMAN version 0x320: **Fact**, the u16 at DBCMAN.IRX .data 0x2714; libdbc (0x0051E6B4)
  accepts any value whose bits 4–15 are 0x32.

### DBCMAN (read from DBCMAN.IRX)

**Fact** (disassembly of the module on the game disc; addresses are .text offsets): the RPC handler
at 0x1C88 dispatches `fno - 0x80001301` through a 0x63-entry table at .rodata 0x2560. Entries:
0x1301 CreateSocket (0x1940 → 0x054C: allocate one of 16 socket slots at bss 0x27C0 and, if the
socket is linked to a device in the link table at bss 0x2D40, mark it in the 0x80-byte common block
and DMA that block to the EE work address), 0x1302/0x1303 (0x05A4, 0x05F4, socket id argument),
0x1304 SetWorkAddr, 0x1315–0x131A, 0x131D, 0x1363 GetVersion. Numbers without an entry return the
buffer unchanged. Devices enter the link table when a device driver (PADMAN, MC2_S1 through SIO2D)
reports a connection ("dbcman: Connect DepNo.=%d"); that side is not read yet.

### Pad

`PadManager` writes the 128-byte `pad_data_new` records (ps2sdk layout) into the EE pad area of
each opened port once per VBLANK, alternating the two records and incrementing `frame` (the EE
reads the record with the higher frame). Port 0 holds a DualShock 2: digital (0x41) at power-on,
analog (0x73) after SetMainMode(1), pressure (0x79) after SetButtonInfo(0xFFF); state STABLE,
request COMPLETE, mode table {4, 7}. Port 1 is DISCONNECT. **Not modelled** (the pad says so
rather than pretending): actuators (reports 0, so vibration is never offered), multitap, hot-plug.
`model` = 3 is unconfirmed. Host input enters through `PadInput` (active-high buttons, libpad bit
order); there is no host input source yet.

## 5. Virtual disc

`VirtualDisc` serves `cdrom0:`/`cdrom:` paths from `P3FES-Extracted/disc` (case-insensitive,
`;1` dropped, `..` refused); `p3fes-run --disc <dir>` selects it. Other devices resolve to nothing.

### Sector-level reads (`DiscSectors`, `cdvd_disc.hpp`)

**Observed:** the CRI file system (DVCI) reads the CVM archives by sector: their header and ISO
directory sectors, then file data, through `sceCdRead`. The extractor therefore writes a sector map
(`P3FES-Extracted/sectors/disc.map` plus `residue.bin`, docs/extraction-pipeline.md) and
`DiscSectors` rebuilds any 2048-byte sector of the image from it. **Fact (test):** every sector of
a test image comes back identical; on the real disc the rebuilt DATA, BGM and BTL containers have
the manifest's SHA-256.

* **0x80000597 sceCdSearchFile** (function 0, `CdSearchFileServer`). Layout read from the game's
  call (0x00511F40–0x005120E0): 0x12C bytes sent, name at +0x24, EE address of the result at
  +0x124, layer at +0x128; 4 bytes back (1 found, 0 not). The 0x24-byte `sceCdlFILE` {lsn, size,
  name[16], date[8], flag} is written to EE memory. **Decision:** name is the raw ISO name cut to
  16 bytes, date and flag are 0 (not kept in the map); layer ≠ 0 stops the run.
* **0x80000595 N-commands** (`CdNCmdServer`):
  * 1 `sceCdRead`. **Fact:** the game's read (0x00512DC0) sends 24 bytes {lbn, sector count, EE
    buffer, mode bytes at +0xC (try count, spindle, data pattern), EE address of a 0x90-byte
    alignment record (0x00783F00), EE address of the read-position word (0x00783FC0)}, NOWAIT, with
    end callback 0x00511AE8, which copies the record's head/tail bytes only when their sizes are
    above 0 (same layout as ps2sdk's `_CdAlignReadBuffer` for cdvdfsv > 0x104). The server writes the
    sectors to the EE buffer in one piece, sets both sizes to 0 and the read position to the byte
    count. **Decision:** the read completes inside the call (no drive timing). Only 2048-byte
    sectors (pattern 0) are served; other patterns and reads past the end stop the run.
  * 0xE disk ready. **Fact:** the game's 0x005122F0 sends nothing and takes 4 bytes; 6 means busy.
    Answered 2 (complete): nothing is ever pending.
  * Anything else stops with its function number and arguments.

**Observed:** the game's libcdvd binds DiskReady as 0x8000059C (0x00512C5C, error string
`Libcdvd bind err CdDiskReady`), one word in (mode), one out; it is served like 0x8000059A
(answer 2, complete), as Play! does.

## 6. Where the boot stops now

**Observed** (`p3fes-run`, 1.31 M instructions, before the decision below): the call to DBCMAN
0x80001301 (CreateSocket), made by libmc2's thread (entry 0x00516838). Serving it faithfully means
reproducing DBCMAN's socket and link tables and the MC2_S1 card protocol behind them, all Sony-only
modules.

**Decision (owner, 2026-12-07):** replace the game's EE libraries that use these drivers with native
code instead of emulating or rewriting the IRX modules (docs/function-replacement.md). libmc2 is
replaced (docs/libmc2-replacement.md), so its thread and its DBCMAN sockets never start; the IRX
modules stay "loaded, not executed".

**Observed** (after the VU control registers and DiskReady 0x8000059C, 6.44 M instructions, one
VBLANK): the game's sound initialisation (0x0010CC70) calls `sceSdRemoteInit` (0x00514AA8, named by
its error string; the library identifies as `PsIIlibsdr  3100`), which binds server 0x80000701 of
SDRDRV.IRX. Following the 2026-12-07 decision, libsdr and the sound libraries above it
(0x0051F7F0 onwards) are the next EE libraries to replace natively. libsdr is replaced since then;
see docs/sound-replacement.md and docs/boot-harness.md for where the boot is now.
