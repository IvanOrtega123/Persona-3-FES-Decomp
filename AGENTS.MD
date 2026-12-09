AGENTS.md
Persona 3 FES — Standalone Native Dynamic Recompilation Project
Project codename: P3FES Native
Target platform: Windows x64 initially
Future platforms: Linux, macOS, potentially Android
Primary language: C++20
Build system: CMake + Ninja
Compiler infrastructure: LLVM ORC JIT
Graphics: Native renderer with PS2 graphics compatibility
Project objective: Create a standalone, moddable native reconstruction of Persona 3 FES using extracted game resources and dynamically recompiled original game code.
1. PROJECT VISION

Build a standalone native version of Persona 3 FES for Windows.

The application must preserve the original game's gameplay and systems while replacing the original PlayStation 2 execution environment with native software implementations.

The final application must:

Run independently of PCSX2.
Not require a mounted PS2 ISO at runtime.
Use extracted game assets.
Dynamically recompile original MIPS R5900 functions into native machine code.
Preserve original game logic wherever practical.
Replace PS2 hardware dependencies with native implementations.
Support extensive modifications.
Provide a public-facing modding SDK.
Be designed for eventual cross-platform deployment.

This is NOT a traditional PS2 emulator.

This is NOT a static recompilation project.

This is NOT simply a new game engine using extracted Persona 3 assets.

The intended architecture combines:

Original game-code preservation.
Runtime MIPS-to-native JIT recompilation.
Native platform services.
Game-specific compatibility implementations.
Replaceable game systems.
A modular modding framework.

1.0 Amendment: native C++ is the main route (owner decision, 2026-12-09)

The project owner decided that the game's code moves to readable native C++ as the main route to the
standalone application. The JIT described in this document becomes optional: it may still be built
(for example to run code not yet ported faster), but no milestone depends on it. The plan is
SRC/docs/native-game-code.md and the plan document "Plan: moving the P3FES engine to native C++".

Where this amendment and the rest of this document differ, this amendment wins:

Atlus game code is ported to C++ from the upstream decompilation, function by function, and bound
at its original entry points (SRC/docs/native-game-code.md). RenderWare, CRI and Sony SDK code are
replaced natively at their API boundaries.
The original MIPS code and its metadata stay in the development package. The reference interpreter
stays as the verifier: every C++ replacement is checked against the original code it replaces
(unit tests on the real executable, the shadow verifier, pad-script regression runs).
Native C++ written from the decompilation is a native replacement (section 1.1). It is not
dynamic recompilation, and it is never described as JIT output.
The other rules stay: no invented symbols or structures, documented uncertainty, no copyrighted
code or assets in the repository, no vendor SDK source.

1.1 Terminology

Use these definitions consistently.

Dynamic recompilation / JIT

Original PS2 machine-code instructions are translated into native host instructions during execution.

Standalone runtime

The final application does not mount or read the original PS2 ISO during normal operation.

Game reconstruction

The process of understanding original game systems, resource formats, execution dependencies and data structures.

Native replacement

A newly implemented C++ component that replaces an original PS2-dependent service or game subsystem.

Compatibility layer

An implementation that preserves the observable behavior expected by original game code.

Modding API

A stable interface allowing modifications without directly editing the original game executable.

2. NON-NEGOTIABLE ARCHITECTURAL RULES

Claude must follow these requirements.

Never silently replace the requested JIT architecture with static recompilation.
Never claim that a function is dynamically recompiled if it was generated ahead of time.
Keep the original MIPS machine code and its metadata available in the development package.
Keep extracted assets independent of the original ISO.
Separate PS2-specific behavior from platform-specific behavior.
Keep game-specific implementations separate from reusable runtime components.
Design every major component for testing and replacement.
Preserve original game behavior before introducing enhancements.
Do not invent executable symbols, game structures or undocumented file formats.
Document uncertain reverse-engineering conclusions.
Never overwrite original extracted resources.
Never distribute copyrighted game executables or extracted assets.
Never require users to possess a specific emulator to run the completed native application.
Avoid hardcoded absolute paths.
Do not implement fake functionality merely to make a milestone appear complete.

