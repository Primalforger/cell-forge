# CellForge

Research-grade PlayStation 3 emulator with hardware-adaptive CPU/GPU execution.

See `CellForge_Full_PS3_Emulator_Roadmap.md` (parent directory) for the full
roadmap, milestones, and development rules.

## Current state

Foundation is in place and the CPU/memory/kernel slices are implemented:

- CMake + vcpkg dependency management
- C++20
- Logging (spdlog)
- Unit testing (GoogleTest, 1471 tests)
- Basic CLI executable

Implemented so far:

- **PPU** â€” instruction decoder, interpreter, x64 JIT, ELF loader with ELFv1
  `.opd` entry resolution and PS3 process-parameter/import-stub boot
- **SPU** â€” decoder, interpreter, JIT, MFC/DMA, 256 KiB local store, the RawSPU
  control registers with their real proxy transfers, and a run-control lifecycle
  that starts, stops, and publishes `SPU_Status`/`SPU_NPC`
- **Memory** â€” 256 MiB main RAM, heap allocator, memory containers, shared
  memory mapper
- **Kernel** â€” 224 syscalls across threads, processes, synchronization,
  events, timers, filesystem, PRX, and `sys_game`; a deterministic
  cooperative thread scheduler; and the first `sysPrxForUser` entry points
  (`sys_initialize_tls`, `sys_time_get_system_time`,
  `sys_ppu_thread_get_id`, `sys_lwmutex_create`, `sys_process_exit`)
  registered as a guest-visible module
- **RSX** â€” NV40 command FIFO and decoder, a 64 KiB register file with
  dirty-range snapshots, the draw-call state machine that turns
  `BEGIN`/`END`-bracketed register writes into coalesced draw calls, the
  guest-visible DMA control block, vertex attribute layout and fetch, and
  the NV4097 `SET_VERTEX_DATA*` register decode, interleaved block assembly,
  vertex address resolution, the vertex data registers that tie them
  together, and the draw pipeline that resolves a `DrawCall` to real
  addresses. The command processor now drains a FIFO packet sequence through
  that pipeline, so a guest stream reaches resolved array and indexed draws
  without a test harness driving the register file by hand. Guest GCM callback
  and flip submissions now copy commands from emulated memory into this FIFO
  processor; the basic-triangle sample produces draw calls at runtime and now
  reaches a deterministic CPU-reference frame from its captured vertex and
  fragment state. A bounded CPU shader interpreter and triangle-list reference
  rasterizer are connected to guest draw output, and an optional Vulkan backend
  renders the same captured triangle offscreen for comparison; host
  presentation is still absent.

  One behaviour here was wrong until it was checked against
  `push_draw_parameter_change`, and it is the kind of thing that is easy to get
  backwards. Writes to `SET_VERTEX_DATA_BASE_OFFSET`,
  `SET_VERTEX_DATA_BASE_INDEX` and `SET_VERTEX_DATA_ARRAY_OFFSET` are **deferred
  when they happen inside a draw**: the register is rolled back to the latch and
  the value is reinserted as a barrier on the current range, so it takes effect
  from that range onward and vertices already emitted keep the old buffer. That
  is how a game rebinds a vertex buffer part way through a draw. Outside a draw
  the function returns *before* the rollback, so the write applies immediately.
  Draws are therefore resolved per range, not as a whole.

  A rebind with no vertices left after it cannot change the draw it was written
  in, but it still lands in the register file â€” the reference does this in
  `draw_clause::execute_pipeline_dependencies`, which calls `REGS(ctx)->decode`
  and so mutates the real registers rather than a per-draw scratch copy. The
  next draw therefore inherits it. `DrawPipeline::take_draws` writes the
  post-barrier state back after resolving each draw; the public `resolve()` stays
  a pure query, because a backend replaying a cached draw must not advance the
  state. Raising the change flag without moving the register would leave the
  renderer invalidating a cache for a base that never changed.

### How these were verified, and what that caught

Every item above is checked line-by-line against RPCS3 rather than reasoned out,
and a test that merely agrees with the implementation is not evidence. Three
claims that had been marked done turned out to be wrong when re-read against the
reference, in each case because a test had been written from the same wrong
assumption as the code:

- The index buffer's first element was offset by the index base offset register
  instead of the draw's first index. The two tests covering it asserted the
  wrong address, so they passed and hid the defect.
- A trailing vertex rebind raised its change flag and was then discarded, so the
  renderer would invalidate a cache for a base that never moved.
- `transform_rate_element_span` widened the end of a range to 64 bits and then
  folded it straight back, so a range ending past 2^32 reported a span billions
  wide.

The lesson worth keeping is that a test written from the same reading as the code
is not an independent check. Re-deriving each behaviour from the reference and
comparing the *two* implementations is what finds these. The interleaved block
assembly, the 1 MiB continuity walk, the 28-bit vertex offset mask, the FIFO
packet protocol and the transform-rate rules all survived that re-reading
unchanged, so the audit is a reason to trust those and not a reason to distrust
everything.

The MMIO slice produced two more instances of the same shape, both worth keeping
because both produced *plausible* results rather than obvious nonsense:

- Every `MmioInterp` test in the first draft addressed EA 0. In `lwz rD, d(rA)`,
  `rA == 0` does not mean "address by r0", it means no base register at all â€” and
  `run_inst` stages the instruction word at EA 0, so the tests read their own
  instruction back as data and compared it against the expected register value.
  Four of them failed on a value that *looked* like a plausible load result. They
  now go through a named `kBaseReg`.
- `Mmio.AnAccessStraddlingTheLocalStoreBoundary*` asserted that an access at
  `LS_SIZE - 3`, which spans the local store and the register half, is served as
  a local-store access. It is not: upstream the test is
  `offset + 3 < SPU_LS_SIZE`, which asks whether the *whole* access fits, so that
  address is a register access. The reasoning about which side of the comparison
  the start address falls on was simply wrong, and it was wrong in the direction
  that makes the implementation look more forgiving than the reference.

The second one survived a full green run and was caught only because a mutation
campaign ran afterwards. That is the argument for mutating new code rather than
trusting a passing suite: a `<=` in place of a `<` changes exactly one address in
the whole 512 MiB window, and no test happened to look at it until one did.

The SPU register slice added two more of the same kind, and one of them is the most
expensive single mistake in the repo's history so far â€” all 37 tests failed at once
for one reason:

- The test fixture built register addresses as `BASE + offset`. It should have been
  `BASE + RAW_SPU_PROB_OFFSET + offset`, because the `reg::` constants are offsets
  from the *register block*, which begins 0x40000 into the slot. Every access
  therefore landed in the local store, and since that is *reported* rather than
  served, all 37 tests failed together with `unmapped_local_store`. Useful only
  because it was loud: 37 identical failures pointing at one arithmetic slip is a
  much better failure than 37 scattered ones.
- Having fixed that, a comment claiming `SPU_RdSigNotify1` (0x1400C) and
  `SPU_RdSigNotify2` (0x1C00C) "sit past the slot's register block" turned out to be
  wrong, and it was wrong in the direction that *removed* a bounds check. Those
  offsets are measured from `RAW_SPU_PROB_OFFSET`, not from the slot base, so they
  land at 0x5400C and 0x5C00C and are comfortably inside slot 0. A test asserting
  the wrong arithmetic caught it, which then let the cross-slot bound in `offset_of`
  be *added* â€” a check the first draft had talked itself out of. Writing down why a
  bound is unnecessary is how you end up shipping without it; the arithmetic has to
  be pinned by a test, not by a comment.
- Two mutations of the 19-mutation SPU campaign survived, and both were test gaps
  rather than code gaps. `SPU_MBox_Status` byte 0 and byte 2 were asserted with both
  counts equal to 1, so swapping the two fields was invisible; and `SPU_RunCntl` had
  its stop request (0) never written, so dropping `|| value == kRunCntlStopRequest`
  changed nothing observable. Neither is the kind of thing that shows up in a code
  review, and both are the kind of thing a mutation pass finds in a minute.

The proxy-transfer slice added three, and the first is the subtlest mistake in
the SPU so far â€” it passed as a *direction bug* wearing a plausible costume:

- The direction test asserted that `GET|BARRIER|FENCE|START` (`0x4B`) transfers.
  It is not a command. The proxy *dispatch* switch matches the raw byte while only
  the *direction* derivation strips bits, and `0x4B` is in no dispatch case, so it
  is an illegal offset. Both halves were derived from the same sentence of
  reference prose and the test silently assumed the generous half applied
  everywhere. This is why the reference's `GETB`/`GETF`/`GETS` constants exist at
  all: the one-bit forms *are* the reachable ones, and masking is a read-side
  necessity rather than an admission rule.
- `AGetPastTheEndOfTheLocalStoreFaults` used `lsa = kLs - 4` with `size = 4` and
  called it out of bounds. `ls_base + size` there is exactly `0x40000`, and the
  test is `> kLsSize`, so it ends precisely *on* the boundary and is in bounds.
  Off-by-one reasoning about an inclusive end, in the direction that made the
  implementation look stricter than it is.
