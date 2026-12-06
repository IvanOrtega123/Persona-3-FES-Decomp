# Guest EE memory (`runtime/memory`)

Covers AGENTS.md sections 6.4, 7.1 and development-plan item P2-3 (memory half). Status: implemented
and tested (2026-12-06). Public API: `runtime/memory/include/p3fes/runtime/guest_memory.hpp`
(`p3fes::runtime`, CMake target `p3fes_guest_memory`) and `elf_loader.hpp` (`p3fes_guest_elf_loader`).

## 1. What it provides

* 32 MiB RDRAM and 16 KiB scratchpad, owned by `GuestMemory`, zeroed on construction, never
  reallocated (host pointers stay valid for the object's life, including across moves).
* `translate(vaddr)`: a pure function from guest virtual address to `{Region, View, offset}`.
* Aligned little-endian accessors for 8/16/32/64/128-bit values: non-throwing `readN`/`writeN`
  returning `AccessResult`, and throwing `loadN`/`storeN` wrappers (`GuestMemoryFault`).
* Bulk `readBytes`/`writeBytes`/`fill` and `hostPointer` for RAM-only ranges.
* MMIO dispatch: devices claim physical ranges with `mapMmio`; unclaimed MMIO goes to
  `LoggingMmioStub`.
* `loadSegments` (format-neutral) and `loadElf`/`loadElfFile` (PT_LOAD segments of an EE ELF).

## 2. Address model

Confirmed facts are from ps2tek's EE memory map (https://israpps.github.io/ps2tek) and are widely used
by emulators; none of this has been measured on hardware by this project.

| Virtual range | Maps to | `View` | Status |
| --- | --- | --- | --- |
| `0x00000000-0x01FFFFFF` | RDRAM offset = vaddr | `Kuseg` | ps2tek; kernel TLB mapping |
| `0x10000000-0x1FFFFFFF` | physical = vaddr (MMIO) | `KusegHardware` | ps2tek |
| `0x20100000-0x21FFFFFF` | RDRAM offset = vaddr - 0x20000000 | `KusegUncached` | ps2tek lists 0x20100000 (first MiB not mirrored) |
| `0x30100000-0x31FFFFFF` | RDRAM offset = vaddr - 0x30000000 | `KusegUncachedAccel` | ps2tek: virtual 0x30100000 -> physical 0x00100000 |
| `0x70000000-0x70003FFF` | scratchpad | `KusegScratchpad` | ps2tek: no physical address |
| `0x80000000-0x9FFFFFFF` | physical = vaddr & 0x1FFFFFFF | `Kseg0` | MIPS architecture |
| `0xA0000000-0xBFFFFFFF` | physical = vaddr & 0x1FFFFFFF | `Kseg1` | MIPS architecture |
| everything else | unmapped (fault) | `None` | model decision |

Physical space: `0x00000000-0x01FFFFFF` RDRAM; `0x10000000-0x1FFFFFFF` is all treated as MMIO
(EE registers 0x10000000, VU memory 0x11000000, GS privileged 0x12000000, IOP RAM 0x1C000000, BIOS
ROM 0x1FC00000; constants in the header). Physical addresses between RDRAM and 0x10000000 are unmapped.

**Implementation decisions / hypotheses**

* This is a fixed model of the kernel's default TLB, not a TLB emulation. If the game calls TLB
  syscalls or touches kseg2/kseg3, accesses fault as `Unmapped` and must be investigated (open item).
* No RDRAM aliasing beyond 32 MiB (e.g. `0x02000000` or `0x82000000`) is modelled.
* Cached, uncached and uncached-accelerated views share the same bytes. The EE data cache and the
  uncached-accelerated write buffer are not modelled; any game dependency on cache incoherence
  (for example DMA reading stale RDRAM) is an open research item.
* IOP RAM and BIOS ROM are reached through MMIO so a future IOP/BIOS service can claim them; until
  then they read zero via the stub.

## 3. Access rules

* All values are little-endian; the host must be little-endian (`static_assert`).
* Alignment is checked before translation: a misaligned access faults `Misaligned` even at an
  unmapped address (the EE raises AdEL/AdES before any TLB exception).
* On a fault nothing is read into `*out` and nothing is written.
* Not handled here, by design: LQ/SQ/LQC2/SQC2 ignore the low 4 address bits, and
  LWL/LWR/LDL/LDR/SWL/SWR/SDL/SDR merge partial words. The CPU (interpreter, later JIT) masks the
  address or performs the aligned reads/writes and merging itself.
* Bulk APIs are byte-granular, RAM-only, and require the whole range to translate contiguously into a
  single region (they never span RDRAM and something else, or wrap). They reject MMIO.

## 4. MMIO

`MmioDevice::read/write` receive `MmioAccess{paddr, vaddr, size}` with values zero-extended into a
`U128`. 128-bit accesses are passed through intact (the GIF/VIF FIFOs are written with SQ). Mappings
are non-overlapping physical ranges inside `0x10000000-0x1FFFFFFF`; `GuestMemory` shares ownership of
devices.

`LoggingMmioStub` is a **placeholder**, not hardware: reads return 0, writes are dropped, accesses
are counted and optionally forwarded to a sink. It exists so original code can run while every
touched register is visible. Real devices (DMAC, GIF, VIF, INTC, timers, GS) belong in
`compatibility/` and register themselves with `mapMmio`.

## 5. ELF loading

`loadElf` copies every PT_LOAD segment, zero-fills `memsz - filesz`, and returns entry point, segment
list, the image span and the `.reginfo` `$gp` value when present. It validates everything (filesz <=
memsz, no 32-bit wrap, each segment entirely in RAM, entry point in RDRAM) before writing anything.
It does not set CPU registers; that is the EE/kernel layer's job.

`p3fes_guest_elf_loader` links `p3fes_elf` from `tools/elf-analyzer`. That is the only runtime ->
tools link and is deliberately kept out of `p3fes_guest_memory`; moving the ELF32 parser into a
shared library is a follow-up.

Real executable (SLES-55354 `main.elf`, `P3FES_MAIN_ELF` test): entry `0x00100008`, image
`0x00100000-0x009AF000`, two PT_LOAD segments; the bytes read back through kseg0 equal the file.

## 6. Tests

`p3fes_memory_tests` (CTest `memory.unit`, 22 cases): translation of every window and its edges,
round trips at every width, endianness, aliasing of all RDRAM views, scratchpad isolation, last bytes
of RDRAM, misaligned and unmapped faults (no side effects), throwing wrappers' fault details, bulk
range rejection, MMIO default stub logging (incl. 128-bit), device mapping/lookup/unmapping and
overlap validation, move semantics, `loadSegments` and `loadElf` (zero fill, atomic rejection).
`p3fes_memory_real_elf_test` (`memory.real_elf`) loads the developer's own ELF from `P3FES_MAIN_ELF`
and is skipped when that is unset.

## 7. Open items

* Code-cache invalidation hook (per-page "contains translated code" bitmap checked on stores and DMA
  writes; docs/jit-design.md section 4). Not implemented yet.
* Whether P3FES uses TLB syscalls, kseg2/kseg3, or relies on cache behaviour.
* Which MMIO ranges the game touches at boot: run original code against the logging stub and record.
* JIT fast path: generated code will call `hostPointer`-style lookups or inline the RDRAM ranges of
  `translate`; that must stay in sync with this table.
