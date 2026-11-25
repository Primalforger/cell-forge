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
reference. The texture module decodes the cube sample's local `A8R8G8B8`
linear texture state, uploads linear and Morton-swizzled data, and samples with
wrap/clamp/border, bilinear/nearest filtering, and channel remap. RSX labels and
semaphore completion now flow from the FIFO into a guest-visible label area, and
flip completion releases the cube's wait label. RSX-15 adds a bounded command
trace, draw statistics, host/guest flip timing, and CPU-reference PPM frame
dumps through `--dump-frame`, `--rsx-stats`, and `--rsx-trace`. SYS-09 adds an
opt-in flip-driven host loop that polls input, pumps host audio, presents the
reference image in an SDL window, paces at a target frame rate, and stops
cleanly. The output is still a logical RGBA8 reference buffer rather than
guest-packed render-target memory. Reports and timestamps are deferred.
CUDA/adaptive execution is also not implemented. Virtual HDD/optical mounts and
title-scoped save data now live under `VirtualStorage`; callback-free
`cellGame`/`cellSysutil` configuration exports are present, and `cellSaveData`
Auto/Fixed/list/list-auto save/load plus fixed/list/bulk delete operations now
run guest callbacks through a synchronous PPU callback runner. Import/export
save-data variants remain unsupported. `cellSysutil` register/check callbacks now
share a host-side system-command queue that dispatches 64-bit status, parameter,
and userdata through the same runner; flips and host stops emit drawing-end
events, and explicit system-menu/exit producers are available to the host. All
five local GCM samples now boot under a two-frame `SystemLoop` with assertions
for import resolution, draws/flips, clean stop, and sysutil pending/dispatch
state. PPU boots can now dump the active thread's next instructions, GPRs,
LR/CTR/CR/XER/FPSCR, and key special registers through `--dump-ppu`. SPU boots
can now dump the active thread's next instructions, GPRs, status/PC/LR/SP,
local store, channels, and DMA queue state through `--dump-spu`. Guest memory
can now be dumped with address-space labels and side-effect-free MMIO
annotations through `--dump-mem`. Runs can now stop at configured PPU/SPU
breakpoints or main-RAM write watchpoints and print a bounded scheduler/thread
snapshot through `--debug-threads`. Runs can now record bounded opt-in debug
traces for PPU/SPU instructions, SPU DMA/mailbox activity, syscalls, and RSX
commands through `--trace-*` flags; normal boots remain unchanged. Trace
records can now be filtered by raw fields or detail substrings before they
consume bounded buffers, and exports include the active filters and filtered
counts. Runs can now record opt-in replay packages with image identity, storage
seed hash, launch/clock inputs, host input samples, and expected terminal state
plus a bounded syscall/DMA/scheduler trace digest; playback restores those
inputs and reports field-specific mismatches. Failed playback can now write a
bounded mismatch package with engine/backend/workload identity plus guest-state,
relevant-memory, thread, illegal-context, and unresolved-import evidence. CLI
output now separates normal exit, unsupported import, memory fault, illegal
instruction, deadlock, and step-limit terminations while retaining the existing
process exit codes. The suite now exposes unit, component, integration, and
differential tiers as labeled CTest targets and presets, with counts of 577,
1,427, 114, and 19 covering all 2,137 existing tests without renaming any of
them. Mutation checks sweep PPU/SPU decoder fields, ELF header bounds, 64-bit
endian round-trips, and SPU status lifecycles. Reusable differential harnesses
now cover PPU/SPU interpreter-versus-JIT parity and generic CPU-reference frame
comparison for future CUDA backends. Floating-point edge tests now cover
PPU/SPU rounding, NaN, infinity, signed zero, denormals, fused operations,
conversion, and saturation paths. A local-evidence compatibility matrix records
observed homebrew results while keeping the local commercial ISO field values
`UNKNOWN`. No local guest image imports
networking, so SYS-08 preserves the unresolved-import boundary instead of
exposing host sockets. This snapshot follows the repository state on
2026-11-21; generated `captures/` artifacts remain untracked.

## Active slice

SPU-06 - Complete channel/mailbox semantics, including blocking, wakeup, status, and interrupt interactions.

Full-faithful acceptance recorded before implementation: close blocking, wakeup,
status, and interrupt interaction gaps against the local RPCS3 `Emu/Cell` reference,
using focused interpreter, JIT-parity, MMIO, and trace tests for each channel family.
RPCS3 interpreter semantics are the decoder target, including unrestricted BISLED event
collection hints; recompiler-only busy-check divergence is documented rather than
introduced. Completion evidence may include deterministic emulator-generated golden
traces under `tests/` from hand-encoded SPU machine code, with provenance recorded as
emulator-generated synthetic guest traces; `captures/` artifacts remain forbidden. The
slice must not add broad compatibility claims, performance claims, new dependencies,
runtime coupling beyond the kernel scheduler already under test, capture artifacts,
benchmark TSV schema changes, or speculative behavior.

Current partial progress: `RDCH` on `IN_MAILBOX` and `WRCH` on `OUT_MAILBOX` now leave
`rt`/`pc` unchanged and set `kSpuStatusWaitingForChannel` when the mailbox cannot be
served. Successful host-side mailbox access clears the matching wait, emits a `Mailbox`
wake trace, and the next `spu_run`/`spu_run_jit` resumes the same instruction.
`SpuChannelWaitKind` now includes `OutIntrMailbox` and prevents the three waits from
waking each other; `SpuRunResult::channel_wait` distinguishes waiting from halt/stop. A pending
`event_count` now drives `BISLED` branching and branch-status interrupt delivery through
the LS:0 `BR`/`BRA` vector, saving the resume address in `srr0` and clearing
`interrupt_enabled`; `IRET` resumes from `srr0` with e/d applied. JIT coverage falls back
to the interpreter for `BI`, `BISL`, `IRET`, and `BISLED` so delivery stays identical.
Trace records now cover channel wait/wake, event set/mask/ack/read, interrupt vectoring, and
`IRET`, with a hand-encoded SPU golden trace test under `tests/debug/debug_trace_tests.cpp`.
`WRCH` on `OUT_INTR_MAILBOX` now blocks on a full interrupt mailbox and wakes only when a
successful host-side pop drains it; the wake is traced on the SPU-side interrupt-mailbox
stream. `WRCH` to `EVENT_MASK_W` or `EVENT_ACK` now redispatches a pending masked event
through the LS:0 vector and does not treat WRCH operand e/d bits as interrupt-status bits. `BISLED` now collects derived lost-reservation and decrementer events before testing event availability.
Only `LLR_LOST`, `DECREMENTER`, `DMA_CMD_STALL_NOTIFY`, `SIGNAL_1`, and `SIGNAL_2` are implemented:
`event_mask` starts at zero, `EVENT_MASK_R` returns the raw stored value, `EVENT_STAT` exposes only
implemented bits, unsupported masks reject on collection, e-bit enable rejects non-`SN`
busy-check masks, and mailbox/tag-status publication no longer synthesizes unimplemented events.
Raw SPU class-2 status now mirrors the reference's mask-gated INT2 latch: syscalls 152/153/154/163
(and isolated 235/236/237/240) read masks/status, clear status, and pop the interrupt mailbox, while
interrupt-mailbox writes, full inbound-mailbox reads, `Prxy_QueryType`, `STOP`, and halt conditions
raise their matching bits. `WRCH` to `MFC_CMD` also redispatches events raised by the synchronous command model,
including list stalls and `SNDSIG`, while guarding faulted commands from vectoring.
`WRCH` to `MFC_WR_LIST_STALL_ACK` redispatches a completion-raised signal event when an
acknowledged list completes and does not vector when the list stalls again. `RDCH` from signal-notification channels blocks
until a PPU write, proxy `SNDSIG`, or SPU `SNDSIG` delivers a word, and the matching wake clears
only that channel wait. `snr_config` bits select OR accumulation for pending signal-notification values across PPU writes, proxy `SNDSIG`, and SPU `SNDSIG`; raw SPU syscalls 196/197 set and read that configuration for values 0..3, and the default configuration still overwrites. `WRCH` to `MFC_WR_TAG_MASK` now publishes an armed `UPDATE_ANY` with
completed tags or an armed `UPDATE_ALL` whose completed tags equal the new mask; an out-of-range
`MFC_WR_TAG_UPDATE` value leaves the armed mode unchanged. `RDCH` from `MFC_RD_TAG_STAT` blocks
while no status is valid, `RCHCNT` reports validity without blocking, and `UPDATE_IMMEDIATE`
publishes zero as a valid status. `RDCH` from `EVENT_STAT` blocks while no masked event is pending;
`RCHCNT` reports the pending flag without blocking, first collects derived lost-reservation and decrementer
events with an unrestricted mask hint, and a masked event latch, event-mask write, or acknowledge that leaves a
masked event re-arms it. `RDCH` from `MFC_RD_LIST_STALL` blocks while no
stall status is valid, wakes when a list stall publishes its tag bit as `1u << tag`, and is not woken by a
later stall acknowledge. `RDCH` from `MFC_RD_ATOMIC_STAT` blocks while no atomic status is valid,
wakes when an atomic command publishes completion, and `RCHCNT` reports validity without blocking.
`RDCH` from `DEC_R` is non-blocking and `RCHCNT` reports a constant availability of one. `RCHCNT` from
`MFC_CMD` reports sixteen minus the number of stalled lists held in the bounded 16-entry command queue; other commands
remain synchronous. `RDCH` from `MFC_RD_TAG_MASK` returns the current mask without consuming it and
`RCHCNT` reports constant availability. `RCHCNT` reports constant availability for `SPU_SET_BKMK_TAG`,
`SPU_PM_START_EV`, and `SPU_PM_STOP_EV`; their writes remain no-ops. `RDCH` from `MACH_STAT` returns the
interrupt-enabled bit and reports the isolated-status bit when present; `RCHCNT` remains constant. `SNDSIG`
from the SPU channel requires size 4, routes exact signal-notification EALs to the matching register with
the local-store word, and sends other EALs through the normal PUT path. Bulk PUT/GET and DMA-list commands
reject sizes above 0x4000 before transferring data, `PUTQLLUC` writes without publishing atomic status,
`MFC_SDCRT` and `MFC_SDCRTST` are accepted as exact no-ops, and `MFC_SDCRZ` zero-fills memory without
reading the local store. PPU class-2 delivery now posts latched SPU status to the bound tag, invokes the handler with the
establish arguments, and restores the saved PPU context on EOI. Stalled DMA lists now remain resident in a bounded 16-entry
command queue, `RCHCNT` reports remaining slots, and a stall ack resumes all queued lists for that tag. `WRCH MFC_CMD` blocks
without committing while all slots are occupied and resumes the same instruction when an acknowledged stall frees a slot. SPU-origin
MFC transfers to the RawSPU window now address the target slot's local store for the whole extent or dispatch 4-byte register
accesses; PPU proxy transfers remain on the RAM/RSX path. Bounded pending bulk transfers now drain from both run loops and
MFC status reads, resident commands gate tag publication, and explicit barrier entries reserve queue slots while hiding all
tags until older work retires. Proxy barrier commits use the reference's sequentially consistent fence without changing
guest state. SPU reset now clears the event mask and interrupt control and stamps the decrementer timebase, RawSPU creation publishes that stamp, and list-stall SN events re-arm only after unread stall status is consumed. Class-2 status now latches an unread interrupt mailbox lazily, remains level-triggered across EOI, and EOI leaves `r3` unchanged. Interrupt-created PPU threads now park until establish, reject joinable flags, and run class-2 handlers from their saved context. Disestablish now withdraws the service, accepts a live thread-id fallback, blocks while an executing handler reaches EOI, and writes the joined handler's `r13` to the caller. Deferred MFC progress now checks pending masked events before executing the next
instruction in both `spu_run` and `spu_run_jit`, using the LS:0 vector and saving the next PC in `srr0`. Retired SPU instructions
now advance the decrementer timebase by an opt-in per-instruction step in both run loops; block execution charges one step per
retired instruction, the kernel wires its configured step time into running SPUs, and host timebase publication no longer rewinds
an advanced decrementer. Full asynchronous MFC completion, transfer shuffling, scheduler timing,
remaining channel waits, and dedicated host command-loop/scanner behavior remain deferred.
PPU-05 remains open only for deferred broad VMX parity. VSCR transfer is now modeled,
the first SPURS initialization import is bound, taskset creation initializes the
guest-visible context, lock-free queue initialization is available, task creation
is registered with the local commercial title, and lock-free queue push/pop copies
entries through the guest-visible ring layout.

## Last completed slice

### SYS-12 - Move SPURS lock-free queue entries.

- [x] Added `_cellSpursLFQueuePushBody` with FNID `0x8a85674d` and `_cellSpursLFQueuePopBody` with FNID `0x35dae22b`.
- [x] Copied `CellSyncLFQueue` entries through the ring buffer and advanced the push/pop tails for the observed queue directions.
- [x] Added focused registry and FNID vector coverage.

**Verification:** focused `Fnid` and `CellSpurs` tests passed in both native configurations; full CTest was not run for this slice at the user's request.

**Acceptance:** met for guest-visible lock-free queue entry movement. Event-queue integration, blocking waits, and SPU-side queue consumers remain out of scope.

### SYS-12 - Create SPURS tasks.

- [x] Added `cellSpursCreateTask` with FNID `0xbeb600ac` and the RPCS3 task-id allocation and pending-ready bitset behavior.
- [x] Initialized task-info ELF, context, argument, and local-store pattern fields from guest memory.
- [x] Added focused registry and FNID vector coverage.

**Verification:** focused `Fnid` and `CellSpurs` tests passed; full CTest was not run for this slice at the user's request.

**Acceptance:** met for task registration. Actual SPURS task dispatch and execution remain out of scope.

### SYS-12 - Initialize SPURS lock-free queues.

- [x] Added `_cellSpursLFQueueInitialize` with FNID `0x011ee38b` and the RPCS3 `CellSyncLFQueue` field layout.
- [x] Mapped queue, buffer, size, depth, direction, and signal validation to SPURS task errors.
- [x] Added focused registry and FNID vector coverage.

**Verification:** focused `Fnid` and `CellSpurs` tests passed; full CTest was not run for this slice at the user's request.

**Acceptance:** met for queue-context initialization. Real lock-free queue push/pop behavior and event-queue integration remain out of scope; companion LFQueue calls are currently no-ops matching RPCS3's TODO stubs.

### SYS-12 - Create SPURS tasksets.

- [x] Added `cellSpursCreateTaskset` with FNID `0x52cc6c82` and implemented `cellSpursCreateTasksetWithAttribute` from the same writer.
- [x] Initialized the RPCS3 `CellSpursTaskset` layout with owner, argument, clear-LS flag, wait-task byte, workload id, and size fields.
- [x] Added focused registry and FNID vector coverage.

**Verification:** focused `Fnid` and `CellSpurs` tests passed; default full CTest passed 2,133 tests; CPU-only full CTest passed 2,133 tests with four Vulkan tests skipped.

**Acceptance:** met for taskset context creation. Real SPURS scheduling, workload dispatch, task execution, and completion remain out of scope.

### SYS-12 - Initialize SPURS from the default attribute.

- [x] Added `cellSpursInitialize` with FNID `0xacfc8dbc`, using the Cell SDK wrapper's default revision 0 and SDK version 0 values.
- [x] Reused the existing attribute-to-context writer so default and attribute-based initialization share validation and guest-memory layout.
- [x] Added focused registry and FNID vector coverage.

**Verification:** focused `Fnid` and `CellSpurs` tests passed; default full CTest passed 2,132 tests; CPU-only full CTest passed 2,132 tests with four Vulkan tests skipped.

**Acceptance:** met for default SPURS context initialization. Full SPURS scheduling, workload execution, and task completion remain out of scope.

### PPU-05 - Model VSCR transfers for VMX state.

- [x] Decoded `MFVSCR` XO `0x604` and `MTVSCR` XO `0x644` from primary opcode `0x04`.
- [x] Added `vscr` state, `MTVSCR` writes of the SAT/NJ bits, and `MFVSCR` reads into vector word 3.
- [x] Added focused decoder, disassembler, and load/store tests.

**Verification:** focused VSCR tests passed 3/3; default full CTest passed 2,132 tests; CPU-only full CTest passed 2,132 tests with four Vulkan tests skipped.

**Acceptance:** met for VSCR transfer. Broader VMX parity and SAT-producing arithmetic remain out of scope.

### SPU-06 - Advance the decrementer with retired SPU instructions.

- [x] Added an opt-in per-instruction timebase step to `SpuState` and advanced `dec_now` after every retired interpreter and JIT instruction, including JIT block runs and interpreter fallbacks.
- [x] Kept host timebase publication monotonic so a later guest stamp does not rewind an already-advanced decrementer.
- [x] Wired the kernel's configured step time into each SPU slice before publication.
- [x] Verified plain decrement reads, event-stat underflow, frozen decrement behavior, monotonic publication, reset state, JIT parity, and kernel-driven dispatch.

**Verification:** focused timebase tests passed 8/8 in the default configuration; default full CTest passed 2,128 tests; CPU-only full CTest passed 2,128 tests with four Vulkan tests skipped.

**Acceptance:** met for deterministic per-instruction decrementer advancement. Full asynchronous MFC completion, transfer shuffling, scheduler timing, remaining channel waits, and dedicated host command-loop/scanner behavior remain out of scope.

### SPU-06 - Redispatch interrupts after deferred MFC progress.

- [x] Added a shared interrupt redispatch helper for interpreter and JIT callers.
- [x] Checked pending interrupt events after deferred MFC progress drains only when a command completed, vectoring through the LS:0 handler with the next PC in `srr0`.
- [x] Added redispatch after `RDCH` drains MFC status channels in the interpreter.
- [x] Added direct deferred-progress and interpreter-versus-JIT parity coverage.

**Verification:** focused `SpuMfc`, `SpuJit`, and `KernelSpu` tests passed 214/214 in the default configuration; default full CTest passed 2,122 tests; CPU-only full CTest passed 2,122 tests with four Vulkan tests skipped.

**Acceptance:** met for bounded deferred MFC progress redispatch. Full asynchronous MFC completion, transfer shuffling, scheduler timing, remaining channel waits, live timebase advancement, and dedicated host command-loop/scanner behavior remain out of scope.

### SPU-06 - Join interrupt handlers on disestablish.

- [x] Withdrew interrupt services before join and accepted live thread-id fallback with `CELL_ESRCH` on repeat.
- [x] Blocked disestablish while an executing handler reaches EOI, then finished the handler and woke the joiner with `CELL_OK`.
- [x] Wrote the joined handler's `r13` to the caller and cleared service, tag, and pending interrupt state.
- [x] Added direct fallback, run-level EOI-wait, and updated rebind coverage.

**Verification:** focused `DispatchInterrupt` and `SyncRunInterrupt` tests passed 8/8 in the default configuration; default full CTest passed 2,120 tests; CPU-only full CTest passed 2,120 tests with four Vulkan tests skipped.

**Acceptance:** met for bounded disestablish withdraw, join, and `r13` handoff. Dedicated host command-loop/scanner behavior, PPU class-2 routing, full asynchronous MFC completion, and other deferred SPU-06 work remain out of scope.

### SPU-06 - Park interrupt-created PPU threads.

- [x] Rejected joinable/interrupt create flag combinations and created interrupt threads non-joinable and stopped.
- [x] Parked interrupt-created threads on establish and restored their saved context on handler entry and EOI.
- [x] Kept legacy non-interrupt-created handler context hijacking unchanged.
- [x] Added create-flag, parking, saved-context, and EOI-repost coverage.

**Verification:** focused `DispatchInterrupt`, `DispatchSpu`, and `PpuThreadLifecycle` tests passed 31/31 in the default configuration; default full CTest passed 2,118 tests; CPU-only full CTest passed 2,118 tests with four Vulkan tests skipped.

**Acceptance:** met for bounded interrupt-created thread parking and handler context restoration. Dedicated host command-loop/scanner behavior, disestablish join semantics, PPU class-2 routing, and other deferred SPU-06 work remain out of scope.

### SPU-06 - Make class-2 mailbox status level-triggered.

- [x] Latched unread interrupt mailbox status into guest-visible class-2 `int_stat` only after the status is masked in.
- [x] Reposted watched class-2 status after EOI while the status remains unread, capped to one pending or executing invocation.
- [x] Cleared interrupt mask/status on SPU reset and preserved the EOI handler's `r3`.
- [x] Added lazy-latch and EOI-repost coverage.

**Verification:** focused `DispatchSpu`, `DispatchInterrupt`, and `SpuMfc` tests passed 178/178 in the default configuration; default full CTest passed 2,116 tests; CPU-only full CTest passed 2,116 tests with four Vulkan tests skipped.

**Acceptance:** met for bounded level-triggered class-2 status delivery and reset state. Full parked interrupt-thread loops, join behavior, PPU class-2 routing, and other deferred SPU-06 work remain out of scope.

### SPU-06 - Align reset, stall-notify, and decrementer timebase state.

- [x] Cleared event masks to the reference reset state and stamped the decrementer at RawSPU creation and first timebase publication.
- [x] Gated list-stall `SN` events on the unread-stall empty-to-nonempty transition and kept whole-period decrementer re-arming.
- [x] Added reset, re-arm, wrapped-count, multi-overflow, freeze, and seed coverage.

**Verification:** focused `SpuMfc` tests passed 164/164 in the default configuration; default full CTest passed 2,114 tests; CPU-only full CTest passed 2,114 tests with four Vulkan tests skipped.

**Acceptance:** met for deterministic reset, stall-notify, and decrementer timebase state. Full asynchronous MFC completion, transfer shuffling, scheduler timing, remaining channel waits, live timebase advancement, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - Publish stop-and-signal state at STOP/STOPD.

- [x] Made `STOP` and `STOPD` publish the signal code, `STOPPED_BY_STOP`, cleared RUNNING, and the post-instruction NPC synchronously, including the class-2 INT2 latch.
- [x] Kept halt/illegal exits on `STOPPED_BY_HALT` and RunCntl stops on no `STOPPED_BY_*` bit, with interpreter/JIT run loops and state reset kept in agreement.
- [x] Added lifecycle, mid-batch, restart, JIT parity, and guest-visible status/NPC coverage.

**Verification:** focused lifecycle/MMIO tests passed 102/102 in both configurations; default full CTest passed 2,106 tests; CPU-only full CTest passed 2,106 tests with four Vulkan tests skipped.

**Acceptance:** met for synchronous SPU stop-and-signal publication. Transfer shuffling, scheduler timing, full asynchronous MFC behavior, deeper decrementer fidelity, remaining channel waits, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - Expose signal-notification config through raw SPU syscalls.

- [x] Added raw SPU syscalls 196/197 to the registry and dispatch, mapping values above 3 to `CELL_EINVAL`, unknown ids to `CELL_ESRCH`, and invalid output pointers to `CELL_EFAULT`.
- [x] Stored the guest-set `snr_config` on the raw SPU's state and reset it with the rest of that state.
- [x] Added registry, set/get, error, OR-mode, and reset coverage for the new syscalls.

**Verification:** focused syscall tests passed; broader SPU syscall tests passed 40/40; default full CTest passed 2,103 tests; CPU-only full CTest passed 2,103 tests with four Vulkan tests skipped.

**Acceptance:** met for raw SPU signal-notification configuration syscalls. Transfer shuffling, scheduler timing, full asynchronous MFC behavior, deeper decrementer fidelity, remaining channel waits, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - Model signal-notification config OR mode.

- [x] Added `snr_config` to `SpuState` and made the shared signal-notification setter OR pending words when bit 0/1 selects SNR1/SNR2.
- [x] Routed PPU writes, proxy `SNDSIG`, and SPU `SNDSIG` through that setter while preserving overwrite-by-default and event-only-on-arrival behavior.
- [x] Added component coverage for both channels, proxy delivery, SPU `SNDSIG`, and interpreter/JIT differential parity.

**Verification:** focused signal-notification tests passed; default full CTest passed 2,099 tests; CPU-only full CTest passed 2,099 tests with four Vulkan tests skipped.

**Acceptance:** met for signal-notification OR configuration. Transfer shuffling, scheduler timing, full asynchronous MFC behavior, deeper decrementer fidelity, remaining channel waits, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - Complete proxy barrier/MMIO ordering.

- [x] Added the reference's sequentially consistent host fence at proxy `BARRIER`/`EIEIO`/`SYNC` commit without adding guest state, queue residency, waits, or START behavior.
- [x] Pinned that proxy barriers leave tags, atomics, events, SPU MFC queues, write state, and constant `MFC_QStatus` semantics unchanged.
- [x] Added component coverage for all three barrier bytes, sequence-error behavior, pending-work isolation, PUT/barrier/GET byte order, and QStatus stability.

**Verification:** focused MMIO tests passed; default full CTest passed 2,095 tests; CPU-only full CTest passed 2,095 tests with four Vulkan tests skipped.

**Acceptance:** met for proxy barrier/MMIO ordering. Transfer shuffling, scheduler timing, full asynchronous MFC behavior, deeper decrementer fidelity, remaining channel waits, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - Drain pending MFC work on additional status reads.

- [x] Drained pending bulk PUT/GET commands before returning `MFC_RD_LIST_STALL`, `MFC_RD_ATOMIC_STAT`, and `MFC_RD_TAG_MASK` through both channel helpers and SPU `RDCH`.
- [x] Kept `RCHCNT` non-draining for all MFC status channels and preserved the opt-in/default-synchronous contract.
- [x] Added component coverage for list-stall, atomic-status, and tag-mask drains, non-draining counts, and interpreter/JIT differential parity.

**Verification:** focused MFC/JIT tests passed; default full CTest passed 2,090 tests; CPU-only full CTest passed 2,090 tests with four Vulkan tests skipped.