When a subsystem is not understood, implement a documented placeholder or compatibility interface rather than pretending it is complete.

3. TARGET GAME
3.1 Game information
Title: Persona 3 FES
Developer: Atlus
Original platform: PlayStation 2
Architecture: Emotion Engine / MIPS R5900
Genre: Role-playing game
Target executable: Original game ELF (Europe: SLES_553.54)
Initial development region: Europe PAL (SLES-55354)
Region architecture: Extensible to NTSC-U (SLUS-21621) and NTSC-J.

The initial development target is the European version (SLES-55354), decided by the project owner on 2026-12-06.

Most community research (including the decompilation references below) targets the USA version. USA findings must be mapped to the European executable and the mapping documented (see SRC/docs/eur-function-map.md); they are not assumed to apply unchanged.

Region-specific differences must be represented explicitly rather than assumed to be identical.

3.2 Gameplay preservation

The reconstructed application must preserve:

Main menu.
New Game and Continue.
Calendar and time progression.
School activities.
Social Links.
Dialogue and event sequences.
Tartarus exploration.
Combat.
Enemy AI.
Persona management.
Fusion.
Equipment.
Inventory.
Skills.
Character progression.
Party management.
Cinematics.
Save and load.
Ending conditions.

The initial objective is compatibility, not redesign.

4. SYSTEM ARCHITECTURE

The project consists of independent layers.

text
P3FES-Native/
│
├── tools/
│   ├── iso-extractor/
│   ├── elf-analyzer/
│   ├── asset-extractor/
│   ├── archive-tools/
│   └── format-converters/
│
├── compiler/
│   ├── mips-decoder/
│   ├── function-analysis/
│   ├── relocation/
│   ├── intermediate-representation/
│   └── jit-backend/
│
├── runtime/
│   ├── ee/
│   ├── vu0/
│   ├── vu1/
│   ├── memory/
│   ├── scheduler/
│   ├── exceptions/
│   └── code-cache/
│
├── compatibility/
│   ├── kernel/
│   ├── iop/
│   ├── dma/
│   ├── graphics/
│   ├── audio/
│   ├── ipu/
│   └── filesystem/
│
├── engine/
│   ├── renderer/
│   ├── animation/
│   ├── audio/
│   ├── input/
│   ├── resources/
│   └── ui/
│
├── game/
│   ├── battle/
│   ├── calendar/
│   ├── social-links/
│   ├── dialogue/
│   ├── tartarus/
│   ├── personas/
│   ├── events/
│   └── progression/
│
├── modding/
│   ├── api/
│   ├── plugin-loader/
│   ├── scripting/
│   └── asset-overrides/
│
├── extracted/
│
├── platform/
│   ├── windows/
│   ├── linux/
│   └── macos/
│
├── tests/
├── docs/
└── CMakeLists.txt


Modules must have clear interfaces.

Avoid circular dependencies.

The compiler must not depend on Persona-specific gameplay systems.

The game layer must not directly depend on Windows APIs.

5. EXTRACTION PIPELINE
5.1 Objective

Create an offline extraction system that transforms a legally obtained PS2 disc image into a structured development package.

The final application must not require the ISO.

The original ISO must remain unmodified.

5.2 Extraction stages
Stage A: Disc inspection

Identify:

Disc filesystem.
ELF executables.
Archive files.
Configuration files.
Audio resources.
Video resources.
Model resources.
Texture resources.
Scripts.
Localization data.
Save-related data.

Generate an extraction manifest.

Stage B: Executable extraction

Extract the main ELF and preserve:

Original executable bytes.
Section information.
Segment information.
Entry point.
Relocations.
Symbol information when available.
Memory addresses.
Executable regions.
Read-only data.
Writable data.

