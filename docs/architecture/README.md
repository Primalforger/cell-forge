# CellForge Architecture

Work-in-progress documentation. See the roadmap for the target architecture.

## Foundations

- Reference-first: correctness before performance.
- CPU-only execution remains a valid configuration; CUDA is an optional accelerator.
- This file records current in-repo boundaries. It is not an external ABI or compatibility guarantee.

### PPU opcode inventory

Current source-name counts are 252 decoder names, 257 interpreter dispatch names,
and 409 names in the RPCS3 opcode header used as a reference inventory. These counts
are not a compatibility measure.

| Priority | Area | Evidence | Conservative status |
| --- | --- | --- | --- |
| 1 | `LMW` and `STMW` | Primary decodes at `0x2e` and `0x2f`; `op_LMW` and `op_STMW` dispatch in `src/ppu/interpreter.cpp`; static GCM sample scan found 31 `LMW` and 59 `STMW` words | Decoded and implemented with sequential 32-bit word transfers from the start register through `r31`, RA==0 handling, and existing load/store fault behavior. |
| 2 | Recurring VMX integer operations | Static GCM sample scan found `VSUBUBS` 154, `VSUM4SHS` 18, `VADDUBM` 8, plus singleton `VSUBSBS`, `VPKSHSS`, `VSLB`, `VSUBUBM`, `VMRGHB`, `VSLO`, and `VMULEUB`; VMX state exists at `src/ppu/state.h:101` | All listed operations are decoded and implemented. `VPKSHSS` packs signed halfwords to bytes with signed saturation; `VMULEUB` multiplies even unsigned bytes into low halfword lanes. `MFVSCR`/`MTVSCR` transfer the modeled SAT/NJ bits; broader VMX parity remains deferred. |
| 3 | Alias and naming cleanup | `TDI`/`TWI` collapse to `TD`/`TW` at `src/ppu/decoder.cpp:48-58`; `FRSQRTE` appears as `FRSE`; `ISYNC` also appears as `ISYNC_XL`; `MTCRF` is unused while `MTOCRF` is dispatched | Exact identities preserved: `TDI`/`TWI` decode separately from `TD`/`TW`; `FRSQRTE`, `ISYNC`, and `MTCRF`/`MTOCRF` match the reference names. |
| 4 | Broad RPCS3 parity | Remaining differences include record/overflow variants, broader VMX coverage, and cache/system operation aliases | Defer until a concrete failing title or stored runtime trace requires the exact form. |

Direct PPU trace evidence is narrow: `tools/gen-homebrew-elf.py:18-23` emits `LI`,
`MULLW`, and `SC`, and `tests/debug/debug_trace_tests.cpp:128-151` verifies PC and raw
word records for `LI`. GCM sample results above are a static executable-segment scan,
not a runtime trace, and are labeled as such. Known semantic approximations are
recorded in `src/ppu/interpreter.cpp`; the JIT remains intentionally narrower than the
interpreter at `src/ppu/jit/jit.cpp:41-77`.

### SPU behavior inventory

Current SPU source-name counts are 200 decoder names including `UNK` (199 real opcodes),
199 interpreter dispatch names, and 199 instruction names in the RPCS3 SPU header used as
a reference inventory. Excluding `UNK`, the decoder names, interpreter dispatch names,
and RPCS3 instruction names match. These counts are not a compatibility measure. SPU
channel/mailbox/event behavior is being completed against the local RPCS3 `Emu/Cell`
reference; accepted evidence includes deterministic emulator-generated golden traces
under `tests/` from hand-encoded SPU machine code, with provenance recorded as
emulator-generated synthetic guest traces rather than hardware traces.

