# EE DMA controller (`compatibility/dma`)

`dma::Dmac` models the DMAC global registers at physical 0x1000E000–0x1000E06F: D_CTRL, D_STAT,
D_PCR, D_SQWC, D_RBSR, D_RBOR, D_STADR (EE User's Manual, ps2tek). Channel registers
(0x10008000–0x1000D4FF) are not mapped yet; reads of them show up as unclaimed MMIO in
`boot-run.json` (**Observed:** the SIF library reads D5_CHCR at 0x1000C000).

* D_STAT: channel status bits 0–9 and 13–15 are write-1-clear; mask bits 16–25 and 29–30 are
  write-1-toggle (**Fact**). `pending()` = status & mask, used by the kernel to raise the DMAC
  interrupt (Cause IP3).
* `complete(channel)` is how a high-level service finishes a transfer (the SIF HLE completes
  channel 5 for every IOP → EE packet).
* `cpcond0()` follows D_PCR CPC bits: true when every selected channel has completed (for
  `bc0t`/`bc0f`). Not yet wired to the interpreter's COP0 condition.
* Partial or unaligned register writes are ignored (no observed use).

## Channel transfers (`DmaChannel`, `channels.hpp`)

`p3fes-run` maps the register blocks of channel 1 (VIF1, 0x10009000), 2 (GIF, 0x1000A000),
8 (fromSPR, 0x1000D000) and 9 (toSPR, 0x1000D400). CHCR/MADR/QWC/TADR/ASR0/ASR1/SADR are stored;
setting CHCR.STR runs the transfer.

| Behaviour | Status |
|---|---|
| Normal mode (QWC quadwords from MADR) | modelled |
| Source chain: refe, cnt, next, ref, refs, call, ret, end; ASP/ASR0/ASR1; CHCR.TAG | modelled (refs stall ignored) |
| TTE on VIF1 (tag bits 127:64 sent as two VIFcodes) | modelled |
| IRQ tag + CHCR.TIE ends the transfer | modelled |
| Chain started with QWC > 0 (resume) | moves MADR data first, ends if CHCR.TAG was refe/end/IRQ+TIE (**Decision**, as PCSX2) |
| Scratchpad: bit 31 of an address, SADR wraps at 16 KB | modelled |
| fromSPR/toSPR normal mode, toSPR source chain | modelled |
| Completion: STR clears, D_STAT bit set, inside the CHCR write | **Decision**: no bus timing |
| D_CTRL.DMAE, stall control (STS/STD), MFIFO, interleave, destination chain, TTE on GIF | not modelled; interleave/dest chain/GIF TTE reported in `unsupported()` |
| Channels 0 (VIF0), 3/4 (IPU), 5-7 (SIF, done at a high level by the SIF HLE) | registers not mapped |

The receivers are `graphics::Vif1` (channel 1) and `graphics::GifUnit` PATH3 (channel 2), see
docs/graphics-compatibility.md. `p3fes-run` writes per-channel counts and the first unsupported
case to `boot-run.json` under `graphics`.

Tests: `tests/test_channels.cpp` (normal mode, a chain using every tag kind with TTE, IRQ+TIE,
scratchpad both ways).
