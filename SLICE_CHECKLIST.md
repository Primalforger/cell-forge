# CellForge Slice Checklist

This is the working, ordered checklist derived from all 69 sections of
`../CellForge_Full_PS3_Emulator_Roadmap.md`. The original roadmap remains the
architecture and long-term requirements source; this file turns it into small
implementation slices that can be completed one at a time.

## How we will work this list

- Work only on the slice marked **ACTIVE**. Do not start a later slice until
  the active slice meets its acceptance line.
- Each slice should stay within one subsystem and produce a reviewable change.
- Ground hardware behavior in the local RPCS3 reference or a primary
  specification. Mark any remaining uncertainty in the code and this list.
- Add focused regression coverage with each behavior change. Do not claim a
  slice complete until the relevant build and verification work has succeeded.
- Update this checklist and `README.md` at each completed slice. Move **ACTIVE**
  to exactly one next item.
- `[x]` means present and previously verified; `[ ]` means open. `PARTIAL`
  means some infrastructure exists, but the stated acceptance condition is
  still unmet.

## Current project checkpoint

The repository already contains the CMake/C++20 foundation, PPU and SPU
interpreters and JITs, memory and MFC/DMA models, a cooperative kernel, ELF and
SELF/ISO boot paths, broad component tests, and RSX FIFO/draw processing. The
basic-triangle guest now submits commands through the runtime `DrawPipeline`,
decodes the captured five-instruction vertex program, and classifies its
fragment instruction; the first-draw shader, primitive, viewport, and surface
state are captured in `captures/rsx/gs_gcm_basic_triangle_first_draw.json`.
The bounded CPU shader interpreter and triangle-list rasterizer now consume the
resolved guest attributes (position and interleaved `unorm8` diffuse color) and
produce a deterministic 1280x720 reference frame: 10,296 covered pixels with a
red/green/blue vertex-color gradient. An optional Vulkan backend enumerates
physical devices, selects a graphics queue independently from CUDA, renders the
same captured triangle offscreen, and compares its readback against the CPU
reference. The output is still a logical RGBA8 reference buffer rather than
guest-packed render-target memory, and host presentation is not implemented.
CUDA/adaptive execution is also not implemented. This snapshot follows the
repository state on 2026-11-05; some of the implementation is in the working
tree and uncommitted.

## Active slice

### RSX-12 - Implement render target, depth/stencil, viewport, scissor, blend, and clear state

- [ ] Drive render-target format, depth/stencil, viewport, scissor, blend, and
  clear state incrementally from observed guest traces.
- [ ] Keep host presentation out of scope until the backend comparison remains
  stable across the new pipeline state.

**Acceptance:** the state listed above is derived from guest writes, covered by
focused regression tests, and does not regress the CPU-reference/Vulkan
comparison.

## Last completed slice

### RSX-11 - Add Vulkan backend/device selection independent from CUDA

- [x] Added optional `vulkan-headers` and `vulkan-loader` dependencies plus a
  `CELLFORGE_ENABLE_VULKAN` CMake option (default ON). When the packages are
  unavailable the backend compiles to stubs and the option falls back to OFF.
- [x] Enumerates physical devices, prefers a discrete GPU, and accepts an
  explicit `CELLFORGE_VULKAN_DEVICE` index or name substring. The backend is
  independent from CUDA and creates its own instance, device, queue, and
  command pool.
- [x] Renders the captured first-draw triangle through an offscreen
  `R8G8B8A8_UNORM` render pass and reads it back to host memory. Clip-space y is
  flipped in the vertex buffer so the output matches the CPU reference's
  top-left origin without requiring a negative viewport height.
- [x] `RsxVulkanBackend` tests compare the fixture and captured triangle against
  `rasterize_triangle_list` with a maximum per-channel delta of 2 and at most
  0.01% differing pixels. Host presentation remains out of scope.

**Acceptance:** met. The captured triangle renders through Vulkan when enabled,
matches the CPU reference within the documented tolerance, and a
`CELLFORGE_ENABLE_VULKAN=OFF` build still compiles and skips the Vulkan tests.

## Ordered implementation checklist

### 0. Project foundation and operating rules

- [x] FND-01 — CMake project, C++20 configuration, and basic executable.
- [x] FND-02 — Logging and dependency management through vcpkg.
- [x] FND-03 — GoogleTest-based component test target.
- [ ] FND-04 — CI build and verification workflow for supported configurations.
- [ ] FND-05 — Architecture documentation covering subsystem ownership,
  interfaces, and guest address spaces.