Do not assume every executable section contains instructions.

Code and data must be distinguished carefully.

Stage C: Resource extraction

Investigate and document the game's formats.

Research areas include:

CVM archives.
AFS archives.
ADX audio.
TMX textures.
RMD models.
BMD dialogue.
BF scripts.
Field maps.
Animation resources.
VU programs.

Do not assume every version of a format uses identical structures.

For each format, create:

Binary format documentation.
Parser.
Validation tests.
Extractor.
Optional converter.
Repacker when justified.
Stage D: Output package

Recommended layout:

text
P3FES-Extracted/
│
├── manifest/
│   ├── game.json
│   ├── files.json
│   ├── checksums.json
│   └── formats.json
│
├── executable/
│   ├── main.elf
│   ├── segments/
│   ├── code/
│   ├── data/
│   └── metadata/
│
├── assets/
│   ├── models/
│   ├── textures/
│   ├── audio/
│   ├── video/
│   ├── maps/
│   └── animations/
│
├── scripts/
├── dialogue/
├── localization/
└── reports/


All extracted files must retain their original identities and provenance.

Never silently convert or overwrite the original binary resources.

6. DYNAMIC RECOMPILATION ENGINE

This is one of the most important parts of the project.

6.1 Architecture

The compiler must dynamically translate MIPS R5900 instructions into native host instructions.

Initial host target:

x86-64 Windows.

Future targets:

x86-64 Linux.
ARM64 macOS.
ARM64 Android.

LLVM ORC JIT is the preferred initial native code-generation infrastructure.

LLVM must not be treated as a complete PS2 compatibility solution.

The project must implement the architecture-specific decoding and semantics.

6.2 Compiler pipeline
text
Original MIPS Code
       |
       v
Instruction Decoder
       |
       v
Instruction Validation
       |
       v
Basic Block Discovery
       |
       v
Intermediate Representation
       |
       v
Optimization
       |
       v
LLVM IR Generation
       |
       v
LLVM ORC JIT
       |
       v
Native Host Function
       |
       v
Execution Cache

6.3 MIPS R5900 support

Implement and validate:

Integer arithmetic.
Logical instructions.
Shifts.
Comparisons.
Branches.
Jumps.
Loads and stores.
Delay-slot semantics.
HI/LO registers.
Multiply and divide.
COP0-related behavior.
COP1-related behavior.
COP2-related behavior.
Floating-point instructions.
Packed integer instructions.
R5900-specific instructions.

The R5900 must not be treated as a generic MIPS processor.

Account for its 128-bit general-purpose register behavior and architecture-specific instructions.

6.4 Register representation

Create a documented guest CPU state.

Example conceptual representation:

cpp
struct EEState
{
    GuestGPR gpr[32];

    uint64_t hi;
    uint64_t lo;

    uint32_t pc;

    GuestFPUState fpu;
    GuestCOP0State cop0;
    GuestVUState vu;

    GuestMemory* memory;
};


This is an architectural example, not a complete implementation.

Use explicitly sized integer types.

Represent guest registers with the widths and lane semantics required by the original architecture.

Never assume host register layout matches guest register layout.

6.5 Dynamic function compilation

The JIT must:

Resolve the requested guest address.
Identify the function or translation block.
Check whether valid native code already exists.
Decode guest instructions.
Generate native code.
Register executable memory.
Store guest-to-host mapping.
Execute the translated function.
Handle invalidation when code changes.

Use a documented compilation cache.

6.6 Branches and control flow

Pay particular attention to:

Branch delay slots.
Indirect jumps.
Function calls.
Return addresses.
Jump tables.
Dynamic branch targets.
Self-modifying code.
Exception handling.

Do not assume every function can be identified through a conventional prologue.

Control-flow analysis must remain conservative.

6.7 JIT cache

The project must support:

