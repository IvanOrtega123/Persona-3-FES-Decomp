# Movie playback (native)

Status: implemented for video and audio. Movie audio (the ADX stream inside each SFD) is decoded
natively and played through the host mixer (docs/audio-output.md).

**Decision (project owner, 2026-12-07):** movies are decoded natively on the host, replacing the
game's movie library at its entry points, instead of modelling the IPU (option 2 of
docs/ipu-video.md). This replaces library code, not game code: the game's own movie task
(H_SfdPlay) still runs and drives the player through the same calls.

## Layers

| Layer | Where | Game knowledge |
|---|---|---|
| SFD demultiplexer, MPEG-1/MPEG-2 video decoder | `engine/video` (`p3fes_video`) | none; written from ISO/IEC 11172-1/-2 and 13818-1/-2 |
| Sofdec player API replacement (`MwPlayer`) | `compatibility/sofdec` (`p3fes_sofdec`) | the mwPly call protocol and structures, learnt from the game's use |
| Entry point addresses | `game/sles55354` (`bindSofdec`) | SLES-55354 addresses |
| File lookup and guest clock | `tools/boot-harness` | where the extracted package is |
| Frame dump tool | `tools/sfd-decoder` (`p3fes-sfd`) | none |

## The movie files

**Fact (all 42 `DATA.CVM` `SFD/*.SFD` decoded by p3fes-sfd):**

- Each file is an MPEG-1 program stream: pack headers (0xBA), a system header (0xBB), padding
  (0xBE), private stream 2 (0xBF, Sofdec's own data, ignored), video (0xE0) and audio (0xC0,
  ADX, not MPEG audio). Files are padded with zero bytes to a sector.
- Video is 640x448 or 640x368 at 30000/1001 frames per second.
- 39 files are MPEG-1 video. P3CTOP, P3FCT003 and STAFF_ROLL_F are MPEG-2 main profile video,
  progressive frame pictures with `frame_pred_frame_dct = 1`, 4:2:0, `intra_vlc_format = 1`,
  `q_scale_type = 1`, no alternate scan.

The decoder supports exactly that: MPEG-1 I/P/B pictures, and MPEG-2 frame pictures with frame
prediction and frame DCT. Field pictures, field prediction, `dct_type`, alternate scan, other
chroma formats and D pictures are refused with an error, never decoded approximately.

**Validation:** every slice of every picture of every movie ends exactly at the next start code
with only zero stuffing left (`slice mismatches: 0` for all 42 files, 104,000+ pictures), and
sampled frames of P3KOEI (MPEG-1) and P3CTOP (MPEG-2) were inspected as PNG. The IDCT is a
separable double-precision transform; MPEG does not define bit-exact output, so frames are
expected to differ from the PS2's IPU by at most rounding.

Speed (Release build, one core): 350 to 1100 pictures per second; at least 10x real time.

## The calls the game makes

**Observed:** outside the library itself, the executable calls these library functions, and
only from the movie task (0x0010A8D0-0x0010C0F0), its start helper 0x001023F0, and the boot:

| Address | Name (from the error string inside it) | Called from | Native |
|---|---|---|---|
| 0x0057E8C0 | mwPlyCalcWorkCprmSfd | 0x0010AB68 | yes |
| 0x0057F818 | mwPlyCreateSofdec | 0x0010ACC4 | yes |
| 0x0057FD98 | no string; Hypothesis mwPlyDestroy | six teardown paths, after mwPlyReleaseLp | yes |
| 0x005805B8 | mwPlySetFrmSync | 0x0010AD1C (mode 0) | yes (stored) |
| 0x005825B8 | mwPlyStartFname | 0x0010247C | yes |
| 0x005864D0 | mwPlyStartFnameLp | 0x00102460 | yes |
| 0x00586578 | mwPlyReleaseLp | six teardown paths | yes |
| 0x00580770 | mwPlyGetCurFrm | 0x0010B2EC | yes |
| 0x00581090 | mwPlyRelCurFrm | 0x0010B6D0 | yes |
| 0x00583A80 | mwPlyGetStat | 0x0010B6DC | yes |
| 0x005819A8 | mwPlyInitSfdFx | 0x001087F0, 0x00199988 (boot) | no: original code |
| 0x00583330 | thunk to 0x00543248 (Hypothesis: the CRI middleware server) | 0x0019AA8C (main loop) | no: original code |