- [ ] FND-06 — Keep CPU-only builds independent of CUDA and graphics SDKs that
  are not enabled.
- [ ] FND-07 — Document and validate optional LLVM, Vulkan, CUDA, SDL, Python,
  and debugger-tool dependencies by build configuration.

### 1. PPU / PPE execution

- [x] PPU-01 — Architectural state, decoder, interpreter, and guest memory
  access for the currently implemented instruction subset.
- [x] PPU-02 — Instruction tests for implemented arithmetic, branch,
  load/store, floating-point, and control-flow groups.
- [x] PPU-03 — x64 JIT and interpreter/JIT instruction coverage for implemented
  operations.
- [ ] PPU-04 — Inventory missing and approximate PPU opcodes against the PPU
  architecture and prioritize those seen in boot traces.
- [ ] PPU-05 — Implement remaining integer, vector, and floating-point
  instruction groups with independent architectural references.
- [ ] PPU-06 — Model program exceptions, alignment faults, privilege behavior,
  and interrupt delivery beyond current fault handling.
- [ ] PPU-07 — Expand differential execution so PPU interpreter and JIT compare
  full architectural state after bounded programs.
- [ ] PPU-08 — Measure PPU interpreter/JIT throughput and identify end-to-end
  bottlenecks before optimizing.

### 2. SPU execution and reference path

- [x] SPU-01 — SPU state, 128-bit register file, and 256 KiB local store.
- [x] SPU-02 — Decoder and reference interpreter for the implemented
  instruction subset.
- [x] SPU-03 — Branch, load/store, arithmetic, and floating-point test groups
  for implemented instructions.
- [x] SPU-04 — CPU JIT for the implemented subset, with parity coverage against
  the interpreter.
- [ ] SPU-05 — Inventory unimplemented channel, mailbox, event, and instruction
  behavior from real program traces.
- [ ] SPU-06 — Complete channel/mailbox semantics, including blocking, wakeup,
  status, and interrupt interactions.
- [ ] SPU-07 — Add a shared SPU IR used by interpreter, CPU JIT, and future CUDA
  translation rather than maintaining separate semantic paths.
- [ ] SPU-08 — Add full-state differential comparisons covering registers,
  local store, channels, DMA effects, and execution status.
- [ ] SPU-09 — Add reusable synthetic SPU workloads and reproducible benchmark
  inputs.

### 3. Memory, DMA, and timing

- [x] MEM-01 — Functional main-memory space, allocator, memory containers, and
  shared-memory mapping.
- [x] MEM-02 — Separate SPU local store and guest-visible RawSPU MMIO model.
- [x] MEM-03 — Functional MFC/DMA transfer path with tags and proxy commands
  for the implemented cases.
- [x] MEM-04 — RSX local-memory address window and guest-memory read bridge.
- [ ] MEM-05 — Audit DMA lists, tag masks, barriers, fences, events, and error
  paths against RPCS3; close uncovered cases individually.
- [ ] MEM-06 — Separate PPU/SPU reservation ownership where the shared memory
  reservation model causes cross-engine collisions.
- [ ] MEM-07 — Add explicit address-space permissions and fault reporting for
  invalid, unmapped, and device-backed accesses.
- [ ] MEM-08 — Complete functional synchronization behavior before introducing
  timing-sensitive scheduling.
- [ ] MEM-09 — Add an approximate timing model for PPU, SPU, DMA, and RSX that
  is deterministic in validation mode.
- [ ] MEM-10 — Compare timing estimates with measured guest workloads and keep
  game-specific adjustments outside core semantics.

### 4. Kernel, threads, syscalls, and HLE

- [x] KRN-01 — Deterministic cooperative PPU thread scheduler and core
  thread lifecycle operations.
- [x] KRN-02 — Implemented synchronization objects, event services, timers,
  memory services, and syscall dispatch surface.
- [x] KRN-03 — RawSPU creation, MMIO attachment lifecycle, and deterministic
  scheduler stepping for running RawSPUs.
- [x] KRN-04 — Guest-visible device/module registry and import-stub dispatch.
- [~] KRN-05 — 224 syscall entries and initial `sysPrxForUser`, `sys_fs`,
  `cellGcmSys`, and `cellSysutil` exports; per-call behavior is still
  compatibility-driven and incomplete.
- [ ] KRN-06 — Maintain a syscall database with signature, argument layout,
  return behavior, privilege gates, reference location, and coverage status.