- Both bulk tests asserted bytes just outside the transfer window were
  untouched, having poisoned only the window itself â€” so the spill checks were
  comparing against memory the test had never written.

And again three mutations survived, all test gaps rather than code gaps. A
zero-sized transfer was exercised only at a *valid* address, so making the size
gate `!= 1` â€” which makes zero-size transfers bounds-checked, the opposite of the
reference â€” changed nothing observable. `SDCRZ`'s own bounds check and its
null-memory fault had no test at all, because the one `SDCRZ` test used a good
address with memory attached, which is the only case where either check does
nothing.

One subtlety from the proxy slice is worth restating here because both halves of it
are easy to get wrong: the proxy *dispatch* switch matches the raw command byte while
only the *direction* derivation strips bits. So `GET|BARRIER|FENCE|START` (`0x4B`) is
an illegal offset even though stripping those bits would have named a GET. The only
byte values that reach the transfer are ones the dispatch already lists -- which is
exactly why those variants have one of the bits set in the first place.

The run-control slice added two more of the "equivalent mutant" kind, both found the
same way -- by mutating rather than by reading:

- The `if (!state.halted)` guard at the top of `spu_run` looked free to drop. Starting
  an already-dead SPU and letting the loop immediately halt it again leaves RUNNING
  cleared and the NPC republished, so every field a test could read came out the same.
  The only thing lost was a status bit the start *discards* and the halt path does not
  restore, which is why the test stages `WAITING_FOR_CHANNEL` and asserts it survives.
- The interpreter/JIT parity test compared the published `status` and `npc` but not
  whether the stop request was *consumed*. A loop that exits without clearing it
  passes every published field and then kills the next run before it executes
  anything.

Three more slices closed seams rather than adding subsystems, and each found
something the unit tests had left implicit:

- **RSX FIFO to draw pipeline.** `CommandProcessor::next` pulls one register write
  and skips zero-length NOP packets, and `run` now routes every write through
  `DrawPipeline::submit` instead of only decoding it. The integration tests drive
  an array draw and an indexed draw from a real FIFO stream, plus a NOP that must
  not end the batch. `next` is public because a caller that owns pipeline state
  must not call `run` and bypass it.
- **ELFv1 entry descriptors.** `e_entry` can name an eight-byte `.opd` record
  rather than the first instruction. The loader resolves `{ code, rtoc }`, checks
  that `code` lies in an executable segment, and sets both `nia` and `r2`. A
  descriptor pointing into a non-executable segment is rejected before any memory
  is touched.
- **Import stubs.** A `PT_PS3_PRX_PARAM` segment carries a `.lib.stub` table. The
  loader now records each `(library, fnid, stub)` import and `boot_elf` binds the
  stub address to the device registry. A dispatched import resumes at `LR`, not
  at `stub + 4`, because the guest reached it with `bl`; normal host-owned export
  stubs still fall through. An unmatched call stops at the stub and reports
  `module:0xfnid`. This also exposed the `copy_state` bug: a booted thread was
  silently losing its far-jump table, which the import-boot test caught.
- **The first guest module surface, and an import-stub side effect.** The
  registry now carries a `sysPrxForUser` module with the TLS bootstrap, the
  system clock, and `sys_ppu_thread_get_id`. `sys_initialize_tls` builds the
  PPU64 layout (`0x30` zeroed system area, `0x7000` static-TLS window, thread
  pointer at `block + 0x7030`) and installs it in `r13`. Exports return
  `u64` because `sys_time_get_system_time` is microseconds, not an error code;
  the `u32&` overloads keep the older handlers unchanged.
- **Lwmutex creation, the PPU exception-handler stub, and process exit.** The
  `sysPrxForUser` surface now includes `sys_lwmutex_create`, which validates the
  recursive/protocol attributes, fills the `sys_lwmutex` control block in the
  reference order (`owner = 0xFFFFFFFF`, zero waiter/recursive count, attribute
  `recursive | protocol`, `sleep_queue = id`) and registers the kernel object.
  Syscall 988 (`sys_dbg_ppu_exception_handler`) is a `CELL_OK` stub. The
  `sys_process_exit` export stages the Lv2 exit syscall and lets the scheduler
  observe it, so a guest exit is a governed halt rather than a missing import.
