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
| CRI ADX (ADXT 9.44, ADXF 7.30, PS2RNA, DTX 1.10) | CRI_ADXI.IRX | DTX RPC (not reached yet) |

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
  the Standard Kit's 0x90F0 stops the run (next step).
- A no-wait call (a0 = 0) and every other command stop the run.

Callback thread init returns -1 when called twice, like the original; otherwise
`kCallbackThreadStandIn` (1) instead of an EE thread id (**Decision**: the only caller, 0x0051FC90,
returns it to 0x0010CC90, which ignores it). Quit returns 0, or -1 without init.

**PLACEHOLDER:** no audio is produced. Key-on is recorded (`Libsd::keyedOn`) and logged, nothing
plays. Voice synthesis, effects and sound memory transfers are later work.

**Observed boot use** (game sound init 0x0010CC70 and 0x0051FC90): remote init twice, callback init
with priority 0x20, MVOLL/MVOLR of core 0 = 0x3FFF and of core 1 = 0, MMIX core 0 = 0x0FC0,
core 1 = 0x0FCC, then Standard Kit commands.

## Standard Kit commands (not replaced yet)

**Observed:** functions 0x0051FD40, 0x0051FE00, 0x0051FEB0, 0x0051FF88, 0x00520030, 0x005200F0,
0x00520198, 0x00520268 clear a 0x40-byte buffer at 0x00784E00, fill it (+0 = 0, +4 = a kind
number, then the arguments) and send it with remote call (1, 0x90F0, buffer, 0x40). The meaning of
the kinds and their arguments has to come from SKSOUND.IRX's user command handler.

## Tests

`compatibility.libsdr`: libsd entry validation, stored values and refusals; libsdr init, libsd
commands, handler commands, user command dispatch, callback init/quit return values.