| Priority | Area | Evidence | Conservative status |
| --- | --- | --- | --- |
| 1 | SPU channel/event core | `src/spu/mfc.cpp` channel reads/writes and counts; `src/spu/state.h` event bits, channel constants, mailbox helpers, and signal/event setters; synthetic `tests/spu/spu_mfc_tests.cpp` | `RDCH`/`WRCH`/`RCHCNT`, event mask/ack/status, signal notification, and mailbox counts are modeled synchronously. `RDCH` on `IN_MAILBOX` and signal-notification channels and `WRCH` on `OUT_MAILBOX`/`OUT_INTR_MAILBOX` block and wake on successful host-side access; PPU proxy `SNDSIG` to a signal-notification EAL delivers the local-store word through the same setter; `snr_config` bits 0/1 select OR accumulation for pending SNR1/SNR2 values, while the default configuration still overwrites; pending-event `BISLED`/branch-status/event-mask/event-ack/MFC-command/stall-ack dispatch and `IRET` resume are modeled; `BISLED` now collects derived lost-reservation and decrementer events before testing event availability. `RDCH` from `EVENT_STAT` blocks while no masked event is pending and wakes when a masked event becomes pending. `RCHCNT` from `EVENT_STAT` first collects derived lost-reservation and decrementer events with an unrestricted mask hint, without consuming a pending masked event. `RDCH` from `MFC_RD_LIST_STALL` blocks while no stall status is valid, wakes when a list stall publishes its tag bit as `1u << tag`, and returns that bit before consuming the value-present count; a later stall acknowledge does not wake it. `RDCH` from `MFC_RD_ATOMIC_STAT` blocks while no atomic status is valid and wakes when an atomic command publishes completion; `RCHCNT` reports validity without blocking. `RDCH` from `DEC_R` is non-blocking, with `RCHCNT` reporting constant availability; reset clears the event mask and stamps the decrementer timebase, retired SPU instructions advance that timebase with an opt-in kernel-configured step in both interpreter and JIT run loops, and list-stall SN events re-arm only after unread stall status is consumed. `RCHCNT` reports constant availability for `SPU_SET_BKMK_TAG`, `SPU_PM_START_EV`, and `SPU_PM_STOP_EV`; their writes remain no-ops and no performance-monitor state is modeled. `RDCH` from `MACH_STAT` reports the interrupt-enabled bit and the isolated-status bit when present, with constant `RCHCNT`; isolation lifecycle remains unmodeled. Raw SPU class-2 INT2 status/mask latches and syscalls 152/153/154/163 are modeled; an unread interrupt mailbox latches its masked status on handler collection, masked status stays level-triggered across EOI until explicitly cleared, and interrupt control resets with the SPU state; raw SPU syscalls 196/197 set and read `snr_config` for values 0..3, with the reference's out-of-range host exception mapped to `CELL_EINVAL`; asynchronous MFC completion, deeper decrementer event fidelity, PPU class-2 routing, and other blocking paths remain absent, with no real-program trace evidence. |
| 2 | MFC commands, lists, tags, atomics | `src/spu/mfc.cpp` command classification, list processing, completion, and execution; `src/spu/mmio.cpp` proxy command commit; synthetic `tests/spu/spu_mfc_tests.cpp` | Command classification, synchronous DMA bounded to 0x4000 bytes, SPU-origin RawSPU-window local-store and 4-byte register transfers, list stalls, tag updates, and LLAR/LLC/LLUC/QLLUC are implemented; `MFC_SDCRT` and `MFC_SDCRTST` are accepted as exact no-op commands, and `MFC_SDCRZ` zero-fills memory without reading the local store. Armed tag updates can also be published by `MFC_WR_TAG_MASK` when the reference conditions are met, and out-of-range `MFC_WR_TAG_UPDATE` writes leave the armed mode unchanged. Completed tag bits are retained across tag-status publication and `MFC_RD_TAG_STAT` reads, so later armed updates can republish them. `RDCH` from `MFC_RD_TAG_STAT` blocks while no status is valid; `RCHCNT` reports validity without blocking, and `UPDATE_IMMEDIATE` publishes zero as a valid status. `RDCH` from `MFC_RD_LIST_STALL` blocks while no status is valid, wakes on stall publication, and returns the tag bit `1u << tag`; `RCHCNT` reports validity without blocking. `RDCH` from `MFC_RD_ATOMIC_STAT` blocks while no status is valid and wakes on atomic command completion; `PUTQLLUC` writes without publishing atomic status, and `RCHCNT` reports validity without blocking. `RCHCNT` from `MFC_CMD` reports sixteen minus the number of stalled lists held in the bounded 16-entry command queue; `WRCH` blocks instead of committing a command while all 16 entries are occupied and resumes the same instruction when an acknowledged stall frees an entry. `RCHCNT` from `MFC_QStatus` remains constant. `RDCH` from `MFC_RD_TAG_MASK` returns the current mask without consuming it, with constant `RCHCNT`. A dormant opt-in pending queue can hold SPU-channel bulk PUT/GET commands for explicit draining via `spu_progress_mfc`; `MFC_RD_TAG_STAT`, `MFC_RD_LIST_STALL`, `MFC_RD_ATOMIC_STAT`, and `MFC_RD_TAG_MASK` reads drain pending commands before returning status, and active `spu_run`/`spu_run_jit` loops make bounded progress once per iteration; `RCHCNT` stays non-draining. Completed tag bits for stalled lists or pending commands remain hidden from publication while those commands are resident, mirroring the reference's fence-gated completion mask. Explicit `BARRIER`/`EIEIO`/`SYNC` commands reserve a bounded queue slot when work is resident, block all tag publication until they retire, and are removed only after older pending work drains and earlier queue entries resolve. Pending and stalled-list occupancy share the bounded `MFC_Cmd` count and full-channel wait, and default execution remains synchronous. Proxy `BARRIER`/`EIEIO`/`SYNC` commits take the reference's sequentially consistent host fence step without queue residency or guest-visible state changes, and constant `MFC_QStatus` remains `0x80000008`. Other commands complete synchronously and barrier/fence/start bits have no ordering effect. `SNDSIG` from both SPU-channel and proxy paths requires size 4; exact signal-notification EALs route to `set_signal_notify` with the local-store word, and other EALs use the normal PUT path. |
| 3 | System and synchronization instructions | `src/spu/interpreter.cpp` `STOP`, `RDCH`, `WRCH`, `BISLED`, `IRET`, `SYNC`, `DSYNC`, and `HBR*` handlers; local `resources/rpcs3/rpcs3/Emu/Cell/SPUInterpreter.cpp` comparison | Decoded and dispatched; `STOP`/`STOPD` synchronously publish signal code, `STOPPED_BY_STOP`, cleared RUNNING, post-instruction NPC, and the class-2 INT2 latch, while halt/illegal exits retain `STOPPED_BY_HALT` and RunCntl stops set no `STOPPED_BY_*` bit; mailbox and signal-notification wait/wake, pending-event `BISLED`/branch-status/event-channel/MFC-command/stall-ack vectoring, and `IRET` resume are modeled, but interrupt-created PPU threads now park until establish and handlers run from their saved context; dedicated host command-loop/scanner behavior, asynchronous MFC completion, deeper decrementer event fidelity, other waits, and fences remain targets of the active full-faithful SPU-06 work. |
| 4 | FP status and double-compare gaps | `src/spu/interpreter.cpp` documented simplifications and `DFCEQ`/`DFCMEQ`/`DFCGT`/`DFCMGT`/`DFTSV` dispatch; local RPCS3 `SPUInterpreter.cpp` comparison | FPSCR latch/enable and double-precision flag behavior are not modeled; these double compares are invalid in CellForge and fatal in the RPCS3 interpreter. Name-level parity exists; semantic parity is narrower. |

