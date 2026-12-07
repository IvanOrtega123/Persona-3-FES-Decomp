# Vector units (`runtime/vu`)

Workstream W6 of [continuation-plan.md](continuation-plan.md). Labels follow AGENTS.md §15.

## Status

Only the control registers the EE writes with `ctc2` are modelled. No VU0 or VU1 microprogram runs:
`vcallms`/`vcallmsr` and writes to CMSAR1 still stop the run as unimplemented, and there is no VU1
register file, data memory or micro memory yet. VU0 macro mode (COP2 arithmetic) is in the
reference interpreter (docs/interpreter.md).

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
break on a running VU.