Guest address lookup.
Native function lookup.
Compilation state.
Cache invalidation.
Guest instruction hashes.
Compiler version.
Architecture version.
Persistent cache metadata.

The persistent cache must never be confused with static recompilation.

It stores code produced by runtime JIT compilation.

6.8 Interpreter fallback

Implement a reference interpreter for instruction validation and unsupported operations.

The interpreter is a fallback and testing reference.

It is not the final execution architecture.

Every instruction supported by both interpreter and JIT must have differential tests.

7. PS2 HARDWARE COMPATIBILITY

A native executable cannot simply execute original game functions without satisfying their hardware dependencies.

Build explicit compatibility interfaces.

7.1 Emotion Engine

Responsibilities:

Guest CPU state.
Memory mapping.
Exceptions.
Interrupts.
Timers.
Execution scheduling.
Instruction semantics.
7.2 VU0 and VU1

Responsibilities:

Vector instructions.
Vector registers.
Microprograms.
Data memory.
Vector control.
VIF interactions.

Start with a reference interpreter.

Add JIT compilation after the semantics and test suite are reliable.

7.3 Graphics Synthesizer

Create a native renderer that can consume the game's rendering commands.

Required research:

GIF packet structure.
GS registers.
Texture formats.
Framebuffers.
CLUT.
Blending.
Depth buffering.
Display modes.
Render targets.

Recommended architecture:

text
Game Rendering Commands
          |
          v
PS2 Graphics Compatibility
          |
          v
Normalized Render Commands
          |
          v
Native Renderer
          |
          v
Windows Graphics Backend


Start with Direct3D 11 on Windows.

Keep the rendering interface independent of Direct3D so a Vulkan backend can be implemented later.

Do not assume that converting models to modern formats is sufficient to reproduce the original rendering behavior.

7.4 DMA, GIF and VIF

Create separate modules.

Preserve command ordering and relevant synchronization behavior.

Do not replace asynchronous operations with immediate operations without proving that the change preserves game behavior.

7.5 IOP

Investigate the game-specific services used by the original executable.

Implement high-level replacements for:

File access.
Audio services.
Controller input.
Memory card operations.
Relevant system calls.
Scheduling and synchronization.

Avoid implementing unnecessary PS2 hardware functionality when the game does not use it.

7.6 SPU2 and audio

Implement:

Audio resource loading.
ADPCM decoding.
Channel management.
Volume and pan.
Playback synchronization.
Streaming audio.
Sound effects.
Music transitions.

Use a native audio backend.

Preserve the original sound assets and timing behavior.

7.7 IPU and video

Investigate:

Cinematic formats.
Video packet handling.
Audio/video synchronization.
Image decoding.

Provide native playback services.

8. PERSONA 3 FES GAME RECONSTRUCTION

The game layer must expose independently testable systems.

Recommended modules:

8.1 Calendar

Responsibilities:

Current date.
Day progression.
Time slots.
Scheduled events.
Availability.
Story progression.
Calendar conditions.
8.2 Social Links

Responsibilities:

Link levels.
Relationship state.
Event selection.
Prerequisites.
Affinity.
Event consequences.
8.3 Combat

Responsibilities:

Turn order.
Damage calculations.
Critical hits.
Knockdowns.
Weaknesses.
Resistances.
Buffs and debuffs.
AI decisions.
Battle transitions.
8.4 Personas

Responsibilities:

Persona definitions.
Skills.
Affinities.
Statistics.
Experience.
Fusion.
Inheritance.
Registration.
8.5 Tartarus

Responsibilities:

Floor definitions.
Procedural or predefined layouts.
Encounters.
Treasure.
Enemy placement.
Floor progression.
Environmental events.
8.6 Dialogue and events

Responsibilities:

Dialogue data.
Character identifiers.
Event conditions.
Text rendering.
Localization.
Event sequencing.

Important rule:

Do not rewrite these systems in C++ merely because their names are understood.