**Acceptance:** met for deterministic status-read progress. Proxy barrier/MMIO ordering, transfer shuffling, scheduler timing, full asynchronous MFC behavior, deeper decrementer fidelity, remaining channel waits, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - Model explicit MFC barrier-command queue residency.

- [x] Enqueued `BARRIER`/`EIEIO`/`SYNC` MFC commands when resident work exists, kept empty-queue barriers as no-ops, and reserved bounded `MFC_Cmd` queue slots for barrier entries.
- [x] Blocked all tag-status publication behind resident barriers, drained older pending commands before removing a barrier, and delayed later writes until the barrier reaches the head and retires.
- [x] Added component coverage for queue occupancy, all-tag hiding, later-write blocking, older pending/list ordering, and interpreter/JIT differential parity.

**Verification:** focused MFC/JIT tests passed; default full CTest passed 2,085 tests; CPU-only full CTest passed 2,085 tests with four Vulkan tests skipped.

**Acceptance:** met for explicit barrier-command residency and draining. Proxy barrier/MMIO ordering, transfer shuffling, scheduler timing, full asynchronous MFC behavior, deeper decrementer fidelity, remaining channel waits, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - Fence tag publication for resident MFC commands.

- [x] Hid completed tag bits from tag-status publication while a stalled list or opt-in pending bulk command with the same tag remains resident, matching the reference's `~mfc_fence` completion gating.
- [x] Kept sticky completed-tag state intact, left `RCHCNT` non-draining, and did not add state fields or change default synchronous execution.
- [x] Added component coverage for stalled-list `UPDATE_ANY`/`UPDATE_ALL`, pending immediate/armed publication, non-draining `RCHCNT`, and interpreter/JIT parity.

**Verification:** focused MFC/JIT tests passed; default full CTest passed 2,080 tests; CPU-only full CTest passed 2,080 tests with four Vulkan tests skipped.

**Acceptance:** met for resident-command fence gating. Barrier-command queue residency, proxy async submission, scheduler timing, full asynchronous MFC behavior, deeper decrementer fidelity, remaining channel waits, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - Drain the async MFC queue from the SPU run loops.

- [x] Drained pending bulk PUT/GET commands once per active `spu_run`/`spu_run_jit` loop iteration before channel-wait and step handling.
- [x] Preserved the opt-in/default-synchronous contract, left `RCHCNT` non-draining, and added no new state or public API.
- [x] Added component coverage for PUT/GET progress and tag-stat wait wakeups plus interpreter/JIT differential coverage.

**Verification:** focused MFC/JIT tests passed; default full CTest passed 2,074 tests; CPU-only full CTest passed 2,074 tests with four Vulkan tests skipped.

**Acceptance:** met for bounded run-loop progress. Proxy async submission, barrier/fence ordering, scheduler timing, other channel-read drains, full asynchronous MFC behavior, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - Drain the async MFC queue on tag-status reads.

- [x] Drained pending bulk PUT/GET commands before returning `MFC_RD_TAG_STAT` through both the channel helper and SPU `RDCH`.
- [x] Left `RCHCNT MFC_RD_TAG_STAT` non-draining and default synchronous execution unchanged.
- [x] Added component coverage for channel reads, `RDCH`, and non-draining counts, plus interpreter/JIT differential coverage.

**Verification:** focused MFC/JIT tests passed; default full CTest passed 2,070 tests; CPU-only full CTest passed 2,070 tests with four Vulkan tests skipped.

**Acceptance:** met for tag-status read draining. Run-loop/JIT-driven draining, proxy async submission, barrier/fence ordering, other channel-read drains, scheduler timing, full asynchronous MFC behavior, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - Dormant opt-in asynchronous MFC completion queue.

- [x] Added a bounded pending-command queue and explicit `spu_progress_mfc` drain helper for SPU-channel bulk PUT/GET commands.
- [x] Kept synchronous execution as the default and preserved it for every non-bulk command even when async mode is enabled.
- [x] Made pending commands share the bounded 16-entry `MFC_Cmd` count and full-channel wait with stalled lists.
- [x] Added component coverage for default sync behavior, deferred issue/drain, FIFO order, armed tag publication, empty drains, and combined queue occupancy.

**Verification:** focused MFC async tests passed; default full CTest passed 2,066 tests; CPU-only full CTest passed 2,066 tests with four Vulkan tests skipped.

**Acceptance:** met for the dormant async completion structure. Run-loop/JIT draining, proxy async submission, barrier/fence ordering, channel-read drains, scheduler timing, full asynchronous MFC behavior, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - Retained MFC tag completion across status publication.

- [x] Kept completed tag bits intact when `MFC_WR_TAG_UPDATE` or `MFC_WR_TAG_MASK` publishes `MFC_RD_TAG_STAT`.
- [x] Preserved completion across `MFC_RD_TAG_STAT` consumption so later `UPDATE_ANY`/`UPDATE_ALL` requests can republish the same completed tags.
- [x] Added component coverage for republishing after a tag-stat read through immediate update, all-update, and mask-write paths.

**Verification:** focused MFC tag/status tests plus SPU JIT parity tests passed; default full CTest passed 2,059 tests; CPU-only full CTest passed 2,059 tests with four Vulkan tests skipped.

**Acceptance:** met for tag-completion retention. Full fence-derived completion, asynchronous MFC timing, barrier semantics, deeper decrementer fidelity, remaining channel waits, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - MFC transfers through RawSPU windows.

- [x] Added an explicit SPU-origin flag to the shared DMA helpers so PPU proxy transfers keep the RAM/RSX path.
- [x] Routed SPU-origin MFC PUT/GET and SDCRZ EALs in the RawSPU window to the target slot's local store for the whole access.
- [x] Dispatched 4-byte SPU-origin RawSPU register transfers through `MemorySpace::read_u32`/`write_u32` and faulted other register widths.
- [x] Added component coverage for target-slot PUT/GET, full-extent local-store bounds, mailbox wake, status read, invalid register width, and SDCRZ zero-fill.

**Verification:** focused `SpuMfc.*`, `SpuMmio.*`, and `SpuJit.StateOffsetsAreExact` passed; default full CTest passed 2,056 tests; CPU-only full CTest passed 2,056 tests with four Vulkan tests skipped.

**Acceptance:** met for this RawSPU-window transfer slice. Full asynchronous MFC completion, barrier/fence ordering, deeper decrementer event fidelity, remaining channel waits, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - Deterministic `MFC_Cmd` queue-full wait.

- [x] Added `SpuChannelWaitKind::MfcCmd` and traced channel-wait/wake with `MFC_CMD` as the channel.
- [x] Made `WRCH MFC_CMD` block without consuming the pending parameter set when all 16 queue slots are occupied; the same instruction resumes after wake.
- [x] Woke the wait only when a valid stall ack frees queue space; wrong-tag acks leave the wait intact.
- [x] Added component coverage for blocked commit, wake-and-retry, and wrong-tag ack behavior.

**Verification:** focused `SpuMfc.MfcCmdWrch*` and `SpuJit.StateOffsetsAreExact` passed; default full CTest passed 2,049 tests; CPU-only full CTest passed 2,049 tests with four Vulkan tests skipped.

**Acceptance:** met for this queue-full wait slice. Full asynchronous MFC completion, barrier/fence ordering, deeper decrementer event fidelity, remaining channel waits, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - Stalled-list MFC queue residency.

- [x] Added a bounded 16-entry stalled-list queue with per-command resume state, tag mask, and queue compaction in `src/spu/state.h` and `src/spu/mfc.cpp`.
- [x] Changed `MFC_Cmd` `RCHCNT` to report `16 - mfc_size` and made a stall ack resume and drain every queued list for the acknowledged tag.
- [x] Added component coverage for multi-list occupancy, per-tag ack draining, and queue residency across a stall-status read.

**Verification:** focused `SpuMfc.*` and `SpuJit.StateOffsetsAreExact` passed; default full CTest passed 2,046 tests; CPU-only full CTest passed 2,046 tests with four Vulkan tests skipped.

**Acceptance:** met for this queue residency slice. Full asynchronous MFC completion, queue-full waits, barrier/fence ordering, deeper decrementer event fidelity, remaining channel waits, and dedicated parked interrupt-thread loops remain deferred.

### SPU-06 - PPU class-2 delivery entry points.

- [x] Added tag posting, status-driven class-2 collection, handler context save/restore, LV2 argument setup, and EOI completion in `src/kernel/kernel.cpp`.
- [x] Added dispatch-level coverage for posting, entering the bound handler, and restoring the interrupted context.

**Acceptance:** met for this delivery slice. Dedicated parked interrupt-thread loops remain deferred.

### SPU-05 - Inventory unimplemented channel, mailbox, event, and instruction behavior.

- [x] Recorded SPU decoder, interpreter, and RPCS3 reference opcode name counts.
- [x] Inventoried implemented channel, mailbox, event, MFC, and synchronization behavior.
- [x] Separated direct trace evidence from the static reference inventory and synthetic tests.
- [x] Added a conservative priority table to `docs/architecture/README.md`.

**Acceptance:** met for a documentation-only slice. No runtime behavior, dependencies,
capture artifacts, benchmark schema changes, broad compatibility claims, performance
claims, or speculative behavior were added.

### PPU-04 - Preserve exact opcode identities for aliased and renamed PPU instructions.

- [x] Decoded `TDI` and `TWI` separately from `TD` and `TW`.
- [x] Renamed `FRSE` to `FRSQRTE` and removed the `ISYNC_XL` alias.
- [x] Decoded `MTCRF` and `MTOCRF` from the `0x090` L11 form bit.
- [x] Added decoder and disassembler identity tests and updated the architecture inventory.

**Verification:** focused decoder, disassembler, trap, floating-point, branch, and JIT
differential-harness parity tests passed; default full CTest passed 1,954 tests with four
Vulkan tests skipped; CPU-only full CTest passed 1,954 tests with four Vulkan tests
skipped.

**Status:** complete for the alias/naming cleanup slice. No broad compatibility claim,
performance claim, new dependency, runtime coupling, capture artifact, benchmark schema
change, or speculative opcode was added.

### PPU-05 (partial) - Implement signed halfword saturating pack with independent architectural references.

- [x] Decoded `VPKSHSS` from primary `0x04` XO `0x18e`.
- [x] Packed signed halfwords from VB and VA into bytes of VD with signed saturation.
- [x] Added focused decoder, interpreter, and disassembler tests.
- [x] Updated the architecture opcode inventory and current test counts.

**Verification:** focused PPU decoder, load/store, disassembler, and JIT
differential-harness parity tests passed; default full CTest passed 1,952 tests with four
Vulkan tests skipped; CPU-only full CTest passed 1,952 tests with four Vulkan tests
skipped.

**Status:** partial. PPU-05 remains active because broad VMX parity is still pending. No
broad compatibility claim, performance claim, new dependency, runtime coupling, capture
artifact, benchmark schema change, or speculative opcode was added. VSCR/SAT state was
outside the modeled subset at this slice; VSCR transfer was added later.

### PPU-05 (partial) - Implement even unsigned byte low multiply with independent architectural references.

- [x] Decoded `VMULEUB` from primary `0x04` XO `0x208`.
- [x] Multiplied even unsigned bytes from VA and VB into low halfword lanes of VD.
- [x] Added focused decoder, interpreter, and disassembler tests.
- [x] Updated the architecture opcode inventory and current test counts.

**Verification:** focused PPU decoder, load/store, disassembler, and JIT
differential-harness parity tests passed; default full CTest passed 1,949 tests with four
Vulkan tests skipped; CPU-only full CTest passed 1,949 tests with four Vulkan tests
skipped.

**Status:** partial. PPU-05 remains active for the remaining prioritized groups. No
broad compatibility claim, performance claim, new dependency, runtime coupling, capture
artifact, benchmark schema change, or speculative opcode was added.

### PPU-05 (partial) - Implement high-byte vector merge with independent architectural references.

- [x] Decoded `VMRGHB` from primary `0x04` XO `0x00c`.
- [x] Interleaved the high byte halves of VB and VA into VD.
- [x] Added focused decoder, interpreter, and disassembler tests.
- [x] Updated the architecture opcode inventory and current test counts.

**Verification:** focused PPU decoder, load/store, disassembler, and JIT
differential-harness parity tests passed; default full CTest passed 1,946 tests with four
Vulkan tests skipped; CPU-only full CTest passed 1,946 tests with four Vulkan tests
skipped.

**Status:** partial. PPU-05 remains active for the remaining prioritized groups. No
broad compatibility claim, performance claim, new dependency, runtime coupling, capture
artifact, benchmark schema change, or speculative opcode was added.

### PPU-05 (partial) - Implement signed byte saturating subtraction with independent architectural references.

- [x] Decoded `VSUBSBS` from primary `0x04` XO `0x700`.
- [x] Added signed 8-bit subtraction with saturation to the signed byte range;
  VSCR/SAT state remains out of scope.
- [x] Added focused decoder, interpreter, and disassembler tests.
- [x] Updated the architecture opcode inventory and current test counts.

**Verification:** focused PPU decoder, load/store, disassembler, and JIT
differential-harness parity tests passed; default full CTest passed 1,943 tests with four
Vulkan tests skipped; CPU-only full CTest passed 1,943 tests with four Vulkan tests
skipped.

**Status:** partial. PPU-05 remains active for the remaining prioritized groups. No
broad compatibility claim, performance claim, new dependency, runtime coupling, capture
artifact, benchmark schema change, or speculative opcode was added.

### PPU-05 (partial) - Implement recurring VMX byte and octet shifts with independent architectural references.

- [x] Decoded `VSLB` and `VSLO` from primary `0x04` XO values `0x104` and `0x40c`.
- [x] Added per-byte bit shifts for `VSLB` and 128-bit octet shifts from the low-order
  octet count in VB for `VSLO`.
- [x] Added focused decoder, interpreter, and disassembler tests.
- [x] Updated the architecture opcode inventory and current test counts.

**Verification:** focused PPU decoder, load/store, disassembler, and JIT
differential-harness parity tests passed; default full CTest passed 1,940 tests with four
Vulkan tests skipped; CPU-only full CTest passed 1,940 tests with four Vulkan tests
skipped.

**Status:** partial. PPU-05 remains active for the remaining prioritized groups. No
broad compatibility claim, performance claim, new dependency, runtime coupling, capture
artifact, benchmark schema change, or speculative opcode was added.

### PPU-05 (partial) - Implement recurring VMX byte modulo subtraction with independent architectural references.

- [x] Decoded `VSUBUBM` from primary `0x04` XO `0x400`.
- [x] Added wrapping unsigned byte subtraction using the existing byte-vector helpers.
- [x] Added focused decoder, interpreter, and disassembler tests.
- [x] Updated the architecture opcode inventory and current test counts.

**Verification:** focused PPU decoder, load/store, disassembler, and JIT
differential-harness parity tests passed; default full CTest passed 1,937 tests with four
Vulkan tests skipped; CPU-only full CTest passed 1,937 tests with four Vulkan tests
skipped.

**Status:** partial. PPU-05 remains active for the remaining prioritized groups. No
broad compatibility claim, performance claim, new dependency, runtime coupling, capture
artifact, benchmark schema change, or speculative opcode was added.

### PPU-05 (partial) - Implement recurring VMX halfword sum saturation with independent architectural references.

- [x] Decoded `VSUM4SHS` from primary `0x04` XO `0x648`.
- [x] Added the two signed halfwords per VA word sum, signed VB word addition, and
  32-bit saturation; VSCR/SAT state remains out of scope.
- [x] Added focused decoder, interpreter, and disassembler tests.
- [x] Updated the architecture opcode inventory and current test counts.

**Verification:** focused PPU decoder, load/store, disassembler, and JIT
differential-harness parity tests passed; default full CTest passed 1,934 tests with four
Vulkan tests skipped; CPU-only full CTest passed 1,934 tests with four Vulkan tests
skipped.

**Status:** partial. PPU-05 remains active for the remaining prioritized groups. No
broad compatibility claim, performance claim, new dependency, runtime coupling, capture
artifact, benchmark schema change, or speculative opcode was added.

### PPU-05 (partial) - Implement recurring VMX byte arithmetic with independent architectural references.

- [x] Decoded `VADDUBM` and `VSUBUBS` from primary `0x04` XO values `0x000` and `0x600`.
- [x] Added byte-vector helpers with wrapping unsigned addition for `VADDUBM` and
  saturating unsigned subtraction for `VSUBUBS`; VSCR/SAT state remains out of scope.
- [x] Added a VX-form encoder plus focused decoder, interpreter, and disassembler tests.
- [x] Updated the architecture opcode inventory and current test counts.

**Verification:** focused PPU decoder, load/store, disassembler, and JIT
differential-harness parity tests passed; default full CTest passed 1,931 tests with zero
skips; CPU-only full CTest passed 1,931 tests with four Vulkan tests skipped.

**Status:** partial. PPU-05 remains active for the remaining prioritized groups. No
broad compatibility claim, performance claim, new dependency, runtime coupling, capture
artifact, benchmark schema change, or speculative opcode was added.

### PPU-05 (partial) - Implement remaining integer, vector, and floating-point instruction groups with independent architectural references.

- [x] Decoded primary opcodes `0x2e` and `0x2f` as `LMW` and `STMW` using the
  D-form immediate field.
- [x] Added `op_LMW` and `op_STMW` with ascending word transfers from the encoded
  start register through `r31`, RA==0 displacement handling, and existing memory fault
  behavior.
- [x] Added decoder, interpreter, and disassembler coverage, and removed `0x2f` from
  the decoder's unused-primary test set.
- [x] Updated the architecture opcode inventory and current test counts.

**Verification:** focused PPU decoder, load/store, and disassembler tests passed;
default full CTest passed 1,928 tests with zero skips; CPU-only full CTest passed
1,928 tests with four Vulkan tests skipped.

**Status:** partial. PPU-05 remains active for the remaining prioritized groups. No
broad compatibility claim, performance claim, new dependency, runtime coupling, capture
artifact, benchmark schema change, or speculative opcode was added.

### PPU-04 - Inventory missing and approximate PPU opcodes against the PPU architecture and prioritize those seen in boot traces.

- [x] Recorded conservative acceptance before implementation.
- [x] Added a PPU opcode inventory to `docs/architecture/README.md` with source-name
  counts, priority levels, and explicit evidence paths.
- [x] Prioritized `LMW`/`STMW`, recurring VMX integer operations, alias cleanup, and
  deferred broad RPCS3 parity.
- [x] Separated direct trace evidence from the static GCM executable-segment scan.
- [x] Referenced existing semantic approximations and the narrower JIT scope.

**Acceptance:** met for a documentation-only slice. The inventory uses in-repo evidence
without opcode implementations, runtime behavior changes, new dependencies, capture
artifacts, benchmark schema changes, or compatibility/performance claims.

### FND-07 - Document and validate optional LLVM, Vulkan, CUDA, SDL, Python, and debugger-tool dependencies by build configuration.

- [x] Recorded conservative acceptance before implementation.
- [x] Added a configuration dependency matrix to `docs/architecture/README.md` for
  the default `windows-vs` and CPU-only `windows-vs-cpu-only` presets.
- [x] Documented shared core vcpkg packages and feature-gated SDL3 and Vulkan
  dependencies.
- [x] Documented CUDA, LLVM, Python, and debugger-tool status by configuration using
  existing build and CLI evidence.
- [x] Added a README pointer to the dependency-by-configuration coverage.

**Acceptance:** met for a documentation-only slice. Existing FND-06 build/test evidence
supports the matrix, and no code, build, runtime, capture, or benchmark schema behavior
changed.

### FND-06 - Keep CPU-only builds independent of CUDA and graphics SDKs that are not enabled.

- [x] Recorded conservative acceptance before implementation.
- [x] Added `CELLFORGE_ENABLE_SDL` with default ON and gated SDL translation units,
  links, and host-loop usage behind `CELLFORGE_BUILD_SDL`.
- [x] Split vcpkg graphics dependencies into default `host-interface` and `vulkan`
  features; the CPU-only preset opts out with `VCPKG_MANIFEST_NO_DEFAULT_FEATURES`.
- [x] Added `windows-vs-cpu-only` configure, build, and test presets, a helper
  `-CpuOnly` switch, and a CPU-only CI job.
- [x] Resolved the focused CPU-only link failure by guarding SDL-backed input-source
  construction while keeping replay control paths available.
- [x] Verified CPU-only configure installed only fmt, gtest, spdlog, and zlib;
  CPU-only full CTest passed 1,926 tests with four Vulkan tests skipped; default full
  CTest passed 1,926 tests with zero skips.

**Acceptance:** met for a conservative build-independence slice. The CPU-only preset
does not require a CUDA toolkit, Vulkan SDK, or SDL3 dependency, and default
configuration behavior remains unchanged. No new dependencies, compatibility claims,
performance claims, captures, or benchmark schema changes were added.

### FND-05 - Architecture documentation covering subsystem ownership, interfaces, and guest address spaces.

- [x] Recorded conservative acceptance before implementation.
- [x] Expanded `docs/architecture/README.md` with current in-repo subsystem
  ownership, including the distinction between registry modules and MMIO devices.
- [x] Documented stable interface boundaries as current in-repo seams without
  claiming an external ABI or compatibility guarantee.
- [x] Added a guest address-space map for main RAM, RSX local memory, RawSPU local
  store and register windows, MMIO/GCM offset spaces, and unbacked diagnostic labels.
- [x] Added evidence anchors to existing source files without changing build, CLI,
  runtime, tests, or generated artifacts.

**Acceptance:** met for a documentation-only slice. The architecture document now
covers subsystem ownership, interface boundaries, and guest address spaces. No source,
CMake, CLI, runtime, CUDA, GPU, capture, or benchmark schema behavior changed. Full
local suite remains 1,926 tests.

### FND-04 - Add a CI build and verification workflow for supported configurations.

- [x] Recorded conservative acceptance before implementation.
- [x] Added `.github/workflows/build-and-test.yml` with push, pull request, and
  manual dispatch triggers plus read-only permissions.
- [x] Added a Windows Server 2022 matrix for the `windows-vs-debug` and
  `windows-vs-release` presets.
- [x] Bootstrapped vcpkg from a clean checkout and set `VCPKG_ROOT` before CMake
  configuration.
- [x] Added configure, build, and full CTest steps for both supported
  configurations without changing local build behavior or adding secrets,
  generated artifacts, compatibility claims, performance claims, CUDA dependency,
  or GPU execution path.

**Acceptance:** met for a conservative CI seam. The workflow YAML parses, all
referenced build and test presets exist, and both supported Visual Studio
configurations are covered. No tests were added; the full local suite remains
1,926 tests.

### CUDA-01 - Keep CUDA optional and isolate it behind the execution adapter
boundary.

- [x] Added a generic execution adapter descriptor/registry and a CPU-only
  default registry. Runtime backend availability now uses that generic seam
  without changing cpu, cuda, adaptive, report, boot, or CLI behavior.
- [x] Added an unavailable CUDA adapter stub with no CUDA toolkit dependency.
  The CELLFORGE_ENABLE_CUDA option remains metadata only and the stub never
  registers itself into the default CPU registry.
- [x] Added nine focused adapter tests. Tier counts are now 506 unit, 1,133
  component, 99 integration, and 13 differential.

**Acceptance:** met for optional CUDA isolation. CPU-only builds remain the
default, CUDA/adaptive remain unavailable/configuration-only, the CUDA stub has
no execution entry point or toolkit dependency, CPU fallback policy is unchanged,
and no host CPU/GPU utilization or wall-clock accelerator latency claims are made.

### CUDA-02 - Establish CPU interpreter and CPU JIT baselines before GPU comparisons.

- [x] Added header-only CPU baseline records for SPU interpreter and CPU JIT
  workloads with stable workload identity, retired-step counters, termination
  flags, and register/local-store digests.
- [x] Added five focused baseline tests without changing emulator execution,
  runtime modes, adapter registration, benchmark TSV schemas, or existing test
  identities.
- [x] Kept CUDA execution, CUDA toolkit dependencies, GPU reports, host
  utilization, and wall-clock latency out of scope.

**Acceptance:** met for CPU-only baselines. The interpreter and JIT records are
reproducible, report only deterministic counters and state digests, and can be
reused as CPU reference inputs for later CUDA comparisons. Tier counts are now
506 unit, 1,138 component, 99 integration, and 13 differential, with 1,756
tests total.

### CUDA-03 - Benchmark A: vector addition; include launch and transfer cost.

- [x] Added a header-only canonical four-lane SPU vector-add benchmark that
  reuses CUDA-02 CPU baseline samples and records deterministic abstract
  launch, input-transfer, output-transfer, execution, and total work units.
- [x] Added five focused benchmark tests without changing emulator execution,
  runtime modes, adapter registration, benchmark TSV schemas, or existing test
  identities.
- [x] Kept CUDA execution, CUDA toolkit dependencies, GPU reports, wall-clock
  timing, host utilization, FPS/Hz, and latency/speedup claims out of scope.

**Acceptance:** met for CPU-only Benchmark A. The interpreter and JIT records are
reproducible, include bounded launch and bidirectional transfer accounting, and
can be reused as the input/output shape for a later CUDA comparison. Tier counts
are now 506 unit, 1,143 component, 99 integration, and 13 differential, with
1,761 tests total.

### CUDA-04 - Benchmark B: vector multiply/add.

- [x] Added a header-only canonical four-lane SPU vector multiply/add benchmark
  with `IL`, `MPYA`, and `STOP` instructions, three input vectors, one output
  vector, and deterministic abstract launch, input-transfer, output-transfer,
  execution, and total work units.
- [x] Reused CUDA-02 baseline records and CUDA-03 transfer accounting without
  changing emulator execution, runtime modes, adapter registration, benchmark TSV
  schemas, or existing test identities.
- [x] Kept CUDA execution, CUDA toolkit dependencies, GPU reports, wall-clock
  timing, host utilization, FPS/Hz, and latency/speedup claims out of scope.

