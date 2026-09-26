# CellForge

Research-grade PlayStation 3 emulator with hardware-adaptive CPU/GPU execution.

See `CellForge_Full_PS3_Emulator_Roadmap.md` (parent directory) for the full
roadmap, milestones, and development rules.

## Current state

Foundation is in place and the CPU/memory/kernel slices are implemented:

- CMake + vcpkg dependency management
- C++20
- Logging (spdlog)
- Unit testing (GoogleTest, 634 tests)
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
  dirty-range snapshots, and the draw-call state machine that turns
  `BEGIN`/`END`-bracketed register writes into coalesced draw calls. No
  renderer is attached yet.

Not yet started: audio, input, and networking. Track B (execution adapters,
workload profiler, CUDA) is also outstanding.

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