Direct SPU trace evidence is narrow: `tools/gen-homebrew-elf.py` emits only PPU `LI`,
`MULLW`, and `SC`; `tests/spu/spu_loader_tests.cpp` exercises `prog1.elf` and `prog2.elf`
without channel instructions; `tests/debug/debug_trace_tests.cpp` records synthetic SPU,
DMA, and mailbox events and now asserts a hand-encoded channel-wait/wake/event golden
trace; and CLI trace flags in `src/emulator/main.cpp` expose those
streams. Untracked `captures/rsx/` JSON files contain RSX register traces, not SPU
runtime traces. The reference inventory comes from
`resources/rpcs3/rpcs3/Emu/Cell/SPUOpcodes.h`; no broad compatibility claim is made.

SPU-06 completion evidence matrix:

| Area | Blocking/wakeup | Status/count | Interrupt interaction | Accepted evidence |
| --- | --- | --- | --- | --- |
| Mailboxes and signal notification | `SPUThread.cpp:6232-6251`, `:7310-7361`, `:7438-7493` | `SPUThread.cpp:5352-5368`, `RawSPUThread.cpp:208-234` | `SPUThread.cpp:6033-6058`, `sys_interrupt.cpp:257-280` | Focused interpreter, JIT, MMIO tests and golden trace assertions |
| Event mask/status/ack | `SPUThread.cpp:5251-5325`, `:5549-5558` | `SPUThread.h:80-99`, `SPUThread.cpp:5352-5368` | `SPUThread.cpp:5327-5349`, `:3893-3906` | Focused state tests, migrated mask tests, and golden trace assertions |
| MFC queue/tag/list/atomic | `SPUThread.cpp:4217-4246`, `:5475-5527` | `SPUThread.cpp:3734-3891`, `:5352-5397` | `SPUThread.cpp:3871-3874`, `:4948-4952` | Interpreter/JIT parity, MMIO proxy tests, and golden trace assertions |
| Decrementer and STOP/HALT | `SPUThread.cpp:5530-5542` | `SPUThread.cpp:5245-5249`, `:6370-6445` | `SPUThread.cpp:6495-6520`, `:6960-6975` | Focused direct and golden trace assertions |
| PPU class-2 routing | `sys_interrupt.cpp:250-302` | `SPUThread.h:109-117`, `:460-480`, `SPUThread.cpp:721-740` | `sys_spu.cpp:2664-2884`, `sys_interrupt.cpp:132-199`, `:237-248` | Kernel dispatch tests and golden syscall/trace assertions |

