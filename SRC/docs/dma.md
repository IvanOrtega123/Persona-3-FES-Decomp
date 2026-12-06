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

Not implemented (W5): channel transfers themselves (VIF0/1, GIF, IPU, SIF2, SPR), chain modes,
stall control, and their timing. Each will be added with the first boot step that needs it.
