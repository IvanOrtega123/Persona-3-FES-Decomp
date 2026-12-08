# Sound library replacement (SLES-55354)

Part of the 2026-12-07 decision (option 3, docs/iop-hle.md §6): the game's EE sound libraries are
replaced natively at their entry points; the Sony and CRI sound modules on the IOP are neither
emulated nor rewritten. Labels follow AGENTS.md §15.

## The game's sound stack

**Observed** (module list from the boot's LOADFILE requests, library tags and strings in main.elf):

| EE side | IOP side | Path |
|---|---|---|
| libsdr (`PsIIlibsdr  3100`, 0x00514AA8-0x00515328) | SDRDRV.IRX → LIBSD.IRX | SIF RPC 0x80000701, callbacks on 0x80000704 |
| spu2mem (`PsIIspu2mem 3100`, from 0x0051F7F0) | none: an EE-side allocator of sound memory | stays original code |
| Standard Kit command layer (0x0051FD40-0x00520330) | SKSOUND, SKHSYNTH, SKSESQ.IRX over MODHSYN, MODSESQ, MODMSIN | libsdr user command 0x90F0 |
| CRI ADX (ADXT 9.44, ADXF 7.30, PS2RNA, DTX 1.10) | CRI_ADXI.IRX | DTX RPC 0x90000200: IOP half replaced natively (docs/cri-adx-replacement.md) |

Sound data named in the executable: `sound/spu/comse.hd/.bd/.sq`, `sound/spu/bse.*` (Sony HD/BD
banks and SQ sequences for the Standard Kit), `sound/v%03d%03d.afs` and `.adx` voice files (CRI).

The IOP modules are stripped (empty symbol tables), so IOP-side behaviour comes from their code.

## libsdr (`compatibility/libsdr`, state in `compatibility/audio`)

**Fact:** command numbers and the argument layout match the public libsdr headers (ps2sdk
`libsdr-common.h`, `sdd_com.c`); the game's remote call (0x00514C00) copies its 3rd-8th arguments
into the RPC buffer at +4.. exactly as SDRDRV reads them.

| Address | Function | Native |
|---|---|---|
| 0x00514AA8 | remote init (`sceSdRemoteInit`, named by its error string) | yes: clears the completion function words 0x00784A08/0x00784A0C, returns 0 |
| 0x00514B58 | EE-to-IOP transfer (SIF DMA, waits when a3 = 1) | stops |
| 0x00514BE0 | sets the completion function, returns the old one | original code |
| 0x00514C00 | remote call: a0 = wait flag, a1 = command, a2.. = arguments | yes, see below |
| 0x00514F88 | callback thread init (a0 = priority) | yes |
| 0x00515088 | callback thread quit | yes |
| 0x005151C0, 0x00515230 | callback thread and its RPC server function | stop (unreachable) |

Remote call, native behaviour:

- Commands 0x8010-0x8080 (set/get param, switch, address, core attribute) go to `audio::Libsd`,
  which validates the entry encoding and keeps the values. A get of a value never set, or of a
  value only playback produces (ENVX, VOLX, MVOLX, ENDX, NAX, KON/KOFF), stops the run instead of
  inventing a value.
- 0x8160/0x8170 (transfer/SPU2 interrupt handler): the handler is kept natively and the previous
  one returned, as the original does on the EE. **Nothing calls the handlers yet**: there are no
  transfers or interrupts.
- 0x9000-0x90F0: user commands, handed to a registered native handler; none is registered yet, so
  the Standard Kit's 0x90F0 goes to `sk::SoundFoundation` (below).
- A no-wait call (a0 = 0) and every other command stop the run.

Callback thread init returns -1 when called twice, like the original; otherwise
`kCallbackThreadStandIn` (1) instead of an EE thread id (**Decision**: the only caller, 0x0051FC90,
returns it to 0x0010CC90, which ignores it). Quit returns 0, or -1 without init.

**PLACEHOLDER:** no audio is produced. Key-on is recorded (`Libsd::keyedOn`) and logged, nothing
plays. Voice synthesis, effects and sound memory transfers are later work.

**Observed boot use** (game sound init 0x0010CC70 and 0x0051FC90): remote init twice, callback init
with priority 0x20, MVOLL/MVOLR of core 0 = 0x3FFF and of core 1 = 0, MMIX core 0 = 0x0FC0,
core 1 = 0x0FCC, then Standard Kit commands.

## Standard Kit commands (`compatibility/sk`)

**Observed:** functions 0x0051FD40, 0x0051FE00, 0x0051FEB0, 0x0051FF88, 0x00520030, 0x005200F0,
0x00520198, 0x00520268 clear a 0x40-byte buffer (0x00784E00, 0x00784E40, 0x00784E80), fill it and
send it with remote call (1, 0x90F0, buffer, 0x40). They only build buffers; the behaviour is in the
IOP modules.

**Decision:** the commands are served at the user-command boundary (libsdr user command 15, routed
by `game::sles55354::bindStandardKit`), from behaviour read out of SKSOUND.IRX. This is the same
level as the other IOP services (docs/iop-hle.md); the IRX code is not run.

**Fact** (SKSOUND.IRX, offsets in its `.text`; imports resolved against the public libsd export
table: 4 Init, 5 SetParam, 9 SetAddr, 11 SetCoreAttr, 17 VoiceTrans, 19 VoiceTransStatus,
23 SetEffectAttr):

- 0x0D8C registers 0x0D30 for user command 0x90F0 (sdrdrv export 5). 0x0D30 takes the module number
  from byte 3 of the buffer (& 0x7F) and calls the handler registered for it (table of 16 at .bss
  0x1750, registration 0x0DEC accepts 0-6); no handler: -0x136.
- Module 0 (0x0E20, registered by SKSOUND itself): kind at +4, arguments from +8. Kinds 0, 1 return
  0; 2 = settings (0x0A64); 3 = tick count when +0xC is 0 (0x0D08); 10 = voice transfer (0x0A00:
  VoiceTrans channel, write, IOP address, SPU address, size, then wait); others -0x136.
- Voice transfer (kind 10, native since 2026-12-07). **Fact:** the game's 0x0051FE00 fills +8
  channel, +0xC IOP address, +0x10 SPU address, +0x14 size. SKSOUND 0x0A00 calls
  `sceSdVoiceTrans(channel (16-bit), 0 = DMA write, iop, spu, size)` and, when that is ≥ 0,
  `sceSdVoiceTransStatus(channel, 1)` (wait); its result is VoiceTrans's. The native libsd model now
  holds the 2 MB SPU2 sound memory: a DMA write copies whole 64-byte blocks ((size + 63) / 64, the
  block count libsd programs) from the HLE IOP RAM and returns `size` as passed (ps2sdk `voice.c`,
  reference only). **Decision:** transfers complete inside the call, so the wait returns 1 at once.
  Reads, IO mode, the status poll (flag 0) and ranges past the end of either memory stop the run
  (libsd would truncate high SPU address bits; not modelled). The sound memory is filled but nothing
  plays from it yet (PLACEHOLDER: no voices, no output).
- Settings (subcommand at +0xC, arguments from +0x10):

| Sub | libsd calls | Native |
|---|---|---|
| 0x80 | SetParam MVOLL/MVOLR of core 1 = v * 0x81 & 0x7FFF | yes |
| 0x81 | SetCoreAttr mute, cores 0 and 1 | yes |
| 0x82 | SetCoreAttr effect enable, cores 0 and 1 | yes |
| 0x83 | SetEffectAttr core 0, then core 1 if it succeeded: mode, depth 0/0, delay, feedback; returns libsd's result | yes (stored only, PLACEHOLDER) |
| 0x84 | SetParam EVOLL/EVOLR of both cores = v * 0x7FFF / 127 | yes |
| 0x8F | SetCoreAttr S/PDIF mode | yes |
| 1, 2 | functions on SKSOUND's track table (0x12B4, 0x1308), purpose unknown | stop |
| other | -0x136 | yes |

Tick count and modules other than 0, 1 and 4 stop the run. The harness gives each module the
arguments its first LOADFILE load received (the game passes `maxtrack=16` to SKSOUND and
`maxentry=16` to SKHSYNTH).

### Module 1: SKHSYNTH (`compatibility/sk/hardware_synth`)

**Fact (SKHSYNTH.IRX disassembly):** the module registers handler 0x1310 through SKSOUND
export 17 (0xDEC). The handler dispatches on the command kind: 0 → 0x820, 1 → 0xC5C,
2 → 0xE90, 3 → 0x119C, anything else returns -0x136.

Kind 0 manages a bank table of `maxentry` slots. The default is 8, and the module argument
`maxentry=` accepts 1–16. The game's LOADFILE line passes `maxentry=16`. Each slot is 0x14
bytes: flags (bit 0 header set, bit 1 body set), header IOP address, body SPU address,
header size and body size. Subcommands 1, 2 and 3 set the fields; slot -1 means the first
free slot; a full table or a bad slot returns -0x65. Subcommand 5 attaches a bank to a
MODHSYN port through modhsyn export 6.

| Part | Native |
|---|---|
| Kind 0 table, subcommands 1–3 | yes (exact) |
| Kind 0 subcommand 5 (attach a bank to a track) | bookkeeping yes; MODHSYN load PLACEHOLDER (assumed to succeed) |
| Kind 2 subcommands 0–2 (two per-port bytes, meaning Unknown) | yes (exact) |
| Kinds 1, 3 and kind 2 subcommands 0x1E, 0x1F, 0x70, 0x71 (reach MODHSYN) | stop: audio deferred |

Subcommand 5 arguments are track, bank slot and a value. Tracks are SKSOUND's: SKSOUND keeps
`maxtrack` track entries of 0x14 bytes (default 8, module argument `maxtrack=` 1–16; the game
passes `maxtrack=16`), and SKHSYNTH sizes its ports with SKSOUND export 8 (track count). Track -1
means the first track whose flags & 3 are 0; no free track or a track past the count returns
-0x65; a bank slot past `maxentry` returns -0x65; a bank without both header and body returns
-0xC9; a value of 16 or more (signed compare) returns -0x66. SKHSYNTH then calls MODHSYN export 6
(work area, track, body SPU address, header IOP address, value); a non-zero result returns -0x192.
On success the track's flags become old | 2 (SKSOUND export 9) and the result is the track.
**Unknown:** what the value means, and the other 0x10 bytes of a track entry.
**PLACEHOLDER:** MODHSYN is not modelled. The attach records track → bank and assumes export 6
returns 0 (**Hypothesis:** MODHSYN accepts a bank the game built itself); nothing reads the bank
header yet.

**Decision (owner, 2026-12-07):** audio output is left for the end of the port. The Standard
Kit pieces are modelled only as far as the boot needs, and anything that would make sound
stops with "audio deferred" instead of pretending to play.

**Observed boot use:** the first bank registration is subcommand 3, slot -1, header IOP
0x146220 size 0x2860, body SPU 0x5010 size 0x8C180. The next command attaches it: subcommand 5,
track -1, bank 0, value 0 (2.12G instructions).

**Observed boot use:** S/PDIF mode 0; effect mode 0x105 (hall, clear work area), delay 0x3C,
feedback 0; effect depth 0x3C/0x3C; effect enable 1; master volume 0x7F/0x7F.

### Module 4: SKSESQ (`compatibility/sk/se_sequencer`)

The game loads `cdrom0:\LIB31\SKSESQ.IRX` ("StandardKit/Sound/SE_Seq_Player", PsIIsksesq 3100).
DATA.CVM's `IRX_NEW/SKSESQ.IRX` is a different build and is not the one read here.

**Fact (disassembly):** the handler 0x1100 dispatches kinds 0 → 0x0770, 1 → 0x0B44, 2 → 0x0CFC,
3 → 0x0FE0, others -0x136. Module arguments: `maxtrack=` (player count) and `maxentry=`
(sequence-data slots), both default 4, 1–16.

Kind 0 subcommands 0 and 0xA register sequence data in a slot of 0xC bytes {flags |= 1, IOP
address, size}; slot -1 = first slot with flags & 1 clear; full or out of range → -0x65; the
result is the slot. Subcommand 5 attaches sequence data to a SKSOUND track: track -1 = SKSOUND
export 16 (first free track); track in use (flags & 1) → -0xCA; slot without data → -0xC9; no free
player → -0x65; MODSESQ export 6 failing → -0x192; on success the track's flags gain bit 0 and
SKHSYNTH export 9 is called (negative → -0x66).

After a successful load SKSESQ sets the player's MODSESQ instance (0x1A0C + player × 0xA48):
output port +0xC = the player, volume 0x7F, pan 0x40, tempo 1000.

Kind 2 (0x0CFC) takes track, subcommand, then a tag that must be 0xA (otherwise the result is 0
and nothing happens) and the subcommand's words. The track must be below SKSOUND's track count
(-0x65), have flags & 3 == 3 (-0xC9) and SKSOUND word +8 == 0xA (export 15, -0x66); the player
holding the track is searched (-0x65).

| Subcommand | Words after the tag | Does | Result |
|---|---|---|---|
| 0, 7 (play) | set, sequence | MODSESQ export 7 selects (negative → -0x66); export 9 starts with mode 0x101 (sub 0: freed at its end) or 1 (sub 7) (non-zero → -0x12F); track flags \|= 0x80010 | the state id |
| 2 (stop) | id | needs track flag 0x80000 (-0x66); export 9 mode 0 (non-zero → -0x130), export 8 frees (non-zero → -0x12E) | 0 |
| others | | | -0x136 |

Kind 3 (0x0FE0) queries a state: track, subcommand, tag 0xA, state id. The track must be below
the count and held by a player (-0x65); there is no flags check. MODSESQ exports 10-12 look the id
up in the player's instance and return -1 when it is not allocated, which SKSESQ turns into -0x12B.

| Subcommand | MODSESQ export | Result |
|---|---|---|
| 0 | 11 (0x26F0) | state flags bit 1 (playing) |
| 1 | 12 (0x276C) | state flags bit 2 (ended) |
| 3 | 10 (0x267C) | the state flags word |
| others | | -0x136 |

Unknown: with a tag other than 0xA, SKSESQ returns register t1, which that path never sets.
Decision: the native side returns 0.

| Part | Native |
|---|---|
| Kind 0 sequence-data table (subcommands 0, 0xA) | yes (exact) |
| Kind 0 subcommand 5 (attach to a track) | yes, with MODSESQ's load |
| Kind 2 (play, stop) | yes |
| MODSESQ (sequencer, `se_engine`) | yes, ticked by SKSOUND's timer; its SE packets go to a sink (below) |
| Kind 3 (state queries) | yes |
| Kind 1 | stops with its arguments |

**Observed boot use:** subcommand 0, slot -1, IOP 0x153240, size 0xF40 (2.12G instructions,
right after the SKHSYNTH bank attach), then subcommand 5, track 0, slot 0. Pressing Start on the
title screen sends kind 2: track 0, play, tag 0xA, set 0, sequence 1 (COMSE.SQ). Pressing Cross on the FES "The Journey / The Answer" menu sends kind 3:
track 0, subcommand 1 (ended?), tag 0xA, id 0, from 0x00520300.

### MODSESQ: the SE sequencer (`compatibility/sk/se_engine`)

The game loads `cdrom0:\LIB31\MODSESQ.IRX`; SKSESQ calls its exports 4-9. It is reimplemented
natively from its disassembly (owner decision "3": no IOP emulation). Offsets below are its .text.

**Fact: sequence data (SQ).** Chunks start with "SCEI" and a name, each word stored
byte-reversed. Vers at the file start; Sequ at Vers +8; Sequ +0x18 is the SeSq chunk's offset
(-1: none), +0x1C an optional "Sesg" chunk. SeSq: +0xC highest set number, +0x10 header size
(0x10) with {u8 volume, u8 pan, u16 tempo} at +0x14, then one offset per set (relative to the
chunk, -1: none). A set: +0 highest sequence number, +4 header size (0xC) with {volume, pan,
tempo} at +8, then one offset per sequence. A sequence: +0 header size (0x10), +4 volume, +5 pan,
+6 tempo, +8 data length; its data follows the header. COMSE.SQ (0xF40 bytes) has 7 sets.

**Fact: data.** [variable-length delta][event], repeated. A byte without bit 7 where a status is
expected ends the sequence (no running status). Events (0x0C9C):

| Status | Bytes after it | Sent to the synth |
|---|---|---|
| 0x9n, 0xAn | b1, b2, velocity | status, b1, b2, scaled velocity, pan (7 bytes) |
| 0xBn | b1, b2, control, then by control (table at 0x2A80) | the bytes read; control 7's last byte is a velocity, scaled; unknown controls end the sequence |
| 0xCn 00/01 | loop id, offset (LE16), count | nothing: jumps to sequence + offset (00: to a delta, 01: to a status); count 0 = endless, otherwise the count of jumps |
| 0xCn 10/11/12/13/20/30/31 | 6 / 3 / 3 / 4 / 2 / 2 / varlen + 2 | the bytes read |
| 0xCn 1F | set, sequence | C0 1F for every state of this instance playing that set and sequence |
| 0xCn 7F | | nothing |
| 0xFF | | nothing: the sequence ended |
| 0x8n, 0xDn, 0xEn | | nothing: logged, the sequence stops |

Velocity (0x0BB0) = velocity × instance volume × SeSq volume / 127² × set volume × sequence volume
/ 127², at most 127. Pan (0x0C44) = 0x40 + instance pan + SeSq pan + set pan + sequence pan −
0x100 (signed bytes), clamped to ±127.

**Fact: timing.** SKSOUND's hard timer ticks every 0x1047 µs (240 Hz; `tickresolution=N` sets
1,000,000/N). Each tick SKSESQ calls export 5, which adds interval << 7 to every playing state's
accumulator and plays sequence ticks while it covers their length: 128,000,000 / tempo, where
tempo is the product of the state's four tempo words, the SeSq tempo and the instance tempo, each
step divided by 1000 (0x07F4). At tempo 1000 a sequence tick is 1 ms. The harness runs the ticks
due by guest time at each vblank end (no more than one second of catch-up).