The library's init and per-frame server stay original. No handle of the library's own is ever
created, so they never start a decode and never touch the IPU.

### Creation parameters (cprm, 0x30 bytes at task+0x08)

Observed values the task writes: +0x00 = 1, +0x04 = 0x4C4B40 (5,000,000; Hypothesis: maximum
bit rate), +0x08 width and +0x0C height from the movie table (0x005D6DEC/0x005D6DF0, stride
0x28), +0x10 = 2, +0x14 = 1, +0x20 = 0x11, +0x24 = 2 (meanings Unknown), +0x1C = the CalcWork
result, +0x18 = the work buffer the game then allocates (CalcWork + 0x40 bytes).

**Decision:** CalcWork returns one RGBA32 frame (width x height x 4, sizes rounded up to 16)
plus 0x40 bytes of alignment room; the library's own work layout is not reproduced. The handle
is the work buffer's address.

### Starting

0x001023F0(handle, name, loop) builds the path into 0x007D1000 and calls mwPlyStartFnameLp when
`loop` is set, otherwise mwPlyStartFname. **Observed:** the name the player receives is relative
to a CRI volume the game set up first, for example `VOL:P3KOEI.SFD`. The harness drops the
device part and looks the rest up case-insensitively in the extracted CVM archives
(`P3FES-Extracted/cvm/<archive>/...`) and the disc tree; failing that, it takes the first file of
that name anywhere in them (Decision: every SFD name is unique in DATA.CVM).

### Frames (mwPlyGetCurFrm)

The task passes a 0x90-byte frame object on its stack and copies it whole. Fields it reads
(Observed):

| Offset | Use | Native value |
|---|---|---|
| +0x00 | frame buffer; NULL means no new frame | the work buffer, aligned to 64 |
| +0x0C, +0x10 | width, height; the task copies width x height x 4 bytes to its own buffer | display size |
| +0x14, +0x18 | passed to the upload (func_001934D0) as width and height in 16-pixel blocks | size / 16 |
| +0x24 | compared with the movie table's fade-out frame (0x005D6E00) | display index from 0 |

Other fields are written as zero.

**Frame layout, Observed in the upload routine func_00193620:** the buffer is consumed as a
column of 16x16 RGBA32 blocks per image transfer, 0x400 bytes per block, one 16-pixel-wide,
full-height column after another. The native player writes that layout: column 0 rows 0 to
h-1 (64 bytes each), then column 1, and so on. The colour conversion is ITU-R BT.601 studio
range. Alpha is 0x80 on every pixel (Hypothesis: what the IPU's CSC gives with zero
thresholds).

Pacing: frame n is shown once guest time since the start reaches n / fps. Late frames are
decoded and dropped. A frame stays held between GetCurFrm and RelCurFrm (the task always
releases it in the same update).

### Status (mwPlyGetStat)

The task ends the movie when the status is 3 or 4. The native player returns 2 while playing,
3 when the last picture has been shown (a looping movie restarts instead), and 4 for a missing
file, a decoding error or a picture larger than the player.

## Presenting frames

**Observed (graphics thread, --gs-dump, commit a290876):** at 3.2G and 3.8G instructions the
Koei logo is intact in GS memory, a 640x448 PSMCT32 buffer at BP 0x2E80, BW 10. This confirms
the 16-pixel column layout and the colour conversion end to end. The displayed framebuffer
stays empty until the GS rasteriser exists (graphics thread).

Nothing movie-specific happens on the graphics side: the game copies each frame to its own
buffer and uploads it to its texture through its normal GS path (func_001934D0), which the
graphics compatibility layer already models.

## Boot result

**Observed (p3fes-run, 7G instructions, commit c000549):** at `##### MOVIE START #####` the task
creates a 640x448 player, starts `VOL:P3KOEI.SFD`, receives 125 of the movie's 150 frames, sees
status 3, destroys the player and goes on loading (CDVD reads continue). 125 = 5 s at 25 Hz:
the game's update loop runs every second PAL field, so it asks for a frame 25 times a second
and the 29.97 fps movie loses about one frame in six (Hypothesis: the original library on a PAL
console drops frames the same way).

## Unknown

- The meaning of cprm +0x10, +0x14, +0x20, +0x24 and of SetFrmSync mode 0.
- The frame object fields the game does not read.
- Whether the original library delays the first frame (prebuffering) and by how much.
- Whether the original library delays audio against video; the native player starts both at the
  start call and keeps one second of audio queued ahead.
