# CRI ADX middleware: IOP side replaced natively (SLES-55354)

Part of the 2026-12-07 sound decision (docs/sound-replacement.md). The game links CRI's ADX
middleware on the EE and loads its IOP half, CRI_ADXI.IRX. The EE half stays original MIPS code
(it decodes ADX on the EE); the IOP half is not emulated: its RPC server and transfer protocol are
replaced by native code in `compatibility/cri`. Addresses below are CRI_ADXI.IRX `.text` offsets
(the IRX is stripped; names are CRI's library names from the version strings, functions are
described by behaviour, not named). Labels follow AGENTS.md §15.

## Libraries

**Fact** (version strings in main.elf): DTX 1.10, PS2RNA 1.32, SJX 1.09, SJRMT 1.03, ADXT 9.44,
ADXF 7.30.

| Library | Role | IOP functions (DTX user function n = RPC function 0x400+n) |
|---|---|---|
| DTX | RPC server 0x90000200 and ping-pong buffer channels | RPC 2 create channel, 3 destroy |
| SJRMT | EE mirrors of IOP stream joints over DTX channel 0 | 0 create, 1 destroy, 2 set u16, 3 attach channel 0 |
| PS2RNA | PCM output on the IOP (SPU2) | 8-0x11 |
| SJX | EE creates and drives IOP stream joints | 0x20 SJRBF create, 0x21 SJMEM create, 0x22 SJUNI create, 0x23-0x2A methods |

## DTX (`dtx.hpp`)

**Fact** (EE: DTX_Init 0x0055BCE8 binds 0x90000200 and loops forever on failure; IOP server
function 0x720, create 0x9D0, destroy 0xAE8, exchange 0xB24):

- RPC 2 creates channel `id` (< 16) with an EE buffer (64-byte aligned), an IOP buffer (32-byte
  aligned) and a size (multiple of 64); invalid or already active → 0, else a handle. The IOP
  buffer is cleared.
- RPC 3 destroys by handle. RPC 0x400+n calls user function n with the argument buffer, which is
  also the reply.
- Exchange: the last 0x40 bytes of the buffer are a trailer with a sequence number at +0x3C. The
  EE sends with sequence+1 by `sceSifSetDma` EE→IOP buffer. The IOP channel starts waiting; when
  the IOP buffer receives data with a newer sequence it calls the channel's receive callback, then
  its send callback fills the buffer, sets sequence+1 and DMAs the buffer back to the EE buffer.

**Decision:** handles are stand-ins (0x00DE0000 + id·0x44), outside IOP RAM; the EE only passes
them back. The SIF layer tells DTX when plain data lands in IOP RAM (`Sif::setDataListener`).

## Stream joints (`stream_joint.hpp`)

CRI's stream joints are chunk queues: chunks {IOP address, signed size} on lanes 0-3 (CRI uses lane
0 for free space, lane 1 for data). Methods by function-table offset: +0xC destroy, +0x10 uuid,
+0x14 reset, +0x18 get chunk, +0x1C unget (to the front), +0x20 put (to the back), +0x24 data size,
+0x28 is-get-chunk, +0x2C error-function setting.

**Fact** (SJUNI: create 0x7A68/0x7AC0, function table .data 0xD530, uuid .data 0xC940):

- 64 objects; create(mode, work, work size) → 0 when all are used. Node pool = work size / 16
  (rounded toward zero); reset puts every node on the free list and empties the lanes.
- Get(lane, n): empty lane → {0,0}; n ≥ first chunk's size → the whole chunk (node freed);
  otherwise mode 1 splits off the first n bytes, other modes return {0,0}.
- Put / unget ignore chunks with size ≤ 0 or address 0; mode 1 merges a chunk adjacent to the
  lane's tail (put) or head (unget); a full node pool calls the error function.
- Data size = sum of the lane; is-get-chunk returns the first chunk's size and, in mode 1,
  size ≥ n, otherwise size == n.
- Invalid lanes (≥ 4) call the joint's error function with -3; the default (0x7900) only prints.