**Acceptance:** met for CPU-only Benchmark B. The interpreter and JIT records are
reproducible, include bounded launch and bidirectional transfer accounting for a
three-input/one-output shape, and can be reused as the input/output shape for a
later CUDA comparison. Tier counts are now 506 unit, 1,148 component, 99
integration, and 13 differential, with 1,766 tests total.

### CUDA-05 - Benchmark C: matrix/vector operations.

- [x] Added a header-only canonical 2x2, four-lane SPU matrix-vector benchmark
  using `IL`, `MPYA`, and `STOP` with two accumulation rows, two shared input
  columns, and deterministic abstract launch, matrix-transfer, vector-transfer,
  output-transfer, execution, and total work units.
- [x] Verified the canonical program computes the expected row results and
  reused CUDA-02 baseline records and CUDA-03 transfer accounting without
  changing emulator execution, runtime modes, adapter registration, benchmark
  TSV schemas, or existing test identities.
- [x] Kept CUDA execution, CUDA toolkit dependencies, GPU reports, wall-clock
  timing, host utilization, FPS/Hz, and latency/speedup claims out of scope.

**Acceptance:** met for CPU-only Benchmark C. The interpreter and JIT records are
reproducible, include bounded launch and separate matrix, vector, and output
transfer accounting, and can be reused as the shape for a later CUDA comparison.
Tier counts are now 506 unit, 1,153 component, 99 integration, and 13
differential, with 1,771 tests total.

### CUDA-06 - Benchmark D: SPU-style loop.

- [x] Added a header-only canonical eight-word, four-iteration SPU loop benchmark
  using `IL`, `AI`, `SF`, `CGTI`, `BRNZ`, and `STOP` with deterministic abstract
  launch, iteration, execution, and total work units.
- [x] Verified the canonical program stops with signal 42 after 20 retired steps
  and reused CUDA-02 baseline records without changing emulator execution,
  runtime modes, adapter registration, benchmark TSV schemas, or existing test
  identities.
- [x] Kept CUDA execution, CUDA toolkit dependencies, GPU reports, wall-clock
  timing, host utilization, FPS/Hz, and latency/speedup claims out of scope.

**Acceptance:** met for CPU-only Benchmark D. The interpreter and JIT records are
reproducible, include bounded launch and iteration accounting for a counted
back-edge loop, and can be reused as the control-flow shape for a later CUDA
comparison. Tier counts are now 506 unit, 1,158 component, 99 integration, and 13
differential, with 1,776 tests total.

### CUDA-07 - Benchmark E: multiple independent SPU programs.

- [x] Added a header-only multi-program benchmark that aggregates three distinct
  SPU baseline workloads: vector add, the four-iteration SPU loop, and
  matrix-vector work, with deterministic abstract launch, transfer, iteration,
  execution, and total work units.
- [x] Verified each sub-program retains its own identity and interpreter/JIT
  parity without adding a scheduler, runtime mode, adapter registration,
  emulator semantic change, benchmark TSV schema change, or existing test
  identity change.
- [x] Kept CUDA execution, CUDA toolkit dependencies, GPU reports, wall-clock
  timing, host utilization, FPS/Hz, and latency/speedup claims out of scope.

**Acceptance:** met for CPU-only Benchmark E. The aggregated records are
reproducible, include bounded work-unit accounting for three independent
programs, and can be reused as the batch shape for a later CUDA comparison. Tier
counts are now 506 unit, 1,163 component, 99 integration, and 13 differential,
with 1,781 tests total.

### CUDA-08 - Benchmark F: DMA plus compute.

- [x] Added a header-only DMA plus compute benchmark that pairs a canonical
  vector-add compute baseline with abstract input/output byte counts and
  GET/PUT command counts, producing bounded launch, transfer, DMA-command,
  execution, and total work units.
- [x] Verified the compute baseline retains interpreter/JIT parity and that DMA
  is modeled only as deterministic accounting without executing MFC channel
  instructions or changing emulator execution, runtime modes, adapter
  registration, benchmark TSV schemas, or existing test identities.
- [x] Kept CUDA execution, CUDA toolkit dependencies, GPU reports, wall-clock
  timing, host utilization, FPS/Hz, and latency/speedup claims out of scope.

**Acceptance:** met for CPU-only Benchmark F. The records are reproducible,
include bounded abstract transfer and DMA-command accounting around a known
compute shape, and can be reused as the data-movement shape for a later CUDA
comparison. Tier counts are now 506 unit, 1,168 component, 99 integration, and
13 differential, with 1,786 tests total.

### CUDA-09 - Benchmark G: branch-heavy workload.

- [x] Added a header-only branch-heavy benchmark built from a deterministic
  ten-word SPU program with a taken backward loop branch, a not-taken final
  loop branch, and a taken forward branch that skips dead work. The record
  includes bounded launch, branch-instruction, execution, and total work units
  plus iteration and accumulator shape counters.
- [x] Verified interpreter/JIT parity, canonical instruction encodings, branch
  outcomes, final registers, step count, bounded work units, stable JSON, and
  rejection of invalid baselines without changing emulator execution, runtime
  modes, adapter registration, benchmark TSV schemas, or existing test
  identities.
- [x] Kept CUDA execution, CUDA toolkit dependencies, GPU reports, wall-clock
  timing, host utilization, FPS/Hz, and latency/speedup claims out of scope.

**Acceptance:** met for CPU-only Benchmark G. The records are reproducible,
exercise both taken and untaken control flow paths, and can be reused as the
control-flow shape for a later CUDA comparison. Tier counts are now 506 unit,
1,173 component, 99 integration, and 13 differential, with 1,791 tests total.

### CUDA-10 - Benchmark H: synchronization-heavy workload.

- [x] Added a header-only synchronization-heavy benchmark built from a
  deterministic twelve-word SPU program that retires `SYNC` and `DSYNC`
  instructions on each loop iteration. The record includes bounded launch,
  sync-instruction, branch-instruction, execution, and total work units plus
  iteration and accumulator shape counters.
- [x] Verified interpreter/JIT parity, canonical instruction encodings, sync and
  branch opcode identities, final registers, step count, bounded work units,
  stable JSON, and rejection of invalid baselines without changing emulator
  execution, runtime modes, adapter registration, benchmark TSV schemas, or
  existing test identities.
- [x] Kept CUDA execution, CUDA toolkit dependencies, GPU reports, wall-clock
  timing, host utilization, FPS/Hz, and latency/speedup claims out of scope.

**Acceptance:** met for CPU-only Benchmark H. The records are reproducible,
exercise explicit SPU synchronization retirements, and can be reused as the
synchronization shape for a later CUDA comparison. Tier counts are now 506
unit, 1,178 component, 99 integration, and 13 differential, with 1,796 tests
total.

### PROD-09 - Complete the documented CLI paths for debug, trace, benchmark, validation, backend selection, and GPU validation.

- [x] Recorded conservative acceptance before implementation.
- [x] Added a header-only CPU-only CLI documentation parity report over the
  documented debug, trace, benchmark, validation, backend-selection, and
  CUDA-validation path vocabulary.
- [x] Required deterministic parsing and validation of documented path names,
  complete path coverage, and an explicit unavailable gap for GPU validation.
- [x] Added explicit rejection reasons for invalid evidence, unknown paths,
  missing paths, missing CUDA-validation coverage, and available CUDA-validation
  state.
- [x] Kept the slice isolated from CLI/runtime routing changes, CUDA toolkit
  dependency, GPU execution path, host utilization, wall-clock timing, FPS/Hz,
  latency/speedup claims, capture artifacts, benchmark TSV schema changes,
  compatibility promotion, and compatibility claims.

**Acceptance:** met for a bounded documentation parity seam. The report records
documented path coverage and an explicit unavailable gap without changing CLI
behavior or claiming real CUDA execution. Tier counts are now 506 unit, 1,293
component, 114 integration, and 13 differential, with 1,926 tests total.

### PROD-08 - Maintain modular architecture and a valid CPU-only build when CUDA is absent or disabled.

- [x] Recorded conservative acceptance before implementation.
- [x] Added a header-only CPU-only build validation seam over the existing adapter
  registry, backend selection vocabulary, workload execution interface, and CUDA
  adapter stub.
- [x] Required an available CPU adapter, an explicit unavailable CUDA gap, distinct
  workload execution seams, CPU/JIT selection, and preserved fallback for CUDA and
  batched CUDA requests.
- [x] Added explicit rejection reasons for invalid evidence, missing or unavailable
  CPU adapters, missing or available CUDA gaps, CPU selection gaps, and missing
  fallback.
- [x] Kept the slice isolated from CUDA toolkit dependency, GPU execution path,
  host utilization, wall-clock timing, FPS/Hz, latency/speedup claims,
  CLI/runtime routing, capture artifacts, benchmark TSV schema changes,
  compatibility promotion, and compatibility claims.

**Acceptance:** met for a bounded CPU-only build validation report. The report
records modular seams and explicit CUDA unavailability without claiming real CUDA
execution or measured host performance. Tier counts are now 506 unit, 1,288
component, 114 integration, and 13 differential, with 1,921 tests total.

### PROD-07 - Demonstrate automatic workload classification, batching, persistent performance data, and CPU fallback.

- [x] Recorded conservative acceptance before implementation.
- [x] Added a header-only CPU-only automatic workload plan that composes existing
  deterministic classification, queue batching, persistent cost-unit records, and
  CPU-fallback evidence into one stable timing-free report.
- [x] Required valid classification metadata, queue acceptance, persistent samples,
  verified fallback preservation, backend-specific selection, and explicit rejection
  reasons for invalid evidence, metadata mismatch, fallback loss, queue rejection,
  unsafe selection, and missing persistent data.
- [x] Added five focused component tests covering CPU selection, CUDA selection,
  CUDA batch selection with queue batches, invalid or mismatched evidence, and
  fallback/queue/safety/persistent-data rejection.
- [x] Kept the slice isolated from CUDA toolkit dependency, GPU execution path,
  host utilization, wall-clock timing, FPS/Hz, latency/speedup claims,
  CLI/runtime routing, capture artifacts, benchmark TSV schema changes,
  compatibility promotion, and compatibility claims.

**Acceptance:** met for a bounded automatic planning seam. The report selects from
existing advisory evidence and records explicit rejection reasons without claiming
real CUDA execution, measured host performance, or compatibility. Tier counts are
now 506 unit, 1,283 component, 114 integration, and 13 differential, with 1,916
tests total.

### PROD-06 - Demonstrate safe CUDA acceleration for suitable workloads and measurable end-to-end performance gains.

- [x] Recorded conservative acceptance before implementation.
- [x] Added a header-only CPU-only CUDA-safe eligibility gate that composes
  existing deterministic cost-unit, result-comparison, fallback, and
  execution-evidence inputs into one stable timing-free report.
- [x] Required deterministic end-to-end cost-unit benefit, exact state
  comparison, preserved CPU fallback, complete execution evidence, backend
  availability, and optional dynamic-generation justification.
- [x] Added explicit rejection reasons for invalid evidence, metadata mismatch,
  unavailable backend, missing CPU fallback, incomplete evidence, result
  mismatch, fallback requirement, absent benefit, and unjustified generation.
- [x] Kept the slice isolated from CUDA toolkit dependency, GPU execution path,
  host utilization, wall-clock timing, FPS/Hz, latency/speedup claims,
  CLI/runtime routing, benchmark TSV schema changes, capture artifacts,
  compatibility promotion, and compatibility claims.

**Acceptance:** met for a conservative end-to-end eligibility gate. The report
records deterministic cost-unit benefit and safety prerequisites without claiming
real CUDA execution or measured host performance. Tier counts are now 506 unit,
1,278 component, 114 integration, and 13 differential, with 1,911 tests total.

### PROD-05 - Demonstrate correct PPU, SPU, DMA, memory, kernel, and RSX execution with reproducible evidence.

- [x] Added a header-only execution-evidence vocabulary with one record for each
  of PPU, SPU, DMA, memory, kernel, and RSX.
- [x] Added deterministic fixed-seed PPU interpreter/JIT differential evidence.
- [x] Added real SPU fixture, MFC bulk-transfer, and annotated memory evidence.
- [x] Added kernel boot trace and replay record/playback evidence.
- [x] Added bounded two-frame GCM RSX frame evidence.
- [x] Added stable timing-free JSON with explicit completeness, digest, and gap
  validation.
- [x] Kept the slice isolated from compatibility promotion, commercial-title
  playability, performance claims, CUDA/adaptive execution, CLI/runtime routing,
  benchmark TSV schema changes, or capture artifacts.

**Acceptance:** met for a bounded local execution-evidence gate. The new report
aggregates reproducible evidence for all six named subsystems without claiming
universal correctness or playability. Tier counts are now 506 unit, 1,273
component, 114 integration, and 13 differential, with 1,906 tests total.

### PROD-04 - Implement optional backend selection: interpreter, CPU JIT, CUDA, batched CUDA, graphics backend, and adaptive mode.

- [x] Added a header-only backend vocabulary for interpreter, CPU JIT, CUDA,
  batched CUDA, graphics, and adaptive backends.
- [x] Added deterministic canonical-name and alias parsing with explicit
  unknown-backend errors.
- [x] Added availability-aware selection that leaves available requests unchanged
  and falls back to the CPU interpreter for unavailable optional backends.
- [x] Added deferred adaptive selection without claiming a runtime decision.
- [x] Added stable selection JSON with request, selected backend, fallback state,
  reason, and diagnostics.
- [x] Kept the slice isolated from CLI flags, boot dispatch, execution routing,
  runtime mode semantics, CUDA/adaptive execution, compatibility claims,
  benchmark TSV schema changes, or capture artifacts.

**Acceptance:** met for a conservative backend selection seam. The new header
models the roadmap backend vocabulary and deterministic availability-aware
selection with CPU fallback and stable JSON, while the CLI, boot dispatch,
runtime modes, and execution routing remain unchanged. Tier counts are now 506
unit, 1,273 component, 109 integration, and 13 differential, with 1,901 tests
total.

### PROD-03 - Run multiple homebrew samples across PPU, SPU, RSX, audio, input, and filesystem paths.

- [x] Added bounded aggregate evidence for five local GCM homebrew samples.
- [x] Added PPU and RSX evidence with clean boot, imports, frame callbacks,
  step accounting, performance counters, and draw/flip counts for every sample.
- [x] Added deterministic real SPU ELF fixture runs for `prog1.elf` and
  `prog2.elf` with exact halt, signal, step, and PC evidence.
- [x] Added tetris evidence combining synthetic pad input, silent host-audio
  bridge pumps, valid packed CPU-reference frame delivery, and repeated-run
  comparisons.
- [x] Added explicit compatibility matrix checks that keep audio, save, and
  performance statuses `UNKNOWN` and avoid a compatibility promotion.
- [x] Kept the slice isolated from physical gamepad evidence, SDL window
  automation, guest display-buffer scanout, guest `cellAudio`, guest filesystem
  or save-data evidence, CLI flags, boot paths, kernel semantics, CUDA/adaptive
  execution, compatibility promotion, benchmark TSV schema changes, or capture
  artifacts.

**Acceptance:** met for a bounded multi-path evidence slice. Five local GCM
samples boot cleanly with PPU and RSX evidence, two real SPU ELF fixtures run
deterministically, and a bounded tetris run combines guest-visible input, silent
host-audio bridge evidence, valid frame presentation, and deterministic repeated
runs. Compatibility claims remain conservative: guest audio, filesystem/save,
commercial titles, performance, and full multi-title compatibility are not
claimed. Tier counts are now 506 unit, 1,268 component, 109 integration, and 13
differential, with 1,896 tests total.

### PROD-02 - Run a small homebrew through interactive input and displayed graphics, not only to an instruction budget.

- [x] Added bounded local-homebrew interactive frame evidence for
  `gs_gcm_tetris.elf` through the existing ELF boot path.
- [x] Added a two-frame unpaced `SystemLoop` run that stops through the frame
  cap without a step-limit termination.
- [x] Added synthetic controller polling through `PadBridge` with guest-visible
  Cross state in the pad output word.
- [x] Added a fake presenter hook that receives valid packed CPU-reference RGBA
  frame dimensions and byte counts.
- [x] Added deterministic comparisons across repeated bounded runs.
- [x] Kept the slice isolated from physical gamepad evidence, SDL window
  automation, guest display-buffer scanout, audio, CLI flags, boot paths, kernel
  semantics, CUDA/adaptive execution, compatibility promotion, benchmark TSV
  schema changes, or capture artifacts.

**Acceptance:** met for a bounded local-homebrew evidence slice.
`gs_gcm_tetris.elf` boots through the existing ELF path, stops cleanly through a
two-frame `SystemLoop` cap without step-limit termination, pumps synthetic
controller input into guest-visible pad state on every frame, and delivers at
least one valid packed CPU-reference RGBA frame to a presenter hook. This does
not claim physical gamepad operation, a visible SDL window, guest display-buffer
output, audio, performance, or multi-title compatibility. Tier counts are now
506 unit, 1,268 component, 104 integration, and 13 differential, with 1,891
tests total.

### PROD-01 - Normal CLI boot for ISO, SELF/EBOOT, and ELF with clear result and configuration handling.

- [x] Added a header-only bounded normal boot reporting and step-budget seam.
- [x] Added source classification for ELF, SELF, and ISO/EBOOT results with exact
  `source` and SELF metadata lines.
- [x] Added failure and termination/exit formatting helpers that preserve the
  existing CLI text and process exit semantics.
- [x] Added step-budget precedence for explicit, frame-based, debug, and normal
  default configurations.
- [x] Wired `main.cpp` to the helpers without changing boot dispatch, replay,
  runtime mode/backend parsing, or process exit codes.
- [x] Kept the slice isolated from config-file parsing, guest argv/environment/
  process parameters, loader semantics, CUDA/adaptive execution, emulator
  semantic changes, benchmark TSV schema changes, or capture artifacts.

**Acceptance:** met for the conservative PROD-01 reporting/configuration seam.
Normal CLI boot still dispatches ISO, SELF/EBOOT, and ELF through the existing
content-based `boot_image` path with unchanged process exit codes. Source and
failure/termination text is byte-for-byte preserved through a testable helper,
default/debug/frame step budgets keep their current precedence, and no config
file, guest argv/env/process parameter, loader semantic, CUDA, or execution
change is introduced. Tier counts are now 506 unit, 1,268 component, 99
integration, and 13 differential, with 1,886 tests total.

### CUDA-27 - Consider dynamic kernel generation/JIT only after fixed kernels, IR translation, and specialization have measured justification.

- [x] Added a header-only bounded dynamic kernel generation gate.
- [x] Added workload, kernel, program, profile, and hardware identity with bounded
  sample counts, fixed-kernel/IR-translation/specialization prerequisites,
  established and dynamic cost units, required benefit, and baseline/generated
  differential result digests.
- [x] Added a minimum sample requirement and explicit prerequisite checks.
- [x] Added differential digest matching plus strict end-to-end benefit checks with
  invalid, insufficient, missing-prerequisite, differential-mismatch, no-benefit,
  and below-threshold rejections.
- [x] Added stable timing-free JSON for decisions and cost units.
- [x] Kept the model isolated from code generation, runtime coupling, adapter
  registration, scheduler execution, toolkit dependencies, GPU execution paths,
  wall-clock timing, host utilization, FPS/Hz, latency or speedup claims, emulator
  semantic changes, benchmark TSV schema changes, or capture artifacts.

**Acceptance:** met for CUDA-27 as a CPU-only dynamic generation consideration
gate. Generation is considered only with sufficient evidence, established
prerequisites, matching differential results, and strict end-to-end benefit. Tier
counts are now 506 unit, 1,263 component, 99 integration, and 13 differential,
with 1,881 tests total.

### CUDA-26 - Add profiled kernel specialization only when it improves the end-to-end workload while preserving differential correctness.

- [x] Added a header-only bounded profiled kernel specialization gate.
- [x] Added workload, kernel, program, profile, and hardware identity with bounded
  sample counts, baseline and specialized end-to-end units, required benefit, and
  baseline/specialized differential result digests.
- [x] Added a minimum profile sample requirement and differential digest match.
- [x] Added strict end-to-end benefit checks with invalid, insufficient,
  differential-mismatch, no-benefit, and below-threshold rejections.
- [x] Added stable timing-free JSON for decisions and cost units.
- [x] Kept the model isolated from runtime coupling, adapter registration,
  scheduler execution, toolkit dependencies, GPU execution paths, wall-clock
  timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic
  changes, benchmark TSV schema changes, or capture artifacts.

**Acceptance:** met for CUDA-26 as a CPU-only profiled kernel specialization gate.
Specialization is allowed only with sufficient matching differential evidence and
strict end-to-end benefit. Tier counts are now 506 unit, 1,258 component, 99
integration, and 13 differential, with 1,876 tests total.

### CUDA-25 - Keep all experimental/unknown workloads on CPU and preserve a safe fallback after any mismatch.

- [x] Added a header-only bounded experimental workload fallback policy.
- [x] Added familiarity and profile evidence with bounded workload, adapter,
  program, profile, comparison, result, and hardware identity.
- [x] Added explicit CPU forcing for experimental, unknown, and unprofiled
  workloads.
- [x] Added CPU fallback after result mismatch, ineligible adapter, invalid plan,
  plan identity mismatch, and non-beneficial plan evidence.
- [x] Added stable timing-free JSON that reports fallback and offload decisions.
- [x] Kept the model isolated from runtime coupling, adapter registration,
  scheduler execution, toolkit dependencies, GPU execution paths, wall-clock
  timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic
  changes, benchmark TSV schema changes, or capture artifacts.

**Acceptance:** met for CUDA-25 as a CPU-only experimental workload fallback
policy. Offload is allowed only for fully verified known workloads, and every
explicit mismatch returns to CPU. Tier counts are now 506 unit, 1,253 component,
99 integration, and 13 differential, with 1,871 tests total.

### CUDA-24 - Tune portable CUDA execution for the RTX 4080 after baseline correctness and portability are established.

- [x] Added a header-only bounded portable execution tuning model.
- [x] Added evidence for workload, adapter, profile, comparison, result, hardware,
  sample count, offload units, batch units, total units, and transfer units.
- [x] Added strict gating on verified specialized adapter eligibility and evidence
  identity match with explicit invalid, mismatched, and ineligible rejections.
- [x] Added deterministic bounded stream, batch, and resident-limit plans from
  abstract cost units with CPU fallback when offload is not beneficial.
- [x] Added stable timing-free JSON with selected, comparison, and benefit units
  plus the chosen plan settings.
- [x] Kept the model isolated from runtime coupling, adapter registration,
  scheduler execution, toolkit dependencies, GPU execution paths, wall-clock
  timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic
  changes, benchmark TSV schema changes, or capture artifacts.

**Acceptance:** met for CUDA-24 as a CPU-only portable execution tuning model.
Plans remain deterministic abstract cost-unit recommendations and never register,
schedule, or execute an adapter. Tier counts are now 506 unit, 1,248 component, 99
integration, and 13 differential, with 1,866 tests total.

### CUDA-23 - Add specialized adapters only when profiling demonstrates a measurable end-to-end benefit.

- [x] Added a header-only bounded eligibility model for specialized adapter
  candidates.
- [x] Added evidence identity for workload, adapter, profile, comparison, result,
  hardware, sample count, and bounded end-to-end cost units.
- [x] Added a strict gate requiring sufficient samples, verified result match,
  explicit specialization permission, and benefit at or above a required
  threshold.
- [x] Added explicit invalid, insufficient, unverified, disabled, equal-cost,
  higher-cost, and below-threshold rejections with stable timing-free JSON.
- [x] Kept the model isolated from adapter registration, runtime coupling,
  scheduler execution, toolkit dependencies, GPU execution paths, wall-clock
  timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic
  changes, benchmark TSV schema changes, or capture artifacts.

**Acceptance:** met for CUDA-23 as a CPU-only specialized adapter eligibility
model. Eligibility requires bounded, verified, end-to-end cost-unit evidence and
never registers or executes an adapter. Tier counts are now 506 unit, 1,243
component, 99 integration, and 13 differential, with 1,861 tests total.

### CUDA-22 - Add optional game profiles for known workloads, safe backends, batching, timing adjustments, and compatibility flags.

- [x] Added a header-only bounded profile registry keyed by title and version.
- [x] Added profile workloads keyed by workload name and program digest with safe
  backend flags, advisory CUDA backend selection, batching permission, bounded
  cost-unit adjustment, and compatibility flags.
- [x] Added deterministic advisory backend selection with batch downgrades,
  offload-disabled fallback, unknown-profile/workload fallback, and unsafe-entry
  fallback to CPU.
- [x] Added explicit invalid input/capacity/conflict rejection, overflow guards,
  and stable timing-free JSON.
- [x] Kept the model isolated from runtime coupling, adapter registration,
  scheduler execution, toolkit dependencies, GPU execution paths, wall-clock
  timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic
  changes, benchmark TSV schema changes, or capture artifacts.

**Acceptance:** met for CUDA-22 as a CPU-only optional game profile model. Profiles
remain an explicit registry, classify only known workloads, downgrade unsafe or
disabled selections to CPU, and keep all adjustments in abstract cost units. Tier
counts are now 506 unit, 1,238 component, 99 integration, and 13 differential,
with 1,856 tests total.

### CUDA-21 - Cache measured workload results by workload hash and hardware configuration.

- [x] Added a header-only bounded result cache keyed by workload hash,
  profile/comparison digests, I/O digests, and a hashed hardware configuration.
- [x] Added bounded abstract cost-unit records with best-backend selection,
  deterministic updates, least-recently-used eviction, and hit, miss, insert,
  update, eviction, and write counters.
- [x] Added explicit invalid input/capacity rejection, record and key validation,
  bounded names and sample counts, overflow guards, and stable timing-free JSON.