Evidence provenance for the golden traces is emulator-generated synthetic guest behavior
from hand-encoded SPU machine code; hardware traces are not claimed.

## Subsystem ownership

| Subsystem | Owner | Notes |
| --- | --- | --- |
| Memory | `MemorySpace` | Owns backing arrays and attachment slots. Attached MMIO devices and RawSPU local-store views are borrowed. |
| Device registry | `DeviceRegistry` | Owns module registration; each module owns its exports. Registry modules are distinct from `MmioDevice` hardware devices. |
| PPU/kernel | `PpuKernel` | Owns syscall registry, scheduler state, and RawSPU state/device objects. |
| SPU/RawSPU | `SpuState`, `SpuControlRegisters` | `SpuState` owns SPU state; `SpuControlRegisters` borrows it. RawSPU local-store and register windows are attached to `MemorySpace`. |
| RSX | RSX command processor and DMA state | Owns command buffers and RSX-local-memory view logic. Address resolution stays in the RSX boundary. |
| Loader/storage | Loader and `VirtualStorage` | Loader produces process image metadata; `VirtualStorage::resolve` handles host-side path resolution. |
| Input | `InputSystem`, `Controller`, `DeviceSource` | `InputSystem` owns SDL gamepad lifetime and port assignments; `Controller` owns a `DeviceSource`; only `DeviceSource` talks to SDL. |
| Audio | `HostAudioOutput`, `AudioDeviceSink`, `GuestAudioBridge` | `HostAudioOutput` owns host device lifetime around a sink; SDL implementation details stay in the SDL sink. |
| Diagnostics | Memory dump and evidence reporters | Label guest address spaces and decisions without changing runtime behavior. |
| Accelerator | `ExecutionAdapterRegistry`, `BackendKind` | Registry owns adapter descriptors. CPU-only validation reports decisions without requiring a GPU path. |

## Stable interface boundaries

These are stable in-repo seams for current callers. Callers should not reach around them.

| Boundary | Interface | Purpose |
| --- | --- | --- |
| Guest memory access | `MemorySpace` access API, `attach_mmio`, `attach_local_store`, `window_ptr`, `window_cptr` | Single owner for guest memory, MMIO attachment, and borrowed local-store views. |
| MMIO | `MmioDevice::read_reg`, `MmioDevice::write_reg`, `AccessResult` | Keeps device side effects and access results at the device boundary. |
| Host-library exports | `DeviceRegistry`, `ExportHandler`, `CallArgs`, `CallContext`, far-jump table | Keeps module export ownership and guest call dispatch explicit. |
| Guest memory bridge | `guest_read_*`, `guest_write_*`, `AddressContext::read_bytes`, `guest_memory_bridge` | Routes guest-effective accesses through one boundary. |
| Storage | `VirtualStorage::resolve` | Resolves guest-visible paths without spreading host filesystem knowledge. |
| Host loop | `SystemLoop::Hooks`, `HostController` | Keeps host integration callbacks explicit and owned by the loop. |
| Input and audio | `DeviceSource`, `AudioDeviceSink`, `HostAudioOutput`, `GuestAudioBridge` | Separates guest-facing devices from host library details. |
| Accelerator selection | `ExecutionAdapter`, `ExecutionAdapterRegistry`, `BackendKind`, CPU-only validation reports | Records backend availability and decisions without coupling execution to CUDA or graphics SDKs. |

