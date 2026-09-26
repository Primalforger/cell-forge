# CellForge

Research-grade PlayStation 3 emulator with hardware-adaptive CPU/GPU execution.

See `CellForge_Full_PS3_Emulator_Roadmap.md` (parent directory) for the full
roadmap, milestones, and development rules.

## Current state

Foundation is in place and the CPU/memory/kernel slices are implemented:

- CMake + vcpkg dependency management
- C++20
- Logging (spdlog)
- Unit testing (GoogleTest, 764 tests)
- Basic CLI executable

Implemented so far:

- **PPU** — instruction decoder, interpreter, x64 JIT, ELF loader
- **SPU** — decoder, interpreter, JIT, MFC/DMA, 256 KiB local store
- **Memory** — 256 MiB main RAM, heap allocator, memory containers, shared
  memory mapper
- **Kernel** — 223 syscalls across threads, processes, synchronization,
  events, timers, filesystem, PRX, and `sys_game`; a deterministic
  cooperative thread scheduler
- **RSX** — NV40 command FIFO and decoder, a 64 KiB register file with
  dirty-range snapshots, the draw-call state machine that turns
  `BEGIN`/`END`-bracketed register writes into coalesced draw calls, the
  guest-visible DMA control block, vertex attribute layout and fetch, and
  the NV4097 `SET_VERTEX_DATA*` register decode, interleaved block assembly,
  and vertex address resolution. No renderer is attached yet.

Not yet started: audio, input, and networking. Track B (execution adapters,
workload profiler, CUDA) is also outstanding.

## Deferred work

Deliberately parked, with the reason and the blocker noted so it can be picked
up cold. Items marked **unverified** need a fact confirmed against the
reference (the local RPCS3 checkout at `..\resources\rpcs3`) before any code
is written — do not guess these constants, because getting them wrong fails
silently rather than loudly.

### RSX

- **RESOLVED — RSX local memory base is `0xC0000000`.** Confirmed as
  `rsx::constants::local_mem_base` in `Emu/RSX/Utils/rsx_utils.h`, commented
  "known as constant", and now used by `src/rsx/rsx_address.cpp`. The earlier
  note that `cellGcmSys.cpp`'s `0x0E000000` was a candidate base was wrong:
  that one really is `gcmGetLocalMemorySize`, a *size*. Note this is the local
  memory (VRAM) window base, **not** the register page below.
- **RSX register page base EA — still unverified.** Distinct from the local
  memory base above. The guest-visible control block and FIFO registers live on
  a separate page whose placement is established at init rather than by a
  constant. Blocked on finding that init code.
- **DMA window offset within the register page — unverified.** The window is
  reached through `rsx_iomap_table::get_addr`, i.e. placed at init rather
  than at a fixed constant. Needed before an address decoder can be written.
- **MMIO dispatch in `MemorySpace` — not started.** `src/memory/memory_space.h`
  is a flat 256 MiB image and explicitly defers `vm`-style MMIO. Any PPU
  access to the RSX page needs a dispatch layer here first.
- **PPU store path and JIT integration — high risk, deferred.** The x64 JIT
  emits guest stores directly (`src/ppu/jit/emitter.h`), so an MMIO store has
  to be intercepted in the interpreter *and* the JIT. This is the least
  test-covered code in the repo, which is why the register semantics above
  were pinned down with tests first.
- **Emulator device registry — not started.** `boot_elf` has no place to hang
  a device; wiring MMIO means restructuring `src/emulator`.
- **Renderer / `DrawCall` consumer — not started.** `DrawCall` is produced
  and tested but nothing consumes it yet.
- **Vertex data base offset register — not started.** Address resolution is
  done (`src/rsx/rsx_address.cpp`): the 28-bit vertex-offset mask, the separate
  20-bit index mask, local-memory and page-table dispatch, and the 1 MiB
  continuity check. Still missing is reading the base offset itself from
  `NV4097_SET_VERTEX_DATA_BASE_OFFSET` and wiring it to the assembled blocks,
  so `InterleavedBlock` does not yet produce a resolved address end to end.
- **Vertex attribute unpacking — not started.** Layout and raw fetch are done
  (`src/rsx/vertex_fetch.cpp`), as is the constant-value register path
  (`src/rsx/vertex_data_registers.cpp`). The remaining part is converting raw
  values to normalized floats in a shader register: snorm16, unorm8, half
  float, and the X11G11Z10 `cmp` format, plus transform-rate and modulo
  handling. The unpack helpers are *not* under the obvious filenames — a
  search for `get_unpack_vector` / `unpack_vector` in `Emu/RSX` returns
  nothing, and `rsx_vertex_data.cpp` is unrelated despite the name. Follow
  `rsx::vertex_array_buffer` consumers instead.
- **Transform-rate / modulo vertex expansion — not started.** The per-location
  `frequency` and `modulo` flags are decoded and recorded, but nothing yet
  expands a low-frequency attribute across the vertices that share it, and
  `set_vertex_array_offset` is not wired up.

### Other subsystems

- **Networking and input syscalls** — next after the RSX command path; the
  kernel already covers 223 syscalls across other categories.
- **Audio** — not started.
- **SPU thread-group and DMA lifecycle** — MFC/DMA and the local store exist;
  the scheduling/lifecycle half is largely unverified.
- **Memory Level 2** — not started.
- **Track B** — execution adapters, workload profiler, CUDA.

Run an image:

```powershell
build/windows-vs/src/emulator/Release/cellforge.exe game.elf
```

## Prerequisites

- Visual Studio 2022 (MSVC, x64)
- CMake >= 3.24
- vcpkg (set `VCPKG_ROOT`)
- Python 3

## Build

A helper script uses the native Kitware CMake (the devkitPro MSYS2 `cmake` in
PATH shadows the system one and lacks the Visual Studio generator):

```powershell
powershell -ExecutionPolicy Bypass -File tools/build.ps1            # Release
powershell -ExecutionPolicy Bypass -File tools/build.ps1 -Config Debug
```

Manual equivalent:

```powershell
$env:VCPKG_ROOT = "D:\web_apps\ps3\vcpkg"
& D:\web_apps\ps3\downloads\tools\cmake\cmake-4.0.2-windows-x86_64\bin\cmake.exe --preset windows-vs
& D:\web_apps\ps3\downloads\tools\cmake\cmake-4.0.2-windows-x86_64\bin\cmake.exe --build --preset windows-vs-debug
& D:\web_apps\ps3\downloads\tools\cmake\cmake-4.0.2-windows-x86_64\bin\ctest.exe --preset windows-vs-debug --output-on-failure
```

Run the CLI:

```powershell
build/windows-vs/src/emulator/Release/cellforge.exe --version
```