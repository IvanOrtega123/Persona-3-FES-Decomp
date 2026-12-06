# Architecture

The authoritative description is AGENTS.md (sections 1, 2, 4, 6, 7). This file records how the code
in this repository maps onto it and what exists today.

| Layer | Folder | Exists | Notes |
| --- | --- | --- | --- |
| Offline tools | `tools/` | yes | `common` (bounded I/O, SHA-256, JSON), `iso-extractor` (ISO 9660, CVM, SYSTEM.CNF, extractor CLI). Never linked into the runtime. |
| Compiler | `compiler/` | no | Plan in `docs/jit-design.md`. |
| Runtime | `runtime/` | no | EE state, memory, scheduler, code cache. |
| Compatibility | `compatibility/` | no | Kernel/IOP/DMA/GS/SPU2/IPU HLE. |
| Engine | `engine/` | no | Renderer, audio, input, resources. |
| Game | `game/` | no | Only after original functions are identified. |
| Modding | `modding/` | no | Phase 7. |
| Platform | `platform/` | no | Windows first. |

Dependency direction (enforced through CMake target links): `game` -> `engine`/`compatibility` ->
`runtime` -> `compiler`; `platform` is reached only through interfaces; `tools` depend on nothing
but `tools/common`.
