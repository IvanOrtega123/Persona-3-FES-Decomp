# EE kernel high-level emulation (`compatibility/kernel`)

Workstream W3 of [continuation-plan.md](continuation-plan.md). The game calls the EE kernel with
`syscall`, number in `$v1` (negative = the interrupt-context `i*` variant), arguments in
`$a0`–`$a3`/`$t0`. The executor stops on the syscall and calls `Kernel::syscall(state, inInterrupt)`.
Labels follow AGENTS.md §15.

## 1. Census

`p3fes-syscalls <elf> <out.json> [--symbols]` (`compiler/function-analysis/syscall_census`) finds
every `syscall` inside a discovered function and the `$v1` constant set before it (backward scan of
up to 8 instructions, stopping at branches, delay slots and other writes to `$v1`). Output schema
`p3fes.syscalls/1`. Names come from `syscall_names.cpp` (ps2tek / ps2sdk numbering).

## 2. Model

* **Threads** live on the host: each owns a saved `EEState`, created with `ee::resetPowerOn` so
  PRId/FCR0 match a fresh CPU. No thread control blocks exist in guest memory. **Difference:**
  guest code that reads kernel TCBs directly would see nothing (none observed).
* **Scheduling** (ps2sdk docs, Play! HLE as behaviour reference): priority 0 is highest, FIFO
  within a priority, a running thread keeps the CPU until it blocks, rotates or a higher-priority
  thread becomes ready at a kernel call or interrupt exit. Deterministic: thread switches are
  state swaps, never host threads.
* **Idle:** when no thread is ready the kernel reports `Idle`; the executor skips time to the next
  interrupt and calls `resumeFromIdle`.
* **Interrupts:** INTC (`intc.cpp`, STAT 0x1000F000 write-1-clear, MASK 0x1000F010 write-1-toggle)
  and DMAC (`compatibility/dma`, D_STAT 0x1000E010). `interruptPending` requires Status IE, EIE,
  !EXL, !ERL plus IM2 (INTC) or IM3 (DMAC). `deliverInterrupts` runs the INTC then DMAC handlers
  of each pending cause as nested guest calls on a separate interrupt state (stack top
  `kInterruptStackTop` = 0x70000, return sentinel `kCallbackReturn` = 0x1000); a negative `$v0`
  ends the handler chain (**Fact**, SDK convention).
* **Custom syscalls:** `SetSyscall` (0x74) with a number below 0x100 writes the handler into a
  guest-visible table at `kSyscallTable` = 0x10000 (Play!'s location; the BIOS address is
  **Unknown**). A custom handler takes precedence over the built-in one. **Fact** (observed): the
  SDK's `_InitSys` installs kernel patches with SetSyscall plus the Copy (0x5A),
  GetEntryAddress (0x5B) and FindAddress (0x83) pattern, which searches kernel memory for its own
  handler addresses, so the table must exist in guest memory. Number 0x12C adds an INTC timer-3
  handler (alarm patch). Custom handlers run with EXL set on a copy of the caller's state.
* **Thread exit stub** at `kThreadExit` = 0x1010 (`addiu v1, zero, 0x23; syscall`): the return
  address of every thread entry, so returning from a thread exits it.

## 3. Implemented calls

| Area | Numbers |
|---|---|
| Display / exit | 0x02 SetGsCrt, 0x04 Exit |
| INTC / DMAC handlers | 0x10–0x13 add/remove, 0x14–0x17 and −0x1A–−0x1D enable/disable, 0x5C–0x5F (±) handler enable/disable |
| Threads | 0x20–0x23, 0x29/−0x2A, 0x2B/−0x2C, 0x2F/−0x2F, 0x30/−0x31, 0x32, 0x33/−0x34, 0x35/−0x36, 0x37/−0x38, 0x39/−0x3A |
| Memory | 0x3C SetupThread (stack −1 → top of RAM − 4 KiB; returns top − 0x2A0; writes argc/argv), 0x3D SetupHeap, 0x3E EndOfHeap |
| Semaphores | 0x40–0x42, −0x43, 0x44, 0x45/−0x46, 0x47/−0x48, −0x49 |
| OSD | 0x4A/0x4B Set/GetOsdConfigParam (stored) |
| Patches | 0x5A Copy, 0x5B GetEntryAddress, 0x74 SetSyscall, 0x83 FindAddress (as custom-handler targets) |
| Misc | 0x63/−0x67 GetCop0, 0x64/−0x68 FlushCache (no-op: the interpreter has no caches), 0x70/0x71 GsGet/PutIMR (stored) |
| SIF | 0x6B SifStopDma, 0x76–0x7A (±) DmaStat/SetDma/SetDChain/SetReg/GetReg, through `SifBackend` (docs/iop-hle.md) |
| Debug / system | 0x7C Deci2Call, 0x7E MachineType = 0, 0x7F GetMemorySize |

Every other number returns `Action::Unimplemented` and changes nothing; the executor stops and
reports it (AGENTS.md §2).

**Deci2Call** (0x7C): open/send/poll/kputs behave like the Play! HLE (a host is "connected" and
accepts everything); text sent is forwarded to the tty sink. **Decision:** retail games are known to
run this way; the game prints its build tag (`jpx235`) through it.

## 4. Open items

* EE timers: done in `timers.hpp/.cpp` (W3b). COUNT/MODE/COMP/HOLD for timers 0–3, BUSCLK =
  EE / 2 with /16 and /256 prescalers, H-BLANK clock at a rounded PAL rate (18 874 EE cycles,
  placeholder), compare/overflow flags (write-1-clear) raising INTC causes 9–12 once per flag,
  ZRET wrapping as in PCSX2. Counts are computed from the cycle clock when read; `p3fes-run`
  produces events each step and skips idle time to the next timer interrupt. Gate mode and ZRET
  with COMP = 0 stop the run as unsupported. **Observed:** the game programs timer 2
  (MODE 0xF82: BUSCLK/256, CUE, CMPE, OVFE, clearing both flags; COMP 0xFFFF) and reads timer 3.
* VBLANK timing is a placeholder (see boot-harness.md).
* Event flags, alarms (beyond the patch), `iWakeupThread` timing edge cases: implement when the
  boot reaches them, each with a test.
