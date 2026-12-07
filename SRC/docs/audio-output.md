# Audio output (native)

Status: movie audio and CRI PS2RNA players (ADX music and voices) play through a native host
mixer. Standard Kit sound effects (SPU2 voices driven by MODHSYN/MODSESQ) are not played yet:
see "Sound effects" below and docs/sound-replacement.md.

**Decision (project owner, 2026-12-07, "continue with audio, implement a native pc solution"):**
audio is produced natively on the host. The PS2's SPU2 output paths that the game's libraries use
are replaced at their library boundaries; no SPU2 hardware emulation is planned for paths that
can be replaced this way.

## Layers

| Layer | Where | Game knowledge |
|---|---|---|
| ADX decoder, PCM streams, mixer, WAV writer | `engine/audio` (`p3fes_sound`, namespace `p3fes::sound`) | none |
| WASAPI output | `platform/windows/audio` (`p3fes_platform_audio`) | none |
| Movie audio | `compatibility/sofdec` (`MwPlayer`) | SFD stream 0xC0 is ADX |
| PS2RNA players | `compatibility/cri` (`Ps2rnaIop`) | CRI_ADXI.IRX PSM behaviour |
| Wiring, guest clock, options | `tools/boot-harness` | none |

## Mixer

- Every sound source is a `PcmStream`: interleaved 16-bit PCM, 1 or 2 channels, any rate (it can
  change between pushes), a left and right gain.
- `Mixer::advanceTo(seconds)` produces 48 kHz stereo output up to that guest time, resampling
  each stream by linear interpolation, summing in float and clipping to 16 bits. The output goes
  to every sink (WAV capture, the host device).
- A stream that runs dry plays silence and counts an underrun (not before its first data). A
  closed stream is dropped once it has played what it holds; so is a drained stream nobody else
  holds.

**Decision: the mixer follows guest time, not wall time.** The harness advances it at every
vblank start to the guest time of that vblank (`retired cycles / 294,912,000`; one retired
instruction is one EE cycle in this harness). What the mixer produces therefore matches what the
game asked for even when emulation runs slower or faster than real time. The WAV capture is exact
in guest time. Live output plays whatever is produced; while the emulation is slower than real
time it will stutter, and the device queue is capped at 0.5 s (oldest frames dropped) so it never
lags further behind.

## Host output

- `--audio-out <file.wav>`: 48 kHz 16-bit stereo WAV of everything mixed; the header is rewritten
  after each write so a stopped run leaves a valid file.
- `--audio-live` (Windows): WASAPI shared mode, 48 kHz s16 stereo with `AUTOCONVERTPCM`, a 100 ms
  device buffer, fed from a render thread that owns the COM objects.
- The JSON report has an `audio` object (frames mixed, peak).

## ADX

Written from the format as FFmpeg's `adx.c`/`adxdec.c` document it (format reference only, no
code copied). Encoding type 3, 18-byte blocks of a big-endian scale and 32 4-bit samples, one block
per channel in turn; prediction coefficients from the header's cutoff frequency; a block whose
scale has the top bit set ends the stream. Version 4 headers (the game's) are unencrypted.

**Fact (p3fes-sfd --wav on all SFDs):** the decoded length equals the video length; SFD audio is
48 kHz stereo. `BGM/01.ADX` is 24 kHz.

## Movie audio

`MwPlayer` demultiplexes stream 0xC0 of the SFD separately from the video, decodes it and keeps one
second of audio queued ahead of the guest clock; the stream starts with the movie and is cleared
and closed when the player is destroyed.

**Observed (boot run, 5G instructions, commit 907b275):** `audio: open 'movie VOL:P3KOEI.SFD', 2
channel(s) at 48000 Hz`; the captured WAV is silent until 10 s of guest time, holds the Koei
jingle from 10 to 15 s (RMS about 5,900 in the loudest second) and fades out with the movie.

**Observed (boot run, 12G instructions, commit 0484e16):** after the Koei logo the game starts
the opening movie `VOL:P3CTOP2.SFD` at about 25 s of guest time; its soundtrack plays in the
capture from 25 s to the end of the run (RMS about 3,000 per second).

## PS2RNA players (ADX music and voices)

The EE side of CRI ADX (ADXT, original code) decodes ADX and sends the PCM to IOP stream joints;
the IOP side's PSM mixer consumes it. The native `Ps2rnaIop` consumes it the same way and plays it
on the host: see docs/cri-adx-replacement.md, section "Playback", for the observed PSM behaviour,
the pacing and what is still a placeholder (pan, output setting).

**Observed (boot run, 40G instructions, after bf99347):** the opening movie ends after 2,227
frames; the game then sets the player's volume to 0, then 181, and starts it as 2 channels at
24 kHz (the rate of `BGM/01.ADX`). Music plays in the capture from about 116 s of guest time to
the end of the run, at RMS 600 to 2,000 per second with level 181 (gain 0.71), with one silent
gap longer than 10 ms in 19.6 s. Which track it is was not identified from the log.

## Sound effects (not played)

The game's sound effects go through the Standard Kit (SKHSYNTH/SKSESQ) to MODHSYN/MODSESQ and
SPU2 voices, from Sony "IECS" banks (`DATA/SOUND/SPU/*.HD` header, `*.BD` VAG ADPCM samples,
`*.SQ` sequences). Playing them needs:

1. Parsers for HD (Vers/Head/Vagi/Sset/Smpl/Prog chunks), BD and SQ (Sequ/Midi, SeSq).
2. A native SPU2 voice engine (VAG ADPCM decoding, pitch, ADSR envelopes, volumes, loop flags)
   producing a `PcmStream`.
3. Native MODHSYN/MODSESQ players behind the Standard Kit commands that stop today with "audio
   deferred" (docs/sound-replacement.md).

Each is research first (the IECS layouts as this game's files have them, and the SK command
semantics), then implementation with tests.