- [ ] KRN-07 — Continue implementing only imports reached by target programs;
  add correct missing behavior instead of generic success stubs.
- [ ] KRN-08 — Complete PPU/SPU synchronization interactions, interrupt
  routing, and scheduler wakeups needed by running software.
- [ ] KRN-09 — Implement process/module lifecycle and PRX relocation/loading
  beyond the currently supported import metadata path.
- [ ] KRN-10 — Add compatibility-driven HLE services for networking, graphics,
  audio, and other required system modules.
- [ ] KRN-11 — Verify guest-visible errors, output structures, endian handling,
  and bounds for every new syscall/module export.

### 5. ELF, SELF, modules, and boot path

- [x] LDR-01 — PPU/SPU ELF parsing, segment mapping, entry-point setup, and
  small test ELF boot.
- [x] LDR-02 — ELFv1 entry descriptor resolution and PS3 import-stub parsing.
- [x] LDR-03 — ISO9660 lookup and SELF APP decryption path for the supported
  retail image format/key set.
- [ ] LDR-04 — Add an ELF/SPRX inspection tool reporting architecture, entry,
  segments, sections, imports, exports, relocations, and symbols.
- [ ] LDR-05 — Implement PRX relocation and module load/unload behavior needed
  by the next homebrew target.
- [ ] LDR-06 — Expand SELF key/metadata coverage with verified fixtures and
  precise unsupported-format errors.
- [ ] LDR-07 — Support executable command-line arguments, environment, and
  process parameters as a guest-visible launch configuration.
- [ ] LDR-08 — Add boot stages for synthetic PPU/SPU programs, ELF homebrew,
  complex homebrew, system modules, and progressively harder titles.
- [ ] LDR-09 — Keep boot failures distinguishable from guest exceptions,
  unresolved imports, step exhaustion, deadlock, and normal process exit.

### 5a. Developer tools

- [ ] TOOL-01 — Build an ELF/SPRX inspector for segments, sections, symbols,
  imports, exports, and relocations.
- [ ] TOOL-02 — Build an SPU binary analyzer reporting instruction mix,
  branches, DMA/channel operations, and candidate workload regions.
- [ ] TOOL-03 — Build an RSX shader/command analyzer for captured transform and
  fragment programs.
- [ ] TOOL-04 — Build trace analyzers for PPU, SPU, DMA, kernel, and RSX logs.
- [ ] TOOL-05 — Build a benchmark runner that records configuration, workload
  identity, correctness result, and timing breakdown.

### 6. RSX command processing and first frame

- [x] RSX-01 — NV40 FIFO packet decoding, flow-control basics, register file,
  draw state machine, vertex/index address resolution, and draw consumer
  primitives.
- [x] RSX-02 — Guest GCM callback/flip submissions wired to the runtime
  `DrawPipeline` and emulated memory.
- [x] RSX-03 — Capture and classify the basic-triangle sample’s transform and
  fragment shader state.
- [x] RSX-04 — Decode the sample’s vertex-program instruction format into a
  small, explicit IR; preserve unsupported opcodes as clear errors.
- [x] RSX-05 — Decode the sample’s fragment-program format and identify texture,
  control, and output behavior required by the first draw.
- [x] RSX-06 — Reconcile captured constants, input/output masks, and shader
  interfaces; preserve any stream gaps without inferring values.
- [x] RSX-07 — Add shader decoder fixtures for captured programs, unsupported
  instructions, and malformed encodings using RPCS3 definitions as reference.
- [x] RSX-08 — Implement a CPU interpreter for the captured VP MOV/DP4 and FP
  MOV subset, reporting unsupported operations explicitly.
- [x] RSX-09 — Add a bounded CPU triangle-list rasterizer with homogeneous
  clipping, top-left coverage, perspective-correct color, scissor bounds, and
  RGBA8 reference output.
- [x] RSX-10 — Produce and inspect the first deterministic frame from
  `gs_gcm_basic_triangle.elf`.
- [x] RSX-11 — Add Vulkan backend/device selection independent from CUDA and
  validate CPU-reference output against it.
- [ ] RSX-12 — Implement render target, depth/stencil, viewport, scissor,
  blend, and clear state incrementally from guest traces. **ACTIVE.**
- [ ] RSX-13 — Implement texture formats, sampling, swizzle, and upload paths
  required by the next sample.
- [ ] RSX-14 — Complete RSX synchronization, labels, reports, flip lifecycle,
  and guest-visible completion behavior.