- **ISO9660 + SELF boot.** `src/loader` now resolves a path through ISO9660
  directory records (case-insensitive, `;1` and `\` accepted), then parses the
  SELF container, selects the APP key by `se_flags`, decrypts metadata with
  AES-256-CBC, decrypts metadata headers and segment payloads with AES-128-CTR,
  inflates zlib segments, and reconstructs the embedded ELF. `boot_image` accepts
  an ISO, a SELF, or a plain ELF and reports `was_iso` / `was_self` plus the SELF
  revision and program type. AES has NIST block, CBC, and CTR vectors; ISO and
  SELF paths have synthetic end-to-end tests including compressed and truncated
  inputs. The APP key table is generated from RPCS3's `key_vault.cpp`; RPCS3 is
  GPLv2 and that provenance applies to the table.

  The sample then stopped at `lwz r9, 0(r2)` with `r2 = 0`. The TOC was not
  being lost by the TLS handler: a PSL1GHT import stub begins with
  `std r2, 0x28(r1)` and the caller reloads its TOC after the call. Intercepting
  at the stub skips that instruction, so the table must reproduce it. That save
  is now done only for loaded-image import stubs; synthesized export stubs have
  no prologue and must not touch the caller's stack. This is the same kind of
  seam as the `LR` resume: the instruction the guest does not execute still has
  an observable contract.

The import code was mutated in three places -- disabling the `LR` resume, dropping
the far-jump propagation, and gating off process-parameter parsing -- and every
mutant failed at least one test. Debug and Release both pass all 1439 tests.

With `sys_lwmutex_create` and `sys_process_exit` in place, the sample no longer
stops on an unresolved import. `gs_gcm_basic_triangle.elf` reports 36 imports
and runs 886 steps, then exits with code 1 through the guest's own
`sys_process_exit`; the retail `BLUS31405` ISO reports ISO9660, SELF revision
`0x001c`, program type 4, 5 segments, 16,753,276 loaded bytes, and 431 imports,
then exits with code 1 after 887 steps. Both are governed halts, not new
unresolved imports: the sample's two `sys_process_exit` call sites both load
`r3 = 1`, so the status is the guest's choice. `homebrew.elf` still exits 42 in
five steps.

Audio is modelled through its port lifecycle and mixdown rules but has no host
output backend; networking is not started (RPCS3 gives nothing to check it
against). The dispatch side of input is done end to end â€” the registry,
the `cellPad` registration, and the PPU far jump that carries a guest `bl` into
them â€” and a controller's state now reaches a handler through a real guest call.
What is still missing is the frame loop that calls `InputSystem::poll()`. Track B
(execution adapters, workload profiler, CUDA) is also outstanding.

## Deferred work

Deliberately parked, with the reason and the blocker noted so it can be picked
up cold. Items marked **unverified** need a fact confirmed against the
reference (the local RPCS3 checkout at `..\resources\rpcs3`) before any code
is written â€” do not guess these constants, because getting them wrong fails
silently rather than loudly.

### RSX

- **RESOLVED â€” RSX local memory base is `0xC0000000`.** Confirmed as
  `rsx::constants::local_mem_base` in `Emu/RSX/Utils/rsx_utils.h`, commented
  "known as constant", and now used by `src/rsx/rsx_address.cpp`. The earlier
  note that `cellGcmSys.cpp`'s `0x0E000000` was a candidate base was wrong:
  that one really is `gcmGetLocalMemorySize`, a *size*. Note this is the local
  memory (VRAM) window base, **not** the register page below.
- **RESOLVED â€” guest commands reach the RSX through the FIFO in main memory,
  not through MMIO.** The two remaining "unverified" items about a register page
  base and a DMA window offset were chasing a page that does not exist the way
  the note assumed. Three findings settle it:
  - PPU memory access in RPCS3 is not address-ranged for the RSX at all.
    `ppu_read_mmio_aware_u32` / `ppu_write_mmio_aware_u32`
    (`Emu/Cell/PPUThread.cpp:568-620`) only special-case RawSPU above
    `RAW_SPU_BASE_ADDR`; anything else is an ordinary memory read or write.
  - `gcmIoOffsetToAddress` (`Emu/Cell/Modules/cellGcmSys.cpp:101`) resolves the
    "GCM IO offset" space through `iomap_table.ea[]`, clearing the upper bits
    when the entry is at or above the local memory base. It is a *table*, not a
    base constant.
  - The puller reads its commands out of main memory: `FIFO_control::read` reads
    a command word via `m_iotable->get_addr(m_internal_get)` and walks the
    packet protocol in place (`Emu/RSX/RSXFIFO.cpp:338-450`).

  So the guest pushes NV4097 register writes into a main-memory buffer and the
  RSX pulls them; `src/rsx/fifo.h` already models that protocol, including the
  packet count field, the auto-incrementing command register, the non-increment
  form, and the jump/call/return flow-control words. The register file those
  writes land in is a register-file *offset* space, resolved per location bit
  through the iomap â€” which is what `src/rsx/rsx_address.cpp` does. There is no
  page base to find.
- **The remaining real gap is handing the RSX its memory, not decoding it.**
  `AddressContext` carries a `read_bytes` callback so the library can fetch
  guest data without depending on emulator internals; address resolution itself
  never needs it, so a resolve-only context still works. What is still missing
  is the *supplier* â€” wiring the callback to `MemorySpace` is the same
  `src/memory/memory_space.h` work described below, and it is the prerequisite
  for the renderer rather than a blocker on register semantics.
- **Renderer â€” not started; the `DrawCall` consumer is done.** `src/rsx/draw_consumer.cpp`
  reads a resolved range's index values (see below), so a `ResolvedDraw` yields
  both halves of a draw with no renderer. What is still absent is rasterisation
  and output: nothing turns the assembled primitives and decoded vertices into
  pixels, and there is no host backend or shader path.
- **Index buffer base addressing â€” corrected.** RPCS3's `get_raw_index_array`
  returns `ptr + min_index * type_size`, so the address of the first index
  element is moved by the *draw's* first index. The index base offset register
  (`kRegVertexDataBaseIndex`) takes no part in it: `get_index_from_base`
  converts an index *value* into a vertex position once the element has been
  read (RPCS3 `VKVertexBuffers.cpp`), so it belongs to whoever consumes the
  array, not to where the array lives. `ResolvedRange::first_index_ea` now
  applies the draw's first index and the element width.
- **Index buffer consumer â€” done.** `src/rsx/index_span.cpp` is the other half
  of the index path. `resolve_draw_addresses` yields the address of the first
  element and deliberately says nothing about the array's *contents*; this side
  takes the elements as a big-endian byte span, the way RPCS3's
  `get_raw_index_array` hands one to the renderer, and reports which vertices
  the draw touches. Restart markers are excluded from the bounds, the span is
  `max - min + 1` wide, and `rebase_index_scan` applies `get_index_from_base`
  to the base the GPU is told about while keeping the raw minimum as the
  compensating `index_base` (`VKGSRender::upload_vertex_data`).
  `vertex_data_window` then reports the slice of a block those vertices occupy.
  The scan reads either a span the caller already holds or guest memory through
  `AddressContext::read_bytes`, so a draw can be walked end to end without a
  renderer.
- **Vertex data base offset register â€” done.** Address resolution
  (`src/rsx/rsx_address.cpp`) covers the 28-bit vertex-offset mask, the
  separate 20-bit index mask, local-memory and page-table dispatch, and the
  1 MiB continuity check. The registers themselves and the end-to-end
  resolution now live in `src/rsx/vertex_data_state.cpp`, which also carries
  the change-flag taxonomy (`vertex_base_changed`, `vertex_arrays_changed`,
  `index_base_changed`) used to invalidate a cached draw.
- **Index array memory location and type â€” done.** `SET_INDEX_ARRAY_ADDRESS`
  exposes only bits [0,29), as expected. The location and element type both come
  from `SET_INDEX_ARRAY_DMA` (0x1820): location in bits [0,4), type in [4,8).
  Index buffers are no longer forced through main memory, and the element width
  is decoded rather than assumed.
- **RESOLVED â€” vertex attribute value conversion, on the CPU, by decision.**
  Layout, raw fetch (`src/rsx/vertex_fetch.cpp`) and the constant register path
  (`src/rsx/vertex_data_registers.cpp`) were already done; the values themselves
  now convert in `src/rsx/vertex_unpack.cpp`. There was no CPU conversion to
  copy -- RPCS3 maps `vertex_base_type` to a host format and lets the GPU unpack,
  or emits the decode inline in GLSL -- so the authority became the shader,
  `Emu/RSX/Program/GLSLSnippets/RSXProg/RSXVertexFetch.glsl` `fetch_attribute`,
  and the rules are copied from it component for component: `snorm16` is
  `(sext16(v) + 0.5) / 32767.5` (the offset makes the mapping symmetric, so
  -32768 -> -1 and 32767 -> +1), `sint16`/`float32`/`float16` are unscaled,
  `unorm8` is `v / 255`, `uint8` is the raw byte, and `cmp32` is unpacked as
  signed X11Y11Z10 with W = 1. A short attribute fills alpha with 1 and the
  middle lanes with 0. Writing the test caught a real fetch bug: a `uint8`/`ub256`
  component had been sized at four bytes, so the fetch read past a four-byte
  attribute instead of four separate bytes. This is a deliberate divergence --
  the CPU decode is the half a test can pin with no GPU present, and nothing
  above it depends on the choice. Feeding the decoded values (and the index
  scan) forward, `src/rsx/vertex_stream.cpp` reads a resolved block as a stream
  of decoded vertices and `src/rsx/draw_consumer.cpp` reads a range's index
  values, so a `ResolvedDraw` now yields both halves of a draw with no renderer.
- **Vertex pipeline integration inputs â€” done.** The three values the draw
  pipeline used to take from its caller are real register writes now, all found
  in `gcm_enums.h` and cross-checked against the NV4097 method table:

  | Register | Offset | Decode |
  | --- | --- | --- |
  | `SET_VERTEX_DATA_ARRAY_FORMAT` | `0x1740` +n | per attribute, 16 registers |
  | `SET_INDEX_ARRAY_DMA` | `0x1820` | location `[0,4)`, type `[4,8)` |
  | `SET_FREQUENCY_DIVIDER_OPERATION` | `0x1fc0` | whole register |
  | `SET_VERTEX_ATTRIB_INPUT_MASK` | `0x1ff0` | whole register |

  `SET_INDEX_ARRAY_DMA` also fixes the index buffer location, which was
  hardcoded to main memory. It is validated, not merely decoded: `check_index_array_dma`
  masks with `~(CELL_GCM_LOCATION_MAIN | (CELL_GCM_DRAW_INDEX_ARRAY_TYPE_16 << 4))`
  and rejects anything surviving, so only bits `0x11` are legal and a bad write
  is discarded with the register rolled back. The 4-bit location field's upper
  bits are therefore illegal too, which is easy to miss.

  Only `SET_VERTEX_DATA_BASE_OFFSET`, `SET_VERTEX_DATA_ARRAY_OFFSET` and
  `SET_VERTEX_DATA_BASE_INDEX` report change flags. `ARRAY_FORMAT` changes the
  resulting layout but has no flag in the reference, so none is claimed.
- **Transform rate / modulo â€” done.** `src/rsx/transform_rate.cpp` decides how
  many vertices share an attribute value â€” per-vertex, division (`i /
  frequency`) or modulo (`i % frequency`) â€” and exposes which element a given
  vertex reads. The non-obvious part is the condition on the modulo case, which
  the reference spells out: the flag is set only when the range actually wraps,
  so a range that never reaches the frequency period is treated as per-vertex.
  That is a hardware optimisation rather than a simplification, and reproducing
  it stops a short draw from being mistaken for a wrapping one. Rates are
  decided per range, since whether a range wraps depends on where it starts.

### Memory, MMIO and the PPU

- **MMIO dispatch in `MemorySpace` â€” done, dispatch layer and device.**
  `MemorySpace` now decodes the RawSPU window and dispatches 32-bit accesses to a
  per-slot device. The decode rules turned out to be small and fully referenceable:
  - the window is `RAW_SPU_BASE_ADDR = 0xE0000000` with `RAW_SPU_OFFSET =
    0x100000` per thread slot (`SPUThread.h:174-175`), and
    `ppu_read_mmio_aware_u32` (`PPUThread.cpp:568-594`) special-cases nothing
    else â€” an address below the base is an ordinary read, full stop;
  - inside a slot, `(ea - base) % RAW_SPU_OFFSET + 3 < SPU_LS_SIZE (0x40000)`
    selects the local store, and that branch is **deliberately empty** upstream:
    RawSPU's LS really is guest memory, so it falls through to the plain access.
    Reproducing an empty branch is only correct if you know that, and the note
    here previously implied the whole window was register-mapped;
  - everything else in the slot goes to the thread's `read_reg`/`write_reg`, and
    an offset the thread does not implement throws rather than reading RAM.

  What landed:
  - `MmioDevice` (`read_reg`/`write_reg` taking the *effective address*, matching
    the reference signature) and `MemorySpace::attach_mmio`/`mmio_device_for`/
    `classify`/`read_u32`/`write_u32`.
  - `ld_be`/`st_be` route their **32-bit instantiation** through it. They are the
    single choke point for every big-endian load and store in the interpreter, so
    that one change covers `lwz`/`lwzu`/`stw`/`stwu`/`stwx`/`stwux` and their
    indexed forms at once.

  Three decisions worth recording, all of which are divergence-shaped:

  - **Only 32-bit accesses consult the window.** `__read_maybe_mmio32` and
    `__write_maybe_mmio32` (`PPUThread.cpp:4931-4932`) are the *only* MMIO-aware
    accessors in the reference, so a byte load or an `ldq` from a control register
    is a plain RAM access upstream and is one here too. Widening this would be an
    easy and wrong improvement: poking a status bit with a byte store is exactly
    the kind of thing firmware does, so the narrow rule is load-bearing.

    It is narrower still than "the PPU's memory access", and one consequence is
    worth writing down because it looks like a bug in the interpreter. Only
    `read_u32`/`write_u32` ever touch `mmio_`, so everything that reaches memory by
    another route bypasses the window completely: all little-endian `lx*`/`stx*`
    forms, every byte/halfword/doubleword instantiation, instruction fetch, the
    kernel's own `write_be_u32` out-params (`kernel.cpp:77-89`),
    `device::guest_read`/`guest_write` (`device/guest_memory.h:32-67`), and SPU DMA,
    which uses `MemorySpace::raw` directly. So `sys_raw_spu_create` writing the id
    through an out-param does *not* go through the window, and a guest using
    `stwex.` against a control register silently misses it.

    `lmx` is the sharpest edge of this: `interpreter.cpp:2029` stores word 0 through
    `st_be<u32>` (MMIO-aware) and bytes 1-3 through `st_be<u8>` (not), so a store-mixed
    to a control register address **half-commits and then faults**. That is
    upstream-faithful rather than accidental, and it is exactly the sort of thing
    that would be "fixed" by accident while widening the access width for unrelated
    reasons.
  - **The local store is reported, not served.** The window sits above our RAM, so
    the LS fall-through lands out of range. It gets its own `AccessResult`
    (`unmapped_local_store`) rather than sharing a code with a bad register
    offset, because "missing mapping" and "decode bug" are different problems.
    When the LS mapping lands, `MmioInterp.AStoreToTheUnmappedLocalStoreHaltsTheThread`
    is the test that has to change â€” to a passing store, not to a deletion.
  - **Failure is an enum, not a bool.** `AccessResult` separates `no_device` from
    `unknown_register` from `unmapped_local_store`, because the failure mode this
    layer exists to prevent is a control register that silently reads as zero, and
    that is undebuggable if every miss looks the same. On any failure the output
    word is left untouched, so a caller that ignores the result gets a stale value
    rather than a plausible zero. The interpreter maps all of these onto its
    existing `illegal`/`halted` path rather than adding a reason code to
    `PpuState`: every field after `nia` is part of the JIT spill-image layout, and
    a diagnostic is not worth that. `AccessResult` is asserted on directly in the
    memory tests instead.

  Two things it deliberately does *not* do. `vm::check_addr(..., page_executable)`
  is not reproduced, because `MemorySpace` has no protection model at all (see the
  far-jump note below for the one place that matters). And `kMmioSlots` is 8 while
  the address space decodes 512 slots â€” an address in an unsupported slot is
  `no_device`, because indexing the array with a slot number that came straight
  out of a 32-bit address is an out-of-bounds read waiting to happen. Both of
  those are load-bearing, not incidental: the mutation pass turns either one into
  a crash.

  The device side now exists as `SpuControlRegisters` (`src/spu/mmio.{h,cpp}`), so
  a slot has something behind it; see the SPU register slice below for what it does
  and, more importantly, what it deliberately does not do yet.
- **RESOLVED â€” PPU store path and JIT integration: the JIT has no memory op.**
  This was filed as "the JIT emits guest stores directly, so a control-register
  store has to be intercepted in the interpreter *and* the JIT", and that premise
  was wrong. `src/ppu/jit/jit.cpp` `supported_op` lists only arithmetic, compare
  and branch opcodes -- there is no load or store case -- so a `stw` is never
  translated: `ppu_run_jit` single-steps it through `ppu_step`, and `ppu_step`
  is where the MMIO window lives. The JIT can therefore never bypass the window,
  and the store path needs no second interception. (The live path is the
  interpreter anyway -- `kernel.cpp:8333` runs `ppu::ppu_run`, not
  `ppu_run_jit` -- but the pin does not depend on that.) `PpuJit.*` now pins the
  behaviour on both sides of the window: `StoreToARawSpuControlRegisterReachesTheDevice`
  runs the same `stw` through `ppu_run` and `ppu_run_jit` against two devices and
  requires both to receive the value, and `StoreToAnUnbackedControlRegisterFaults`
  requires both to fault (not read or write RAM) when no device is behind the
  slot. That is the guard that keeps a future load/store fast path honest.
- **PPU `mfspr` time-base SPRs â€” fixed.** `mfspr rd, 268` / `mfspr rd, 269` are
  `mftb`/`mftbu` under a different opcode (0x153 vs 0x173), and the reference
  serves both from the time base (`PPUInterpreter.cpp:4795-4796`, MFSPR cases
  `0x10C`/`0x10D`). CellForge decoded them but `op_MFSPR` only knew XER/LR/CTR/
  VRSAVE, so the `mfspr` form faulted as illegal where `mftb` was fine. Both now
  read `s.timebase`, pinned by `PpuControl.MfsprReadsTheTimeBaseLikeMftb`. Two
  related reference details were checked and deliberately *not* copied: the
  reference's `MTSPR`/`MFSPR` place XER's CNT field in the low seven bits (its
  `xer` is an abstract `{so,ov,ca,cnt}` struct, not the register), whereas
  CellForge stores the architectural word with CNT at bits 16-22 -- the
  architecturally correct layout, so the whole-word move is kept; and `mtspr` to
  a time-base SPR is rejected, as it is upstream (their `MTSPR` has no such case).
- **Emulator device registry â€” done, see "Other subsystems".** `boot_elf` takes an
  optional `EmulatedDevices`, so the registry has somewhere to live and
  `cellPad` is registered against it, and a PPU far jump now carries a guest
  `bl` into it. What remains for control registers is the MMIO dispatch above,
  not a place to hang devices.

### Other subsystems

- **Networking syscalls â€” blocked on a reference, not on effort.** `sys_net_*` is
  the obvious next category and the kernel can host it easily, but RPCS3 gives
  nothing to check it against: all 53 `sys_net_*` functions in
  `Emu/Cell/Modules/sys_net_.cpp` are stubs whose entire body is
  `return 0;` or `return CELL_OK;` behind a `libnet.todo(...)` log, and only
  `sys_net_initialize_network_ex` is even registered. `sys_net_initialize`, the
  one games actually call, is absent entirely.

  This matters beyond tidiness. Copying the reference here would mean
  `sys_net_socket` returning descriptor 0 for every socket â€” a plausible-looking
  value that lets a game run on until it misbehaves much later, instead of
  failing cleanly. A correct implementation needs the sockaddr struct layouts,
  the errno mapping, the non-blocking rules and the `sys_net_socketpoll`
  event-queue integration, and those have to come from documentation or a
  different source. Pick the source before starting.
- **Input (pad) is not a syscall category either.** This looked like the
  tractable half of "networking and input" and is not, for a structural reason
  worth writing down. There are no LV2 kernel syscalls in the pad path: RPCS3
  implements `cellPad*` as a native host module, and `cellPadGetData` reads
  `pad::get_pad_thread()->GetPads()` directly with no syscall in between. Games
  reach it by calling into `libpad.sprx`.

  So the work is not "add rows to `kSyscallTable`" the way the other 223 were.
  It needs (a) a host-library layer that intercepts guest calls to a library
  export, which does not exist here â€” `sys_prx_*` is bookkeeping that hands back
  module ids and does not execute or stand in for a module â€” and (b) a
  controller backend, since there is no hardware behind it.

  The *semantics* are well documented by the reference: `cellPad.cpp` is largely
  real (23 registered functions against 12 `todo` markers), so port limits,
  uninitialized/no-device error ordering, the `CellPadData` layout and the
  press/sensor mode state can all be derived as the RSX work was. That is the
  easy part, and it is worth doing on its own â€” as a self-contained pad state
  model, testable without any dispatch layer â€” before deciding how a guest call
  would reach it.

  **Done, in two layers.** The state model is `src/pad` (73 tests, derived from
  the reference rather than from the shape of the code). Below it, `src/input` is
  the Input API the roadmap asks for at section 30 â€” PS3 Input â†’ Input API â†’
  Host Controller â€” which is what a real controller would feed. Neither is wired
  to a dispatch layer, which was the point of doing them separately.

  What the state-model tests pin down:

  - the init/end lifecycle, including that `cellPadInit` tests "already
    initialized" before it validates `max_connect`, so a second init with a
    nonsense count is still ALREADY_INITIALIZED and not INVALID_PARAMETER;
  - the shared port prologue and its *order*, which is observable: an
    uninitialized system answers UNINITIALIZED even for port 999, and a
    disconnected pad inside the range answers NO_DEVICE. Verified by mutation â€”
    swapping those two checks fails `UninitializedBeatsAnOutOfRangePort` and
    nothing else;
  - `CellPadInfo` and `CellPadInfo2` disagreeing in two ways a game can see.
    GetInfo reports max_connect *unclamped* (up to 127) while GetInfo2 clamps
    it to 7; and GetInfo clears the sticky ASSIGN_CHANGES bit *before* copying
    so it never appears, while GetInfo2 copies first so it appears exactly once
    and is gone from the next call. Also verified by mutation;
  - `set_port_setting` taking the whole mask rather than a delta â€” asking for
    sensor-off also turns press off â€” while `set_press_mode`/`set_sensor_mode`
    touch one bit each and reject a pad lacking the capability, which
    `set_port_setting` never checks. All three return success for a port past
    the setting range, before any capability is consulted;
  - the length rules: the metadata word is `0x7 << 4 | len / 2`, press-off
    zeroes the pressure slots while press-on carries them, and the sensor slots
    are only filled when sensor mode is on;
  - the ~10ms sensor resend window, which re-reports on a cadence even when
    nothing moved, and is absent entirely with sensors off;
  - that a cleared buffer is *not* all zeros (sticks rest at 128, the
    accelerometer with 1G off Y) â€” but that a fresh controller reaches those
    resting values through its seeded input list rather than through
    `clear_pad_buffer`, because `CellPadData data{}` is zero-initialized and
    `cellPadInit` never plants them;
  - the LDD path, including that `cellPadLddGetPortNo` answers **FATAL** where
    `cellPadLddUnregisterController` answers **NO_DEVICE** for the identical
    situation (an in-range port that is not an LDD controller) â€” an
    inconsistency upstream flagged itself as "might be incorrect"
    (cellPad.cpp:1258-1259 against :1282-1283), reproduced deliberately rather
    than smoothed over. This model had it wrong: unregister answered FATAL,
    which is `GetPortNo`'s answer, not its own. That was found by mutation
    rather than by re-reading, which is the point of running it. LDD reads also
    report on every call because they return before the change detection. The
    audit turned up a second real bug: an LDD read memcpies all `len` slots out
    of the inserted buffer and
    returns *before* the block that writes 0x0 into slot 0 and `0x7<<4|len/2`
    into slot 1 (cellPad.cpp:385 against :570-574), so those two slots belong to
    the guest-side library that inserted the data and must not be regenerated
    here. This model had been overwriting them, which threw away the one part of
    the buffer an LDD caller is in a position to get right and the model is not.
    Mutation-checked: putting the regeneration back fails
    `TheInsertedBufferOwnsSlotsZeroAndOne` and nothing else, so no other test had
    come to depend on it. A companion test pins the other half â€” an ordinary
    port's slot 1 *is* the model's own metadata â€” so the exemption cannot be
    mistaken for "the header is never written".

  The same audit found `get_info2` already correct: `device_capability` and
  `device_type` come from the live pad object rather than from `reported_info`
  (cellPad.cpp:989-990), and the sticky ASSIGN_CHANGES bit is cleared *after* the
  copy, so it shows up in exactly one query. Both were left alone.

  The two digital words reuse bit values across them â€” START is 0x08 in word 1
  and L1 is also 0x08 in word 2 â€” so the button type is split into
  `Digital1Button` and `Digital2Button`. The reference gets away with one enum
  because it has two separate switches; a caller of the model cannot, and a
  single flat enum would have routed every press to the wrong word.

  The Input API layer (45 more tests) is the part that decides what a
  controller *is*. It reports raw host slots plus a mapping rather than
  normalized floats, because a device's counts, travel and resting point are
  device-specific, and a host that normalized them itself would push its own
  deadzone into every backend where the emulator's config can no longer correct
  it. Three rules in the reference's normalization that the obvious
  implementation gets wrong, all pinned:

  - the deadzone is a **rescale**, not a subtraction: it raises the minimum and
    stretches what is left back out, so a value at the deadzone is 0 *and full
    travel still reaches the full range*. Subtracting it caps the top of the
    range, and a trigger then feels like it tops out early;
  - `ConvertAxis` truncates, so a centred axis is **127**, while the pad
    model's resting value is 128. A stick that has been moved and returned
    reads 127 and one that has never been touched reads 128, and a game
    watching for that difference sees a change where the player sees nothing;
  - stick Y is inverted as `255 - y` on the *converted* value, which is not the
    same as negating the input, because the conversion truncates a half step.
    The two differ by one, so there is a test that pins the exact form.

  The reference's stick and trigger axes also do not share a convention: a stick
  axis is centred on zero and a trigger axis is 0-based with release at 0, and
  `NormalizeStickDeadzone` is why. Both the rescale and the Y inversion were
  mutation-checked.

  **The Host Controller layer is `src/input/sdl_*` (31 more tests), and SDL3
  rather than SDL2 for one API**: SDL2 has no gamepad sensor interface, so the
  accelerometer and gyro a PS3 pad reports would simply be unavailable. The
  reference made the same choice. It is split so that only
  `sdl_device_source.cpp` includes SDL â€” the mapping, the translation and the
  controller all sit behind a `DeviceSource` interface, so the whole backend is
  exercised with no controller attached.

  Three things in it that are not obvious and were each caught by the tests
  failing before they were right:

  - **L1/R1 are the shoulder buttons and L2/R2 are the analog triggers**, not
    the other way round. The trigger axes go to L2/R2 and the shoulder *buttons*
    are digital. Both reference backends separate them this way (evdev:
    BTN_TL/BTN_TR versus ABS_Z/ABS_RZ), and getting it backwards reports a
    pressure a real L1 cannot produce while leaving the actual triggers silent.
    The face buttons share digital2 with them, which is why that word holds six
    bindings and digital1 holds nine.
  - **A stick's raw counts have to be rescaled before the deadzone sees them.**
    `NormalizeStickDeadzone` divides by 255 to get a magnitude, but `ConvertAxis`
    does *not* clamp what comes out, so an SDL count handed straight through
    reports 2127 instead of 255 â€” a stick thrown several times past its stops.
    The reference avoids this by normalizing each direction through
    `NormalizeStickInput` first and only then differencing the two directions
    (PadHandler.cpp:458 and :773). The deadzone is a *fraction* of travel either
    way, so it survives the rescale unchanged.
  - **The accelerometer's sign flip belongs to the mapping, not the translation.**
    SDL reports the device's own frame and the reference negates all three axes
    getting to a DS3's (sdl_pad_handler.cpp:665-667) â€” but not the gyro, which it
    scales as it stands (:684), because a DS3 already reads rotation that way
    round. So it is `MotionBinding::inverted`, while the m/sÂ² and rad/s to
    milli-unit conversions are `translate`'s, since those are properties of SDL's
    API rather than of a DS3.

  Two smaller reference behaviours are pinned: a sensor only counts if it can also
  be *enabled* (:261-262 and :290-309), so a pad advertising a gyro it will not
  produce reports as having none; and trigger rumble is deliberately not claimed,
  because the reference asks for it and then never sends it (:868-871).

  `InputSystem` puts each gamepad on the lowest free pad port and drops the ones
  that go away, enumerating rather than tracking SDL events so a controller
  already attached at startup is found. Nothing calls its `poll()` yet â€” the
  emulator is still a headless ELF runner with no frame loop, and inventing one to
  hang this off seemed worse than leaving the layer complete and unwired.

    Still open: a frame loop to drive `InputSystem::poll()`, and the JIT's
  handling of a branch traced into an export stub. The three input layers, the
  registry and the far jump are done.
- **The module registry and the host-library interception layer are `src/device`.**
  `ppu_module_manager` in RPCS3 is a per-module table keyed by function id, and a
  game reaches `libpad.sprx` by having the PPU call into it. Both halves are now
  reproduced â€” the table in `src/device`, and the call itself in
  `src/ppu/far_jump.cpp`.

  **Done: `src/device/fnid`, `device_registry` and `guest_memory` (26 tests), plus
  `src/pad/pad_device.cpp` (25 more).** The registry mirrors
  `ppu_module_manager` rather than inventing a shape:

  - a **module owns its exports**, and the registry owns the modules. This is
    not a style preference. The first implementation registered a pointer to a
    function-local `Module`, so the registry kept a reference to a destroyed
    stack frame; it showed up as 22 failures that were all access violations
    rather than wrong answers, which is the least diagnosable failure mode
    available. `register_module(std::unique_ptr<Module>)` makes it
    unrepresentable, and `Registry.OwnsItsModulesRatherThanBorrowing` builds a
    module in a scope that has already exited and then resolves it.
  - **first registration of a name wins**, because the reference registers with
    `map::emplace` (PPUModule.cpp:113): a second module of the same name is
    discarded whole, exports included, rather than merging.
  - a duplicate FNID **inside** a module is refused, matching
    `access_static_function` throwing (PPUModule.cpp:118). The reference throws
    where this returns `false` â€” registration failure is a link-time condition
    here, so there is no caller to catch it, but the *state* is the same: the
    colliding export is dropped and the original survives.
  - **FNID is SHA-1**, not a checksum: `name` plus a fixed 16-byte suffix, first
    four digest bytes little-endian. Implemented from scratch so the vectors can
    be checked against something other than the implementation, and pinned
    against six reference ids plus names either side of the 64-byte SHA-1 block
    boundary. Both endianness of the read and the presence of the suffix are
    mutation-checked, as is SHA-1's 56-mod-64 padding rule â€” dropping it breaks
    37 tests.
  - exports dispatch by FNID but are also reachable **by name**, because the name
    is the only handle a developer has on a symbol; `REG_FNID` exists so a symbol
    can be exported under a name that is not its C++ name, and both lookup paths
    follow the id rather than re-hashing the display name.
  - a call takes a `CallContext` carrying an **optional** `MemorySpace` and a
    deterministic clock. Optional because a scalar-only export has to work with
    nothing configured, and the clock because the sensor resend window needs one
    and the real thing comes from a thread. An export registered with no handler
    is listed but not dispatchable, so an unimplemented entry point looks like
    "no such export" rather than throwing out of the bridge.

  `src/pad/pad_device.cpp` sits on top of that and registers 19 of `cellPad`'s
  entry points, marshalling guest pointers to and from XDR big-endian through
  `guest_memory.h`. Three are deliberately not registered â€”
  `cellPadPeriphGetInfo`, `cellPadPeriphGetData` and `cellPadFilterIIRInit` â€”
  because the reference implements the first two as `todo` stubs with no
  behaviour to copy. `cellPadInit`'s `ppu_thread&` argument is dropped: it is
  not guest state, and keeping it would shift `max_connect` into r4 and make
  every title see INVALID_PARAMETER.

  One marshalling bug was caught here by mutation rather than by reading.
  `cellPadGetDataExtra` clears `button[24]` and `button[25]` *outside* the
  `len > NO_CHANGE` guard that covers the rest of the buffer (cellPad.cpp:722-723),
  because a BD remote has no sensor slots; writing the buffer through a helper
  that honours `len` silently dropped them. `GetDataExtraReadsOnceAndClearsTheTwoTrailingSlots`
  seeds both slots with junk and reads them back.

  **Referenceable, and then implemented. An earlier note here said the
  guest-side call was not referenceable, and that was wrong** â€” I had assumed
  the marshalling lived in `_sceErmodStart`, whose implementation is in
  `Emu/FS/sys_ermod.h` and `Emu/Cell/Module.cpp`, neither of which is in the
  local checkout. It does not.
  A guest export call is intercepted *inside the PPU*, by a far jump, and all of
  that is in files we do have:

  - `ppu_far_jumps_t::all_info_t::get_target` (`PPUThread.cpp:889-935`) is the
    whole contract: a far jump is registered at a guest `entry` and carries
    `{target, link, with_toc, module_name}`. For an export, `target` is the
    **FNID** rather than an address (`PPUThread.cpp:1099`, "Exported functions
    are using target as FNID, must not be changed"), and `module_name` being
    non-empty forces `with_toc = true` and `link = true` (`:1137-1147`).
  - `ppu_get_exported_func_addr(fnid, module_name)` is one line
    (`PPUModule.cpp:699-702`): a lookup of `(module_name, fnid)` in
    `ppu_linkage_info`. That is the bridge to the module registry, and it is a
    table lookup â€” which is what `DeviceRegistry` already is.
  - `flink.export_addr = target - 4` (`PPUModule.cpp:897`) is why the recorded
    address is four *below* the stub: the guest's `bl` lands on the stub and the
    arithmetic has to come back out one instruction later. On return,
    `ppu_return_from_far_jump` sets `cia = saved.cia + 4` and restores LR and R2
    from a per-thread stack (`PPUThread.cpp:859-874`).
  - the OPD (`ppu_func_opd_t`) read at the resolved address supplies `rtoc` into
    R2, which is why LR and R2 are saved rather than just clobbered
    (`PPUThread.cpp:909-926`).

  So the missing piece is narrower than it looked: gather r3-r10, call the
  registry, put the result in r3, restore LR/R2, advance cia by 4. That is a
  real slice and it is now the next one.

  **Done since: `src/ppu/far_jump.{h,cpp}` (22 tests), wired into `ppu_step`.**
  A guest export call now runs end to end. The table is consulted at the top of
  `ppu_step` instead of by installing a decoder entry at each stub
  (`ppu_register_function_at`, `PPUThread.cpp:1154`), which is the same
  interception without the function-registration machinery and leaves the JIT
  untouched. Two consequences of doing it here rather than there:

  - the check runs **before the fetch**, so a stub the loader never wrote is still
    callable. That is not a convenience â€” a stub address is not ordinary guest
    memory, so a valid export call would otherwise fault as a bad fetch.
  - it only covers the interpreter. `ppu_run_jit` reaches the same code through
    its `ppu_step` fallback, but a branch that the JIT traces *into* a stub is not
    intercepted, because the trace follows the branch itself. That is the next
    thing to check, not something this slice claims.

  What the table does and does not keep is worth stating, because the omissions
  look like oversights:

  - the reference record is `{target, link, with_toc, module_name}`, and only
    `{target, module_name}` survives here. `with_toc` and `link` are *forced* true
    for any far jump naming a module (`:1137-1147`), so they cannot vary; the
    function-descriptor path then turns `link` back off (`:913`) and installs a
    return trampoline instead, so LR is never written for an export. What is left
    is the part a guest can observe.
  - **LR and R2 are left untouched**, which is the one place this needed a
    judgement call. The reference genuinely writes both â€” `gpr[2]` to `opd.rtoc`,
    `lr` to a trampoline address (`:915-926`) â€” and then restores them in
    `ppu_return_from_far_jump`. With no host stub the `rtoc` read is zero, so the
    round trip is the identity and the faithful *net* effect is that a call is
    transparent to both. This is flagged in the header as the spot to revisit if a
    real LLE stub with a TOC is ever added.
  - `flink.export_addr = target - 4` (`PPUModule.cpp:897`) is **not** modelled. It
    is host-side bookkeeping that locates the function descriptor preceding a
    JIT-compiled stub; there is no guest address four below anything here.
    Reproducing it would be trivia with no observable effect, which is worse than
    omitting it.
  - a far jump with an *empty* module name is a different feature â€” a jump to
    patched guest code, not a host export â€” and is not modelled. It therefore
    *misses* rather than dispatching somewhere, which
    `FarJump.AnEmptyModuleNameDoesNotResolve` pins.

  Two of the design constraints were forced by existing code rather than chosen.
  `PpuJit.StateOffsetsAreExact` caught the new `PpuState` fields immediately: the
  JIT hardcodes byte offsets into the register spill image (`jit_off` in
  `jit/jit.h`, `gpr` at 8 because only the `MemorySpace&` precedes it), so the two
  host-side fields live at the *end* of the struct, past `nia`, and nothing is
  inserted ahead of the register block. And `FarJumpTable` holds its
  `DeviceRegistry` by reference fixed at construction rather than taking it per
  call, which makes a mismatched table/registry pair unrepresentable â€” at the cost
  of `EmulatedDevices` having to be non-copyable and non-movable, since a move
  would leave the table pointing at the old object.

  The dispatch is mutation-checked: 15 mutations, none surviving. Dropping the
  `entry + 4`, writing the result anywhere but r3, shifting the argument window by
  one register, truncating it to four slots, turning the half-open `remove` range
  into a closed one, dropping the 64-bit end computation, reporting an unresolved
  export as dispatched, and nulling the `MemorySpace` were each caught. So were all
  three interpreter-side mutations: skipping the call, mis-reporting a consumed
  step, and losing the fault address.

  Writing the tests was itself worth recording, because the failures were all
  *test* bugs that looked like implementation bugs. Seven tests built a table,
  forgot `add_export`, and read a null dispatch as a dispatch failure; the next
  five built the table correctly but forgot `s.nia = kStub`, which `call` resolves
  the entry from. Both classes are now unrepresentable - `call` reads the address
  out of the thread, so the fixture owns the registry, the table, *and* a thread
  already parked on the stub.

  Two follow-ups from reading the reference harder while writing this, one of
  which corrects a note above:

  - **What is still missing is a PRX loader, and it is blocked.** A far jump has
    to be *registered* by something, and in RPCS3 that is `ppu_load_imports`
    (`PPUModule.cpp:971-1064`), which walks a module's import table and writes a
    link address into each import slot. It reads `ppu_prx_module_info` for the
    module name, the FNID array and the address-of-use array. **Neither that
    struct nor the `lib_info` struct carrying `imports_start`/`imports_end` is in
    this checkout** - both are referenced from `PPUModule.cpp` and defined
    nowhere in the tree, which holds only 39 files under `Emu/Cell`. So the
    import-table layout is exactly the situation `_sceErmodStart` was, and
    guessing a binary layout that then gets written into guest memory is the
    failure mode this README warns about twice already. Nothing in `src/` calls
    `add_export` yet, and that is deliberate rather than forgotten: there is no
    referenceable way to learn which address is which export.
  - **One divergence is a real permissiveness, not a fidelity point.**
    `ppu_form_branch_to_code` refuses to register unless
    `vm::check_addr(entry, vm::page_executable)` (`PPUThread.cpp:1129-1133`), so
    upstream a far jump always sits in executable memory. `MemorySpace` has no
    protection model, so this table will accept an entry over *nothing* - which
    is what makes the unwritten-stub case work, and which also means a table
    populated from bad metadata fails later and further away than it would
    upstream. Kept, because refusing would need a protection model we do not
    have, but it should be read as a known looseness rather than a feature.
  - for the record, the keying does match. `ppu_far_jump` resolves through
    `vm::get_addr(this_op)` (`PPUThread.cpp:1084`) - the address of the
    instruction being executed, which is the branch target and also the key
    `add_value` used. An earlier note in this file claimed it indexed `cia - 4`;
    it does not.

- **Audio â€” port lifecycle, accumulation and the full mixdown matrix; the event
  path still open.** The state model is `src/audio` (37 tests), derived from the
  reference rather than from the shape of the code. Two layers so far:
  - *lifecycle*: the init/quit rules, the eight-port allocation table, the
    `closed`/`opened`/`started` transitions with the exact error each reports, the
    shared parameter validation (`nChannel` in {0,2,8}, `nBlock` in {2,4,8,16,32}),
    the `CellAudioPortConfig` layout, and the ring maths (`position`/`buf_addr`,
    `portSize = channels * blocks * 256 * 4`). One upstream behaviour is
    reproduced deliberately because it looks like a bug -- an open that fails the
    level check leaves the slot `opened`, consuming it (`cellAudio.cpp:1351`).
  - *samples*: `cellAudioAddData`/`Add2chData`/`Add6chData` accumulation into the
    port's current block with the reference's volume clamp (`[-16,16]`,
    non-finite -> 0) and Add6chData's six-channel remap, and the whole
    `cell_audio_thread::mix` downmix matrix -- STEREO (2ch copied, 8ch combined
    with -3 dB on the fronts and the LFE dropped), SURROUND_5_1 and SURROUND_7_1,
    the last two across both 6- and 8-channel outputs, including 5.1 folding the
    rear pair into the surround slots on a 7.1 output. The port's sample ring
    lives in host memory (the reference keeps it in the guest buffer the port
    reports); modelling it locally is what lets the accumulation and mix rules be
    tested with no memory space.
  Like `src/pad`, it is a self-contained model with no dispatch layer and no host
  backend, which is the point. What is *not* modelled: resampling/time-stretching,
  the 13ms volume ramp (`set_port_level` applies immediately), and the event-queue
  notification path (`cellAudioSetNotifyEventQueue`, `CELL_AUDIO_EVENT_MIX`). The
  reference's blocking `lv2_sleep` calls around open/start are also dropped, since
  nothing observable depends on them.
- **PRX import resolution â€” blocked.** The one thing standing between the far
  jump and a real guest reaching `cellPad`. See the note under the module
  registry for which two struct layouts are missing and why guessing them is
  worse than leaving the gap visible.
- **SPU `read_reg`/`write_reg` â€” decode, transfer and lifecycle all done; not
  reachable from a guest.** `SpuControlRegisters` (`src/spu/mmio.{h,cpp}`) is a real
  `MmioDevice` attached to a slot, and it reproduces the decode and the read/write
  rules of `RawSPUThread::read_reg`/`write_reg` (`RawSPUThread.cpp:39-444`): the
  17 register offsets, the MFC five-field commit with its sequence-error path,
  `MFC_QStatus` as the reference's constant, `Prxy_TagStatus` aliasing
  `Prxy_QueryMask` (an upstream quirk, kept), the mailbox counts, the `0x3FFFD` NPC
  mask, and the `SPU_NPC` reads-zero-while-running rule.

  The proxy transfer path is now real. `PUT`/`GET` commit through
  `spu_dma_transfer`, direction decided the reference's way -- mask
  `BARRIER|FENCE|START` off the command byte and compare against `MFC_GET_CMD`
  (`SPUThread.cpp:2044`) -- so `GETB`/`GETF`/`GETS` are read correctly instead of
  being mistaken for writes. `SDCRZ` writes zeros through `spu_dma_zero` and never
  reads the local store, matching the zero-buffer substitution at
  `SPUThread.cpp:2144`. As in the reference, a zero size short-circuits before any
  address validation, and a bounds violation faults the SPU without changing the
  `ENQUEUE_SUCCESSFUL` the proxy reports.

  Two things are knowingly absent, both because the infrastructure does not exist
  yet rather than because the decode is unknown:

  - **Nothing schedules the SPU.** `spu_run` is a batch stepper: it starts the SPU on
    entry, publishes `SPU_Status`/`SPU_NPC` on exit, and otherwise only advances when
    something calls it. `SPU_RunCntl` and `MFC_START_MASK` now really do start and
    stop it â€” `spu_try_start` is `try_start` (`RawSPUThread.cpp:9-37`) and
    `spu_try_stop` is the stop arm (`:385-405`) â€” but a guest cannot observe RUNNING
    from between two instructions the way it could against a real SPU thread, and a
    stop request is honoured by the next run rather than by the write that made it.
    That last one is a deliberate divergence: upstream's stop *spins* on `status` until
    the SPU clears RUNNING, so the write is a synchronous join. There is no thread
    here to join, and blocking would deadlock a single-threaded emulator.
  - **`SpuControlRegisters` is now attached by the kernel in production.** `PpuKernel` creates `SpuState` + `SpuControlRegisters` per RawSPU, attaches each to `MemorySpace` via `attach_mmio(slot, ...)`, and detaches/releases on destroy, `reset_run_state()` (including `_sys_process_exit2` rebuilds), and `PpuKernel::~PpuKernel()`; see `src/kernel/kernel.cpp:4186-4207`, `src/kernel/kernel.cpp:598-611`, `src/kernel/kernel.cpp:632-670`, `src/kernel/kernel.cpp:585-597`. The MMIO window remains per-slot with the register half at `+kProb` (0x40000). The MFC proxy executes against the guest's `MemorySpace` (`src/spu/mfc.cpp`). A minimal deterministic SPU scheduler is present in `PpuKernel::run()` (`src/kernel/kernel.cpp:8412-8421`): each kernel quantum steps every `spu.alive && state != nullptr && !halted` SPU through `spu::spu_run(*spu.state, budget)`, with no host threads. It preserves the interpreter's `spu_run`/`spu_try_start`/`spu_try_stop` lifecycle, so a guest observes RUNNING at quantum boundaries rather than between two instructions.

    The good news first: everything else is already connected. `ld_be`/`st_be`
    dispatch through `MemorySpace::read_u32`/`write_u32` to `mmio_device_for`,
    `MmioDevice` and `attach_mmio` all exist, `cellforge_core` already links
    `cellforge_spu` (`emulator/CMakeLists.txt:8`), and `emulator.cpp` already
    includes `<spu/interpreter.h>`. The *entire* minimal fix is one `#include` and
    four statements:

    ```cpp
    spu::SpuState raw_spu;
    raw_spu.attach_memory(&mem);
    spu::SpuControlRegisters regs{raw_spu, 0};
    mem.attach_mmio(0, &regs);
    ```

    That is tempting, and it is **wrong**, for one reason: nothing ties slot 0 to the
    guest. `handle_raw_spu_create` (`kernel.cpp:4077-4137`) allocates its own
    `KernelSpu` and hands the guest `slot` as the id; it never looks at
    `MemorySpace` and attaches nothing. Both numbering schemes happen to start at
    zero, so a one-SPU title works by coincidence and a two-SPU title receives an id
    with no device behind it. Separately, a guest that writes `SPU_RunCntl` and then
    polls `SPU_Status` hangs forever, because nothing calls `spu_run`.

    Doing it properly is a different amount of work, and the awkwardness is
    structural rather than incidental:

    - **`cellforge_kernel` would have to link `cellforge_spu`.** This is the
      dependency the note above has been calling undecided. There is no cycle â€”
      `cellforge_spu` needs only `cellforge_memory` â€” so adding it is safe, but it
      is the point at which the two halves of the machine stop being disjoint.
    - **`KernelSpu` cannot hold an `SpuState` by value.** `SpuState` embeds a
      `LocalStore` of `std::array<u8, 0x40000>` (`local_store.h:15-20`), so it is
      ~257 KiB and `std::vector<KernelSpu>` would grow by that per slot. It needs a
      `std::unique_ptr<spu::SpuState>` plus one for the device, which also puts
      three lifetimes in play by hand â€” `MemorySpace` > `SpuState` > device â€”
      because `attach_mmio` stores a bare pointer and nothing owns anything.
    - **There is no `detach_mmio`.** `attach_mmio(slot, nullptr)` is the only way to
      clear a slot (`memory_space.h:208-214`), so `handle_raw_spu_destroy`
      (`kernel.cpp:4139-4183`) has to remember to call it, and `reset_run_state()`'s
      `spus_.clear()` (`kernel.cpp:613-615`) would otherwise leave `MemorySpace::mmio_`
      pointing at freed storage. That is the trap in this whole item: it does not
      crash at the `clear()`, it crashes on the next guest access to the slot, after
      a `_sys_process_exit2` reboot.
    - **The slot caps are three unrelated numbers**: `kRawSpuSlotCount = 5`
      (`kernel.h:326`), `kMmioSlots = 8` (`memory_space.h:200`) and the address
      decode's 512 (`memory_space.h:257-260`). Nothing asserts that one fits inside
      the next. Reusing `KernelSpu::id` as the MMIO slot is in range *today* only
      because 5 â‰¤ 8.
    - **`EmulatedDevices` is not where this belongs.** The registry is
      `(module, fnid) -> host function` reached by a far jump at a guest address;
      MMIO is `slot -> MmioDevice` reached by effective address. They share no type,
      no registration and no owner, `EmulatedDevices` has no `MemorySpace` member at
      all (`devices.h:75-77`), and `MemorySpace` is a stack local inside `boot_elf`
      (`emulator.cpp:95`) that neither the registry nor `PpuKernel` can see. There is
      no machine object to hang a second device model off.

  Auditing the lifecycle blockers turned up four constraints that are not obvious
  from the register code and that shape the fix. They are recorded here because
  three of them are traps:

  - **`SpuState`'s layout is pinned by the JIT.** `src/spu/jit/jit.h:15-25`
    hardcodes byte offsets and `SpuJit.StateOffsetsAreExact` asserts each one
    against the real struct, so every field from `srr0` (0x40814) onward shifts if
    anything is inserted before it. `stop_requested` is therefore placed after
    `run_ctrl`, and `kSpuStatus*`/`kRunCntl*` moved out of `mmio.h` into `state.h`
    rather than being duplicated.
  - **`spu_run` has no cancellation check at all.** It exits on `halted`, on the
    step budget, and on nothing else â€” so a stop request had nowhere to land. The
    identical loop in `spu_run_jit` (`jit.cpp:852`) has to gain the same condition,
    because its own comments promise the two are observably identical. They are now
    duplicated rather than factored out, so the parity test is what keeps the
    promise honest.
  - **There is no host threading anywhere in `src/`.** No `<thread>`, no mutex, no
    condition variable, no event loop; `kernel.h:1025` states the policy outright.
    Every 40-plus kernel test depends on deterministic single-threaded ordering. A
    per-SPU `std::thread` would be the first thing in the tree to break that
    determinism, and it would make every MMIO read a data race against the
    interpreter. The reference runs its SPU on a real thread; matching that
    observationally means making the scheduler own the SPU instead.
  - **`src/kernel/` does not link `cellforge_spu` and never includes `../spu/*`.**
    `PpuKernel` schedules `PpuVirtualThread`, whose payload is a `ppu::PpuState`,
    and `KernelSpu` (`kernel.h:838-845`) is a slot table with no state in it. So
    the two halves of the machine are presently disjoint, and wiring the scheduler
    to the SPU needs the dependency added.

  Three details in what landed are worth stating because the reference does the
  opposite of what looks reasonable:

  - **`try_start` replaces `status`, it does not OR into it.**
    `value.status = RUNNING | (value.status & IS_ISOLATED)` (`RawSPUThread.cpp:24`)
    discards `STOPPED_BY_STOP` and `STOPPED_BY_HALT` on the way through. OR-ing
    instead would leave a status claiming the SPU is both running and stopped.
  - **A RunCntl stop sets no `STOPPED_BY_*` bit.** The exit path is `cpu_return`
    (`SPUThread.cpp:1379-1391`), whose own comment says it is "used only by RunCtrl
    stop requests", and it clears RUNNING and publishes the NPC and nothing else.
    `STOPPED_BY_STOP` belongs to `stop_and_signal` (`:6502`), the SPU-syscall path,
    which `spu_run` does not implement.
  - **A published NPC carries the interrupt-enabled bit in bit 0**
    (`state.npc = pc | +interrupts_enabled`, `:1386` and `:6964`), even though a
    *guest* write to `SPU_NPC` is masked with `0x3FFFD` and so clears it. The mask
    is on the write path only; applying it on publication would be a plausible
    "consistency" fix that loses a real bit.

  And one upstream behaviour this slice had to start reproducing: `try_start`
  clears the stop flag (`spu.state -= cpu_flag::stop`, `RawSPUThread.cpp:28`).
  Under the earlier deferred model that clear was provably unreachable -- `spu_try_stop`
  refused to arm a request unless RUNNING was set, and every run that cleared RUNNING
  also consumed the request -- so shipping it would have described a mechanism that
  did not exist. Making the RunCtrl stop **synchronous** removed that argument: the
  write now clears RUNNING itself and *leaves* the stop flag set, and that flag is the
  only thing keeping the next scheduler slice from auto-starting the SPU. The clear in
  `try_start` is therefore load-bearing, and is what a RunCtrl RUN depends on.
- **RawSPU local store mapping** â€” the window's LS half classifies as
  `unmapped_local_store` rather than being served, because it sits above our
  256 MiB of RAM. See the MMIO note above.
- **Memory Level 2** â€” in progress. Synchronization correctness. First gap
  closed: the atomic reservation opcodes (`lwarx`/`ldarx`/`stwcx.`/`stdcx.`) now
  fault on an unaligned effective address, matching `PPUThread.cpp:3397,3543` --
  the only memory instructions the reference requires to be aligned, checked
  before the reservation effect so a faulted load reserves nothing. The
  reservation *model* is otherwise already the accurate one (128-byte line, not
  the 8-byte-word optimisation), so it needs no change. Remaining: the reservation
  slot is global to `MemorySpace`, so PPU and SPU reservations would collide once
  the two halves run together (see `src/spu/mfc.cpp`).
- **Track B** â€” execution adapters, workload profiler, CUDA.

Run an image:

```powershell
build/windows-vs/src/emulator/Release/cellforge.exe game.iso
build/windows-vs/src/emulator/Release/cellforge.exe EBOOT.BIN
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

# Next Slice: RSX-12 - render-target and pipeline state

- Status: RSX-03 captured the first draw, RSX-04 decoded its five vertex
  instructions, and RSX-05 decoded the fragment program as `MOV R0.xyzw`.
  Shader control `0x02000440` selects 32-bit exports, with no depth export;
  there are no texture or control-flow instructions. The bounded capture is
  [gs_gcm_basic_triangle_first_draw.json](captures/rsx/gs_gcm_basic_triangle_first_draw.json).
  RSX-06 reconciled the constants: 16 uploaded words populate vector
  registers 256-259 referenced by the vertex program. Input mask `0x9` maps to
  `position` and `diffuse_color`; output mask `0x25` maps to `diffuse_color`,
  `back_diffuse_color`, and `point_size`. The fragment program reads
  interpolated `COL0`.
- RSX-08 added a bounded CPU interpreter for the captured vertex `MOV`/`DP4`
  and fragment `MOV` programs. It preserves write masks, reports unsupported
  operations, and requires explicit shader-register inputs. The fragment
  `MOV` reads `COL0`; an earlier reading of the decoded word as TEMP50 was a
  byte-order mistake. Eight focused decoder/interpreter cases pass.
- RSX-09 added a bounded triangle-list CPU rasterizer with homogeneous clipping,
  top-left pixel coverage, perspective-correct color interpolation, optional
  scissor, and logical RGBA8 output. Five focused rasterizer cases pass. The
  sample's captured first draw is a 3-vertex triangle array targeting 1280x720
  `A8R8G8B8`, with viewport scale `(640, -360, 0.5, 0)` and offset
  `(640, 360, 0.5, 0)`; scissor registers were not explicitly written.
- RSX-10 is complete. The sample now produces a deterministic CPU-reference
  frame from observed guest state. Attribute 0 is float32x3 at `0xc0a8c400`;
  attribute 3 is interleaved `unorm8`x4 at `0xc0a8c40c`, both with stride 16.
  Array offset/format registers are indexed by attribute
  (`(register - base) / 4`); that indexing bug had hidden attribute 3.
  `SET_VERTEX_DATA*` register attributes are decoded for draws that use them.
- The vertex program writes position and diffuse color; fragment `COL0` maps to
  vertex output 1. The first draw covers 10,296 pixels in 1280x720 and renders
  a red/green/blue gradient triangle. The capture reports `status=complete`,
  `first_vertex_inputs.status=complete`, and
  `cpu_frame.status=cpu_reference_frame`.
- GCM tracing found 42,179 flips, 396 callbacks, and 42,575 consumes. Later
  command buffers only swap the display target and reload the same transform
  program; they do not change the captured vertex block or shader state.
- RSX-11 is complete. `CELLFORGE_ENABLE_VULKAN` (default ON) adds optional
  Vulkan headers/loader dependencies, enumerates physical devices, prefers a
  discrete GPU or the device named/indexed by `CELLFORGE_VULKAN_DEVICE`, and
  renders the captured triangle through an offscreen `R8G8B8A8_UNORM` pass.
  Readback matches the CPU reference within a maximum channel delta of 2 and at
  most 0.01% differing pixels. Configurations without Vulkan build against stubs
  and skip the Vulkan tests.
- The output is still an internal logical RGBA8 reference buffer, not
  guest-packed render-target memory; host presentation remains out of scope.
- RSX-12 is next: render target, depth/stencil, viewport, scissor, blend, and
  clear state driven from guest traces. See
  [SLICE_CHECKLIST.md](SLICE_CHECKLIST.md) for the active slice.
- Capture command: `cellforge.exe --capture-rsx <output.json>
  <path-to-gs_gcm_basic_triangle.elf>`.