## Guest address spaces

| Guest range or space | Label | Owner or boundary |
| --- | --- | --- |
| `[0x00000000, 0x10000000)` | main RAM, main-memory RAM window | `MemorySpace` backing array. |
| `[0xC0000000, 0xD0000000)` | RSX local memory (VRAM) | RSX local-memory view logic with base `0xC0000000`. |
| `[slot_base, slot_base + 0x40000)`, where `slot_base = 0xE0000000 + index * 0x100000` | RawSPU local store | Borrowed local-store view attached to `MemorySpace`; 256 KiB per slot. |
| `slot_base + 0x40000` offset space | RawSPU register window | RawSPU MMIO device; offsets are not raw guest addresses. |
| Register-file and GCM IO offsets | MMIO offset space, GCM IO offset space | Device boundary; side-effect-free annotations remain local to the device. |
| Unbacked regions | `unmapped`, `unmapped_local_store`, `spu_unsupported_slot` | Diagnostics labels only; no backing bytes are served. |

Only currently backed RawSPU slots are served. The broader decoded slot space remains diagnostic label space.

## Configuration dependencies

| Dependency | Default `windows-vs` | CPU-only `windows-vs-cpu-only` | Source and validation |
| --- | --- | --- | --- |
| Toolchain | Visual Studio 2022 x64, CMake 3.24+ | Same | `CMakePresets.json` |
| Core vcpkg packages | `fmt`, `gtest`, `spdlog`, `zlib` | Same | Root `vcpkg.json` dependencies; both presets install these packages. |
| SDL3 | Enabled through the `host-interface` vcpkg feature and `CELLFORGE_ENABLE_SDL=ON` | Disabled; no `host-interface` feature and `CELLFORGE_ENABLE_SDL=OFF` | `vcpkg.json`, `CMakeLists.txt`, `src/input/CMakeLists.txt`, `src/audio/CMakeLists.txt`, `src/emulator/CMakeLists.txt`; CPU-only configure installs no `sdl3`. |
| Vulkan headers and loader | Enabled through the `vulkan` vcpkg feature and `CELLFORGE_ENABLE_VULKAN=ON` | Disabled; no `vulkan` feature and `CELLFORGE_ENABLE_VULKAN=OFF` | `vcpkg.json`, `CMakeLists.txt`, `src/rsx/CMakeLists.txt`; default CTest runs Vulkan tests, CPU-only CTest skips them. |
| CUDA | Off; no toolkit discovery | Off; no toolkit discovery | `CELLFORGE_ENABLE_CUDA=OFF`, header-only `cuda_adapter_stub.h`, no CUDA language enablement, `.cu` sources, or CUDA runtime headers. |
| LLVM | Off; no package discovery | Off; no package discovery | `CELLFORGE_ENABLE_LLVM=OFF`; no `find_package(LLVM)` in the build. |
| Python 3 | Not required by configure, build, or CTest | Not required by configure, build, or CTest | Optional fixture generation only through `tools/gen-homebrew-elf.py`. |
| Debugger tools | No external debugger required | No external debugger required | In-process CLI breakpoints, watchpoints, thread dumps, and trace flags; no `gdb` or `lldb` invocation in the build or test path. |

Default features remain `host-interface` and `vulkan`; the CPU-only preset sets
`VCPKG_MANIFEST_NO_DEFAULT_FEATURES=ON`. Both configurations run the full
2,138-test suite. No timing or throughput claims are made here.

## Evidence anchors

- `src/memory/memory_space.h`
- `src/memory/memory_dump.h`
- `src/device/device_registry.h`
- `src/kernel/kernel.h`, `src/kernel/kernel.cpp`
- `src/spu/mmio.h`
- `src/rsx/rsx_address.h`
- `src/input/sdl_controller.h`
- `src/audio/output.h`, `src/audio/sdl_audio.h`, `src/audio/guest_audio.h`
- `src/accelerator/adapter/execution_adapter.h`
- `src/emulator/backend_selection.h`, `src/emulator/cpu_only_build_validation.h`