- [ ] RSX-15 — Add screenshot/frame dump, frame timing, draw statistics, and
  command trace output for graphics debugging.
- [ ] RSX-16 — Expand shader and graphics coverage from the triangle to cube,
  hello-world, and progressively more complex RSX samples.

### 7. Audio, input, filesystem, and storage

- [~] SYS-01 — Audio port lifecycle, mixing, and channel conversion are
  modeled, but there is no host output backend.
- [~] SYS-02 — Input API, controller state, SDL source, and guest dispatch exist;
  polling is not yet tied to a running frame/event loop.
- [~] SYS-03 — In-memory filesystem and basic `cellFs` exports exist; there is
  no persistent virtual HDD/optical-media/save-data layer.
- [ ] SYS-04 — Add host audio output with buffering, timing, resampling, and
  clean shutdown.
- [ ] SYS-05 — Poll controllers from the emulator event loop; complete button,
  stick, trigger, mapping, and vibration behavior.
- [ ] SYS-06 — Add virtual HDD, optical media, title paths, and guest filesystem
  mount rules without arbitrary host path writes.
- [ ] SYS-07 — Implement save-data/configuration services over virtual storage
  and test persistence between boots.
- [ ] SYS-08 — Add basic networking abstractions only as demanded by a target;
  preserve correct unsupported behavior otherwise.
- [ ] SYS-09 — Add a single system event loop coordinating input, audio, RSX
  presentation, pacing, and guest shutdown.

### 8. Debugging, tracing, replay, and diagnostics

- [ ] DBG-01 — PPU disassembly view with register and special-register state.
- [ ] DBG-02 — SPU disassembly/state view including local store, channels, and
  DMA queues.
- [ ] DBG-03 — Memory viewer with address-space and MMIO annotations.
- [ ] DBG-04 — Breakpoints, watchpoints where practical, and thread inspection.
- [ ] DBG-05 — Configurable PPU instruction, SPU instruction, DMA, mailbox,
  syscall, and RSX command traces.
- [ ] DBG-06 — Trace filtering, bounded buffers, export, and performance-safe
  disabled defaults.
- [ ] DBG-07 — Deterministic record/replay of inputs, syscalls, DMA, scheduler
  choices, seeds, and timing inputs.
- [ ] DBG-08 — Replay mismatch packages containing guest state, relevant
  memory, engine/backend, and workload identity.
- [ ] DBG-09 — Make illegal instruction, memory fault, unsupported import,
  deadlock, step limit, and normal exit diagnostics distinct in CLI output.

### 9. Correctness, regression, compatibility, and performance

- [ ] VAL-01 — Maintain unit, component, integration, and differential test
  tiers as separate targets and report their results clearly.
- [ ] VAL-02 — Add mutation checks to high-risk decoder, bounds, endian,
  lifecycle, and guest-memory paths.
- [ ] VAL-03 — Build reusable differential harnesses for PPU/SPU interpreter
  versus JIT and later CPU versus CUDA.
- [ ] VAL-04 — Cover rounding, NaN, infinity, signed zero, denormals, fused
  operations, conversion, and saturation for floating-point paths.
- [ ] VAL-05 — Keep a title compatibility matrix for boot, menu, gameplay,
  graphics, audio, input, save, performance, and known issues.
- [ ] VAL-06 — Expand homebrew/regression suite before progressing to complex
  commercial titles.
- [ ] VAL-07 — Record PPU/SPU throughput, workload latency, DMA bandwidth,
  memory bandwidth, synchronization, frame time, stutter, and utilization.
- [ ] VAL-08 — Add subsystem profiling and benchmark baselines; evaluate total
  emulator performance for every optimization.
- [ ] VAL-09 — Add performance regression thresholds on reproducible workloads.
- [ ] VAL-10 — Add failure-safe accelerator behavior: validate output, disable
  a mismatching workload/backend, capture diagnostics, and fall back to CPU.
- [ ] VAL-11 — Add explicit build/runtime modes for debug, trace, validation,
  deterministic behavior, benchmark, and GPU validation.

### 10. CUDA research adapter

- [ ] CUDA-01 — Keep CUDA optional and isolate it behind the execution adapter
  boundary.
- [ ] CUDA-02 — Establish CPU interpreter and CPU JIT baselines before GPU
  comparisons.