First identify the original executable functions and data structures.

Preserve original MIPS logic when practical.

Create native replacements only when necessary or when explicitly required by the modding architecture.

9. MODDING SDK

Modding is a core project requirement.

It must not be an afterthought.

9.1 Asset replacement

Support:

Textures.
Models.
Animations.
Audio.
Dialogue.
Fonts.
UI resources.
Video resources where practical.
9.2 Gameplay modifications

Expose controlled APIs for:

Character statistics.
Enemy statistics.
Persona data.
Skills.
Equipment.
Items.
Combat rules.
Social Links.
Calendar events.
Progression.
9.3 Plugins

Use a versioned plugin API.

Recommended initial approach:

Native C++ plugins.
Stable C ABI boundary.
Explicit lifecycle.
Version checking.
Safe unloading rules.
Dependency declarations.

Never expose internal C++ implementation details as an unstable public ABI.

9.4 Scripting

Evaluate Lua as an initial scripting language.

Scripts should be able to modify documented game-level systems without directly accessing arbitrary process memory.

9.5 Mod structure
text
Mods/
│
├── HD_Textures/
│   ├── manifest.json
│   └── textures/
│
├── Gameplay_Overhaul/
│   ├── manifest.json
│   ├── scripts/
│   └── plugins/
│
├── New_Personas/
│   ├── manifest.json
│   ├── models/
│   └── data/
│
└── Audio_Replacement/
    ├── manifest.json
    └── audio/


Implement:

Mod priorities.
Dependencies.
Conflict reporting.
Enable/disable controls.
Version compatibility.
Resource override rules.
Error logging.
10. WINDOWS DEVELOPMENT ENVIRONMENT

Primary development environment:

Windows 10 or Windows 11.
Visual Studio 2022.
C++20.
CMake.
Ninja.
LLVM.
LLVM ORC JIT.
SDL3.
Direct3D 11 initially.
Vulkan for future portability.
Dear ImGui for debugging tools.
Ghidra for reverse engineering.

Use dependency versions compatible with the project's pinned build configuration.

Do not rely on arbitrary global packages installed on the developer machine.

Prefer reproducible dependency management.

Recommended initial repository files:

text
CMakeLists.txt
CMakePresets.json
.gitignore
.editorconfig
.clang-format
.clang-tidy
README.md
AGENTS.md
LICENSE
THIRD_PARTY_NOTICES.md


Never include proprietary game assets in source control.

11. PLATFORM ABSTRACTION

Although Windows is the initial target, platform-specific functionality must be isolated.

Create interfaces for:

Filesystem.
Windowing.
Input.
Audio.
Graphics.
Timing.
Threading.
Memory allocation.
Dynamic libraries.

Avoid direct Windows API calls outside the Windows backend.

Recommended future backends:

text
platform/
│
├── windows/
│   ├── filesystem/
│   ├── graphics/
│   ├── audio/
│   └── input/
│
├── linux/
│
└── macos/


Do not attempt all platforms simultaneously.

Windows must be stable before introducing additional targets.

12. TESTING AND VALIDATION

Correctness is more important than premature optimization.

12.1 Decoder tests

Test every implemented instruction.

Include:

Normal arithmetic.
Boundary values.
Overflow.
Sign extension.
Unaligned accesses where architecturally relevant.
Branches.
Delay slots.
HI/LO operations.
Floating-point edge cases.
R5900-specific instructions.
12.2 Interpreter versus JIT

For each supported instruction or instruction block:

Initialize equivalent guest states.
Execute through the interpreter.
Execute through the JIT.
Compare guest-visible results.
Report discrepancies.
12.3 Extraction tests

Verify:

File sizes.
Hashes.
Archive boundaries.
Resource identifiers.
Successful round-trip conversion where applicable.
12.4 Game regression tests

Create repeatable checkpoints.

Suggested initial checkpoints:

