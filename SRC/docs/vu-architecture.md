# Vector units (`runtime/vu`)

Workstream W6 of [continuation-plan.md](continuation-plan.md). Labels follow AGENTS.md §15.

## Status

The control registers the EE writes with `ctc2`, and a micro-mode **reference interpreter**
(`vu::VuMicro`) that runs VU1 microprograms started by VIF1 MSCAL/MSCALF/MSCNT
(docs/graphics-compatibility.md). It interprets; it is not a JIT, and VU1 JIT compilation waits
until this interpreter and its tests are trusted (AGENTS.md §7.2). VU0 micro mode (`vcallms`,
`vcallmsr`) and starting VU1 through CMSAR1 still stop the run as unimplemented. VU0 macro mode
(COP2 arithmetic) is in the EE reference interpreter (docs/interpreter.md).

## Micro mode (`vu::VuMicro`)

Instruction set (**Fact**, VU User's Manual; encodings cross-checked with ps2tek): every upper
FMAC operation (ADD/SUB/MUL/MADD/MSUB/MAX/MINI with bc, Q, I and full forms, the ACC forms,
OPMULA/OPMSUB, ITOF/FTOI, ABS, CLIP, NOP) and every lower operation (LQ/SQ/LQI/LQD/SQI/SQD,
ILW/ISW/ILWR/ISWR, the integer ALU, MOVE/MR32/MTIR/MFIR, FDIV, the clip/status/MAC flag
instructions, branches and jumps with one delay slot, the R unit, MFP, XTOP/XITOP, XGKICK and the
EFU). Float arithmetic reuses the EE interpreter's PS2 float model (`interp::ps2f`). The I bit
loads the lower word into I after the upper op has read the old I. The E bit ends the program
after the next pair. When the upper and lower ops write the same VF, the upper result is kept.

Timing (**Decision**, approximating PCSX2's interpreter; not verified on hardware): one pair per
cycle; reading a VF written less than 4 cycles earlier stalls until it is ready; MAC/status/clip
flags become visible 4 cycles after the FMAC op that set them; Q after 7 (DIV, SQRT) or 13
(RSQRT) cycles, or at WAITQ / the next FDIV; P after PCSX2's EFU latencies or at WAITP / the next
EFU op. Software-pipelined code that reads the previous Q or old flags depends on this.

**Hypotheses / not modelled:** EFU results come from host doubles rounded once (may differ in the
last bits); the RNEXT LFSR is PCSX2's; the D and T bits are reported, not acted on; the VI value a
branch sees right after an integer write, XGKICK and branch stalls, and the M bit are not
modelled. A program that does not end within 50M pairs is stopped and reported.

## Control registers (`vu::controlWrite`)

The interpreter hands `ctc2` writes to TPC (26), FBRST (28), VPU-STAT (29) and CMSAR1 (31) to
`Environment::vu0ControlWrite`; `p3fes-run` binds it to `vu::controlWrite`. Behaviour reference:
PCSX2 (`VU0.cpp` CTC2, `vu0ResetRegs`, `vu1ResetRegs`); no Sony manual was available to confirm it.

| Register | Write behaviour | Grade |
|---|---|---|
| TPC, VPU-STAT | ignored (read-only from the EE) | Hypothesis (PCSX2) |
| FBRST | keeps only bits 2, 3, 10, 11 (D/T enables of VU0/VU1); bit 1 (VU0 reset) clears VPU-STAT bits 0–7, bit 9 (VU1 reset) clears bits 8–15; bits 0 and 8 (force break) do nothing while the VU is idle | Hypothesis (PCSX2) |
| CMSAR1 | would start VU1 at the given address: unimplemented, stops the run | Decision |

A force break while VPU-STAT shows the VU running stops the run (cannot happen yet, nothing runs).
**Unknown:** whether a hardware reset also clears VF/VI registers; PCSX2 leaves them, and so does
this model. **Not modelled:** the reset's effect on VIF0/VIF1 STAT.VEW (VIF registers are not
modelled yet; their MMIO goes to the logging stub, docs/boot-harness.md).

**Observed (SLES-55354):** graphics initialisation at 0x004D8D50 resets VIF1, VIF0 and the GIF
through their MMIO registers, then sets FBRST bit 9 and bit 1 with two `cfc2`/`ctc2` pairs.

## Tests

`runtime.vu`: FBRST kept bits and resets, read-only registers, refusal of CMSAR1 and of a force
break on a running VU; micro mode: FMAC with dest masks, the I immediate, LQ/SQ, a VI loop with a
delay slot, the E bit and TPC, Q latency and WAITQ, MAC flag latency, XGKICK.