- [ ] CUDA-03 — Benchmark A: vector addition; include launch and transfer cost.
- [ ] CUDA-04 — Benchmark B: vector multiply/add.
- [ ] CUDA-05 — Benchmark C: matrix/vector operations.
- [ ] CUDA-06 — Benchmark D: SPU-style loop.
- [ ] CUDA-07 — Benchmark E: multiple independent SPU programs.
- [ ] CUDA-08 — Benchmark F: DMA plus compute.
- [ ] CUDA-09 — Benchmark G: branch-heavy workload.
- [ ] CUDA-10 — Benchmark H: synchronization-heavy workload.
- [ ] CUDA-11 — Implement a narrow hand-written CUDA kernel for a proven,
  data-parallel SPU workload.
- [ ] CUDA-12 — Define workload input/output and execution adapter interfaces
  without changing emulator semantics.
- [ ] CUDA-13 — Build SPU IR translation for the supported CUDA-safe subset.
- [ ] CUDA-14 — Compare interpreter, CPU JIT, single CUDA, and batched CUDA
  results across registers, local store, memory, DMA, channels, and status.
- [ ] CUDA-15 — Measure launch, copy, synchronization, and kernel time
  separately and reject unprofitable offloads.
- [ ] CUDA-16 — Implement workload profiling for instruction mix, branches,
  memory, DMA, synchronization, size, and independent task count.
- [ ] CUDA-17 — Start with deterministic classifier rules for short, branching,
  synchronization-heavy, and data-parallel workloads.
- [ ] CUDA-18 — Implement a cost model comparing CPU decode/execute/memory
  costs with GPU submission/transfer/kernel/synchronization costs.
- [ ] CUDA-19 — Add GPU work queues, batches, streams, asynchronous completion,
  and persistent buffers only after single-kernel correctness is established.
- [ ] CUDA-20 — Add residency tracking and reduce transfers across consecutive
  eligible workloads.
- [ ] CUDA-21 — Cache measured workload results by workload hash and hardware
  configuration.
- [ ] CUDA-22 — Add optional game profiles for known workloads, safe backends,
  batching, timing adjustments, and compatibility flags.
- [ ] CUDA-23 — Add specialized adapters only when profiling demonstrates a
  measurable end-to-end benefit.
- [ ] CUDA-24 — Tune portable CUDA execution for the RTX 4080 after baseline
  correctness and portability are established.
- [ ] CUDA-25 — Keep all experimental/unknown workloads on CPU and preserve a
  safe fallback after any mismatch.
- [ ] CUDA-26 — Add profiled kernel specialization only when it improves the
  end-to-end workload while preserving differential correctness.
- [ ] CUDA-27 — Consider dynamic kernel generation/JIT only after fixed kernels,
  IR translation, and specialization have measured justification.

### 11. End-to-end production and success gates

- [ ] PROD-01 — Normal CLI boot for ISO, SELF/EBOOT, and ELF with clear result
  and configuration handling.
- [ ] PROD-02 — Run a small homebrew through interactive input and displayed
  graphics, not only to an instruction budget.
- [ ] PROD-03 — Run multiple homebrew samples across PPU, SPU, RSX, audio,
  input, and filesystem paths.
- [ ] PROD-04 — Implement optional backend selection: interpreter, CPU JIT,
  CUDA, batched CUDA, graphics backend, and adaptive mode.
- [ ] PROD-05 — Demonstrate correct PPU, SPU, DMA, memory, kernel, and RSX
  execution with reproducible evidence.
- [ ] PROD-06 — Demonstrate safe CUDA acceleration for suitable workloads and
  measurable end-to-end performance gains.
- [ ] PROD-07 — Demonstrate automatic workload classification, batching,
  persistent performance data, and CPU fallback.
- [ ] PROD-08 — Maintain modular architecture and a valid CPU-only build when
  CUDA is absent or disabled.
- [ ] PROD-09 — Complete the documented CLI paths for debug, trace, benchmark,
  validation, backend selection, and GPU validation.

## Roadmap coverage map

The checklist above carries the full roadmap into actionable slices:

| Roadmap sections | Checklist areas |
| --- | --- |
| 1-5: philosophy, tracks, repo, stack, hardware | Foundation; subsystem architecture and operating rules |
| 6-10: PPU, SPU, reference interpreter, IR, CPU JIT | PPU and SPU execution |
| 11-17: CUDA, batching, adapters, profiler, scheduler, cost, residency | CUDA research adapter |
| 18-24: memory, local store, DMA, timing, scheduler, syscalls, loaders | Memory/DMA, kernel, loader |
| 25-28: HLE, RSX, command translation, shaders | RSX command processing and first frame |
| 29-31: audio, input, storage | Audio/input/filesystem/storage |
| 32-36: debugger, tracing, differential, float, GPU safety | Debugging and validation |
| 37-46: adaptive runtime, database, profiles, adapters, RTX/CUDA, benchmarks, boot, compatibility | CUDA, performance, compatibility |
| 47-55: milestones, testing, replay, metrics, profiling, failures, modes, CLI, order | Project gates, diagnostics, validation |
| 56-61: guard rails and engineering prompts | How we execute each slice |
| 62-65: staged versions; 66-67: final architecture/success | SPU/CUDA/production gates |
| 68-69: starter tasks and golden rule | Foundation checklist and slice acceptance rule |