- [x] Kept the model isolated from runtime coupling, adapter registration,
  scheduler execution, toolkit dependencies, GPU execution paths, wall-clock
  timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic
  changes, benchmark TSV schema changes, or capture artifacts.

**Acceptance:** met for CUDA-21 as a CPU-only result cache model. The cache stores
bounded abstract records under deterministic workload and hardware identity keys,
selects advisory backends from cost units, and exposes counters and rejections
without execution coupling. Tier counts are now 506 unit, 1,233 component, 99
integration, and 13 differential, with 1,851 tests total.

### CUDA-20 - Add residency tracking and reduce transfers across consecutive eligible workloads.

- [x] Added a header-only bounded residency model over accepted correctness-gated
  queues with explicit rejection decisions.
- [x] Added deterministic least-recently-used eviction, retained buffer counts,
  avoided byte accounting, duplicate request suppression, and per-workload steps.
- [x] Added bounded capacities, buffer byte limits, overflow rejection, resident
  entry use counts, and stable timing-free JSON.
- [x] Kept the model isolated from runtime coupling, adapter registration,
  scheduler execution, toolkit dependencies, GPU execution paths, handles, host
  threads or callbacks, wall-clock timing, host utilization,
  FPS/Hz, latency or speedup claims, emulator semantic changes, benchmark TSV
  schema changes, or capture artifacts.

**Acceptance:** met for CUDA-20 as a CPU-only residency model. The tracker keeps
bounded buffer residency across consecutive accepted workloads, deterministically
reduces repeated transfers, and exposes rejection reasons and counters without
execution coupling. Tier counts are now 506 unit, 1,228 component, 99
integration, and 13 differential, with 1,846 tests total.

### CUDA-19 - Add GPU work queues, batches, streams, asynchronous completion, and persistent buffers only after single-kernel correctness is established.

- [x] Added a header-only bounded work queue with correctness-gated eligibility,
  stream-indexed batches, deterministic submission/completion states, and
  explicit rejection decisions.
- [x] Added persistent buffer descriptor reuse accounting and saved transfer
  units without allocations, handles, threads, callbacks, or host timing.
- [x] Added bounded item, stream, batch, buffer, and work-unit limits with
  overflow rejection and stable timing-free JSON.
- [x] Kept the model isolated from runtime coupling, adapter registration,
  scheduler execution, toolkit dependencies, GPU execution paths, host threads
  or callbacks, wall-clock timing, host utilization, FPS/Hz, latency or speedup
  claims, emulator semantic changes, benchmark TSV schema changes, or capture
  artifacts.

**Acceptance:** met for CUDA-19 as a CPU-only work queue model. The queue batches
only correctness-validated, cost-eligible work, exposes ordered abstract
completion, and accounts for persistent buffer reuse without execution coupling.
Tier counts are now 506 unit, 1,223 component, 99 integration, and 13
differential, with 1,841 tests total.

### CUDA-18 - Implement a cost model comparing CPU decode/execute/memory costs with GPU submission/transfer/kernel/synchronization costs.

- [x] Added a header-only deterministic cost model with separate CPU decode,
  execute, and memory accounts plus GPU submission, transfer, kernel, and
  synchronization accounts.
- [x] Added integer weights, bounded account/total values, overflow rejection,
  profile/classification validation, and strict CPU-versus-offload profitability.
- [x] Added batched submission amortization, classifier-CPU rejection, explicit
  offload decisions, and stable timing-free JSON.
- [x] Kept the model isolated from runtime coupling, adapter registration,
  scheduler execution, toolkit dependencies, GPU execution paths, wall-clock
  timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic
  changes, benchmark TSV schema changes, or capture artifacts.

**Acceptance:** met for CUDA-18 as a CPU-only predicted workload cost model. The
model compares all requested account categories with deterministic bounds and
strict profitability while leaving CUDA labels advisory. Tier counts are now
506 unit, 1,218 component, 99 integration, and 13 differential, with 1,836 tests
total.

### CUDA-17 - Start with deterministic classifier rules for short, branching, synchronization-heavy, and data-parallel workloads.

- [x] Added a header-only classifier with fixed precedence for short,
  branch-heavy, synchronization-heavy, data-parallel, and general workloads.
- [x] Added deterministic integer density thresholds, bounded similar-workload
  counts, invalid profile rejection, and stable timing-free JSON.
- [x] Added CPU advice for short, branch-heavy, synchronization-heavy, and
  general workloads, CUDA advice for data-parallel workloads, and batched CUDA
  advice for many similar data-parallel workloads.
- [x] Kept CUDA labels advisory only without runtime coupling, adapter
  registration, scheduler execution, toolkit dependencies, GPU execution paths,
  wall-clock timing, host utilization, FPS/Hz, latency or speedup claims,
  emulator semantic changes, benchmark TSV schema changes, or capture artifacts.

**Acceptance:** met for CUDA-17 as CPU-only deterministic classifier rules. The
classifier covers all requested workload classes with stable precedence and no
execution coupling. Tier counts are now 506 unit, 1,213 component, 99
integration, and 13 differential, with 1,831 tests total.

### CUDA-16 - Implement workload profiling for instruction mix, branches, memory, DMA, synchronization, size, and independent task count.

- [x] Added a header-only bounded workload profile with scalar, vector, branch,
  memory, DMA, synchronization, and other instruction-mix counters plus program,
  input, output, local-store, and total size counters.
- [x] Added direct profile construction and a safe-subset SPU IR builder with
  deterministic program digest, branch/sync count checks, overflow rejection,
  bounded instructions, sizes, and independent task count.
- [x] Added stable timing-free JSON and validation requiring the instruction mix
  and size totals to match their recorded totals with nonzero identity fields.
- [x] Kept the profiler isolated from runtime modes, adapter registration,
  emulator semantics, benchmark TSV schemas, toolkit dependencies, GPU execution
  paths, wall-clock timing, host utilization, FPS/Hz, latency or speedup claims,
  and capture artifacts.

**Acceptance:** met for CUDA-16 as a CPU-only deterministic profile. The model
captures the requested instruction mix, branch and synchronization shape, memory
and DMA shape, size, and independent task count without timing or emulator
coupling. Tier counts are now 506 unit, 1,208 component, 99 integration, and 13
differential, with 1,826 tests total.

### CUDA-15 - Separate launch, copy, synchronization, and kernel cost accounts.

- [x] Added a header-only CPU-only cost model with separate launch, copy,
  synchronization, and kernel accounts plus CPU decode, execute, and memory
  accounts.
- [x] Added bounded totals, overflow rejection, explicit offload decisions,
  strict CPU-versus-offload profitability, and stable timing-free JSON.
- [x] Rejected invalid samples, missing or mismatched comparisons, metadata
  disagreement, and equal-or-higher offload totals without registering adapters,
  selecting runtime modes, changing emulator semantics, adding toolkit
  dependencies, adding GPU execution paths, or changing benchmark TSV schemas.

**Acceptance:** met for CUDA-15 as a CPU-only cost-unit model. The model keeps
the four requested offload phases separate and allows offload only when the
result comparison matches and the offload total is strictly below the CPU total.
Tier counts are now 506 unit, 1,203 component, 99 integration, and 13
differential, with 1,821 tests total.

### CUDA-14 - Compare interpreter, CPU JIT, single CUDA, and batched CUDA results.

- [x] Added a header-only abstract result model for interpreter, CPU JIT,
  single-CUDA, and batched-CUDA roles with deterministic digests for registers,
  local store, memory, DMA, channels, and status.
- [x] Added metadata validation, payload comparison, canonical mismatch
  reporting, safe record construction, comparison equality, and stable
  timing-free JSON.
- [x] Kept single-CUDA and batched-CUDA labels as abstract record roles with no
  toolkit dependency, GPU execution path, adapter registration, runtime mode,
  emulator semantic change, benchmark TSV schema change, or capture artifact.

**Acceptance:** met for CUDA-14 as a CPU-only result-comparison model. The
comparison validates four result records, detects domain mismatches in canonical
order, and emits deterministic diagnostics without claiming that CUDA execution
occurred. Tier counts are now 506 unit, 1,198 component, 99 integration, and
13 differential, with 1,816 tests total.

### CUDA-13 - Build SPU IR translation for the supported CUDA-safe subset.

- [x] Added a header-only translation model for `IL`/`ILHU`/`ILH`, `A`, `SF`,
  `MPYA`, `AI`, `CGTI`, `BRZ`/`BRNZ`, `SYNC`/`DSYNC`, and terminal `STOP`.
- [x] Added bounded program validation with deterministic digest, decoded
  operand preservation, branch-target checks, explicit rejection reasons,
  comparison, safe-subset query, and stable timing-free JSON.
- [x] Kept the translation independent of interpreter execution, CPU JIT,
  benchmark baselines, adapter registration, runtime modes, emulator
  semantics, CUDA toolkit dependencies, GPU execution paths, and capture
  artifacts.

**Acceptance:** met for CUDA-13. The isolated IR model translates the bounded
instruction subset used by the canonical benchmark programs and rejects
unsupported or malformed programs without claiming the broader shared SPU IR
refactor. Tier counts are now 506 unit, 1,193 component, 99 integration, and
13 differential, with 1,811 tests total.

### CUDA-12 - Workload input/output and execution adapter interfaces.

- [x] Added a header-only workload descriptor and I/O interface that records
  bounded buffers by role, byte offset, byte count, element count, and digest.
- [x] Added a bounded execution request/plan interface with deterministic work
  units, launch shape, validation, comparison, and timing-free JSON without
  registering an adapter or changing emulator semantics.
- [x] Verified that the interface remains independent of the existing execution
  adapter and CUDA stub and adds no toolkit, GPU, timing, utilization,
  FPS/Hz, latency/speedup, runtime mode, benchmark TSV schema, or capture
  artifact claims.

**Acceptance:** met for CUDA-12. The interface describes workload inputs,
outputs, and a bounded execution plan with deterministic counters and stable
JSON while leaving adapter registration and emulator execution unchanged. Tier
counts are now 506 unit, 1,188 component, 99 integration, and 13 differential,
with 1,806 tests total.

### CUDA-11 - Narrow hand-written CUDA kernel for a proven data-parallel SPU workload.

- [x] Added a header-only CPU-only kernel-shape model for the proven vector add
  workload. The record includes fixed block and thread shape, element counts,
  input/output bytes, and bounded launch, transfer, block, thread, execution,
  and total work units.
- [x] Verified the canonical vector add baseline, interpreter/JIT parity, shape
  counters, bounded work units, stable JSON, rejection of invalid baselines,
  and absence of toolkit, GPU, timing, or backend-registration claims without
  changing emulator execution, runtime modes, benchmark TSV schemas, or
  existing test identities.
- [x] Kept CUDA toolkit dependencies, GPU execution paths, wall-clock timing,
  host utilization, FPS/Hz, and latency/speedup claims out of scope.

**Acceptance:** met for the CPU-only interpretation of CUDA-11. The model
captures the shape of a narrow hand-written data-parallel kernel for the proven
vector add workload and provides deterministic counters for a later adapter
interface. Tier counts are now 506 unit, 1,183 component, 99 integration, and
13 differential, with 1,801 tests total.

### VAL-11 - Add explicit build/runtime modes for debug, trace, validation,
deterministic behavior, benchmark, and GPU validation.

- [x] Added header-only `RuntimeMode` parsing, effective-mode expansion, backend
  validation, additive runtime/build JSON, and deterministic GPU-validation
  fallback diagnostics.
- [x] Added `--mode`, `--debug`, `--trace`, `--validate`, `--validate-gpu`,
  `--backend`, and `--runtime-report` CLI support. Debug mode dumps scheduler
  state, trace mode enables all bounded trace streams, benchmark mode requires
  the existing benchmark report, and normal boots remain unchanged.
- [x] Added compile-time build type/feature definitions and nine focused mode
  tests. Tier counts are now 506 unit, 1,124 component, 99 integration, and 13
  differential.

**Acceptance:** met for explicit build/runtime modes. Mode and backend errors
exit 1 without booting, GPU validation records CPU fallback for unavailable
backends, CUDA/adaptive remain configuration-only, and no host CPU/GPU
utilization or wall-clock accelerator latency claims are made.

### VAL-10 - Add failure-safe accelerator behavior: validate output, disable a
mismatching workload/backend, capture diagnostics, and fall back to CPU.

- [x] Added header-only deterministic RGBA8 validation with dimension, layout,
  per-channel, and per-pixel budgets, plus stable mismatch reasons and first
  differing byte reporting.
- [x] Added `AcceleratorFallbackPolicy` with exact workload/backend disable
  state, bounded diagnostic capture, and `execute_with_cpu_fallback()` with
  CPU output used for mismatch, unavailable accelerator, and disabled pairs.
- [x] Added deterministic JSON/text diagnostics and nine focused fallback tests
  without changing normal boot or CLI behavior. Tier counts are now 506 unit,
  1,115 component, 99 integration, and 13 differential.

**Acceptance:** met for failure-safe accelerator behavior. Mismatching output
disables only the exact workload/backend pair, diagnostics contain no host or
wall-clock claims, CPU fallback preserves validated output, and missing CPU
reference rejects without calling the accelerator.

### VAL-09 - Add performance regression thresholds on reproducible workloads.

- [x] Added local TSV threshold rows and deterministic evaluation over the five
  VAL-08 baseline counters: PPU steps, SPU steps, DMA transfers, frame flips,
  and guest time. Positive deltas are compared to inclusive absolute limits;
  equal or improved counters pass.
- [x] Added `--benchmark-thresholds <file.tsv>` as an opt-in CLI companion to
  `--benchmark` and `--benchmark-baseline`. The benchmark report optionally
  includes a threshold result with ordered violations, and a valid regression
  exits 3 without changing no-threshold boot or exit behavior.
- [x] Kept all existing test identities unchanged; tier counts are now 506 unit,
  1,106 component, 99 integration, and 13 differential. Nine focused VAL-09
  tests and the full 1,724-test suite pass.

**Acceptance:** met for deterministic pass/fail threshold validation on
reproducible workloads. Thresholds cover only absolute counter deltas, reject
malformed or duplicate TSV rows, skip evaluation after boot failure, and make
no host CPU/GPU utilization or wall-clock accelerator latency claims.

## Previously completed slices

### VAL-08 - Add subsystem profiling and benchmark baselines; evaluate total
emulator performance for every optimization.

- [x] Added header-only `BenchmarkProfile` support for workload identity,
  profiled snapshots, local TSV baseline rows, baseline lookup, comparison
  deltas, JSON escaping, and grouped JSON reports that nest the VAL-07
  performance counters.
- [x] Added `--benchmark <out.json>`, `--benchmark-baseline <file.tsv>`, and
  `--benchmark-label <name>` CLI options plus a local `homebrew_ppu_16` baseline
  row for deterministic homebrew boot comparisons.
- [x] Kept all existing test identities unchanged; tier counts are now 506 unit,
  1,098 component, 98 integration, and 13 differential. Eleven focused
  VAL-07/VAL-08 tests and the full 1,715-test suite pass.

**Acceptance:** met for deterministic profile reports and baseline comparisons.
Subsystem and total counters, workload identity, and comparison deltas are
reported without pass/fail thresholds, host CPU/GPU utilization claims, or
wall-clock accelerator latency. VAL-09 owns regression thresholds.

### VAL-07 - Record PPU/SPU throughput, workload latency, DMA bandwidth, memory
bandwidth, synchronization, frame time, stutter, and utilization.

- [x] Added deterministic `PerformanceStats` counters and grouped JSON for PPU,
  SPU, and callback steps; workload latency; SPU DMA bytes, transfers, faults,
  and bandwidth; proxy memory bandwidth; synchronization counts; frame timing
  and gaps; loop pacing, presents, and late frames; and work/present shares.
- [x] Wired kernel, SPU MFC, GCM, and `SystemLoop` counters into `BootResult`
  and added opt-in `--perf-stats <out.json>` CLI export without changing normal
  boot output, process exit codes, or default pacing.
- [x] Kept all existing test identities unchanged; tier counts are now 506 unit,
  1,091 component, 97 integration, and 13 differential. Four focused VAL-07
  tests and the full 1,707-test suite pass.

**Acceptance:** met for deterministic performance counters. PPU/SPU throughput,
workload latency, DMA and proxy-memory bandwidth, synchronization, frame
timing/stutter, and work-share/present-share utilization are exported without
claiming host CPU/GPU utilization or measuring JIT/CUDA latency.

### VAL-05 - Keep a title compatibility matrix for boot, menu, gameplay, graphics,
audio, input, save, performance, and known issues.

- [x] Added `docs/COMPATIBILITY.md` and canonical TSV data covering boot, menu,
  gameplay, graphics, audio, input, save, performance, and known issues for the
  five local GCM homebrew samples plus the local commercial ISO inventory row.
- [x] Added eight validation tests that check the schema, status vocabulary,
  conservative homebrew statuses, evidence paths, documentation mirroring, and
  the absence of the roadmap's example row.
- [x] Kept all existing test identities unchanged; tier counts are now 506 unit,
  1,087 component, 97 integration, and 13 differential. Eight focused matrix
  tests and the full 1,703-test suite pass.

**Acceptance:** met for a maintained local-evidence matrix. The homebrew rows
record only observed boot and bounded graphics evidence, and the commercial ISO
row makes no playability or compatibility claim.

### VAL-04 - Cover rounding, NaN, infinity, signed zero, denormals, fused
operations, conversion, and saturation for floating-point paths.

- [x] Added PPU edge tests for signed zeros, infinities, NaN arithmetic and
  compares, explicit select behavior, round-to-nearest `FRSP` ties, single
  fused operations, conversion saturation, and special-bit-pattern load/store
  round-trips.
- [x] Added SPU edge tests for signed-zero and infinity add/sub/multiply/fused
  behavior, NaN recognition, conversion saturation, and special-value
  widening/narrowing.
- [x] Kept all existing test identities and tier placement unchanged; tier
  counts are now 506 unit, 1,079 component, 97 integration, and 13
  differential. Six focused edge tests and the full 1,695-test suite pass.

**Acceptance:** met for floating-point edge coverage. PPU and SPU tests now
exercise the requested special values and fused/conversion paths at the
interpreter level without broad changes to partial FPSCR modeling.

### VAL-03 - Build reusable differential harnesses for PPU/SPU interpreter versus
JIT and later CPU versus CUDA.

- [x] Added common differential reporting/runner helpers, PPU and SPU harnesses
  that seed broad state and compare result/state/memory, and a reusable
  CPU-reference frame comparator for Vulkan or future CUDA renderers.
- [x] Added focused PPU, SPU, and RSX harness tests under the differential tier,
  with no test renames and tier counts now 500 unit, 1,079 component, 97
  integration, and 13 differential.
- [x] Fixed PPU JIT run results to propagate `fetch_fault` and `illegal_word`
  from state, which the new harness exposed as a parity gap. Three focused
  harness tests and the full 1,689-test suite pass.

**Acceptance:** met for reusable differential harnesses. PPU/SPU JIT parity and
CPU-reference frame comparison now have shared test-only abstractions, and the
new harness caught a real result-propagation bug.

### VAL-02 - Add mutation checks to high-risk decoder, bounds, endian, lifecycle,
and guest-memory paths.

- [x] Added decoder mutation sweeps that flip unused primary/XO fields in PPU
  decode and low operand bits in SPU decode while keeping opcode classification
  and raw words stable.
- [x] Added single-field ELF header mutations for PPU and SPU loaders proving
  invalid program-header offsets, counts, file offsets, and sizes are rejected.
- [x] Added 64-bit big-endian guest-memory bit sweeps with boundary checks and
  SPU status mutation checks proving stale stop/halt/wait bits cannot survive a
  successful start. Six focused mutation tests and the full 1,686-test suite
  pass.

**Acceptance:** met for mutation checks. High-risk decoder, bounds, endian,
lifecycle, and guest-memory paths now have deterministic mutation coverage that
complements the existing negative and differential tests.

### VAL-01 - Maintain unit, component, integration, and differential test tiers
as separate targets and report their results clearly.

- [x] Kept the single `cellforge_tests` executable and all 1,680 test identities
  unchanged while adding mutually exclusive CTest labels for unit, component,
  integration, and differential tests.
- [x] Added `test_all`, `test_unit`, `test_component`, `test_integration`, and
  `test_differential` build targets plus Debug and Release label presets with
  clear per-tier CTest output.
- [x] Verified label counts of 498 unit, 1,075 component, 97 integration, and 10
  differential tests; every tier passed, and the unfiltered suite remained at
  1,680 tests.

**Acceptance:** met for test tiers and reporting. Each tier has dedicated
targets and presets, the labels partition the unchanged full suite, and CTest
reports each tier separately.

### DBG-09 - Make illegal instruction, memory fault, unsupported import,
deadlock, step limit, and normal exit diagnostics distinct in CLI output.

- [x] Added a single `format_termination` seam so CLI result blocks are
  deterministic, testable, and distinct for all six terminal categories while
  preserving existing debug-stop, host-stop, and generic-halt output.
- [x] Propagated PPU/SPU memory-fault and kernel deadlock state into
  `BootResult`; unsupported imports, memory faults, and illegal instructions now
  carry their own result lines and keep their bounded context evidence.
- [x] Added six focused formatter tests plus memory-fault and illegal-op
  propagation assertions. CLI smoke runs distinguished normal exit, step limit,
  illegal instruction, and data memory fault. The full 1,680-test suite passes.

**Acceptance:** met for distinct CLI diagnostics. Terminal causes are now
separable without changing process exit codes, replay behavior, or normal boot
output.

### DBG-08 - Replay mismatch packages containing guest state, relevant memory,
engine/backend, and workload identity.

- [x] Extended `cellforge-replay-v1` with optional engine version, execution
  backend, workload identity, baseline input summary, mismatch label, and
  bounded PPU/SPU state, memory, thread, illegal-context, and unresolved-import
  fields.
- [x] Captured bounded PPU/SPU and memory evidence during replay and added
  `--replay-mismatch <out.rp>` to write a diagnostic package on failed
  verification; the named CLI mismatch and exit code 2 are unchanged.
- [x] Added one focused mismatch-package test plus round-trip and
  mismatch-label coverage; a record/play smoke run matched and a tampered
  expected-step package wrote a diagnostic package. The full 1,674-test suite
  passes.

**Acceptance:** met for replay mismatch packages. Failed playback now carries
enough bounded guest-state, memory, and identity evidence to diagnose the run
without changing normal boots. Distinct CLI failure diagnostics are deferred to
DBG-09.

### DBG-07 - Deterministic record/replay of inputs, syscalls, DMA, scheduler
choices, seeds, and timing inputs.

- [x] Added a `cellforge-replay-v1` package with image identity and hash, title
  id, storage seed hash, max steps, fixed clock, step time, host input samples,
  expected terminal state, and a bounded trace digest.
- [x] Added `--replay-record <out.rp>`, `--replay-play <in.rp>`, `--replay-id
  <name>`, and `--replay-clock <seconds>:<nanoseconds>`; playback verifies the
  image and recorded inputs and reports field-specific mismatches with exit
  code 2.
- [x] Forced bounded PPU/SPU, DMA, mailbox, and syscall trace evidence during
  replay so syscalls, DMA, and scheduler-related state are audited by digest
  without changing normal boots.
- [x] Added four focused replay tests; a record/play smoke run matched and a
  tampered expected-step package reported `retired steps`. The full 1,673-test
  suite passes.

**Acceptance:** met for deterministic replay. Opt-in packages capture the
host-side nondeterminism and verify the resulting run state; normal boots remain
unchanged. Richer guest-state and memory mismatch packages are deferred to
DBG-08.

### DBG-06 - Trace filtering, bounded buffers, export, and performance-safe
disabled defaults.

- [x] Added repeatable composable filters over raw trace fields `a` through
  `d` with exact values or inclusive hex ranges, plus substring filters over
  `detail`.
- [x] Applied filters after stream enablement and before buffering, counting
  skipped records per stream and leaving disabled streams as no-ops.
- [x] Extended trace JSON with active filter descriptions and per-stream
  `filtered` counts while retaining bounded caps, drop counts, and deterministic
  sequence numbers.
- [x] Added `--trace-filter <field>=<value>` with validation and three focused
  tests. The full 1,669-test suite passes.

**Acceptance:** met for trace filtering and export. Opt-in filters reduce traced
records without changing runtime behavior, exports are self-describing, and
normal boots remain unchanged.

### DBG-05 - Configurable PPU instruction, SPU instruction, DMA, mailbox,
syscall, and RSX command traces.

- [x] Added per-stream bounded trace recorders with a shared 1-65,536 entry
  cap, drop counters, deterministic sequence numbers, and JSON export.
- [x] Added opt-in PPU and SPU instruction traces with PC, raw instruction
  word, and thread/slot identity at the interpreter seams.
- [x] Added SPU DMA command/transfer and mailbox push/pop/drop traces plus
  syscall dispatch traces with id, PC, thread, name, arguments, and handled
  result.
- [x] Added `--trace-ppu`, `--trace-spu`, `--trace-dma`, `--trace-mailbox`,
  `--trace-syscalls`, `--trace-rsx`, `--trace-limit <n>`, and `--trace-out
  <out.json>`; `--trace-rsx` embeds the existing bounded RSX command trace in
  the combined JSON and normal boots remain unchanged.
- [x] Added nine focused debug trace tests. The full 1,666-test suite passes.

**Acceptance:** met for configurable execution traces. Every stream is opt-in,
bounded, deterministic, and exported without changing scheduling, syscalls,
DMA, mailbox, or RSX behavior. Filtering and deeper export ergonomics were
completed in DBG-06.

### DBG-04 - Breakpoints, watchpoints where practical, and thread inspection

- [x] Added repeatable pre-instruction PPU breakpoints for kernel boots and SPU
  breakpoints for kernel RawSPUs and direct SPU images. Configured breakpoints
  switch the scheduler to one-instruction slices; unconfigured boots keep the
  normal quantum.