**Decision:** the native model stops the run where CRI calls the error function (the original
prints and carries on with a no-op; reaching it means our model or our inputs are wrong). Nodes are
kept natively, not in the IOP work area the EE passed (nothing else reads it). Handles are
stand-ins (0x00E00000 + slot·0x30).

**Not replaced:** SJRBF (0x67C8, function table .data 0xD500) and SJMEM (0xB2D8); their SJX
create functions stop the run.

## SJX (`sjx.hpp`)

**Fact** (0x8AE0-0x8DB8): every function takes the joint handle at +0 and calls through the
joint's function table without checking it. Arguments and replies:

| n | Call | Arguments | Reply |
|---|---|---|---|
| 0x22 | SJUNI create | +0 mode, +4 work, +8 work size | +0 handle |
| 0x23 | destroy | | |
| 0x24 | uuid | | +0..+0xF |
| 0x25 | reset | | |
| 0x26 | get | +4 lane, +8 bytes | +0 address, +4 size |
| 0x27 | unget | +4 lane, +8 address, +0xC size | |
| 0x28 | put | +4 lane, +8 address, +0xC size | |
| 0x29 | data size | +4 lane | +0 bytes |
| 0x2A | is-get-chunk | +4 lane, +8 bytes | +0 result, +4 first chunk size |

**Decision:** a handle that names no native joint stops the run (the original would jump through
garbage).

## SJRMT (`sjrmt.hpp`)

**Fact** (create 0x914C, destroy 0x920C, 0x9218, attach 0x9228, receive 0x8F60, send 0x900C):

- 32 slots of 0x14 bytes: used, u16 (+2, function 2), IOP joint (+4), EE id (+8), lane (+0xC: 0
  when the EE passes direction 1, else 1), EE object (+0x10). Create returns the slot or 0.
- Send (IOP→EE, every exchange): for each used slot, take every chunk on its lane (get with
  0x7FFFFFFF bytes) into 16-byte entries {flag 0, lane, u16, EE object, address, size}, at most
  0x80 entries; +0 = count.
- Receive (EE→IOP): +0 count, entries from +0x10; each entry with flag 0 names a slot at +4 and its
  chunk is put on **lane 1** of that slot's IOP joint.

So for a lane-0 slot the IOP offers free space, the EE writes data into IOP memory (SIF DMA) and
hands the chunk back as data. **Decision:** create with a handle naming no native joint stops the
run (the original would fail at the next exchange).

## PS2RNA (`ps2rna.hpp`)

**Fact:**

- 0xC (0x14C8): stores the base sampling frequency (the EE sends 48000) and initialises CRI's IOP
  engine (0x1FAC, reference-counted), returns the output mode (.data 0xD410, initially 0).
- 0xB (0x1494): sets the output mode (0x1798 accepts 0, 1, 2 only), then shuts the engine down and
  initialises it again.
- 0xA (0x1408): engine set-up (0x1C70 with three arguments), then binds DTX channel 1 with receive
  0xEA0 (a command list, opcodes 0-0xD through the table at .data 0xC390) and send 0x10F8 (writes
  count 0). Not replaced yet.
- 8 (0x12B8): creates one of 16 players (0x1C bytes at .bss 0xE770): +0 channel count, +8.. one
  stream joint per channel. Not replaced yet.

**PLACEHOLDER:** the engine initialisation sets up nothing (no SPU2 voices, no sound memory, no
audio). A restart (0xB with the engine running) stops the run.

## Current boot result

The boot gets through DTX init, SJRMT attach, PS2RNA engine init and 16 SJUNI + SJRMT pairs (one
per PCM channel buffer) and stops at PS2RNA function 0xA (6.63 M instructions). Next: the PS2RNA
engine set-up and players, which consume PCM from lane 1 at the playback rate; this is where
native audio output starts.

## Tests

`compatibility.cri`: DTX create validation, user functions, the ping-pong exchange (stale sequence
ignored), SJUNI split/merge/node pool/modes, SJX functions over DTX, SJRMT exchange both ways and
the PS2RNA output mode. Synthetic data only.