## Slice completion record

| Date | Slice | Result | Verification |
| --- | --- | --- | --- |
| 2026-10-31 | Runtime GCM submissions through `DrawPipeline` | Resolved guest vertex blocks and index values; rendering still pending | Release build; basic-triangle sample reached step budget |
| 2026-10-31 | RSX-03 shader-state capture | Complete first-draw snapshot: 20 vertex-program words, 16 fragment-program bytes, masks, and bounded JSON/CLI capture; RSX-06 corrected its initial constant-write accounting gap | Release build; sample run (42,179 draws); JSON parsed with RPCS3 references |
| 2026-10-31 | RSX-04 vertex-program IR | Decoded all five instructions into MOV/NOP and four DP4/NOP records with sources, masks, destination, condition, and END fields; no unsupported fields | Release build; basic-triangle runtime capture reports five valid instructions and zero errors |
| 2026-10-31 | RSX-05 fragment-program IR | Decoded the fragment program as MOV R0.xyzw; shader control reports 32-bit exports, no depth export, and two registers; no texture/control-flow ops | Release build; sample capture reports one valid fragment instruction and zero decode errors |
| 2026-10-31 | RSX-06 constants and interfaces | Captured 16 constant words for referenced vector registers 256-259; mapped input mask 0x9 to position/diffuse_color and output mask 0x25 to diffuse_color/back_diffuse_color/point_size; fragment program reads interpolated `COL0` | Release build; basic-triangle sample (42,179 draws); capture JSON parsed and values checked |
| 2026-10-31 | RSX-07 shader decoder fixtures | Added captured-program fixtures plus unsupported opcode, fragment constant-slot, invalid-length, and missing-END cases for both shader decoders | Release test target build; five `RsxShaderDecoderFixtures` cases passed |
| 2026-10-31 | RSX-08 CPU shader interpreter | Added bounded vertex MOV/DP4 and fragment MOV execution with explicit input/constant banks, write masks, deterministic float outputs, and explicit unsupported-operation errors. Fragment temporary 50 must be supplied by the caller; its initialization is not inferred from the capture. | Release test target build; eight focused decoder/interpreter cases passed |
| 2026-10-31 | RSX-09 CPU rasterizer | Added bounded triangle-list rasterization with -w..w x/y clipping, RSX 0..w depth clipping, top-left pixel coverage, perspective-correct RGBA interpolation, optional scissor, and logical RGBA8 output. Sample first-draw state is recorded as a 3-vertex triangle array targeting 1280x720 A8R8G8B8; output remains an internal RGBA8 reference buffer. | Release build; basic-triangle runtime capture parsed; five focused rasterizer cases passed |
| 2026-11-02 | RSX-10 first deterministic guest frame | Fixed array offset/format register indexing (`(register - base) / 4`), captured interleaved `unorm8` attribute 3 at `0xc0a8c40c`, added `SET_VERTEX_DATA*` register-attribute decoding, mapped vertex output 1 to fragment `COL0`, and produced a 1280x720 PPM with 10,296 covered pixels (red/green/blue gradient). GCM trace confirmed 42,179 flips and no later vertex/shader state changes. | Debug and Release builds; 155 focused RSX/vertex tests plus the full 1,468-test suite pass; capture reports `status=complete` and `cpu_reference_frame` |
| 2026-11-05 | RSX-11 Vulkan backend | Added optional Vulkan headers/loader dependencies and `CELLFORGE_ENABLE_VULKAN`; enumerates physical devices, prefers a discrete GPU (or `CELLFORGE_VULKAN_DEVICE`), renders the captured triangle offscreen, and compares against the CPU reference with max channel delta 2 and at most 0.01% differing pixels. | Debug and Release builds; 3 focused Vulkan tests; full 1,471-test suite passed; `CELLFORGE_ENABLE_VULKAN=OFF` build compiled and Vulkan tests skipped |

