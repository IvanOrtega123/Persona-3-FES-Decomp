# Graphics compatibility (`compatibility/graphics`)

PS2-specific, not game-specific, no platform code. Workstream W5 of
[continuation-plan.md](continuation-plan.md). The module holds the GS privileged registers, the
GS local memory layouts, the GS general register file with image transfers and primitive
assembly, the GIF packet processor with its three PATHs, VIF1 and the renderer interface
(`GsGpu`). `p3fes-run` feeds them from DMA channels 1 and 2 and the VIF1 FIFO. Drawing happens
only on the GPU (see "GPU renderer"); there is no CPU rasteriser. Not written yet: PATH
arbitration.

| Piece | File | Status |
|---|---|---|
| Privileged registers (CSR, IMR, SIGLBLID, display regs) | `gs_privileged.hpp` | modelled, mapped by `p3fes-run` |
| Local memory, every PSM layout | `gs_memory.hpp` | modelled, tested |
| General registers, transfers, primitive assembly | `gs_core.hpp` | modelled, tested |
| Renderer interface (drawing is GPU only) | `gs_gpu.hpp` | sprites, triangles, lines, points; see "Drawing rules" and "GPU renderer" |
| GIFtag / PACKED / REGLIST / IMAGE | `gif.hpp` | modelled, tested |
| GIF registers, PATH1-3 (`GifUnit`) | `gif_unit.hpp` | each PATH processed on arrival, no arbitration |
| VIF1 command stream, MPG, DIRECT/DIRECTHL | `vif.hpp` | modelled, tested; UNPACK/MSCAL* skipped and counted |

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

## GS local memory (`GsLocalMemory`)

4 MB, addressed by block pointer (BP, 256-byte blocks) and buffer width (BW, 64-pixel units).

**Fact** (GS User's Manual ch. 8, ps2tek): 512 pages of 8 KB; a page is 32 blocks of 256 bytes; a
block is 4 columns of 64 bytes. Page sizes in pixels: PSMCT32/24 64×32, PSMCT16/16S 64×64, PSMT8
128×64, PSMT4 128×128 (Z formats as their colour counterparts). PSMT8H/4HL/4HH store in bits
31:24 / 27:24 / 31:28 of a PSMCT32 word.

The in-page block order and in-block pixel order are generated from their bit structure
(`gs_memory.cpp`) rather than typed in as tables. **Verified**: on 2026-12-07 every entry of the
generated orders was compared with PCSX2's `GSTables.cpp` (blockTable32/16/16S/8/4,
columnTable32/16/8/4): all equal. PCSX2 is GPL; nothing was copied from it.

**Decisions** (same as PCSX2): x and y wrap at 2048; block numbers wrap at 16384 (4 MB); BP is
added to (not ORed with) the in-page block number; Z formats XOR the in-page block number with 0x18.

Tests (`tests/test_gs_memory.cpp`): spot addresses for every layout, a no-collision check that each
layout maps one page of pixels onto exactly one 8 KB page, and the shared-word modes keeping each
other's bits.

## GS general registers (`GsCore`)

All general registers 0x00–0x62 are stored as written; a write to an address that names no
register is reported through `unsupported()` and has no effect.

| Behaviour | Status |
|---|---|
| Vertex queue: XYZ2/XYZF2 queue and kick, XYZ3/XYZF3 queue only, PRIM empties the queue | modelled |
| Point / line / line strip / triangle / strip / fan / sprite assembly, attributes from PRIM or PRMODE (PRMODECONT.AC) | modelled, handed to a listener |
| Reserved primitive type 7 | reported, vertex dropped |
| Rasterisation (drawing into local memory) | on the GPU through `GsGpu`, see "Drawing rules" |
| Host → local (TRXDIR 0, data through HWREG / GIF IMAGE), all PSMs incl. 24-bit packing | modelled |
| Local → host (TRXDIR 1): pixels queued packed as 64-bit words (`popHostRead`) | modelled; not yet readable by the guest (needs the VIF1/GIF FIFO and BUSDIR) |
| Local → local (TRXDIR 2), DIR order | modelled for equal pixel sizes; different sizes reported |
| HWREG data after a transfer's last pixel, or with no transfer active | dropped (**Decision**) |
| Last local → host word of an odd-sized transfer | padded with zero bits (**Decision**) |
| SIGNAL / LABEL update SIGLBLID; SIGNAL and FINISH set their CSR events | modelled (`GsPrivileged::signal/label/finish`) |
| A second SIGNAL stalls the GS until CSR.SIGNAL is cleared | not modelled (write applied) |
| FINISH timing | immediate (drawing is synchronous here) |