Application startup.
Atlus logo.
Title screen.
Main menu.
New Game.
Opening sequence.
Dialogue.
First controllable character.
First battle.
Save and load.

Capture screenshots and structured logs.

Compare against the original game running in an authorized reference environment.

12.5 Performance tests

Measure:

JIT compilation time.
Cache hit rate.
Native execution time.
Graphics frame time.
Audio latency.
Memory consumption.
Asset loading time.

Never sacrifice correctness to improve a benchmark.

13. DEVELOPMENT MILESTONES
Phase 0 — Research and project initialization

Deliverables:

Repository created.
Build environment documented.
Original executable identified.
Disc filesystem documented.
Existing research reviewed.
Format inventory created.
Initial test infrastructure created.

No speculative implementation of undocumented formats.

Phase 1 — Extraction tools

Deliverables:

ISO filesystem extractor.
ELF extraction.
ELF section analyzer.
Asset inventory.
Checksums.
Resource format documentation.
Extraction manifest.

Acceptance criteria:

The complete game resource inventory can be generated reproducibly from a legally obtained disc image.

Phase 2 — MIPS decoder

Deliverables:

R5900 instruction decoder.
Guest register model.
Memory abstraction.
Reference interpreter.
Instruction tests.
Function metadata format.

Acceptance criteria:

Every implemented instruction passes its corresponding tests.

Phase 3 — First dynamic JIT

Deliverables:

Basic-block translation.
LLVM IR generation.
ORC integration.
Native code execution.
Guest-to-host mapping.
Compilation cache.
Interpreter fallback.

Acceptance criteria:

A controlled test program executes correctly through both interpreter and JIT.

This milestone does not claim complete PS2 compatibility.

Phase 4 — PS2 compatibility layer

Deliverables:

EE execution services.
Memory.
Exceptions.
Interrupts.
Relevant DMA operations.
VU support.
IOP services.
Graphics command processing.
Audio services.

Acceptance criteria:

The game can execute progressively more original code while maintaining documented compatibility.

Phase 5 — Native game runtime

Deliverables:

Native Windows launcher.
Resource manager.
Native rendering backend.
Audio.
Input.
Save system.
Game-specific service integration.

Acceptance criteria:

A standalone application can start without mounting the original ISO.

Phase 6 — Persona 3 FES compatibility

Deliverables:

Title screen.
Opening sequence.
Gameplay.
Dialogue.
Combat.
Tartarus.
Calendar.
Social Links.
Save and load.

Acceptance criteria:

The supported gameplay sequence works without requiring PCSX2.

Phase 7 — Modding SDK

Deliverables:

Asset override system.
Plugin loader.
Scripting.
Data modification API.
Mod manager.
Documentation.

Acceptance criteria:

A third-party test mod can replace an asset and change a supported gameplay parameter without modifying the original executable.

Phase 8 — Cross-platform development

Deliverables:

Platform abstraction validation.
Linux backend.
macOS backend.
ARM64 backend investigation.

Acceptance criteria:

Platform-specific code remains isolated from game logic and guest instruction semantics.

14. EXISTING RESEARCH AND REFERENCES

Use existing community projects as research references, not as proof that the requested architecture already exists.

Persona 3 FES
P3FES Decompilation: https://github.com/C-GBL/P3FES-Decompilation
P3FES Decomp (Megami-Decomps, splat-based, USA SLUS_216.21 symbols): https://github.com/Megami-Decomps/p3fes-decomp
FES PC Recomp: https://github.com/Virtual-AK/fes-pc-recomp
Persona 3 FES modding documentation: https://docs.shrinefox.com/getting-started/persona-3-fes-ps2-mod-support
Development infrastructure
LLVM: https://llvm.org/
LLVM ORC documentation: https://llvm.org/docs/ORCv2.html
Ghidra: https://ghidra-sre.org/
SDL3: https://www.libsdl.org/
Vulkan: https://www.vulkan.org/
CMake: https://cmake.org/
Dear ImGui: https://github.com/ocornut/imgui

