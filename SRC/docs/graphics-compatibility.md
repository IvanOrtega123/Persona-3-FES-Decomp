# Graphics compatibility (`compatibility/graphics`)

PS2-specific, not game-specific, no platform code. Workstream W5 of
[continuation-plan.md](continuation-plan.md). Today the module holds only the GS privileged
registers; GIF processing, GS local memory and the renderer interface are not written yet.

## GS privileged registers (`GsPrivileged`)

Mapped at physical 0x12000000–0x12001FFF by `p3fes-run`.

**Fact** (GS User's Manual, ps2tek): 64-bit registers on a 16-byte stride. PMODE 0x12000000,
SMODE1 +0x10, SMODE2 +0x20, SRFSH +0x30, SYNCH1/2 +0x40/+0x50, SYNCV +0x60, DISPFB1 +0x70, DISPLAY1
+0x80, DISPFB2 +0x90, DISPLAY2 +0xA0, EXTBUF +0xB0, EXTDATA +0xC0, EXTWRITE +0xD0, BGCOLOR +0xE0 are
write-only. CSR 0x12001000, IMR 0x12001010, BUSDIR 0x12001040, SIGLBLID 0x12001080.

CSR: bit 0 SIGNAL, 1 FINISH, 2 HSINT, 3 VSINT, 4 EDWINT (event flags, writing 1 clears), 8 FLUSH,
9 RESET, 12 NFIELD, 13 FIELD, 15:14 FIFO, 23:16 REV, 31:24 ID. IMR bits 8–12 mask the events'
interrupts (INTC cause 0).

| Behaviour | Status |
|---|---|
| VSINT set at every VBLANK start | modelled |
| FIELD alternates at every VBLANK start while SMODE2.INT = 1 (interlaced) | modelled |
| Event interrupt (INTC 0) when an event is set and IMR does not mask it | modelled |
| Writing 1 to an event bit clears it; RESET clears all events | modelled |
| IMR from MMIO and from the `GsPutIMR` kernel call (`KernelConfig::gsPutImr`) | modelled |
| FIFO reads as empty (01) | **Decision**: nothing queues GIF data yet |
| REV/ID read as 0 | **Unknown**: the real values are not established here |
| SIGNAL, FINISH, HSINT, EDWINT, NFIELD, FLUSH | not modelled (stay 0): no GIF packets, no H-blank events |
| FIELD in progressive mode | not modelled (stays as it is) |
| Reads of display registers return 0 | **Hypothesis**: write-only registers read as 0 (unverified) |
| Display registers stored as written (`display(index)`) | for the future renderer |

**Observed (SLES-55354):** the game calls `SetGsCrt(interlace=1, mode=3 (PAL), frame=0)`, sets IMR to
0xFF00 (all GS interrupts masked), writes SMODE2 = 1 (interlaced, field mode) and reads CSR in its
VBLANK handler 0x0019EA90, which ends the INTC handler chain (returns -1) when FIELD is 0. CRI's
handler later in the chain (0x00199740) wakes the CRI file-server threads, so without FIELD the
game's file system never progresses (docs/boot-harness.md).

Tests: `compatibility/graphics/tests/test_gs_privileged.cpp` (field alternation, write-only display
registers, VSINT clear, IMR-gated interrupt edge, RESET).