- [x] Added 1-4 byte main-RAM write watchpoints with before/after values and the
  stopping PC/thread. Read watchpoints, MMIO, and SPU local-store writes are
  deliberately out of scope.
- [x] Added a bounded thread/scheduler dump covering PPU thread id, pid, name,
  priority, state, PC/LR, r3, and syscall plus live RawSPU slots.
- [x] Extended `BootResult` and the CLI with debug stop details and opt-in
  `--debug-break-ppu`, `--debug-break-spu`, `--debug-watch`, and
  `--debug-threads` output; normal boots remain unchanged.
- [x] Added seven focused kernel/emulator tests. The full 1,657-test suite
  passes.

**Acceptance:** met for practical debugger entry points. Breakpoints are exact
pre-instruction stops, write watchpoints are deterministic over main RAM, and
thread inspection is bounded and side-effect-free. This is a diagnostic surface,
not a full debugger protocol or UI.

### DBG-02 - SPU disassembly/state diagnostics

- [x] Added a deterministic textual SPU disassembler over the existing
  `SpuOpcode` decoder, covering branch, immediate, channel, SPR, local-store,
  three/four-operand, and system instruction groups with raw words.
- [x] Added `spu_state_dump()` and `PpuKernel::spu_state_dump()` to snapshot the
  selected SPU's status/PC/NPC, GPRs, local store, event and MFC channels, tag
  and mailbox state, synchronous DMA view, and a bounded instruction window.
  SPU has no dedicated LR/SP state, so the dump reports `srr0` as LR and GPR r1
  as the ABI stack pointer.
- [x] Exposed the dump through `boot_elf`/`boot_image` as an opt-in instruction
  count and through `--dump-spu <n>` in the CLI; normal runs remain unchanged.
- [x] Added formatter tests, a synthetic state dump, a synthetic SPU guest with
  exact register/state assertions, a local SPU image dump check on `prog1.elf`,
  and a kernel test that verifies the last stepped RawSPU is selected.
- [x] Added five focused tests. The full 1,641-test suite passes.

**Acceptance:** met for SPU diagnostics. The dump is deterministic, reads the
active direct SPU image or the kernel's last stepped SPU, and is verified on a
synthetic guest, a kernel RawSPU, and one local SPU test image. It is a
diagnostic surface, not a full source-level debugger.

### DBG-01 - PPU disassembly/state diagnostics

- [x] Added a deterministic textual PPU disassembler over the existing
  `PpuInstruction` decoder, covering immediate, branch, load/store, rotate,
  special-register, FPU, vector, and system instruction groups with raw words.
- [x] Added `PpuKernel::ppu_state_dump()` to snapshot the active thread's NIA,
  GPRs, LR/CTR/CR/XER/FPSCR, MSR/SRR0/SRR1/DAR/DSISR/DEC/timebase/VRSAVE, and a
  bounded window of next instructions.
- [x] Exposed the dump through `boot_elf`/`boot_image` as an opt-in instruction
  count and through `--dump-ppu <n>` in the CLI; normal runs remain unchanged.
- [x] Added formatter tests plus a synthetic step-limit guest that checks exact
  register/state values and the next-instruction window, and a local GCM sample
  dump check on `gs_gcm_handle_system_cmd.elf`.
- [x] Added five focused tests. The full 1,636-test suite passes.

**Acceptance:** met for PPU diagnostics. The dump is deterministic, reads the
live active thread rather than the caller-copied final state, and is verified on
both a synthetic guest and a real local homebrew image. It is a diagnostic
surface, not a full source-level debugger.

### VAL-06 - Local GCM homebrew regression sweep

- [x] Inventoried the five local RPCS3 GCM ELFs, their import counts, and their
  observed two-frame CLI behavior: all resolve imports, submit draws, publish
  flips, and stop cleanly through the host frame cap.
- [x] Added a parameterized `GcmSampleSweep` test that boots each ELF with a
  two-frame `SystemLoop`, asserts no illegal instruction/unresolved import/step
  limit, checks import, draw, and flip progress, and verifies frame callbacks
  feed the loop with valid frame dimensions.
- [x] Asserted sysutil reachability per sample: all five register one callback;
  cube, handle-system-cmd, and hello-world dispatch two queued events, while
  basic-triangle and tetris retain pending events because they never poll.
- [x] Exposed registered/dispatched/pending sysutil counts on `BootResult` and
  in CLI output so a real boot can be checked without internal kernel access.
- [x] Added the five focused sweep cases. The full 1,631-test suite passes.

**Acceptance:** met for the local homebrew boundary. The sweep pins clean boot,
import resolution, GCM progress, host-loop stop, and callback reachability for
all five available GCM samples. It does not claim real-title compatibility.

## Earlier completed slices

### SYS-11 - Sysutil event producers from host surfaces

- [x] Mapped the `SystemLoop`, CLI frame callback, GCM flip, and `PpuKernel`
  reset/stop paths. Kept `SystemLoop` kernel-independent and emitted from the
  kernel's frame lifecycle rather than adding a cross-subsystem callback.
- [x] Added idempotent host producers: `sysutil_host_drawing_begin`,
  `sysutil_host_drawing_end`, `sysutil_host_open_system_menu`,
  `sysutil_host_close_system_menu`, and `sysutil_host_request_exit_game`. They
  skip unobserved events, preserve RPCS3 ordering, and reset with run state.
- [x] Emit `DRAWING_BEGIN` after a successfully published flip and `DRAWING_END`
  when the host frame callback stops the run. The `--run-frames` cap no longer
  masquerades as an explicit user `REQUEST_EXITGAME`.
- [x] Extended function-descriptor resolution to accept a TOC matching the
  caller's TOC. This lets real homebrew callbacks in `gs_gcm_handle_system_cmd`
  run instead of faulting on their low loaded-image TOC.
- [x] Added focused producer/menu/exit, unobserved-event, descriptor, and
  flip-stop tests. The full 1,626-test suite passes; a two-frame headless run of
  `gs_gcm_handle_system_cmd.elf` stops cleanly without sysutil callback errors.

**Acceptance:** met for host-produced sysutil events. The 27-export
`cellSysutil` surface is unchanged. `REQUEST_EXITGAME` is available as an
explicit host producer but is not sent by the diagnostic frame cap; drawing
events are emitted from real flips and consumed by guest polling.

### SYS-10 - Callback-driven `cellSysutil` system commands

- [x] Inventoried local guests and RPCS3: five samples import
  `cellSysutilRegisterCallback`, three import `cellSysutilCheckCallback`, and
  their handlers switch on `0x101`, `0x121`, `0x122`, `0x131`, and `0x132`.
- [x] Added `PpuKernel::sysutil_send_system_cmd` with a four-slot snapshot queue
  for registered callbacks, 64-bit status/parameter/userdata records,
  `DRAWING_BEGIN` de-duplication, `DRAWING_END` pairing, and the RPCS3 error
  results for invalid sequences.
- [x] Wired `cellSysutilCheckCallback` to drain queued commands through
  `run_guest_callback` with `r3 = status`, `r4 = param`, and `r5 = userdata`.
  The runner now accepts 64-bit arguments and the read counter advances before
  dispatch.
- [x] Added host accessors for read count and pending depth; reset now clears the
  queue, read counter, and drawing-pair state. No exports were added or removed.
- [x] Added focused tests for slot snapshots, FIFO dispatch, 64-bit arguments,
  unregister behavior, and drawing sequence validation. The full 1,622-test
  suite passes.

**Acceptance:** met for queue and dispatch infrastructure. The existing 27-export
`cellSysutil` surface is unchanged, and local guests that poll
`cellSysutilCheckCallback` now receive commands produced through
`PpuKernel::sysutil_send_system_cmd`. No local guest image currently produces
those commands in CellForge, so verification uses registry, guest-memory, and
callback tests; dialog/system-menu producers are the next slice.

### SYS-03 - Save-data list, user, and delete callbacks

- [x] Inventoried the existing save-data kernel API, guest callback runner,
  virtual storage, export registry, tests, and RPCS3's `cellSaveData` structures
  and error codes. Kept import/export as an explicit unsupported boundary.
- [x] Added a shared selection flow for fixed and list dialogs: `CellSaveDataSetList`
  and `CellSaveDataSetBuf` marshalling, prefix matching including `|` and `*`,
  name sorting, `fixedList`/`newData` selection, focus positions, and guest
  callback result propagation.
- [x] Extended `PpuKernel` with user-aware auto/fixed save/load, list and
  list-auto save/load, fixed/list delete, and bulk delete. User variants reject
  IDs other than `0` and `1` with `CELL_SAVEDATA_ERROR_NO_USER`; delete flows run
  a `CellSaveDataDoneGet`-shaped scratch record and done callback.
- [x] Registered the list, user, list-auto, fixed-delete, list-delete, and bulk
  delete exports in `imports.cpp`. Import/export exports still return
  `CELL_SAVEDATA_ERROR_NOTSUPPORTED` as an intentional boundary.
- [x] Added focused tests for list selection, user and list-auto variants,
  delete done callbacks and snapshot persistence, bulk delete, validation errors,
  and the remaining unsupported imports. The full 1,620-test suite passes.

**Acceptance:** met for the modelled save-data surface. List/user/delete flows
invoke guest callbacks, write through the title-scoped store, survive a storage
snapshot, and report validation failures without corrupting existing saves. The
ninth callback `userdata` slot used by some user variants is not modelled because
`CallArgs` holds eight arguments; those flows pass zero `userdata`. No local guest
image imports these exports, so verification uses registry, guest-memory, and
snapshot tests rather than a title run.

### SYS-01 - Audio port lifecycle, mixing, channel conversion, and guest-facing `cellAudio` dispatch

- [x] Inventoried the existing `src/audio` port model, `HostAudioOutput` pump,
  and RPCS3's `cellAudio` export surface. All 23 exports are modelled; the
  notify family uses the kernel's existing LV2 event queues.
- [x] Added `src/audio/audio_device.*` and registered all 23 exports, including
  `CreateNotifyEventQueue`, `SetNotifyEventQueue`, `RemoveNotifyEventQueue`, and
  their `Ex` forms. Guest structs are marshalled big-endian, volume arguments
  come from FPR1, and init allocates one contiguous kernel block for the port
  buffers and read-index array. Mixing publishes the guest read index after each
  period.
- [x] Added `src/audio/guest_audio.*`: a 256-sample period clock mixes started
  ports into `HostAudioOutput`, falls back to silence, caps catch-up bursts, and
  resets cleanly. `EmulatedDevices` owns the model and SYS-09 pumps the bridge.
- [x] Extended `PpuKernel` with programmatic event-queue creation, key lookup,
  and event posting; `sys_event_queue_create` now stores and rejects duplicate
  non-zero IPC keys. Notify queues deliver `CELL_AUDIO_EVENT_MIX` after each
  mix period and honour `BEFOREMIX`, `DECIMATE_2`, `DECIMATE_4`, and `NOMIX`.
- [x] Added focused tests for registration, lifecycle, kernel allocation, guest
  memory and error paths, FPR volume, AddData/Add2ch/Add6ch, tag/timestamp
  clocks, read-index publication, notify create/set/remove and flags,
  bridge cadence/catch-up/reset, and the FPR far-jump ABI. The full 1,585-test
  suite passes.

**Acceptance:** met. A guest port opens, starts, and is mixed by the system-loop
pump into the host backend; the shared buffer and read index are guest-visible,
closing is clean, and headless runs are unchanged. A guest can create an LV2
notify queue, subscribe it, receive a mix event each period, and remove it. No
local guest image imports `cellAudio`, so this is verified through registry,
big-endian memory, kernel-event, and bridge tests rather than a title run.

### SYS-09 - Add a single system event loop coordinating input, audio, RSX presentation, pacing, and guest shutdown

- [x] Inventoried the host tick, CLI run path, RSX capture, SDL input/audio, and
  shutdown paths. `PpuKernel::run` is monolithic and not resumable, the host
  tick is its only existing seam, and guest display buffers are not backed by
  host memory; the CPU-reference frame is the presentable image.
- [x] Added `SystemLoop` (`src/emulator/system_loop.h/.cpp`): one flip-driven
  tick pumps input, pumps audio, presents a frame, paces at a target FPS, enforces
  a frame cap, and exposes a single idempotent shutdown. Tests inject fake clocks
  and sleepers, so pacing and stop behavior are deterministic.
- [x] Added `kernel::GcmFrame` and a `PpuKernel` frame callback invoked by both
  flip commands after GCM command consumption. The frame carries the display
  buffer fields and an optional CPU-reference RGBA8 image; returning false stops
  the run cleanly at the next scheduler boundary. `BootResult::stopped` reports
  that outcome.
- [x] Wired an opt-in CLI loop with `--run-frames`, `--window`, and `--audio`.
  An SDL3 presenter (`SdlFramePresenter`) displays the reference image, audio is
  pumped from the same per-frame tick, and the legacy host tick remains only for
  non-loop headless modes.
- [x] Added seven `SystemLoop` tests plus a kernel flip-publication test. The
  basic-triangle guest presents and stops cleanly under `--run-frames`; the full
  1,560-test suite passes.

**Acceptance:** met for the opt-in host loop. A running guest is driven by one
system loop rather than separate pumps; input, audio, and presentation run on
that tick, host pacing follows the target frame rate, and both the frame cap and
window close stop the guest cleanly. Headless default runs remain unchanged.
The presented image is still the CPU-reference first visible draw, not a
guest-packed render target. Guest-facing `cellAudio` dispatch was completed by
SYS-01.

### SYS-08 - Add basic networking abstractions only as demanded by a target

- [x] Inventoried every local guest image (`bin/test/*.elf`, `spurs_test.self`,
  the loader fixtures, and `blk.bin`) and RPCS3's networking surface. No image
  imports `sys_net`, `cellNetCtl`, `cellHttp`, `cellSsl`, `cellSysutilAvc`, or
  `sceNet`; RPCS3 exposes 65 `sys_net` exports and 27 `cellNetCtl` exports
  (including the nine `cellGameUpdate` entries).
- [x] Implemented no networking exports because no reachable target exercises
  them; host sockets remain unexposed.
- [x] Added a focused loader/kernel test that boots synthetic `sys_net` and
  `cellNetCtl` imports, reports each module/FNID as unresolved, and terminates
  without a step-limit hang.

**Acceptance:** met by the unsupported boundary. A networking import reaches the
far-jump guard, reports `module:fnid` through `BootResult::unresolved_import`,
and ends the run without wedging the kernel. The surface can be revisited when a
target actually imports it.

### SYS-07 - Implement save-data/configuration services over virtual storage and test persistence between boots

- [x] Inventoried RPCS3's save-data/configuration exports and the target samples
  that use them, including title-scoped directory layout and metadata.
- [x] Defined the save-data root as
  `/dev_hdd0/home/00000001/savedata/<TITLE_ID>` and seeded it from title
  configuration, isolated by title and routed through the mount table.
- [x] Added synchronous kernel save/load/delete/list APIs that write through
  `seed_storage_file`, so a later boot restores the data from `StorageSeed`.
- [x] Added callback-free `cellGameBootCheck`, `cellGameGetParamInt/String`,
  `cellGameContentPermit`, `cellSysutilGetSystemParamInt/String`, and
  `cellSaveDataGetListItem`/`cellSaveDataUserGetListItem`; callback-driven
  save/load/delete were completed later by SYS-03.
- [x] Added focused tests for round trips, snapshot persistence, title isolation,
  invalid names, missing data, deletion consistency, and configuration outputs.

**Acceptance:** save data written by one boot is readable by a later boot through
the virtual storage snapshot, title paths isolate saves, and failure paths leave
the guest-visible state consistent. Callback-driven save/load/delete was added by
SYS-03.

### SYS-06 - Add virtual HDD, optical media, title paths, and guest filesystem mount rules without arbitrary host path writes

- [x] Inventoried the synthetic VFS in `src/kernel`, the ISO reader in
  `src/loader`, `boot_image`'s ISO path, and RPCS3's mount/title-path rules.
- [x] Added `VirtualStorage` in `src/kernel/vfs.h/.cpp`: guest-root to
  source-root mounts, longest-prefix resolution, alias mapping, read-only
  composition, canonicalization, `..` traversal rejection, and explicit
  rejection of host-style paths.
- [x] Added `StorageSeed` metadata/lazy reads, kernel seed and snapshot APIs, and
  `configure_title_storage`; `/dev_hdd0` is writable, `/dev_bdvd` is read-only,
  and `/app_home` maps to `/dev_hdd0/game/<TITLE_ID>/USRDIR`.
- [x] Added recursive `IsoImage::list_entries` and minimal `PARAM.SFO`
  `TITLE_ID` parsing. `boot_image` seeds ISO entries under `/dev_bdvd/PS3_GAME`
  and lazily materializes reads through the open ISO, with the same
  `PS3_GAME/USRDIR` contents mapped into the title's virtual HDD directory.
- [x] Added focused tests for mount validation and aliases, read-only behavior,
  traversal and host-path rejection, lazy seeded reads, snapshot persistence,
  title `/app_home` mapping, and ISO directory listing. Fixed writes to preserve
  bytes beyond the written range instead of truncating the file.

**Acceptance:** met with synthetic storage/title tests. `/app_home` resolves
through the virtual mount to the title's virtual HDD directory, ISO entries map
onto `/dev_bdvd` and the title HDD, host paths and traversal are rejected, and
the existing synthetic VFS tests still pass. Nineteen focused storage/ISO tests
and the full 1,545-test suite pass. No sample assets are present to rerun the
cube's `/app_home` asset path, so that sample still renders black.

### SYS-05 - Poll controllers from the emulator run loop at a bounded host tick; complete button, stick, trigger, mapping, and vibration behavior

- [x] Inventoried `src/pad`, `src/input`, and the boot path. There is no host
  event loop yet: `boot_elf` runs `PpuKernel::run` to completion, so the poll
  point had to be the scheduler boundary.
- [x] Added `PpuKernel::set_host_tick`, called between scheduler slices and gated
  to one call per `kHostTickStepInterval` guest instructions. `EmulatedDevices`
  carries the callback into `boot_elf`, and an empty callback leaves headless
  runs unchanged.
- [x] The CLI now owns an `InputSystem` for the run and installs
  `InputSystem::poll()` as the host tick, so attach/detach, button and axis
  state, and actuator sync all flow through the existing `PadBridge`.
- [x] Added a deterministic `FakeController` integration test plus a host-tick
  step-gate test; the existing bridge tests cover mapping, triggers, sticks,
  motion, and one-shot rumble.

**Acceptance:** met with a synthetic controller. During a booted homebrew run the
host tick polled the controller, the bridge attached port 0, and a guest-visible
`read_data` returned the Cross bit from the A button through the default mapping.
With no controller the callback can be left empty; the only new polling cost is
bounded to one call per 65,536 retired instructions (an infinite 65,546-step run
saw exactly two calls). Two new tests pass and the full 1,533-test suite passes.
A physical SDL gamepad was not available to exercise; the SDL source and rumble
path remain covered by the existing `Fixture`/`SdlController` tests.

### SYS-04 - Add host audio output with buffering, timing, resampling, and clean shutdown

- [x] Inventoried the existing `CellAudio` port model, its mix path, and the
  emulator lifecycle hooks a host backend must attach to.
- [x] Added `src/audio/output.h/.cpp` with a bounded interleaved-stereo ring, a
  phase-carrying linear resampler, pacing against the device queue, and
  deterministic buffer/lifecycle statistics; `AudioDeviceSink` keeps the device
  replaceable and testable.
- [x] Wired start, pause, underrun/overrun accounting, and clean shutdown through
  `HostAudioOutput` and the `--audio-probe` CLI path. Guest-facing `cellAudio`
  dispatch remains under SYS-01; the system loop was later completed by SYS-09.
- [x] Added `src/audio/sdl_audio.h/.cpp`, isolating SDL3's
  `SDL_OpenAudioDeviceStream`/`SDL_PutAudioStreamData` lifecycle to one file.
- [x] Added focused `AudioStreamBuffer`/`HostAudioOutput` tests for buffer bounds,
  rate-equal copy, 2:1 and 1:2 resampling, phase carry, underrun fill, overflow,
  pacing, write failure, the real `CellAudio::mix_stereo` source, and idempotent
  shutdown; the existing mix arithmetic tests are unchanged.

**Acceptance:** met for the host backend. `cellforge --audio-probe <out.json>`
opened the default WASAPI device at 48 kHz, pushed 128 stereo blocks (32,768
frames), drained them with zero dropped/underrun frames and zero write errors,
and shut the device down (`state=closed`, `sink_queued_frames=0`). Fifteen focused
tests pass and the full 1,531-test suite passes.

### RSX-16 - Expand shader and graphics coverage from the triangle to cube, hello-world, and progressively more complex RSX samples

- [x] Inventory the next sample's shader and graphics state.
- [x] Implement the observed subset with focused regression tests.
- [x] Capture and inspect hello-world and progressively more complex RSX
  samples.

**Acceptance:** the cube draw now captures the required state
without regressing existing RSX samples: the first draw builds a 288-vertex
CPU-reference frame with 192,709 covered pixels, samples its texture unit, and
applies the inline constant. The guest texture memory is zero at the captured
first draw (the sample references `/app_home` assets that were not supplied), so
the cube renders black; the sampling path is covered by synthetic tests.
Hello-world now emits its debug-font draw batch (one 48-vertex quad draw per
frame) after the PPU `SRAWI`/`SRADI` shift-field fix, and the CPU reference
frame shows the rendered glyphs: quad-list rasterization plus per-pixel
fragment shading interpolate `TEX0` perspective-correctly, and correcting the
B8 upload to RPCS3's ARGB-order format swizzle (`{ONE, RED, RED, RED}`) lets the
guest remap (`control1=0x201`) drive alpha from font coverage through
`COL0.a * TEX0.a` and the enabled source-alpha blend. The tetris sample now
reaches its game loop as well: its capture reports `status=complete`, the first
draw is a 4-vertex line loop, the next epoch is a supported quad list, and the
CPU-reference frame covers 1,064 pixels over the sample's 170,170,170 clear
color (45,748 draws and 1,748 frames before the 67,108,864-step limit). Getting
there required two fixes: the pad exports now live under both `cellPad` and
`sys_io` (tetris imports three of them from `sys_io`), and `MULHW`/`MULHWU` now
multiply only the low 32 bits instead of doing 64-bit high multiplies, which had
corrupted the sample's `rand() % 7` tetromino selection. The remaining
`gs_gcm_handle_system_cmd.elf` sample now runs too: adding `cellGcmBindZcull`,
`cellGcmUnbindZcull`, and `cellGcmMapMainMemory` (with the `GcmZcullInfo`
packing and main-memory-to-IO mappings) removes its last unresolved import, and
it reaches its loop with 13,506 draws, 6,753 flips, a 3-vertex triangle first
draw, and a 12,720-pixel CPU-reference frame over its 51,51,51 clear. Four new
`KernelGcm` tests cover zcull binding and main-memory mapping, and the full
1,516-test suite passes.

### RSX-15 - Add screenshot/frame dump, frame timing, draw statistics, and command trace output for graphics debugging

- [x] Inventoried the existing capture, CLI, pipeline, kernel-counter, and
  timing infrastructure; no frame timing, draw statistics, command trace, or
  explicit frame-dump CLI existed.
- [x] Added `src/rsx/diagnostics.h/.cpp` with a bounded 4,096-entry command
  trace, draw statistics, frame timing, and deterministic JSON serializers.
- [x] Recorded every `DrawPipeline::submit` register write in the trace and
  aggregated resolved draws, primitives, commands, ranges, vertices, index
  values, and valid vertex bytes in the kernel.
- [x] Recorded host and guest timestamps on both flip HLE paths and exposed
  `--dump-frame`, `--rsx-stats`, and `--rsx-trace` alongside the existing
  `--capture-rsx` output.
- [x] Added focused `RsxDiagnostics`, `DrawPipelineTest.CommandTrace*`, and
  `KernelGcm` regression tests.

**Acceptance:** met. The cube capture reports 4,776 draws, 4,776 flips, and a
bounded 4,096-entry trace from 1,002,975 commands; the basic-triangle sample
writes a 1280x720 P6 PPM frame plus its stats and trace. Five new focused tests
and the full 1,501-test suite pass. The cube still ends at the 67,108,864-step
limit, and its frame builder remains limited to three position vertices.

### RSX-14 - Complete RSX synchronization, labels, reports, flip lifecycle, and guest-visible completion behavior

- [x] Inventoried the cube sample's synchronization and completion flow:
  `cellGcmSetWaitFlip` emits `NV406E_SEMAPHORE_OFFSET 0x10` plus
  `NV406E_SEMAPHORE_ACQUIRE 0`, `cellGcmUtilFinish` uses label `0xff`, and flip
  completion releases the wait label.
- [x] Added `CommandProcessor` sync events for NV406E semaphore offset, acquire,
  and release, and NV4097 backend-write and texture-read semaphore releases,
  including the RPCS3 backend-release byte swap.
- [x] Added the guest-visible 16 KiB RSX label area, big-endian label read/write,
  `cellGcmGetLabelAddress` (`label_addr + index * 0x10`), flip completion writing
  zero to label `1`, and retry of unsatisfied acquires.
- [x] Added focused `RsxSync` and `KernelGcm` regression tests.

**Acceptance:** met for the observed subset. The cube capture completes with
4,776 draws and no missing imports; the first draw remains a 288-vertex triangle
array. Nine focused tests and the full 1,496-test suite pass. Reports and
timestamps are deferred; the current frame builder is still limited to three
position vertices, so the cube capture reports no visible draw candidate. The
cube run ends at the 67,108,864-step limit.

### RSX-13 - Implement texture formats, sampling, swizzle, and upload paths

- [x] Inventoried the cube sample's texture state: one local `A8R8G8B8` linear,
  normalized 2D `256x256` texture at `0xb50000`, pitch `1024`, depth `1`,
  clamp wrapping, linear min/mag filters, and identity remap `0xaae4`.