Always verify current APIs, repository status and dependency versions before implementation.

Do not assume external projects are maintained or compatible without inspecting their source.

15. DOCUMENTATION REQUIREMENTS

Every significant subsystem must have documentation.

Required documents:

text
docs/
│
├── architecture.md
├── build-instructions.md
├── extraction-pipeline.md
├── executable-analysis.md
├── mips-r5900.md
├── jit-design.md
├── guest-memory.md
├── ee-compatibility.md
├── vu-architecture.md
├── graphics-compatibility.md
├── audio-compatibility.md
├── asset-formats.md
├── game-systems.md
├── modding-sdk.md
├── platform-abstraction.md
├── testing.md
└── reverse-engineering-notes.md


Reverse-engineering notes must distinguish:

Confirmed facts.
Observed behavior.
Hypotheses.
Unknowns.
Implementation decisions.

When a conclusion changes, update the documentation.

16. CLAUDE CODE WORKING INSTRUCTIONS

Claude must work incrementally.

Before implementing a subsystem:

Inspect the repository.
Read this AGENTS.md.
Read the relevant subsystem documentation.
Identify existing implementations.
Determine the actual scope.
Create a short implementation plan.
Implement one coherent unit.
Build and test.
Document results.
Report limitations.
16.1 Code quality
Use C++20.
Prefer RAII.
Prefer explicit ownership.
Avoid global mutable state.
Use fixed-width integer types for guest architecture data.
Avoid undefined behavior.
Keep guest and host representations separate.
Validate binary inputs.
Use clear error reporting.
Avoid unnecessary abstractions.
Keep public interfaces small.
Use descriptive names.
16.2 Error handling

Binary parsers must validate:

Input size.
Offsets.
Lengths.
Alignment.
Integer overflow.
Archive boundaries.
Resource counts.

Malformed input must not cause arbitrary memory access.

16.3 Testing

Every new parser requires tests.

Every new CPU instruction requires tests.

Every new compatibility service requires tests.

Every bug fix must include a regression test where practical.

16.4 Implementation honesty

Claude must never:

Claim the whole game is supported when only a test program works.
Claim an interpreter is a JIT.
Claim a precompiled function is dynamically compiled.
Invent extraction results.
Fabricate symbol names.
Pretend a placeholder is a working hardware implementation.
Mark a milestone complete without its acceptance criteria.
16.5 Scope management

Do not attempt to implement the entire PS2 architecture in one task.

Prefer independently testable milestones.

If an implementation depends on an undocumented behavior, record it as an open research item.

17. FIRST TASK FOR CLAUDE

Start with Phase 0 and Phase 1 planning.

Do not immediately attempt to write the complete recompiler.

First inspect the repository and determine what already exists.

Then produce:

A repository status report.
A dependency plan for Windows.
A proposed CMake configuration.
An extraction pipeline design.
A format inventory for Persona 3 FES.
A list of known and unknown ELF characteristics.
A detailed MIPS R5900 JIT implementation plan.
A first set of extraction tests.
A prioritized development task list.

After documenting the plan, implement the first working extraction component.

Use a legally obtained original game image as the local input.

Never commit the ISO, executable or copyrighted extracted assets.

18. DEFINITION OF DONE

The project is considered successful when:

Persona 3 FES launches as an independent native Windows application.
The application does not require the PS2 ISO at runtime.
Original game logic is dynamically recompiled where supported.
PS2-specific dependencies are handled by native compatibility services.
Original gameplay is preserved.
Extracted resources are loaded independently.
Saves work.
Mods can replace assets and supported gameplay behavior.
The modding SDK is documented.
The codebase is structured for additional operating systems.

The final goal is a maintainable, moddable native Persona 3 FES reconstruction, not a conventional emulator and not a static recompilation.

Priority order: correctness → compatibility → standalone execution → modding → performance → portability.