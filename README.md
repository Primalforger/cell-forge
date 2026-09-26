# CellForge

Research-grade PlayStation 3 emulator with hardware-adaptive CPU/GPU execution.

See `CellForge_Full_PS3_Emulator_Roadmap.md` (parent directory) for the full
roadmap, milestones, and development rules.

## Current state

Foundation is in place and the CPU/memory/kernel slices are implemented:

- CMake + vcpkg dependency management
- C++20
- Logging (spdlog)
- Unit testing (GoogleTest, 817 tests)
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
  vertex address resolution, the vertex data registers that tie them
  together, and the draw pipeline that resolves a `DrawCall` to real
  addresses. No renderer is attached yet.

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
- **Vertex data base offset register — done.** Address resolution
  (`src/rsx/rsx_address.cpp`) covers the 28-bit vertex-offset mask, the
  separate 20-bit index mask, local-memory and page-table dispatch, and the
  1 MiB continuity check. The registers themselves and the end-to-end
  resolution now live in `src/rsx/vertex_data_state.cpp`, which also carries
  the change-flag taxonomy (`vertex_base_changed`, `vertex_arrays_changed`,
  `index_base_changed`) used to invalidate a cached draw.
- **Index array memory location — not started.** `SET_INDEX_ARRAY_ADDRESS`
  exposes only bits [0,29); the reference reads the location from a separate
  register (`index_array_location()`), so index buffers are currently always
  resolved through main memory. The index array *type* is likewise tracked as
  state rather than decoded, because the reference decoder for that register
  does not expose it. Both need the right registers read first.
- **Vertex attribute unpacking — reframed after a second search.** Layout and
  raw fetch are done (`src/rsx/vertex_fetch.cpp`), as is the constant-value
  register path (`src/rsx/vertex_data_registers.cpp`). The remaining part is
  converting raw values to normalized floats: snorm16, unorm8, half float, and
  the X11G11Z10 `cmp` format, plus transform-rate and modulo handling.

  I had assumed RPCS3 CPU-unpacks these, and that assumption was wrong.
  Searching for `snorm`/`unorm` across all of `Emu` turns up only texture and
  fragment-shader code — `VKFormats.cpp`, `VKDraw.cpp`, `GLDraw.cpp` and
  friends. Every vertex-side match is *texture* format selection. RPCS3 does
  not unpack vertex attributes on the CPU at all: it maps `vertex_base_type` to
  a host `VkFormat`/`GLenum` and lets the GPU unpack. `VKFormats.cpp` is the
  closest thing to an authority, but it is a Vulkan format table, not a
  conversion, so copying it would pull a backend dependency into a
  renderer-agnostic core.

  So this is a design decision, not a lookup. Either model the host format
  mapping as RPCS3 does and stay unpack-free, or unpack on the CPU and diverge
  deliberately. Nothing above this layer depends on the choice.
- **Vertex pipeline integration inputs — not started.**
  `src/rsx/draw_pipeline.cpp` now resolves a `DrawCall` to real addresses, but
  three inputs come from the caller because their registers are not modelled:
  the vertex program input mask (from vertex program metadata), the
  per-attribute frequency-divider mask, and `ARRAY_FORMAT`, whose register
  number is still unverified — the packing in `decode_vertex_array_format` is
  implemented, only the register carrying it is missing.
  `set_vertex_array_offset` is likewise not wired up.
- **Transform-rate / modulo vertex expansion — not started.** The per-location
  `frequency` and `modulo` flags are decoded and recorded, but nothing yet
  expands a low-frequency attribute across the vertices that share it.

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