**Fact: ids and states.** Export 7 takes the first free id after the last one chosen (one
counter for all instances, starting so the first id is 1). A state ending with 0xFF stops
quietly; any other end first sends C0 1F. Stopping a playing state (export 9 mode 0) sends C0 1F.

**Fact: SE packets.** MODSESQ writes 0xFE, 1, a 4-byte id, then the message to the player's output
buffer; MODHSYN reads them. The id is the state's +0x38 word, or, when -1 (always so far),
{port, player, state id, 0xF1}.

**Not modelled:** the output buffer's capacity (MODSESQ drops a packet that does not fit), the
set-to-port table at instance +0x10 (nothing seen fills it), exports 10–14.

**PLACEHOLDER:** MODHSYN, the synth that turns these packets into SPU2 voices, is not reimplemented
yet. The sequencer runs and its packets are counted; no sound effect is heard.

## CRI ADX

The IOP half (DTX, stream joints, SJX, SJRMT, PS2RNA) is replaced natively; see
docs/cri-adx-replacement.md.

## Tests

`compatibility.sk`: the game's boot settings through module 0, scaling, error results and stops;
MODSESQ on synthetic SQ data (chunk checks, ids, timing, loops, velocity and pan, kinds 2 and 3).
`compatibility.libsdr`: libsd entry validation, stored values and refusals; libsdr init, libsd
commands, handler commands, user command dispatch, callback init/quit return values.