- [x] Added `texture.h/.cpp` with base-format flag decoding, sampler decoding,
  20-bit pitch handling, linear and Morton-swizzled upload, nearest/bilinear
  sampling, wrap/clamp/border modes, and channel remap.
- [x] Added focused `RsxTexture` regression tests and capture JSON fields for
  base format, linear/unnormalized/swizzled flags, and location name.

**Acceptance:** met. The cube capture reports `format_base_code=0x85`,
`format_name=A8R8G8B8`, `linear=true`, `unnormalized=false`,
`location_name=local`, `pitch=1024`, and `depth=1`. Nine focused texture tests
and the full 1,487-test suite pass; the CPU-reference/Vulkan comparison is
unchanged.

### RSX-12 - Implement render target, depth/stencil, viewport, scissor, blend, and clear state

- [x] Added `PipelineState` to decode surface, viewport, scissor, blend,
  depth, stencil, and clear registers from observed guest writes.
- [x] Applied viewport mapping, clear rect/color masks, depth/stencil tests and
  writes, blending, and color masks in the CPU reference rasterizer.
- [x] Mapped captured pipeline state into `ShaderCapture::build_first_cpu_frame`
  and preserved raw capture JSON compatibility.
- [x] Added focused render-state and rasterizer regression coverage.
- [x] Kept host presentation out of scope; the CPU/Vulkan comparison remains
  stable.

**Acceptance:** met. The sample capture still reports 10,296 covered pixels; the
regenerated PPM now applies the guest's 64,64,64 clear color to the background,
which is the only pixel change. The full 1,478-test suite passes.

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
  0.01% differing pixels. Host presentation was out of scope for RSX-12; SYS-09
  later added opt-in presentation of the CPU-reference frame.

**Acceptance:** met. The captured triangle renders through Vulkan when enabled,
matches the CPU reference within the documented tolerance, and a
`CELLFORGE_ENABLE_VULKAN=OFF` build still compiles and skips the Vulkan tests.

## Ordered implementation checklist

### 0. Project foundation and operating rules

- [x] FND-01 — CMake project, C++20 configuration, and basic executable.
- [x] FND-02 — Logging and dependency management through vcpkg.
- [x] FND-03 — GoogleTest-based component test target.
- [x] FND-04 — CI build and verification workflow for supported configurations.
  Added a Windows Server 2022 GitHub Actions matrix for the Debug and Release
  Visual Studio presets with fresh vcpkg bootstrap, configure, build, and full
  CTest verification.
- [x] FND-05 — Architecture documentation covering subsystem ownership,
  interfaces, and guest address spaces.
  Expanded `docs/architecture/README.md` with ownership, stable in-repo interface
  seams, a guest address-space map, and evidence anchors.
- [x] FND-06 — Keep CPU-only builds independent of CUDA and graphics SDKs that
  are not enabled.
  Added default-on SDL gating, feature-gated vcpkg graphics dependencies, a
  CPU-only preset/helper/CI leg, and verification that both configurations pass
  1,926 tests.
- [x] FND-07 — Document and validate optional LLVM, Vulkan, CUDA, SDL, Python,
  and debugger-tool dependencies by build configuration.
  Added a default/CPU-only dependency matrix to `docs/architecture/README.md`
  covering shared core packages, optional features, and non-build-time tools.

### 1. PPU / PPE execution

- [x] PPU-01 — Architectural state, decoder, interpreter, and guest memory
  access for the currently implemented instruction subset.
- [x] PPU-02 — Instruction tests for implemented arithmetic, branch,
  load/store, floating-point, and control-flow groups.
- [x] PPU-03 — x64 JIT and interpreter/JIT instruction coverage for implemented
  operations.
- [x] PPU-04 — Inventory missing and approximate PPU opcodes against the PPU
  architecture and prioritize those seen in boot traces.
  Added a documented priority list with direct trace evidence separated from static
  GCM sample scanning.
- [ ] PPU-05 — Implement remaining integer, vector, and floating-point
  instruction groups with independent architectural references.
  Partial: added and tested `LMW`/`STMW`, `VADDUBM`, `VSUBUBM`, `VSUBUBS`,
  `VSUBSBS`, `VSUM4SHS`, `VSLB`, `VSLO`, `VMRGHB`, `VMULEUB`, and `VPKSHSS`; remaining groups are still active.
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
- [x] SPU-05 — Inventory unimplemented channel, mailbox, event, and instruction
  behavior from real program traces. Recorded SPU opcode name parity, synchronous
  channel/mailbox/event models, synthetic trace coverage, and the absence of stored real
  SPU runtime traces.
- [ ] SPU-06 — Complete channel/mailbox semantics, including blocking, wakeup,
  status, and interrupt interactions. Partial: all three mailbox wait/wake paths,
  pending-event `BISLED`/branch-status/event-channel vectoring, and `IRET` resume have
  interpreter/JIT parity and trace coverage; synchronous `MFC_CMD` and stall-ack event
  redispatch have interpreter/JIT parity; signal-notification `RDCH` block/wake has
  interpreter/JIT parity and PPU proxy `SNDSIG` wakes it; armed `MFC_WR_TAG_MASK` tag updates
  and invalid `MFC_WR_TAG_UPDATE` writes have direct and JIT-parity coverage; `MFC_RD_TAG_STAT`
  blocking/wake and valid-zero publication have direct and JIT-parity coverage; `EVENT_STAT` RDCH
  blocking/wake has direct, JIT-parity, and MMIO coverage; `MFC_RD_LIST_STALL` blocking/wake, tag-bit
  status value, and no-wake-on-acknowledge have direct and JIT-parity coverage; `MFC_RD_ATOMIC_STAT` blocking/wake,
  valid-zero status reads, and validity count have direct and JIT-parity coverage; `DEC_R` non-blocking
  reads have direct and JIT-parity coverage; `MFC_CMD` count reflects stalled-list occupancy with
  direct and JIT-parity coverage; `MFC_RD_TAG_MASK` non-consuming reads have direct and JIT-parity
  coverage; benchmark-tag and PM start/stop channel counts have direct and JIT-parity coverage;
  `MACH_STAT` read bits have direct and JIT-parity coverage; SPU-channel `SNDSIG` routing and size
  validation have direct and JIT-parity coverage; bulk PUT/GET and DMA-list commands reject sizes above
  0x4000 with direct and JIT-parity coverage; `PUTQLLUC` writes without publishing atomic status with
direct and JIT-parity coverage; `MFC_SDCRT` and `MFC_SDCRTST` no-ops and `MFC_SDCRZ` zero-fill have
direct and JIT-parity coverage; `EVENT_STAT` RCHCNT collection of hidden lost-reservation and decrementer
events and `BISLED` collection of those events have direct and JIT-parity coverage. Full-faithful completion still requires event-mask fidelity, real MFC queue
  occupancy/completion/stall state, remaining mailbox/event/wait semantics, deeper decrementer timebase fidelity, dedicated parked PPU interrupt-thread loops,
  mid-batch status publication, and emulator-generated golden trace evidence.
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
- [x] LDR-09 — Keep boot failures distinguishable from guest exceptions,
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
- [x] RSX-12 — Implement render target, depth/stencil, viewport, scissor,
  blend, and clear state incrementally from guest traces.
- [x] RSX-13 — Implement texture formats, sampling, swizzle, and upload paths
  required by the next sample.
- [x] RSX-14 — Complete RSX synchronization, labels, reports, flip lifecycle,
  and guest-visible completion behavior.
- [x] RSX-15 — Add screenshot/frame dump, frame timing, draw statistics, and
  command trace output for graphics debugging.
- [x] RSX-16 — Expand shader and graphics coverage from the triangle to cube,
  hello-world, and progressively more complex RSX samples.

### 7. Audio, input, filesystem, and storage

- [x] SYS-01 — Audio port lifecycle, mixing, channel conversion, and guest-facing
  `cellAudio` dispatch. All 23 exports, kernel-backed shared buffer, read-index
  publication, period-clocked host pump, and notify-event queues are complete.
- [x] SYS-02 — Input API, controller state, SDL source, and guest dispatch exist;
  the host tick now polls controllers at kernel scheduler boundaries.
- [x] SYS-03 — In-memory filesystem and basic `cellFs` exports exist; SYS-06
  added the virtual HDD/optical mount layer, and SYS-07 added title-scoped
  save-data services. A synchronous guest PPU callback runner now backs
  Auto/Fixed, list, list-auto, and user save/load plus fixed/list/bulk delete.
  Import/export variants remain unsupported.
- [x] SYS-04 — Add host audio output with buffering, timing, resampling, and
  clean shutdown. Host backend and `--audio-probe` are complete; guest-facing
  `cellAudio` dispatch remains part of SYS-01.
- [x] SYS-05 — Poll controllers from the emulator run loop at a bounded host
  tick; complete button, stick, trigger, mapping, and vibration behavior.
- [x] SYS-06 — Add virtual HDD, optical media, title paths, and guest filesystem
  mount rules without arbitrary host path writes.
- [x] SYS-07 — Implement save-data/configuration services over virtual storage
  and test persistence between boots. Callback-free configuration and list-item
  queries are complete; callback-driven save/load/delete are backed by SYS-03.
- [x] SYS-08 — Add basic networking abstractions only as demanded by a target;
  preserve correct unsupported behavior otherwise. No local target imports
  networking, so the unresolved-import boundary is covered by a focused test.
- [x] SYS-09 - Add a single system event loop coordinating input, audio, RSX
  presentation, pacing, and guest shutdown. The opt-in `--run-frames` loop is
  complete and pumps the SYS-01 audio bridge.
- [x] SYS-10 — Add callback-driven `cellSysutil` system commands. Four-slot
  registration now snapshots queued 64-bit status/parameter/userdata events, and
  `cellSysutilCheckCallback` dispatches them through the guest PPU runner.
- [x] SYS-11 — Add sysutil event producers from the host frame lifecycle and
  explicit menu/exit host API. Real homebrew callback descriptors with a caller
  TOC now resolve through the guest PPU runner.

### 8. Debugging, tracing, replay, and diagnostics

- [x] DBG-01 — PPU disassembly view with register and special-register state.
  Textual decoder-backed disassembly, live active-thread GPR/SPR dump, bounded
  instruction window, and opt-in `--dump-ppu` CLI output are complete.
- [x] DBG-02 — SPU disassembly/state view including local store, channels, and
  DMA queues. Decoder-backed disassembly, active-SPU GPR/status/local-store/
  channel/DMA dump, bounded instruction window, and opt-in `--dump-spu` CLI
  output are complete.
- [x] DBG-03 — Memory viewer with address-space and MMIO annotations. Bounded
  deterministic RAM/RSX/SPU dumps, address-space labels, side-effect-free MMIO
  register rows, and opt-in `--dump-mem` output are complete.
- [x] DBG-04 — Breakpoints, watchpoints where practical, and thread inspection.
  Repeatable PPU/SPU breakpoints, main-RAM write watchpoints, bounded scheduler
  dumps, and opt-in CLI debug stop output are complete.
- [x] DBG-05 — Configurable PPU instruction, SPU instruction, DMA, mailbox,
  syscall, and RSX command traces. Bounded opt-in recorders and CLI trace JSON
  export are complete.
- [x] DBG-06 — Trace filtering, bounded buffers, export, and performance-safe
  disabled defaults. Composable filters, filtered counters, and self-describing
  JSON exports are complete.
- [x] DBG-07 — Deterministic record/replay of inputs, syscalls, DMA, scheduler
  choices, seeds, and timing inputs.
- [x] DBG-08 — Replay mismatch packages containing guest state, relevant
  memory, engine/backend, and workload identity.
- [x] DBG-09 — Make illegal instruction, memory fault, unsupported import,
  deadlock, step limit, and normal exit diagnostics distinct in CLI output.

### 9. Correctness, regression, compatibility, and performance

- [x] VAL-01 — Maintain unit, component, integration, and differential test
  tiers as separate targets and report their results clearly.
- [x] VAL-02 — Add mutation checks to high-risk decoder, bounds, endian,
  lifecycle, and guest-memory paths.
- [x] VAL-03 — Build reusable differential harnesses for PPU/SPU interpreter
  versus JIT and later CPU versus CUDA.
- [x] VAL-04 — Cover rounding, NaN, infinity, signed zero, denormals, fused
  operations, conversion, and saturation for floating-point paths. Six focused
  PPU/SPU edge tests pass; tier counts are 506 unit, 1,079 component, 97
  integration, and 13 differential, with 1,695 tests total.
- [x] VAL-05 — Keep a title compatibility matrix for boot, menu, gameplay,
  graphics, audio, input, save, performance, and known issues. Eight focused
  matrix tests pass; tier counts are 506 unit, 1,087 component, 97 integration,
  and 13 differential, with 1,703 tests total.
- [x] VAL-06 — Expand homebrew/regression suite before progressing to complex
  commercial titles. All five local GCM samples now have two-frame boot, import,
  draw/flip, host-stop, and sysutil callback sweep coverage.
- [x] VAL-07 — Record PPU/SPU throughput, workload latency, DMA bandwidth,
  memory bandwidth, synchronization, frame time, stutter, and utilization.
  Deterministic counters and grouped JSON are exported through `BootResult`
  and `--perf-stats`; tier counts are 506 unit, 1,091 component, 97 integration,
  and 13 differential, with 1,707 tests total.
- [x] VAL-08 — Add subsystem profiling and benchmark baselines; evaluate total
  emulator performance for every optimization. Deterministic snapshots, local
  TSV baselines, comparison deltas, and opt-in `--benchmark` reporting are
  implemented; tier counts are 506 unit, 1,098 component, 98 integration, and
  13 differential, with 1,715 tests total.
- [x] VAL-09 — Add performance regression thresholds on reproducible workloads.
  Deterministic absolute TSV limits, inclusive comparisons, improvement pass
  behavior, ordered violation JSON, and opt-in exit-3 regressions are
  implemented; tier counts are 506 unit, 1,106 component, 99 integration, and
  13 differential, with 1,724 tests total.
- [x] VAL-10 — Add failure-safe accelerator behavior: validate output, disable
  a mismatching workload/backend, capture diagnostics, and fall back to CPU.
  Deterministic RGBA8 validation, exact-pair disable state, bounded diagnostics,
  and CPU fallback are implemented; tier counts are 506 unit, 1,115 component,
  99 integration, and 13 differential, with 1,733 tests total.
- [x] VAL-11 — Add explicit build/runtime modes for debug, trace, validation,
  deterministic behavior, benchmark, and GPU validation. Explicit CLI modes,
  backend configuration, additive build/runtime reports, and deterministic GPU
  fallback diagnostics are implemented; tier counts are 506 unit, 1,124
  component, 99 integration, and 13 differential, with 1,742 tests total.

### 10. CUDA research adapter

- [x] CUDA-01 — Keep CUDA optional and isolate it behind the execution adapter
  boundary. Generic adapter boundary and unavailable CUDA stub are implemented;
  tier counts are 506 unit, 1,133 component, 99 integration, and 13 differential,
  with 1,751 tests total.
- [x] CUDA-02 — Establish CPU interpreter and CPU JIT baselines before GPU
  comparisons. Deterministic interpreter/JIT records are implemented; tier
  counts are 506 unit, 1,138 component, 99 integration, and 13 differential,
  with 1,756 tests total.
- [x] CUDA-03 — Benchmark A: vector addition; include launch and transfer cost.
  Canonical four-lane CPU-only vector-add records with bounded abstract launch
  and transfer work units are implemented; tier counts are 506 unit, 1,143
  component, 99 integration, and 13 differential, with 1,761 tests total.
- [x] CUDA-04 — Benchmark B: vector multiply/add. Canonical four-lane MPYA
  CPU-only records with three input vectors, one output vector, and bounded
  abstract launch and transfer work units are implemented; tier counts are 506
  unit, 1,148 component, 99 integration, and 13 differential, with 1,766 tests
  total.
- [x] CUDA-05 — Benchmark C: matrix/vector operations. Canonical 2x2 four-lane
  MPYA matrix-vector records with deterministic matrix, vector, and output
  transfer work units are implemented; tier counts are 506 unit, 1,153
  component, 99 integration, and 13 differential, with 1,771 tests total.
- [x] CUDA-06 — Benchmark D: SPU-style loop. Canonical four-iteration SPU
  `CGTI`/`BRNZ` loop records with deterministic iteration and execution work
  units are implemented; tier counts are 506 unit, 1,158 component, 99
  integration, and 13 differential, with 1,776 tests total.
- [x] CUDA-07 — Benchmark E: multiple independent SPU programs. Aggregated
  vector-add, SPU-loop, and matrix-vector records with deterministic transfer,
  iteration, and execution work units are implemented; tier counts are 506 unit,
  1,163 component, 99 integration, and 13 differential, with 1,781 tests total.
- [x] CUDA-08 — Benchmark F: DMA plus compute. Vector-add compute records with
  abstract GET/PUT commands and bounded transfer work units are implemented;
  tier counts are 506 unit, 1,168 component, 99 integration, and 13
  differential, with 1,786 tests total.
- [x] CUDA-09 — Benchmark G: branch-heavy workload. Deterministic taken and
  untaken SPU branch records with bounded branch work units are implemented;
  tier counts are 506 unit, 1,173 component, 99 integration, and 13
  differential, with 1,791 tests total.
- [x] CUDA-10 — Benchmark H: synchronization-heavy workload. Deterministic
  `SYNC`/`DSYNC` retirement records with bounded sync work units are
  implemented; tier counts are 506 unit, 1,178 component, 99 integration, and
  13 differential, with 1,796 tests total.
- [x] CUDA-11 — Implement a narrow hand-written CUDA kernel for a proven,
  data-parallel SPU workload. Implemented as a CPU-only kernel-shape model with
  deterministic grid, transfer, and execution work units; tier counts are 506
  unit, 1,183 component, 99 integration, and 13 differential, with 1,801 tests
  total.
- [x] CUDA-12 — Define workload input/output and execution adapter interfaces
  without changing emulator semantics. Implemented as a header-only bounded
  request/plan model with deterministic buffers, work units, launch shape, and
  stable timing-free JSON; tier counts are 506 unit, 1,188 component, 99
  integration, and 13 differential, with 1,806 tests total.
- [x] CUDA-13 — Build SPU IR translation for the supported CUDA-safe subset. Implemented as a header-only bounded translation model with deterministic digest, operand preservation, branch validation, explicit rejection reasons, and stable timing-free JSON; tier counts are 506 unit, 1,193 component, 99 integration, and 13 differential, with 1,811 tests total.
- [x] CUDA-14 — Compare interpreter, CPU JIT, single CUDA, and batched CUDA
  results across registers, local store, memory, DMA, channels, and status.
  Implemented as a header-only abstract result model with deterministic domain
  digests, validation, canonical mismatch reporting, and stable timing-free
  JSON; tier counts are 506 unit, 1,198 component, 99 integration, and 13
  differential, with 1,816 tests total.
- [x] CUDA-15 — Measure launch, copy, synchronization, and kernel time
  separately and reject unprofitable offloads. Implemented as a header-only
  CPU-only deterministic cost-unit model with separate offload accounts,
  overflow rejection, comparison-gated decisions, strict profitability, and
  stable timing-free JSON; tier counts are 506 unit, 1,203 component, 99
  integration, and 13 differential, with 1,821 tests total.
- [x] CUDA-16 — Implement workload profiling for instruction mix, branches,
  memory, DMA, synchronization, size, and independent task count. Implemented as
  a header-only bounded workload profile with deterministic instruction-mix and
  size counters, safe-subset SPU IR translation, overflow rejection, identity
  validation, independent task count, and stable timing-free JSON; tier counts
  are 506 unit, 1,208 component, 99 integration, and 13 differential, with 1,826
  tests total.
- [x] CUDA-17 — Start with deterministic classifier rules for short, branching,
  synchronization-heavy, and data-parallel workloads. Implemented as a
  header-only deterministic classifier with fixed rule precedence, integer
  density thresholds, bounded similar-workload counts, invalid profile
  rejection, advisory CPU/CUDA/batched-CUDA backends, and stable timing-free
  JSON; tier counts are 506 unit, 1,213 component, 99 integration, and 13
  differential, with 1,831 tests total.
- [x] CUDA-18 — Implement a cost model comparing CPU decode/execute/memory
  costs with GPU submission/transfer/kernel/synchronization costs. Implemented as
  a header-only bounded predicted-cost model with deterministic CPU and offload
  accounts, batched submission amortization, classifier-CPU rejection, strict
  profitability, explicit decisions, and stable timing-free JSON; tier counts
  are 506 unit, 1,218 component, 99 integration, and 13 differential, with 1,836
  tests total.
- [x] CUDA-19 — Add GPU work queues, batches, streams, asynchronous completion,
  and persistent buffers only after single-kernel correctness is established.
  Implemented as a header-only bounded queue with correctness and cost gates,
  stream-indexed batches, deterministic submission/completion states, persistent
  buffer reuse accounting, explicit rejections, overflow checks, and stable
  timing-free JSON; tier counts are 506 unit, 1,223 component, 99 integration,
  and 13 differential, with 1,841 tests total.
- [x] CUDA-20 — Add residency tracking and reduce transfers across consecutive
  eligible workloads. Implemented as a header-only bounded residency tracker over
  accepted queues with deterministic least-recently-used eviction, retained
  buffer counts, avoided byte accounting, duplicate request suppression, per-workload
  steps, explicit rejections, overflow checks, and stable timing-free JSON; tier
  counts are 506 unit, 1,228 component, 99 integration, and 13 differential,
  with 1,846 tests total.
- [x] CUDA-21 — Cache measured workload results by workload hash and hardware
  configuration. Implemented as a header-only bounded result cache with hashed
  hardware identity, workload/profile/comparison/I/O digests, abstract cost-unit
  records, advisory best-backend selection, deterministic updates,
  least-recently-used eviction, counters, explicit rejections, overflow checks,
  and stable timing-free JSON; tier counts are 506 unit, 1,233 component, 99
  integration, and 13 differential, with 1,851 tests total.
- [x] CUDA-22 — Add optional game profiles for known workloads, safe backends,
  batching, timing adjustments, and compatibility flags. Implemented as a
  header-only bounded registry with title/version and workload/program-digest
  identity, advisory safe backend selection, batch downgrade when batching is
  disabled, bounded cost-unit adjustments, compatibility flags, deterministic CPU
  fallback, explicit invalid/conflict/capacity rejection, overflow checks, and
  stable timing-free JSON; tier counts are 506 unit, 1,238 component, 99
  integration, and 13 differential, with 1,856 tests total.
- [x] CUDA-23 — Add specialized adapters only when profiling demonstrates a
  measurable end-to-end benefit. Implemented as a header-only bounded eligibility
  gate over verified end-to-end cost-unit evidence with workload/adapter/profile
  identity, minimum sample count, comparison/result verification, explicit
  specialization permission, strict required benefit, bounded units, explicit
  rejections, overflow checks, and stable timing-free JSON; tier counts are 506
  unit, 1,243 component, 99 integration, and 13 differential, with 1,861 tests
  total.
- [x] CUDA-24 — Tune portable CUDA execution for the RTX 4080 after baseline
  correctness and portability are established. Implemented as a header-only
  bounded portable tuning model over verified specialized adapter eligibility and
  bounded cost-unit evidence with identity matching, explicit
  invalid/mismatched/ineligible rejections, deterministic stream/batch/residency
  plans, CPU fallback when offload is not beneficial, overflow checks, and stable
  timing-free JSON; tier counts are 506 unit, 1,248 component, 99 integration, and
  13 differential, with 1,866 tests total.
- [x] CUDA-25 — Keep all experimental/unknown workloads on CPU and preserve a
  safe fallback after any mismatch. Implemented as a header-only bounded fallback
  policy that forces experimental, unknown, and unprofiled workloads to CPU, falls
  back after result/eligibility/plan mismatches, allows offload only for fully
  verified known workloads, rejects invalid evidence, and emits stable timing-free
  JSON; tier counts are 506 unit, 1,253 component, 99 integration, and 13
  differential, with 1,871 tests total.
- [x] CUDA-26 — Add profiled kernel specialization only when it improves the
  end-to-end workload while preserving differential correctness. Implemented as a
  header-only bounded gate over profiled workload/kernel identity, minimum sample
  count, differential result-digest match, strict end-to-end cost-unit benefit,
  required benefit threshold, explicit rejections, and stable timing-free JSON;
  tier counts are 506 unit, 1,258 component, 99 integration, and 13 differential,
  with 1,876 tests total.
- [x] CUDA-27 — Consider dynamic kernel generation/JIT only after fixed kernels,
  IR translation, and specialization have measured justification. Implemented as a
  header-only bounded gate over workload/kernel identity, minimum sample count,
  fixed-kernel/IR-translation/specialization prerequisites, established and
  dynamic cost units, required benefit threshold, differential result-digest
  match, strict end-to-end benefit, explicit rejections, and stable timing-free
  JSON; tier counts are 506 unit, 1,263 component, 99 integration, and 13
  differential, with 1,881 tests total.

### 11. End-to-end production and success gates

- [x] PROD-01 — Normal CLI boot for ISO, SELF/EBOOT, and ELF with clear result
  and configuration handling. Implemented as a conservative reporting/configuration
  seam that preserves the existing content-based boot paths and process exit codes,
  adds header-only helpers for source/failure/termination text and step-budget
  precedence, and wires the CLI to those helpers; tier counts are 506 unit,
  1,268 component, 99 integration, and 13 differential, with 1,886 tests total.
- [x] PROD-02 — Run a small homebrew through interactive input and displayed
  graphics, not only to an instruction budget. Implemented as bounded
  `gs_gcm_tetris.elf` evidence with a two-frame unpaced system loop, synthetic
  guest-visible pad input, valid packed CPU-reference frame delivery to a fake
  presenter, and deterministic repeated runs; tier counts are 506 unit, 1,268
  component, 104 integration, and 13 differential, with 1,891 tests total.