## GIF packets (`GifUnpacker`)

**Fact** (EE User's Manual ch. 7, ps2tek): GIFtag NLOOP 14:0, EOP 15, PRE 46, PRIM 57:47, FLG 59:58,
NREG 63:60 (0 = 16), REGS 127:64. PACKED descriptors convert as follows (bit positions in the
128-bit data): RGBAQ R 7:0, G 39:32, B 71:64, A 103:96 with the latched Q; ST S/T 63:0 and Q 95:64
latched; UV U 13:0, V 45:32; XYZF2 X 15:0, Y 47:32, Z 91:68, F 107:100; XYZ2 X, Y, Z 95:64; ADC
(bit 111) turns XYZF2/XYZ2 into XYZF3/XYZ3; FOG F 107:100; A+D writes 63:0 to the register at
71:64; TEX0/CLAMP/XYZF3/XYZ3 take 63:0. Q resets to 1.0 at each tag. REGLIST writes 64-bit words,
an odd count pads the last quadword. IMAGE and FLG 3 send quadwords to HWREG.

* PRE is honoured for PACKED tags only (**Decision**, as PCSX2; the manual's wording does not settle
  REGLIST/IMAGE).
* Descriptor 0xB (reserved) writes nothing (**Unknown** what hardware does). In REGLIST, A+D (0xE)
  writes nothing (**Hypothesis**: the manual says REGLIST cannot use it).
* One `GifUnpacker` per PATH keeps the tag state across calls, so DMA slices may split packets.
  PATH1/2/3 arbitration (IMAGE-mode slicing of PATH3, PATH priority) is not implemented yet.

Tests (`tests/test_gif.cpp`): CT32/CT24/T4 uploads, local → host round trip, local → local into a Z
buffer, PACKED conversions and the Q latch, ADC, strip assembly, REGLIST padding, split packets,
SIGNAL/FINISH/LABEL.

## VIF1 (`Vif1`) and the GIF unit (`GifUnit`)

See the header comments for the facts. The VIFcode stream is cut into commands with their exact
data sizes (UNPACK: `(n * (32 >> vl) * (vn + 1) + 31) / 32` words with n reduced for filling
writes when CYCLE.WL > CL). MPG data goes to VU1 micro memory, DIRECT/DIRECTHL quadwords to GIF
PATH2.

**UNPACK** writes VU1 data memory (`vu::VuMicro`, 16 KB, addresses wrap at 1024 quadwords):
S/V2/V3/V4 with 32/16/8-bit elements (sign-extended unless USN) and V4-5 (RGBA 5:5:5:1 to
`c << 3`, alpha bit to 0x80). Vector j goes to `ADDR + (j / WL) * CL + j % WL` when WL <= CL
(skipping write) and to `ADDR + j` otherwise (filling write; cycles `j % WL >= CL` read no data).
FLG adds TOPS. STMOD 1 adds ROW, 2 accumulates into ROW. With the m bit, STMASK selects per lane
and per cycle row (min(j % WL, 3)): data, ROW, COL[row] or write protect. **Decisions (unknown
hardware behaviour):** V2 writes (x, y, x, y) and V3 writes w = 0 when the mask lets the undefined
lanes through; lanes of data-less filling cycles take ROW.

**Double buffer:** BASE and OFFSET are kept; OFFSET also sets DBF = 0 and TOPS = BASE. MSCAL,
MSCALF and MSCNT set TOP = TOPS, ITOP = ITOPS, flip DBF and set TOPS = BASE (+ OFFSET when DBF is
now 1), then run the microprogram (MSCNT from where the last one stopped) to its end before the
next VIFcode (**Decision:** synchronous, so FLUSH*/MSCALF have nothing to wait for and VIF1_STAT
shows only DBF). XGKICK sends the GIF packet at `VI[is] * 16` to PATH1 at once, reading quadwords
until EOP. Only the VIFcode interrupt bit is still counted in `skipped()`.

**PATH3 masking** (GIF_MODE.M3R, VIF1 MSKPATH3): GIF_STAT reports M3R/M3P/IMT/PSE and FQC. While
PATH3 is masked, GIF DMA data is held in order (FQC = held quadwords, at most 16) and goes to the
GS when the mask clears. **Observed (SLES-55354, func_004D6590):** the game masks PATH3 by a 16-byte
store to the VIF1 FIFO, polls GIF_STAT.M3P, starts a GIF chain, polls GIF_STAT.FQC != 0, then starts
a VIF1 chain whose MSKPATH3 releases PATH3. Without M3P/FQC the boot spun there from ~2.135G
instructions. **Decision:** the GIF DMA itself completes at once instead of stalling on a full FIFO.

**Mask at packet end.** **Fact** (EE User's Manual, MSKPATH3): a mask set while PATH3 transfers
takes effect at the end of the current GIF packet. **Observed (SLES-55354 title screen,
2026-12-08):** each frame the game holds a GIF chain of 16 texture packets (88,607 quadwords)
behind the mask, then its VIF1 chain repeats `MSKPATH3 0, MSKPATH3 1` back to back, each pair
followed by the VU1 draws that use that texture. Releasing everything at the first unmask let the
later textures overwrite the shared texture pool (0x3200-0x3FFF) before the earlier draws read
it: the title screen showed a font sheet and garbage blocks instead of the window background.
**Decision (model):** clearing MSKPATH3 marks held data as running; setting it again before any
other VIFcode (NOP aside) sends exactly one packet, to its EOP; any other VIFcode, a GIF_STAT
read, a GIF_MODE write, new GIF DMA data or the next vblank sends the rest. A packet that the DMA
had not finished when the mask came is completed when its data arrives. With this, the title
screen matches the original's layout; the movie-phase dump at 10.5G is byte-identical to before.

A+D writes to register address 0x7F are ignored silently: **Observed** as packet padding in this
game; no register exists there. Other unknown addresses are reported.

**Observed in a 3.0G-instruction boot (2026-12-07):** 75 VIF1 chains (167k quadwords), 17,294
PATH2 tags, 232 PATH3 tags, 5,961 primitives assembled; VIF1 skipped 5,500 UNPACKs and 2,750
MSCALFs (VU1 work); the main thread then waits on a semaphore each frame (syscall 0x32).

## Observed GS traffic (SLES-55354)

From `boot-run.json` (unclaimed MMIO) of the 2026-12-07 boot runs: the game starts a **GIF DMA**
(channel 2, CHCR 0x101 = normal mode, from memory) of 0x11 quadwords at 0x00966D60, and a **VIF1
chain** (channel 1, CHCR 0x105, TADR 0x007B7300); it writes GIF_CTRL (0x10003000), VIF0/VIF1 FBRST
and VIF1_ERR, and 16-byte stores to the VIF1 FIFO (0x10005000). It also runs ~80 scratchpad DMA
transfers each way (channels 8/9). Since the channel transfers were added these all move data;
see `boot-run.json` → `graphics` for what a run fed through.

## GS dumps (`p3fes-run --gs-dump <instructions>`, `gs_image.hpp`)

Research instrument. At each given instruction count `p3fes-run` writes `<out>/gs-<n>/gsmem.bin`
(the 4 MB local memory, little-endian words), one BMP per buffer that host → local transfers
wrote colour pixels into (`GsCore::uploadTargets()`: bounding rectangle per DBP/DBW/DPSM), and
`displayN.bmp` for each read circuit PMODE enables (DISPFB/DISPLAY, unscaled, no merge),
`frame.bmp`, both circuits merged as on screen (`composeDisplay`, see `gs_image.hpp` for the
PCRTC facts and the hypotheses taken), and
`draws.txt`: the privileged display registers and every primitive drawn so far grouped by FRAME
(FBP/FBW/PSM) and TEX0 (TBP/TBW/PSM), with primitive and pixel counts (`GsCore::drawGroups()`). Indexed
buffers are skipped (no CLUT lookup yet). The images come from the user's own disc: they stay
in the gitignored output folder.

**Verified (2026-12-07, boot to 4.5G instructions):** the native movie player's frames uploaded by
the game itself (func_00193620, BITBLT of 16-pixel PSMCT32 columns) land in a 640×448 PSMCT32
buffer at BP 0x2E80, BW 10; the dumps at 3.2G and 3.8G show the Koei logo animation correctly
de-swizzled, which also confirms the PSMCT32 layout and host → local path on real data. The
displayed framebuffer is still black: see the observation under Drawing rules.

## Drawing rules

What the GPU renderer's pixel shader applies. These rules were first written as a software
rasteriser (`gs_raster.cpp`), which the GPU renderer was verified against word for word. The
software rasteriser was removed on 2026-12-08 at the project owner's request ("must be directly on
GPU"); commit 3888364 is the last one that has it. Its behaviour is now pinned by known-answer
tests (see "GPU renderer").

| Feature | Status |
|---|---|
| Sprites, triangles (list/strip/fan), lines, points | drawn; flat (last vertex) or Gouraud (IIP) colour |
| XYOFFSET, SCISSOR, context 1/2 (PRIM.CTXT) | applied |
| Frame PSMCT32/24/16/16S, FBMSK, FBA, COLCLAMP | applied (FBMSK on 16-bit frames in 32-bit space: **Decision**) |
| Z32/24/16/16S, ZTST, ZMSK; ZTE = 0 means no test and no Z write | applied (**Decision** for ZTE = 0, as PCSX2) |
| Alpha test (ATST, AREF, AFAIL), destination alpha test (DATE/DATM) | applied |
| Blending ((A-B)*C>>7)+D with ABE, PABE | applied |
| Textures CT32/24/16/16S, T8/T4 (+8H/4HL/4HH) with CSM1 CLUT (CLD 0-5), TEXA, CLAMP modes, TFX, TCC, FST/STQ | applied |
| TEX1 LOD (LCM, L, K), MMAG/MMIN nearest or bilinear on the base level | applied (**Decision**: no mipmap levels are read; MMIN 2/4 act as nearest, 3/5 as bilinear) |
| Mipmap levels (MIPTBP), CSM2 (TEXCLUT), fog, dithering, AA1, SCANMSK | not applied (CSM2 reported) |
| Coverage | integer sample positions, top-left rule (**Decision**; not yet compared with hardware/PCSX2 output) |

Tests (now in `platform/windows/graphics/tests/test_d3d11_gs.cpp`, run on the GPU): sprite
coverage and scissor, DECAL texturing, alpha blend, two triangles sharing an edge with no gap or
overlap, Z GEQUAL, T8 through a CSM1 CLUT, TEX1 bilinear.

The observations below were made with the software rasteriser, before the GPU renderer existed.

**Observed (2026-12-07, boot to 3.4G with the rasteriser on):** DISPFB1/2 both read FBP 0, FBW 10
(DBY 1 on circuit 2, the interlaced field). Every primitive the GIF delivered up to then is an
untextured, unblended sprite: 3,920 into FBP 0 and 4,040 into FBP 0x1400 (both BW 10, PSMCT32,
together ~130M pixels) plus one 1024-wide clear. They are the double-buffer clears; the displayed
frame is opaque black (0x80000000 everywhere). No textured primitive reads the movie buffer at
0x2E80. Meanwhile VIF1 skipped 2,781 MSCALF and 5,562 UNPACK. **Hypothesis:** the movie quad (and
the rest of the game's drawing) is built by a VU1 microprogram from UNPACKed data and sent with
XGKICK on PATH1 (0 PATH1 tags so far, as expected with no VU1); confirming it needs the VIF1 UNPACK
path and a VU1 interpreter, the next graphics step.

**Verified (2026-12-07, same boot with VIF1 UNPACK and the VU1 interpreter):** 2,781 VU1
programs (200k instruction pairs) and 2,781 XGKICKs gave 8,343 PATH1 tags. The draw tally now
shows textured, blended triangle strips reading the movie buffer at TBP 0x2E80 (22 per frame
buffer) and PSMT4 textures at 0x32A0-0x3600 into both frame buffers, and the display dump at 3.3G
shows the Koei logo animation on the displayed frame. The frame is greyer than the
uploaded movie frame: the project owner confirmed the Koei movie fades in (2026-12-07), which
matches.

**Observed (2026-12-07, boot to 14G with VU1 and bilinear filtering):** the displayed frame shows
the Atlus logo fading in at 6.0G and the P3 opening movie at 10.5G and 13.9G, both drawn by VU1
through the software GS. By 14G: 4,369 VU1 programs, 12,159 PATH1 / 196,455 PATH2 / 59,287 PATH3
tags, 87,991 primitives. No GS, GIF or VU1 unsupported behaviour was reported.

## Live window (`p3fes-run --window`)

`render::FramePresenter` (engine/renderer, no platform code) is the interface; the Windows backend
`platform::openD3d11Window` (platform/windows/graphics) opens a Win32 window and draws the picture
with Direct3D 11 (a dynamic RGBA texture on a full-screen triangle, bilinear scaling, 4:3
letterboxed, no vsync so the emulation is not paced by the display). At every vblank start
`p3fes-run` reads back from the GPU only the blocks the two read circuits show
(`displayBlocks`, `GsGpu::downloadBlocks`), composes them (`composeDisplay`) and presents the
picture; closing the window stops the run ("window closed").
The window also takes controller and keyboard input and paces the run to real time
(docs/input.md).

**Measured (2026-12-07, boot to 3.5G):** 592 frames presented for 593 vblanks in 158 s, the same
time as without the window (about 3.7 frames per second: the EE interpreter is the bottleneck).

**Measured (2026-12-08, boot to the title screen, 12.4G = 2,102 vblanks = 42 s of game time,
`--window --no-pace`, RTX 4060):** presenting was about 45% of the time (a 4 MB readback and a
per-pixel `pixelAddress` per frame): 46.7 s, slower than real time. `readRgba` now addresses
pixels through one page table per mode, `composeDisplay` skips the floating-point blend where the
alpha is exactly 0 or 1 (same result), and only the displayed blocks are read back: 34.5 s.
Tested: `readRgba` equals `readPixel` for every mode with block/x/y wrapping, and the merge equals
the former per-pixel version on random registers, also when only `displayBlocks` were copied; the
title-screen dump (12.30G) is byte-identical.

## GPU renderer (always on in `p3fes-run`)

`graphics::GsGpu` (compatibility/graphics/gs_gpu.hpp, no platform code) is the interface: GsCore
hands it, in GIF order, every primitive with the drawing registers in effect (`GsDrawState`),
every CLUT load the TEX0 CLD rules decide on, host -> local pixels (also partial transfers, before
any draw that follows them) and local -> local copies. `buildGpuVertices` normalises a primitive
into what the pixel shader draws: sprites become two triangles, flat shading takes the last vertex's
colour, lines are stepped into single pixels and points sit on `ceil` of their position.

The Direct3D 11 backend (`platform::openD3d11Gs`, platform/windows/graphics/d3d11_gs.cpp):

- **Memory.** The 4 MB local memory is one raw buffer on the GPU with the same word layout as
  `GsLocalMemory`, followed by the 512-entry CLUT. Nothing is converted to Direct3D textures or
  render targets, so every PSM, aliasing between buffers and the PCRTC readout keep their meaning.
- **Drawing.** Direct3D rasterises the triangles into no render target (viewport 2048x2048,
  positions + 0.5 so its pixel-centre samples fall on the GS's integer coordinates). The pixel
  shader is a port of `drawFragment`/`sampleTexture` (TFX, TEXA, CLUT, TEX1 LOD and bilinear,
  alpha/destination-alpha/depth tests, blending, PABE, COLCLAMP, FBA, FBMSK, 16-bit packing) and
  of the gs_memory.cpp swizzle, reading and writing the buffer through a rasterizer-ordered view,
  so overlapping primitives of one draw call land in submission order. Consecutive primitives with
  the same drawing state go into one draw call.
- **Exactness (Decision).** Triangles and sprites do not use Direct3D's attribute interpolation:
  each Direct3D triangle has a record with its GS vertices, and the shader computes edge weights,
  colours, Z (in double), STQ and UV per pixel with the same float operations, in the same order,
  as the removed software rasteriser (`precise`, no fused multiply-add). Divisions go through double precision when
  the device has extended double instructions, because GPU float division is not correctly
  rounded. Points use their vertex values unchanged.
- **Other work.** Uploads, CLUT loads and local -> local copies are compute shaders on the same
  buffer (copies gather into a temporary buffer, then scatter: equal to a copy in the right DIR
  order). Direct3D 11 orders UAV accesses between draws and dispatches.
- **Shaders.** The HLSL is in platform/windows/graphics/shaders/ and is compiled while building
  by the Windows SDK's `fxc` (a CMake custom command, the same `/O3` the former run-time
  `D3DCompile` used; the window's presenter `/O1`); the bytecode is embedded as `const BYTE`
  arrays. Nothing is compiled at run time: no shader cache, no D3DCompiler DLL (the run-time
  compile took about 6 s before the first frame). Four pixel-shader variants exist (`USE_ROV`,
  `USE_DOUBLE`); the device's features pick one.
- **Readback.** `download()` copies the memory back for local -> host transfers, the window and
  `--gs-dump`. With a GPU attached, GsCore keeps no CPU copy of transferred pixels.

`p3fes-run` always draws on the GPU; on a platform without a backend it stops with "no GPU
renderer backend on this platform". `boot-run.json` → `graphics.gpu_renderer` gives the adapter
and the number of draw calls.

**Tested (known answers):** `p3fes_platform_graphics_tests` sends a fixed register stream (uploads in
CT32/CT16/T8/T4, T8 and T4 CLUTs with CSA, gouraud strips with Z24 GEQUAL, a bilinear CLUT sprite,
an STQ-textured blended triangle, region-repeat clamping with an alpha test, lines, points, a
local -> local copy, a CT16 frame with FBMSK) and checks the FNV-1a 64 hash of the 4 MB memory
after each stage, on WARP and on the hardware adapter. The hashes were recorded on 2026-12-08 from
the software rasteriser, which matched the GPU on WARP and an NVIDIA RTX 4060 at every stage
(0 differing words) before it was removed.

**Measured (2026-12-07, boot to 14G, RTX 4060, fast interpreter):** `--gpu` compared the GPU and
software memories at 3.5G, 6.0G, 10.5G and 13.9G (Atlus logo and opening movie): 0 differing
words at every dump, 6,330 draw calls. The same boot took 127 s with the software rasteriser and
26 s with `--gpu-only`, and the displayed frame at 13.9G was byte-identical.

**Verified (2026-12-08, after the software rasteriser was removed):** the 14G boot dump at 13.9G
(`gsmem.bin`, `frame.bmp`, every upload BMP) is byte-identical to the 2026-12-07 dump that the
software rasteriser had verified; 6,330 draw calls.

**Observed:** with chained conditional expressions selecting the page/block shifts, optimised
shaders put every odd page one page to the right (WARP; unoptimised shaders were right). The
shifts are now constants per layout; a regression test uploads pixels across pages.

**Unknown / limits:** devices without rasterizer-ordered views fall back to one draw call per
primitive (correct, slow); without extended doubles the results may differ by an ulp at edges and
texel boundaries (reported in the log). Fog, dithering, anti-aliasing, mipmap levels and CSM2 are
not implemented (see "Drawing rules").
