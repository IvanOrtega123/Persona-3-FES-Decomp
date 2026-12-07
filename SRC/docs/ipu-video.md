# Movies and the IPU (SLES-55354)

Status: superseded for movies. The project owner chose option 2 (native decoding) on 2026-12-07;
see docs/video-playback.md. The IPU stays unmodelled; this page keeps the research that led to
the decision.

## Where the boot meets the first movie

**Observed (p3fes-run, commit 23482a9, 8G instructions):** at about 3.06G instructions the game
prints `##### MOVIE START #####` and opens `DATA.CVM` `SFD/P3KOEI.SFD` (disc LBA 2228608,
1,941,504 bytes; the Koei logo). It creates a CRI PS2RNA player with 2 channels (the movie's
audio), reads 304 and then 98 sectors of the file, and then never reads again. Up to 8G
instructions, the main loop keeps running (1,356 VBLANKs), but the movie makes no progress.

**Observed register traffic (counts at 8G):**

| Register | Access | Count | Last value / note |
|---|---|---|---|
| IPU_CMD 0x10002000 | write (4 bytes) | 45,058,958 | 0x40000008 (FDEC, 8 bits), from func_00504D48 |
| IPU_CMD 0x10002000 | read (8 bytes) | 45,058,951 | polled for BUSY (bit 63) in func_004FF718 |
| IPU_CTRL 0x10002010 | read / write | 45M / 6 | bit 14 polled; reads 0 |
| IPU_BP 0x10002020 | read | 2 | |
| D4_CHCR 0x1000B400 (to IPU) | write | 11 | 0x30000100 |
| D4_MADR 0x1000B410, D4_QWC 0x1000B420, D4_TADR 0x1000B430 | write | 3 / 4 / 3 | last 0x00080000 / 0x00160380 / 0x01683800 |
| D3 (from IPU) 0x1000B000-0x1000B080 | write | | set up by func_004FCB58 |

**Fact:** none of the IPU registers or DMA channels 3/4 are modelled (docs/dma.md), so the
unclaimed MMIO stub returns 0. The game's decoder then sees an IPU that is never busy, never
consumes the bitstream and never returns data, and repeats FDEC forever.

**Hypothesis:** func_004FF718 (wait for IPU_CMD.BUSY or IPU_CTRL bit 14, feeding DMA channel 4
when the input FIFO runs low) and func_00504D48 (issue an IPU command) belong to the movie
library's IPU driver. The USA-derived symbols `H_SfdPlay_*` (0x0010A8D0-0x0010C0F0) are the
game's own movie task wrapper above it. Neither is verified on the Europe ELF yet.

## Options (decided: option 2)

1. IPU compatibility layer (`compatibility/ipu`): IPU commands (BCLR, IDEC, BDEC, VDEC, FDEC,
   SETIQ, SETVQ, SETTH, CSC, PACK), input FIFO fed by DMA channel 4, output by DMA channel 3,
   MPEG-2 intra/non-intra decoding and colour conversion. Keeps the game's movie code unchanged.
2. Native replacement of the movie library at its entry points, decoding SFD (MPEG video + ADX
   audio) on the host.
3. A documented PLACEHOLDER that ends each movie at once, as if skipped, to explore the boot past
   the logos.

## Unknown

- Resolved: 39 movies are MPEG-1 video and three are MPEG-2 (docs/video-playback.md).
- Whether the Koei logo can be skipped by the player on hardware.