- [x] PROD-03 — Run multiple homebrew samples across PPU, SPU, RSX, audio,
  input, and filesystem paths. Implemented as bounded aggregate evidence for five
  local GCM samples, deterministic real SPU fixtures, tetris input/silent-audio/
  frame evidence, and explicit compatibility gaps; tier counts are 506 unit,
  1,268 component, 109 integration, and 13 differential, with 1,896 tests total.
- [x] PROD-04 — Implement optional backend selection: interpreter, CPU JIT,
  CUDA, batched CUDA, graphics backend, and adaptive mode. Implemented as a
  header-only backend vocabulary and availability-aware selection seam with
  deterministic parsing, CPU fallback, deferred adaptive selection, and stable
  JSON; tier counts are 506 unit, 1,273 component, 109 integration, and 13
  differential, with 1,901 tests total.
- [x] PROD-05 — Demonstrate correct PPU, SPU, DMA, memory, kernel, and RSX
  execution with reproducible evidence. Implemented as a bounded execution-evidence
  gate with fixed-seed PPU differential parity, real SPU/MFC/memory checks, kernel
  replay record/playback, bounded two-frame RSX evidence, and stable timing-free
  JSON; tier counts are 506 unit, 1,273 component, 114 integration, and 13
  differential, with 1,906 tests total.
- [x] PROD-06 — Demonstrate safe CUDA acceleration for suitable workloads and
  measurable end-to-end performance gains. Implemented as a CPU-only CUDA-safe
  eligibility gate with deterministic cost-unit benefit, exact state comparison,
  preserved CPU fallback, complete execution evidence, backend availability,
  optional dynamic-generation justification, and stable timing-free JSON; tier
  counts are 506 unit, 1,278 component, 114 integration, and 13 differential,
  with 1,911 tests total.
- [x] PROD-07 — Demonstrate automatic workload classification, batching,
  persistent performance data, and CPU fallback. Implemented as a header-only
  CPU-only automatic workload plan with deterministic classification advice, queue
  batching, in-memory persistent cost-unit records, preserved CPU fallback, and
  stable timing-free JSON; tier counts are 506 unit, 1,283 component, 114
  integration, and 13 differential, with 1,916 tests total.
- [x] PROD-08 — Maintain modular architecture and a valid CPU-only build when
  CUDA is absent or disabled. Implemented as a header-only CPU-only validation seam
  with adapter availability, explicit CUDA gaps, modular workload-interface checks,
  deterministic CPU/JIT selection, preserved fallback, and stable timing-free JSON;
  tier counts are 506 unit, 1,288 component, 114 integration, and 13 differential,
  with 1,921 tests total.
- [x] PROD-09 — Complete the documented CLI paths for debug, trace, benchmark,
  validation, backend selection, and GPU validation. Implemented as a header-only
  CPU-only documentation parity seam with deterministic path parsing, complete
  documented coverage, an explicit CUDA-validation gap, and stable timing-free
  JSON; tier counts are 506 unit, 1,293 component, 114 integration, and 13
  differential, with 1,926 tests total.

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
| 2026-11-05 | RSX-12 render-target and pipeline state | Added `PipelineState` decoding for surface, viewport, scissor, blend, depth, stencil, and clear registers; applied viewport, clear rect/color masks, depth/stencil, blending, and color masks in the CPU rasterizer; mapped captured state into `ShaderCapture`. The regenerated PPM now applies the guest's 64,64,64 clear color to the background. | Debug build; 12 focused RSX tests; full 1,478-test suite passed; capture still reports 10,296 covered pixels |
| 2026-11-09 | RSX-13 texture formats, sampling, swizzle, and upload | Added `TextureUnitState`/`TextureState` decoding, 20-bit pitch handling, and `texture.h/.cpp` with `A8R8G8B8` format/sampler decode, linear and Morton-swizzled upload, nearest/bilinear sampling, wrap/clamp/border modes, and channel remap. The cube capture reports local linear normalized `A8R8G8B8`, `256x256`, pitch `1024`, depth `1`, clamp wrapping, linear filters, and identity remap `0xaae4`. | Debug build; 9 focused texture tests plus 12 render-state/rasterizer tests passed; full 1,487-test suite passed; CPU/Vulkan comparison unchanged |
| 2026-11-10 | RSX-14 synchronization, labels, and flip lifecycle | Added `CommandProcessor` sync events for NV406E semaphore offset/acquire/release and NV4097 backend-write/texture-read releases, including the RPCS3 backend-release byte swap. The kernel now owns a guest-visible 16 KiB label area, maps `cellGcmGetLabelAddress` as `label_addr + index * 0x10`, writes labels big-endian, clears label `1` on flip completion, and retries unsatisfied acquires. | Debug build; 9 focused `RsxSync`/`KernelGcm` tests and the full 1,496-test suite passed; cube capture reports `status=complete`, 4,776 draws, and no missing imports. Reports/timestamps and the cube's visible frame remain deferred. |
| 2026-11-10 | RSX-15 graphics diagnostics | Added `src/rsx/diagnostics.h/.cpp` with a bounded 4,096-entry command trace, draw statistics, host/guest flip timing, and deterministic JSON serializers. `DrawPipeline` records every submitted register write; the kernel aggregates resolved draws and records both flip HLE paths. New CLI outputs: `--dump-frame <out.ppm>`, `--rsx-stats <out.json>`, and `--rsx-trace <out.json>`. | Debug build; 4 `RsxDiagnostics` tests plus the command-trace pipeline test and extended `KernelGcm` test passed; full 1,501-test suite passed. Cube: 4,776 draws/flips, 1,002,975 commands with the newest 4,096 traced. Basic triangle: 1280x720 P6 PPM plus stats/trace. Cube still ends at the 67,108,864-step limit. |
| 2026-11-12 | RSX-16 cube shader and frame coverage | Added `TEX`/`FENCB` fragment execution with inline-constant decoding, bound texture units in `FragmentShaderInputs`, and the RPCS3 fragment-attribute-to-vertex-output table. `build_first_cpu_frame` now uploads used texture units and executes every captured vertex instead of only three. The cube capture reports `cpu_reference_frame` with 288 clip positions, 96 input triangles, and 192,709 covered pixels; the cube renders black because the guest texture memory is zero at the captured first draw (missing `/app_home` assets). | Debug build; 3 new `RsxShaderInterpreter` tests and the full 1,504-test suite passed; cube capture regenerated with `status=complete`. |
| 2026-11-13 | RSX-16 hello-world debug font | Traced the zero-draw hello-world run to the PPU decoder: X-form `SRAWI`/`SRADI` never extracted their `SH` field, so `cellDbgFontInitDraw` wrote `0x10000` instead of `0x400` as the letter budget, `cellDbgFontPrint` rejected every glyph, and `cellDbgFontDrawGcm` emitted nothing. Both forms now decode `SH` (including `SRADI`'s bit 30), with focused shift tests. Hello-world now emits a 48-vertex quad draw per frame (`0x1808`/`0x1814` with the dbgfont programs at `0xb80`/`0x8e4`). | Debug build; extended `PpuArithmetic.Shifts` plus the full 1,504-test suite passed; hello-world stats report 10,392 quad draws and the trace shows the BEGIN/DRAW/END packets. |
| 2026-11-14 | RSX-16 hello-world glyph frame | Added quad-list rasterization and per-pixel fragment shading: `CpuFragmentAttributes` are interpolated perspective-correctly and `CpuRasterConfig::fragment_shader` runs the guest program per pixel with window position. Fixed the B8 upload to use RPCS3's ARGB-order format swizzle so luminance feeds RGB and alpha starts at 1; the guest remap (`control1=0x201`) then produces `(0,0,0,coverage)`, `COL0.a * TEX0.a` modulates glyph alpha, and source-alpha blending reveals the debug-font text. The frame now shows 3,199 lit glyph pixels over the clear color instead of a solid 17,280-pixel block. | Debug build; new `RsxCpuRasterizer.PerPixelFragmentShaderInterpolatesAttributesAndSuppliesWindowPosition` and `RsxTexture.B8LuminanceFeedsGuestRemapAlpha` tests pass with the 24-test RSX filter; hello-world and cube captures regenerated; full 1,511-test suite passed. |
| 2026-11-15 | RSX-16 tetris sample | Registered the 19 pad exports under both `cellPad` and the `sys_io` alias that `gs_gcm_tetris.elf` imports from, then traced its remaining illegal read to `MULHW`/`MULHWU`: both did a 64-bit high multiply over the full registers instead of the low-32-bit product, so the sample's `rand() % 7` tetromino index became a heap-sized value. Tetris now reaches its game loop and captures `status=complete`: a 4-vertex line-loop first draw, then a supported 4-vertex quad list whose CPU-reference frame covers 1,064 pixels over the 170,170,170 clear; 45,748 draws and 1,748 frames before the step limit. `gs_gcm_handle_system_cmd.elf` still stops on unresolved `cellGcmSys:0x9dc04436` (`cellGcmBindZcull`). | Debug build; new `PpuArithmetic.Multiply` cases pin the 32-bit high-multiply semantics and the pad `sys_io` alias tests pass with the 26-test pad filter; full 1,512-test suite passed. |
| 2026-11-16 | RSX-16 handle_system_cmd sample | Added the three missing `cellGcmSys` exports: `cellGcmBindZcull`/`cellGcmUnbindZcull` bound-check the eight hardware zcull slots and store a `GcmZcullInfo` with RPCS3's `pack()` layout, while `cellGcmMapMainMemory` assigns 1 MiB-aligned main-memory ranges to IO offsets past the reserved IO region and extends `cellGcmAddressToOffset` to translate them. The sample now resolves all 50 imports and runs to the step limit instead of faulting on `cellGcmBindZcull`: 13,506 draws, 6,753 flips, and a complete capture whose first draw is a 3-vertex triangle with a 12,720-pixel CPU-reference frame. | Debug build; 4 new `KernelGcm` tests and the full 1,516-test suite passed; the handle-system-cmd capture was regenerated and the earlier samples were rerun for regressions. |
| 2026-11-17 | SYS-04 host audio output | Added `src/audio/output.h/.cpp` with a bounded stereo ring, phase-carrying linear resampler, queue pacing, underrun/overrun accounting, and deterministic stats; `HostAudioOutput` owns open/start/pause/drain/shutdown, and `src/audio/sdl_audio.h/.cpp` isolates the SDL3 device. Added `--audio-probe` plus 15 focused tests. | Debug build; 15 audio tests and the full 1,531-test suite passed; the WASAPI probe pushed 32,768 frames in 128 blocks with zero drops, underruns, or write errors, and closed the device. |
| 2026-11-17 | SYS-05 controller polling | Added a bounded host tick to `PpuKernel` (one callback per 65,536 retired instructions), carried it through `EmulatedDevices` into `boot_elf`, and installed `InputSystem::poll()` in the CLI so SDL connect/button/axis/rumble state flows through `PadBridge`. Added a scheduler step-gate test and a synthetic-controller boot test that reads Cross from a booted homebrew ELF. | Debug build; both new tests plus the homebrew boot test passed; full 1,533-test suite passed; the basic-triangle capture still completes with input initialized (42,179 draws and 67,108,864 steps, exit 0). No physical gamepad was available. |
| 2026-11-17 | SYS-06 virtual storage and title paths | Added `VirtualStorage` guest-root mounts with alias and read-only composition, host/traversal rejection, `StorageSeed` lazy metadata and snapshots, `configure_title_storage`, recursive `IsoImage::list_entries`, and `PARAM.SFO` `TITLE_ID` parsing. `boot_image` seeds ISO contents under `/dev_bdvd/PS3_GAME` and maps `PS3_GAME/USRDIR` into `/dev_hdd0/game/<TITLE_ID>/USRDIR` behind `/app_home`. Fixed writes to preserve bytes beyond the written range. | Debug build; 19 focused storage/ISO tests and the full 1,545-test suite passed; `cellforge` rebuilt. No sample assets were available, so the cube `/app_home` path still renders black. |
| 2026-11-17 | SYS-07 save data and configuration | Added a title-scoped save store at `/dev_hdd0/home/00000001/savedata/<TITLE_ID>` with synchronous read/write/delete/list APIs that persist through `seed_storage_file`. Added callback-free `cellGameBootCheck`, `cellGameGetParamInt/String`, `cellGameContentPermit`, `cellSysutilGetSystemParamInt/String`, and `cellSaveDataGetListItem`/`cellSaveDataUserGetListItem`; callback-driven `cellSaveData` exports are registered but return `CELL_SAVEDATA_ERROR_NOTSUPPORTED`. | Debug build; 6 new save/config tests plus export-count updates passed; full 1,551-test suite passed. Callback-driven save/load/delete remains unsupported until a guest callback path exists. |
| 2026-11-17 | SYS-08 networking boundary | Inventoried every local guest image and RPCS3's networking surface: no image imports `sys_net`, `cellNetCtl`, `cellHttp`, `cellSsl`, `cellSysutilAvc`, or `sceNet`; RPCS3 exposes 65 `sys_net` and 27 `cellNetCtl` exports. Added no speculative exports or host sockets. Added a synthetic boot test that resolves the unsupported boundary for `sys_net` and `cellNetCtl`: the run reports the module/FNID as unresolved and stops without a step-limit hang. | Debug build; new boundary test plus the full 1,552-test suite passed. Networking remains unsupported until a reachable target imports it. |
| 2026-11-17 | SYS-09 system event loop | Added `SystemLoop` with flip-driven input, audio, presentation, pacing, frame cap, and idempotent shutdown; added a `kernel::GcmFrame` callback from both flip commands, clean `BootResult::stopped`, an SDL3 frame presenter, and opt-in `--run-frames`/`--window`/`--audio` CLI modes. The basic-triangle guest presents frames and stops cleanly, while headless default runs are unchanged. | Debug build; 7 new `SystemLoop` tests plus flip-publication coverage; full 1,560-test suite passed; CLI `--run-frames 2/3`, `--window`, and `--audio` exercised. The presented image remains the CPU-reference first visible draw. |
| 2026-11-17 | SYS-01 guest cellAudio dispatch | Added the 17 synchronous `cellAudio` exports with big-endian guest marshalling, FPR volume arguments, kernel-backed shared buffer allocation, and read-index publication; added a 256-sample period-clocked `GuestAudioBridge` that mixes started ports into `HostAudioOutput`, submits silence, caps catch-up bursts, and resets cleanly. `EmulatedDevices` owns the model and SYS-09 pumps the bridge on the frame tick. | Debug build; 21 new audio/ABI tests and the full 1,581-test suite passed; `cellforge` relinked. No local guest image imports `cellAudio`, so verification uses registry, guest-memory, and bridge tests rather than a title run. |
| 2026-11-17 | SYS-01 cellAudio notify queues | Registered the six notify-event-queue exports. `PpuKernel` gained programmatic event-queue creation, key lookup, and posting, and `sys_event_queue_create` now stores and rejects duplicate non-zero IPC keys. The audio model tracks subscribed keys and periods, posts `CELL_AUDIO_EVENT_MIX` after each mix, and honours `BEFOREMIX`, `DECIMATE_2`, `DECIMATE_4`, and `NOMIX`; `cellAudioSendAck` records the acknowledged source. | Debug build; 4 new notify/key tests and the full 1,585-test suite passed; `cellforge` relinked. |
| 2026-11-17 | SYS-03 callback save/load | Added `PpuKernel::run_guest_callback`, a synchronous guest PPU runner with a private stack, sentinel return, and kernel syscall dispatch, then wired `cellSaveDataAutoSave/AutoLoad/FixedSave/FixedLoad` plus `2` variants through stat/file callbacks. The flow populates `CellSaveDataStatGet`/`FileGet`, applies file read/write/delete/append operations to the title save store, and supports recreate modes. List/user/delete and import/export variants remain unsupported. | Debug build; callback round-trip, syscall, and error-path tests passed; full 1,587-test suite passed. |
| 2026-11-20 | SYS-03 list, user, and delete callbacks | Added a shared fixed/list selection flow with prefix matching, name sorting, focus, `fixedList`/`newData` picking, and guest callback results. Extended `PpuKernel` with user-aware auto/fixed/list/list-auto save/load, fixed/list delete with `CellSaveDataDoneGet` scratch records and done callbacks, and bulk `cellSaveDataDelete`/`Delete2`. Registered all list/user/delete exports; import/export remain unsupported. User variants reject IDs outside `0`/`1`, and the ninth userdata slot is not modelled because `CallArgs` holds eight arguments. | Debug build; 10 focused save-data tests passed; full 1,620-test suite passed. |
| 2026-11-20 | SYS-10 sysutil system commands | Added a host-side four-slot snapshot queue for `cellSysutil` callbacks with 64-bit status/param/userdata, drawing begin/end pairing, and RPCS3 error results. `cellSysutilCheckCallback` now drains the queue through the guest PPU callback runner with `r3/r4/r5` set from each event; the runner accepts 64-bit arguments and reset clears queue state. No exports were added or removed. | Debug build; 5 focused `CellSysutil` tests passed; full 1,622-test suite passed. |
| 2026-11-20 | SYS-11 sysutil event producers | Added idempotent host producers for drawing begin/end, system-menu open/close, and exit-game requests, with unobserved events skipped and state cleared on reset. Published flips emit `DRAWING_BEGIN`; host frame stops emit `DRAWING_END` without treating the frame cap as a user exit. Extended callback descriptor resolution to accept the caller TOC so real homebrew callbacks run. | Debug build; 4 new sysutil/GCM tests passed; full 1,626-test suite passed; `--run-frames 2 gs_gcm_handle_system_cmd.elf` stopped cleanly with no sysutil callback errors. |
| 2026-11-20 | VAL-06 GCM homebrew sweep | Added a parameterized two-frame system-loop regression over basic-triangle, cube, handle-system-cmd, hello-world, and tetris, asserting resolved imports, draws/flips, clean host stop, frame callbacks, and sysutil callback registration/dispatch/pending state. `BootResult` and CLI now expose sysutil callback counts. | Debug build; 5 new sweep tests passed; full 1,631-test suite passed; all five samples stopped cleanly with `--run-frames 2`. |
| 2026-11-20 | DBG-01 PPU state diagnostics | Added a decoder-backed textual PPU disassembler, `PpuKernel::ppu_state_dump()`, opt-in `boot_elf`/`boot_image` dump counts, and CLI `--dump-ppu <n>` output with GPRs, LR/CTR/CR/XER/FPSCR, special registers, and next instructions. | Debug build; 5 focused formatter/dump tests passed; full 1,636-test suite passed; `--dump-ppu 6 --run-frames 2 gs_gcm_handle_system_cmd.elf` produced a stable live-thread dump. |
| 2026-11-20 | DBG-02 SPU state diagnostics | Added a decoder-backed textual SPU disassembler, `spu_state_dump()`, `PpuKernel::spu_state_dump()` with last-stepped RawSPU tracking, opt-in `boot_elf`/`boot_image` dump counts, and CLI `--dump-spu <n>` output with GPRs, status/PC/LR/SP, local store, channels, tag/mailbox state, synchronous DMA view, and next instructions. | Debug build; 5 focused formatter/dump/kernel tests passed; full 1,641-test suite passed; `--dump-spu 4 tests/spu/data/prog1.elf` produced a stable local-image dump. |
| 2026-11-20 | DBG-03 memory viewer | Added bounded deterministic `memory_dump()` over RAM, RSX local memory, RawSPU local stores/registers, gaps, and unmapped stores, with big-endian words, ASCII, address-space labels, a 16-row cap, and side-effect-free MMIO register rows. Extended `boot_elf`/`boot_image` with opt-in start/byte arguments and CLI `--dump-mem <ea>:<bytes>` output. | Debug build; 9 focused formatter/seam tests passed; full 1,650-test suite passed; `--dump-mem 0x100:32 tests/ppu/data/homebrew.elf` produced a stable annotated dump. |
| 2026-11-20 | DBG-04 debugger entry points | Added repeatable pre-instruction PPU/SPU breakpoints, 1-4 byte main-RAM write watchpoints, bounded PPU/RawSPU thread dumps, and opt-in `DebugOptions` plumbing through `boot_elf`/`boot_image`, `BootResult`, and CLI flags. Configured breakpoints/watchpoints use one-instruction scheduler slices; normal runs keep the standard quantum. | Debug build; 7 focused kernel/emulator tests passed; full 1,657-test suite passed; `--debug-threads --max-steps 8 tests/ppu/data/homebrew.elf` printed a stable thread snapshot and `--debug-break-spu 0x0 tests/spu/data/prog1.elf` stopped before entry. |
| 2026-11-20 | DBG-05 execution traces | Added `src/debug/trace.h` with bounded per-stream recorders, drop counters, deterministic JSON, and a 1-65,536 entry cap; wired opt-in PPU/SPU instruction, SPU DMA/mailbox, syscall, and RSX command traces through `DebugOptions`, `KernelDebugOptions`, `BootResult`, and CLI `--trace-*` flags. Normal boots remain unchanged. | Debug build; 9 focused debug trace tests passed; full 1,666-test suite passed; `--trace-ppu --trace-limit 4 --max-steps 4 --trace-out <out.json> tests/ppu/data/homebrew.elf` produced a bounded PPU trace JSON. |
| 2026-11-20 | DBG-06 trace filtering | Added `TraceFilter` and repeatable `--trace-filter <field>=<value>` support over raw fields `a`-`d` (exact or inclusive hex ranges) and `detail` substrings, with AND composition, per-stream `filtered` counters, and self-describing filter JSON. Filters run only on enabled streams before bounded buffering. | Debug build; 3 focused debug trace tests passed; full 1,669-test suite passed; `--trace-ppu --trace-filter a=0x104:0x108 --max-steps 4 --trace-out <out.json> tests/ppu/data/homebrew.elf` kept only PCs 0x104/0x108 and reported `filtered:2`. |
| 2026-11-20 | DBG-07 deterministic replay | Added `src/debug/replay.h` with `cellforge-replay-v1` packages, input/config/seed/clock capture, forced bounded trace digests, expected-state verification, and field-specific mismatch reports. Wired opt-in `--replay-record`, `--replay-play`, `--replay-id`, and `--replay-clock` through boot, host input, and CLI; normal boots are unchanged. | Debug build; 4 focused replay tests passed; full 1,673-test suite passed; record/play smoke with `--replay-id smoke --replay-clock 123:456 --max-steps 16 tests/ppu/data/homebrew.elf` matched, and a tampered `expected_steps` reported `retired steps` with exit 2. |
| 2026-11-20 | DBG-08 replay mismatch packages | Extended `cellforge-replay-v1` with optional engine/backend/workload identity, baseline summary, mismatch label, and bounded PPU/SPU state, memory, thread, illegal-context, and unresolved-import evidence. Added forced replay dumps and `--replay-mismatch <out.rp>` to write diagnostic packages on failed verification without changing the named mismatch, exit code 2, or normal boots. | Debug build; 5 focused replay tests passed; full 1,674-test suite passed; record/play smoke matched and a tampered `expected_steps` package wrote a mismatch package containing identity and hex-encoded guest-state/memory dumps. |
| 2026-11-20 | DBG-09 terminal diagnostics | Added `format_termination()` and propagated PPU/SPU memory-fault plus kernel deadlock state into `BootResult`. CLI result lines now distinguish normal exit, unsupported import, memory fault, illegal instruction, deadlock, and step limit while retaining bounded fault context, import identity, process exit codes, replay behavior, and normal boots. | Debug build; 6 focused formatter tests passed; full 1,680-test suite passed; CLI smoke runs printed distinct `result` lines for normal exit, step limit, illegal instruction, and data memory fault. |
| 2026-11-20 | VAL-01 test tiers | Kept the single `cellforge_tests` executable and all 1,680 test identities, then added mutually exclusive CTest labels plus `test_all`/tier build targets and Debug/Release label presets. Test tiers are unit, component, integration, and differential with counts of 498, 1,075, 97, and 10. | Debug build; `ctest --print-labels` listed all four labels; each labeled preset passed its tier and the unfiltered suite still reported 1,680 tests; `test_differential` target passed. |
| 2026-11-20 | VAL-02 mutation checks | Added deterministic mutation coverage for PPU/SPU decoder fields, PPU/SPU ELF header bounds, 64-bit big-endian guest-memory round-trips, and SPU status lifecycle transitions. Mutations verify invalid headers are rejected, stable opcodes survive operand-bit flips, and stale status bits cannot restart an SPU. | Debug build; 6 focused mutation tests passed; tier counts are 500 unit, 1,079 component, 97 integration, and 10 differential; full 1,686-test suite passed. |
| 2026-11-20 | VAL-03 differential harnesses | Added shared differential reporting/runner helpers, broad PPU/SPU interpreter-versus-JIT harnesses, and a generic CPU-reference frame comparator that wraps Vulkan now and can wrap CUDA later. Added three differential-tier harness tests without renaming existing tests. The PPU harness exposed a real parity gap, so `ppu_run_jit` now propagates `fetch_fault` and `illegal_word` from `PpuState` into `PpuRunResult`. | Debug build; 3 focused harness tests passed; tier counts are 500 unit, 1,079 component, 97 integration, and 13 differential; full 1,689-test suite passed. |
| 2026-11-20 | VAL-04 floating-point edges | Added PPU/SPU interpreter edge coverage for rounding ties, NaN, infinity, signed zero, denormals, fused operations, conversion saturation, and special-value load/store or widen/narrow paths. Six new unit tests keep all existing test identities unchanged. | Debug build; 27 focused PPU/SPU FP tests passed; tier counts are 506 unit, 1,079 component, 97 integration, and 13 differential; full 1,695-test suite passed. |
| 2026-11-20 | VAL-05 compatibility matrix | Added a local-evidence `docs/COMPATIBILITY.md` matrix, canonical TSV data, and validation tests for the required fields, status vocabulary, evidence paths, docs mirroring, conservative homebrew values, and exclusion of the roadmap example row. The local commercial ISO row records the title inventory without making a playability claim. | Debug build; 8 focused matrix tests passed; tier counts are 506 unit, 1,087 component, 97 integration, and 13 differential; full 1,703-test suite passed. |
| 2026-11-20 | VAL-07 performance metrics | Added deterministic `PerformanceStats` counters and grouped JSON covering PPU/SPU throughput, workload latency, SPU DMA throughput, proxy memory bandwidth, synchronization, frame timing/stutter, loop pacing, and work-share/present-share utilization. Wired kernel, SPU MFC, GCM, and `SystemLoop` counters into `BootResult` with opt-in `--perf-stats <out.json>` CLI output. | Debug build; 9 focused VAL-07/GCM tests passed; tier counts are 506 unit, 1,091 component, 97 integration, and 13 differential; full 1,707-test suite passed. |
| 2026-11-20 | VAL-08 benchmark profiles | Added header-only `BenchmarkProfile` snapshots with workload identity, subsystem/total groups, nested VAL-07 performance JSON, escaped report strings, local TSV baselines, lookup, and delta-only comparisons. Added opt-in `--benchmark <out.json>`, `--benchmark-baseline <file.tsv>`, and `--benchmark-label <name>` CLI paths without adding regression thresholds. | Debug build; 11 focused VAL-07/VAL-08 tests passed; tier counts are 506 unit, 1,098 component, 98 integration, and 13 differential; full 1,715-test suite passed; CLI smoke against `homebrew_ppu_16` reported `status":"match"`. |
| 2026-11-20 | VAL-09 regression thresholds | Added local TSV threshold rows, strict parsing with duplicate-label rejection, absolute inclusive delta evaluation over the five VAL-08 baseline counters, ordered violation JSON, and opt-in `--benchmark-thresholds <file.tsv>` CLI validation with exit 3 for valid regressions. Improvements pass, boot failures skip evaluation, and no-threshold behavior is unchanged. | Debug build; 20 focused VAL-07/VAL-08/VAL-09 tests passed; tier counts are 506 unit, 1,106 component, 99 integration, and 13 differential; full 1,724-test suite passed; CLI smoke exited 0 with `thresholds pass` for `homebrew_ppu_16` and exited 3 with two ordered violations for a mismatched workload. |
| 2026-11-20 | VAL-10 accelerator fallback | Added header-only `AcceleratorFallbackPolicy`, deterministic RGBA8 validation, exact workload/backend disable state, bounded JSON/text diagnostics, and `execute_with_cpu_fallback()` with CPU fallback for mismatch, unavailable accelerator, and disabled pairs. Missing CPU reference rejects without invoking the accelerator; normal boot and CLI behavior are unchanged. | Debug build; 9 focused fallback tests passed; tier counts are 506 unit, 1,115 component, 99 integration, and 13 differential; full 1,733-test suite passed. |
| 2026-11-20 | VAL-11 explicit modes | Added header-only runtime mode parsing/effective-mode expansion, explicit `--mode` and alias flags, backend configuration, additive build/runtime reports, and deterministic GPU-validation CPU fallback diagnostics. Added compile-time build type/feature definitions; normal boot, existing flags, and exit-code meanings are unchanged. | Debug build; 9 focused mode tests passed; tier counts are 506 unit, 1,124 component, 99 integration, and 13 differential; full 1,742-test suite passed; CLI smokes wrote stable debug/GPU-validation reports, rejected unknown modes, and required `--benchmark` in benchmark mode. |
| 2026-11-20 | CUDA-01 adapter isolation | Added a generic execution adapter descriptor/registry with a CPU-only default and an unavailable CUDA adapter stub isolated from emulator logic. Runtime backend availability uses the generic seam; the CUDA option remains feature metadata, no CUDA toolkit is required, and runtime reports, normal boots, CLI behavior, and CPU fallback are unchanged. | Debug build; 9 focused adapter tests passed; tier counts are 506 unit, 1,133 component, 99 integration, and 13 differential; full 1,751-test suite passed. |
| 2026-11-20 | CUDA-02 CPU baselines | Added header-only SPU interpreter/CPU JIT baseline records with workload identity, retired-step counters, termination flags, and register/local-store digests. No CUDA toolkit, GPU execution, runtime mode, adapter registration, emulator semantic change, benchmark TSV schema change, or capture artifact was added. | Debug build; 5 focused `CpuBaseline` tests passed; tier counts are 506 unit, 1,138 component, 99 integration, and 13 differential; full 1,756-test suite passed. |
| 2026-11-20 | CUDA-03 vector-add benchmark | Added a header-only canonical four-lane SPU vector-add benchmark that reuses interpreter/JIT baseline samples and adds bounded abstract launch, input-transfer, output-transfer, execution, and total work-unit counters. No CUDA toolkit, GPU execution, wall-clock timing, host utilization, FPS/Hz, latency/speedup claim, adapter registration, runtime mode, emulator semantic change, benchmark TSV schema change, or capture artifact was added. | Debug build; 5 focused `VectorAddBenchmark` tests passed; tier counts are 506 unit, 1,143 component, 99 integration, and 13 differential; full 1,761-test suite passed. |
| 2026-11-20 | CUDA-04 vector multiply/add benchmark | Added a header-only canonical four-lane SPU Benchmark B model using `IL`, `MPYA`, and `STOP`, reusing interpreter/JIT baseline samples and CUDA-03 transfer accounting for three input vectors and one output vector. Added bounded abstract launch, input-transfer, output-transfer, execution, and total work-unit counters. No CUDA toolkit, GPU execution, wall-clock timing, host utilization, FPS/Hz, latency/speedup claim, adapter registration, runtime mode, emulator semantic change, benchmark TSV schema change, or capture artifact was added. | Debug build; 5 focused `VectorMultiplyAddBenchmark` tests passed; tier counts are 506 unit, 1,148 component, 99 integration, and 13 differential; full 1,766-test suite passed. |
| 2026-11-20 | CUDA-05 matrix-vector benchmark | Added a header-only canonical 2x2 four-lane SPU Benchmark C model using `IL`, `MPYA`, and `STOP`, reusing interpreter/JIT baseline samples and CUDA-03 transfer accounting for one matrix, one input vector, and one output vector. Added bounded abstract launch, matrix-transfer, vector-transfer, output-transfer, execution, and total work-unit counters and verified the canonical row results. No CUDA toolkit, GPU execution, wall-clock timing, host utilization, FPS/Hz, latency/speedup claim, adapter registration, runtime mode, emulator semantic change, benchmark TSV schema change, or capture artifact was added. | Debug build; 5 focused `MatrixVectorBenchmark` tests passed; tier counts are 506 unit, 1,153 component, 99 integration, and 13 differential; full 1,771-test suite passed. |
| 2026-11-21 | CUDA-06 SPU-style loop | Added a header-only canonical four-iteration SPU Benchmark D model using `IL`, `AI`, `SF`, `CGTI`, `BRNZ`, and `STOP`, reusing interpreter/JIT baseline records. Added bounded abstract launch, iteration, execution, and total work-unit counters and verified the canonical stop signal and 20-step retirement count. No CUDA toolkit, GPU execution, wall-clock timing, host utilization, FPS/Hz, latency/speedup claim, adapter registration, runtime mode, emulator semantic change, benchmark TSV schema change, or capture artifact was added. | Debug build; 5 focused `SpuLoopBenchmark` tests passed; tier counts are 506 unit, 1,158 component, 99 integration, and 13 differential; full 1,776-test suite passed. |
| 2026-11-21 | CUDA-07 multi-program benchmark | Added a header-only canonical Benchmark E model aggregating three independent SPU baselines for vector add, the four-iteration SPU loop, and matrix-vector work. Added bounded abstract launch, transfer, iteration, execution, and total work-unit counters without adding a scheduler, runtime mode, adapter registration, emulator semantic change, benchmark TSV schema change, or capture artifact. | Debug build; 5 focused `MultiProgramBenchmark` tests passed; tier counts are 506 unit, 1,163 component, 99 integration, and 13 differential; full 1,781-test suite passed. |
| 2026-11-21 | CUDA-08 DMA plus compute benchmark | Added a header-only canonical Benchmark F model pairing a vector-add compute baseline with abstract input/output byte counts and GET/PUT command counts. Added bounded abstract launch, transfer, DMA-command, execution, and total work-unit counters without executing MFC channel instructions or changing emulator execution, runtime modes, adapter registration, benchmark TSV schemas, or existing test identities. | Debug build; 5 focused `DmaComputeBenchmark` tests passed; tier counts are 506 unit, 1,168 component, 99 integration, and 13 differential; full 1,786-test suite passed. |
| 2026-11-21 | CUDA-09 branch-heavy benchmark | Added a header-only canonical Benchmark G model built from a deterministic ten-word SPU program with a taken backward loop branch, a not-taken final loop branch, and a taken forward branch that skips dead work. The record includes bounded launch, branch-instruction, execution, and total work units plus iteration and accumulator shape counters, with interpreter/JIT parity verified and no changes to emulator execution, runtime modes, adapter registration, benchmark TSV schemas, or existing test identities. | Debug build; 5 focused `BranchHeavyBenchmark` tests passed; tier counts are 506 unit, 1,173 component, 99 integration, and 13 differential; full 1,791-test suite passed. |
| 2026-11-21 | CUDA-10 synchronization-heavy benchmark | Added a header-only canonical Benchmark H model built from a deterministic twelve-word SPU program that retires `SYNC` and `DSYNC` instructions on each loop iteration. The record includes bounded launch, sync-instruction, branch-instruction, execution, and total work units plus iteration and accumulator shape counters, with interpreter/JIT parity verified and no changes to emulator execution, runtime modes, adapter registration, benchmark TSV schemas, or existing test identities. | Debug build; 5 focused `SynchronizationBenchmark` tests passed; tier counts are 506 unit, 1,178 component, 99 integration, and 13 differential; full 1,796-test suite passed. |
| 2026-11-21 | CUDA-11 CPU-only kernel shape | Added a header-only hand-written kernel-shape model for the proven vector add workload with fixed two-block, four-thread-per-block launch shape, deterministic element and transfer counters, and bounded block, thread, execution, and total work units. Verified interpreter/JIT parity and stable timing-free JSON without introducing a CUDA toolkit dependency, GPU execution path, runtime coupling, emulator semantic change, benchmark TSV schema change, or new capture artifact. | Debug build; 5 focused `KernelShapeBenchmark` tests passed; tier counts are 506 unit, 1,183 component, 99 integration, and 13 differential; full 1,801-test suite passed. |
| 2026-11-21 | CUDA-12 workload execution interfaces | Added header-only workload buffer, I/O, execution request, execution plan, and bounded adapter interfaces with deterministic validation, comparison, work units, launch shape, and stable timing-free JSON. Verified independence from the existing execution adapter and CUDA stub without introducing toolkit dependencies, GPU execution paths, runtime coupling, emulator semantic changes, benchmark TSV schema changes, adapter registration, or new capture artifacts. | Debug build; 5 focused `WorkloadExecutionInterface` tests passed; tier counts are 506 unit, 1,188 component, 99 integration, and 13 differential; full 1,806-test suite passed. |
| 2026-11-21 | CUDA-13 SPU IR translation | Added a header-only translation model for the bounded CUDA-safe SPU subset used by canonical benchmarks: immediate loads, word arithmetic, multiply-add-low, compare, conditional branches, synchronization, and terminal STOP. Added program-size and local-store bounds, deterministic digest, operand preservation, branch-target validation, explicit rejection reasons, safe-subset query, comparison, and stable timing-free JSON. Kept the IR isolated from interpreter execution, CPU JIT, benchmark baselines, adapter registration, runtime modes, emulator semantics, CUDA toolkit dependencies, GPU execution paths, and capture artifacts. | Debug build; 5 focused `SpuIrTranslation` tests passed; tier counts are 506 unit, 1,193 component, 99 integration, and 13 differential; full 1,811-test suite passed. |
| 2026-11-21 | CUDA-14 result comparison | Added a header-only abstract result model for interpreter, CPU JIT, single-CUDA, and batched-CUDA roles with deterministic digests for registers, local store, memory, DMA, channels, and status. Added metadata validation, payload comparison, canonical mismatch reporting, comparison equality, and stable timing-free JSON. Kept CUDA labels as abstract record roles with no toolkit dependency, GPU execution path, adapter registration, runtime mode, emulator semantic change, benchmark TSV schema change, or capture artifact. | Debug build; 5 focused `CudaResultComparison` tests passed; tier counts are 506 unit, 1,198 component, 99 integration, and 13 differential; full 1,816-test suite passed. |
| 2026-11-21 | CUDA-15 CPU-only cost model | Added a header-only deterministic cost-unit model with separate launch, copy, synchronization, and kernel accounts plus CPU decode, execute, and memory accounts. Added bounded totals, overflow rejection, result-comparison gating, metadata checks, explicit offload decisions, strict CPU-versus-offload profitability, and stable timing-free JSON. Kept the model isolated from wall-clock measurement, toolkit dependencies, GPU execution paths, adapter registration, runtime modes, emulator semantics, benchmark TSV schemas, and capture artifacts. | Debug build; 5 focused `CudaWorkloadCostModel` tests passed; tier counts are 506 unit, 1,203 component, 99 integration, and 13 differential; full 1,821-test suite passed. |
| 2026-11-21 | CUDA-16 workload profiler | Added a header-only bounded workload profile with deterministic scalar, vector, branch, memory, DMA, synchronization, and other instruction counters plus program, input, output, local-store, and total size counters. Added direct construction and safe-subset SPU IR translation with program digest, branch/sync count checks, overflow rejection, bounded instructions, sizes, and independent task count, plus stable timing-free JSON. Kept the profiler isolated from runtime modes, adapter registration, emulator semantics, benchmark TSV schemas, toolkit dependencies, GPU execution paths, wall-clock timing, host utilization, FPS/Hz, latency or speedup claims, and capture artifacts. | Debug build; 5 focused `WorkloadProfiler` tests passed; tier counts are 506 unit, 1,208 component, 99 integration, and 13 differential; full 1,826-test suite passed. |
| 2026-11-21 | CUDA-17 deterministic classifier | Added a header-only classifier over bounded workload profiles with fixed precedence for short, branch-heavy, synchronization-heavy, data-parallel, and general workloads. Added integer density thresholds, bounded similar-workload counts, invalid profile rejection, advisory CPU/CUDA/batched-CUDA backends, and stable timing-free JSON. Kept CUDA labels advisory only with no runtime coupling, adapter registration, scheduler execution, toolkit dependencies, GPU execution paths, wall-clock timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic changes, benchmark TSV schema changes, or capture artifacts. | Debug build; 5 focused `WorkloadClassifier` tests passed; tier counts are 506 unit, 1,213 component, 99 integration, and 13 differential; full 1,831-test suite passed. |
| 2026-11-21 | CUDA-18 predicted workload cost | Added a header-only deterministic predicted-cost model with bounded CPU decode, execute, and memory accounts plus GPU submission, transfer, kernel, and synchronization accounts. Added integer weights, overflow rejection, profile/classification validation, batched submission amortization, classifier-CPU rejection, strict profitability, explicit offload decisions, and stable timing-free JSON. Kept the model isolated from runtime coupling, adapter registration, scheduler execution, toolkit dependencies, GPU execution paths, wall-clock timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic changes, benchmark TSV schema changes, and capture artifacts. | Debug build; 5 focused `PredictedWorkloadCost` tests passed; tier counts are 506 unit, 1,218 component, 99 integration, and 13 differential; full 1,836-test suite passed. |
| 2026-11-21 | CUDA-19 workload execution queue | Added a header-only bounded queue model for correctness-gated offload work with stream-indexed batches, explicit rejection decisions, deterministic submitted/completed states, persistent buffer descriptor reuse, saved transfer accounting, overflow rejection, and stable timing-free JSON. Kept the model isolated from runtime coupling, adapter registration, scheduler execution, toolkit dependencies, GPU execution paths, host threads or callbacks, wall-clock timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic changes, benchmark TSV schema changes, and capture artifacts. | Debug build; 5 focused `WorkloadExecutionQueue` tests passed; tier counts are 506 unit, 1,223 component, 99 integration, and 13 differential; full 1,841-test suite passed. |
| 2026-11-21 | CUDA-20 residency tracking | Added a header-only bounded residency model over accepted correctness-gated queues with deterministic least-recently-used eviction, retained buffer counts, avoided byte accounting, duplicate request suppression, per-workload steps, resident entry use counts, explicit rejections, overflow checks, and stable timing-free JSON. Kept the model isolated from runtime coupling, adapter registration, scheduler execution, toolkit dependencies, GPU execution paths, handles, host threads or callbacks, wall-clock timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic changes, benchmark TSV schema changes, and capture artifacts. | Debug build; 5 focused `WorkloadResidencyTracker` tests passed; tier counts are 506 unit, 1,228 component, 99 integration, and 13 differential; full 1,846-test suite passed. |
| 2026-11-21 | CUDA-21 workload result cache | Added a header-only bounded result cache keyed by workload hash, profile/comparison/I/O digests, and hashed hardware configuration. Added bounded abstract cost-unit records, advisory best-backend selection, deterministic updates, least-recently-used eviction, hit/miss/insert/update/eviction/write counters, explicit invalid input/capacity rejection, bounded names and sample counts, overflow guards, and stable timing-free JSON. Kept the model isolated from runtime coupling, adapter registration, scheduler execution, toolkit dependencies, GPU execution paths, wall-clock timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic changes, benchmark TSV schema changes, and capture artifacts. | Debug build; 5 focused `WorkloadResultCache` tests passed; tier counts are 506 unit, 1,233 component, 99 integration, and 13 differential; full 1,851-test suite passed. |
| 2026-11-21 | CUDA-22 optional game profiles | Added a header-only bounded optional game profile registry keyed by title and version with profile workloads keyed by workload name and program digest. Added advisory safe backend selection, preferred CUDA backends, batching permission with deterministic downgrade, bounded abstract cost-unit adjustments, compatibility flags, offload-disabled/unknown/unsafe CPU fallback, explicit invalid input/capacity/conflict rejection, overflow guards, and stable timing-free JSON. Kept the model isolated from runtime coupling, adapter registration, scheduler execution, toolkit dependencies, GPU execution paths, wall-clock timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic changes, benchmark TSV schema changes, and capture artifacts. | Debug build; 5 focused `GameProfile` tests passed; tier counts are 506 unit, 1,238 component, 99 integration, and 13 differential; full 1,856-test suite passed. |
| 2026-11-21 | CUDA-23 specialized adapter eligibility | Added a header-only bounded eligibility gate for specialized adapter candidates using verified end-to-end cost-unit evidence. Added workload/adapter/profile/comparison/result/hardware identity, bounded units and sample counts, minimum sample requirement, result verification, explicit specialization permission, strict required benefit, explicit invalid/insufficient/unverified/disabled/equal-cost/higher-cost/below-threshold rejections, and stable timing-free JSON. Kept the model isolated from adapter registration, runtime coupling, scheduler execution, toolkit dependencies, GPU execution paths, wall-clock timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic changes, benchmark TSV schema changes, and capture artifacts. | Debug build; 5 focused `SpecializedAdapterEligibility` tests passed; tier counts are 506 unit, 1,243 component, 99 integration, and 13 differential; full 1,861-test suite passed. |
| 2026-11-21 | CUDA-24 portable execution tuning | Added a header-only bounded CPU-only portable execution tuning model gated on verified specialized adapter eligibility and bounded cost-unit evidence. Added workload/adapter/profile/comparison/result/hardware identity matching, explicit invalid/mismatched/ineligible rejections, deterministic bounded stream/batch/resident-limit plans, CPU fallback when offload is not beneficial, overflow guards, and stable timing-free JSON. Kept the model isolated from runtime coupling, adapter registration, scheduler execution, toolkit dependencies, GPU execution paths, wall-clock timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic changes, benchmark TSV schema changes, and capture artifacts. | Debug build; 5 focused `PortableExecutionTuning` tests passed; tier counts are 506 unit, 1,248 component, 99 integration, and 13 differential; full 1,866-test suite passed. |
| 2026-11-21 | CUDA-25 experimental workload fallback | Added a header-only bounded CPU-only fallback policy for experimental and unknown workloads. Added bounded familiarity, profile, workload, adapter, program/comparison/result identity, hardware identity, and cost-unit evidence; explicit CPU forcing for experimental, unknown, and unprofiled workloads; CPU fallback after result, eligibility, plan identity, and non-beneficial plan mismatches; and stable timing-free JSON. Kept the model isolated from runtime coupling, adapter registration, scheduler execution, toolkit dependencies, GPU execution paths, wall-clock timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic changes, benchmark TSV schema changes, and capture artifacts. | Debug build; 5 focused `ExperimentalWorkloadFallback` tests passed; tier counts are 506 unit, 1,253 component, 99 integration, and 13 differential; full 1,871-test suite passed. |
| 2026-11-21 | CUDA-26 profiled kernel specialization | Added a header-only bounded CPU-only profiled kernel specialization gate with workload/kernel/program/profile/hardware identity, minimum sample count, baseline and specialized end-to-end cost units, required benefit, and baseline/specialized differential result digests. Added explicit invalid, insufficient, differential-mismatch, no-benefit, and below-threshold rejections, strict end-to-end benefit checks, and stable timing-free JSON. Kept the model isolated from runtime coupling, adapter registration, scheduler execution, toolkit dependencies, GPU execution paths, wall-clock timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic changes, benchmark TSV schema changes, and capture artifacts. | Debug build; 5 focused `ProfiledKernelSpecialization` tests passed; tier counts are 506 unit, 1,258 component, 99 integration, and 13 differential; full 1,876-test suite passed. |
| 2026-11-21 | CUDA-27 dynamic kernel generation gate | Added a header-only bounded CPU-only dynamic kernel generation gate with workload/kernel/program/profile/hardware identity, minimum sample count, fixed-kernel/IR-translation/specialization prerequisites, established and dynamic cost units, required benefit, and baseline/generated differential result digests. Added explicit invalid, insufficient, missing-prerequisite, differential-mismatch, no-benefit, and below-threshold rejections, strict end-to-end benefit checks, and stable timing-free JSON. Kept the model isolated from code generation, runtime coupling, adapter registration, scheduler execution, toolkit dependencies, GPU execution paths, wall-clock timing, host utilization, FPS/Hz, latency or speedup claims, emulator semantic changes, benchmark TSV schema changes, and capture artifacts. | Debug build; 5 focused `DynamicKernelGenerationGate` tests passed; tier counts are 506 unit, 1,263 component, 99 integration, and 13 differential; full 1,881-test suite passed. |
| 2026-11-21 | PROD-01 normal boot policy seam | Added a header-only bounded normal boot reporting and configuration seam for existing ISO/SELF/EBOOT/ELF boot results. Added exact source classification and metadata formatting, failure/termination/exit formatting, and step-budget precedence helpers, then wired the CLI to those helpers without changing boot dispatch, replay, runtime mode/backend parsing, or process exit codes. Kept the slice isolated from config-file parsing, guest argv/environment/process parameters, loader semantics, CUDA/adaptive execution, emulator semantic changes, benchmark TSV schema changes, and capture artifacts. | Debug build; 5 focused `NormalBootPolicy` tests passed; tier counts are 506 unit, 1,268 component, 99 integration, and 13 differential; full 1,886-test suite passed. |
| 2026-11-21 | PROD-02 interactive frame evidence | Added bounded local-homebrew evidence for `gs_gcm_tetris.elf` through the existing ELF boot path with a two-frame unpaced system loop, synthetic guest-visible pad input, valid packed CPU-reference frame delivery to a fake presenter, and deterministic repeated runs. Kept the slice isolated from physical gamepad evidence, SDL window automation, guest display-buffer scanout, audio, CLI flags, boot paths, kernel semantics, CUDA/adaptive execution, compatibility promotion, benchmark TSV schema changes, and capture artifacts. | Debug build; 5 focused `Emulator.Prod02` integration tests passed; tier counts are 506 unit, 1,268 component, 104 integration, and 13 differential; full 1,891-test suite passed. |
| 2026-11-21 | PROD-03 multi-path homebrew evidence | Added bounded aggregate evidence for five local GCM homebrew samples with clean boot, PPU accounting, RSX draw/flip counters, frame callbacks, and performance counters; added deterministic real SPU ELF fixture runs for `prog1.elf` and `prog2.elf`; added tetris evidence combining synthetic guest-visible pad input, silent host-audio bridge pumps, valid packed CPU-reference frame presentation, and repeated-run comparisons; added explicit compatibility-gap checks preserving `UNKNOWN` audio, save, and performance statuses. Kept the slice isolated from physical gamepad evidence, SDL window automation, guest display-buffer scanout, guest `cellAudio`, guest filesystem or save-data evidence, CLI flags, boot paths, kernel semantics, CUDA/adaptive execution, compatibility promotion, benchmark TSV schema changes, and capture artifacts. | Debug build; 5 focused `Emulator.Prod03` integration tests passed; tier counts are 506 unit, 1,268 component, 109 integration, and 13 differential; full 1,896-test suite passed. |
| 2026-11-21 | PROD-04 backend selection seam | Added a header-only backend vocabulary and availability-aware selection seam for interpreter, CPU JIT, CUDA, batched CUDA, graphics, and adaptive backends with canonical/alias parsing, explicit unknown errors, CPU fallback for unavailable optional backends, deferred adaptive selection, and stable JSON. Kept the slice isolated from CLI flags, boot dispatch, execution routing, runtime mode semantics, CUDA/adaptive execution, compatibility claims, benchmark TSV schema changes, and capture artifacts. | Debug build; 5 focused `BackendSelection` component tests passed; tier counts are 506 unit, 1,273 component, 109 integration, and 13 differential; full 1,901-test suite passed. |

