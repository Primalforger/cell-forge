#include <bit>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "../../src/device/device_registry.h"
#include "../../src/device/fnid.h"
#include "../../src/emulator/devices.h"
#include "../../src/ppu/far_jump.h"
#include "test_helpers.h"

using namespace cellforge::ppu;
using namespace cellforge::ppu::testutil;
using cellforge::device::CallArgs;
using cellforge::device::CallContext;
using cellforge::device::DeviceRegistry;
using cellforge::device::ExportHandler;
using cellforge::device::Module;

namespace {

constexpr u32 kStub = 0x2000;
constexpr char kModuleName[] = "cellTest";
constexpr char kExportName[] = "testExport";

const u32 kFnid = cellforge::device::generate_fnid(kExportName);

// A registry with one module and one export, a table with that export's stub
// installed at kStub, and a PPU thread already positioned on the stub.
//
// Registering the stub and staging `nia` in the fixture rather than in each test
// is deliberate. An earlier draft had seven tests that built a table, forgot
// `add_export`, and read a null dispatch as a dispatch failure; the next draft
// had five that built the table correctly but forgot `s.nia = kStub`, which
// `call` resolves from. `call` reads the address out of the thread, so the
// thread is part of the fixture. Anything wanting a different shape builds the
// pieces directly instead.
struct WiredExport
{
	DeviceRegistry registry;
	FarJumpTable table{registry};
	MemorySpace mem;
	PpuState state{mem};

	explicit WiredExport(ExportHandler handler) : state(mem)
	{
		auto mod = std::make_unique<Module>(kModuleName);
		mod->add(kExportName, std::move(handler));
		registry.register_module(std::move(mod));
		table.add_export(kStub, kModuleName, kFnid);
		state.nia = kStub;
	}
};

// Writes a word big-endian at `ea`, the way guest memory holds instructions.
void put_word(MemorySpace& mem, u32 ea, u32 word)
{
	u8* p = mem.ptr(ea);
	p[0] = static_cast<u8>(word >> 24);
	p[1] = static_cast<u8>(word >> 16);
	p[2] = static_cast<u8>(word >> 8);
	p[3] = static_cast<u8>(word);
}

} // namespace

// ---------------------------------------------------------------------------
// Table shape
// ---------------------------------------------------------------------------

TEST(FarJump, AnAddressWithNoEntryIsOrdinaryCode)
{
	DeviceRegistry reg;
	FarJumpTable table(reg);
	MemorySpace mem;
	PpuState s{mem};

	s.nia = kStub;
	s.gpr[3] = 0x1234;

	EXPECT_EQ(table.call(s, 0), ExportCallResult::not_a_far_jump);
	// Nothing may move: this is the path every non-export instruction takes.
	EXPECT_EQ(s.nia, kStub);
	EXPECT_EQ(s.gpr[3], 0x1234u);
}

TEST(FarJump, EntryIsForcedFourByteAligned)
{
	// `ppu_form_branch_to_code` masks both ends with -4 rather than rejecting an
	// odd address, because an unaligned entry could never be fetched anyway.
	DeviceRegistry reg;
	FarJumpTable table(reg);
	table.add_export(kStub + 2, kModuleName, kFnid);

	EXPECT_EQ(table.find(kStub + 2), nullptr);
	const FarJump* aligned = table.find(kStub);
	ASSERT_NE(aligned, nullptr);
	EXPECT_EQ(aligned->fnid, kFnid);
	EXPECT_EQ(aligned->module_name, kModuleName);
	EXPECT_EQ(table.size(), 1u);
}

TEST(FarJump, ReRegisteringAnAddressOverwritesIt)
{
	// `ppu_far_jumps_t` stores into a std::map, so `add_value` on an existing
	// key replaces rather than duplicating. Two stubs for one export would
	// otherwise be indistinguishable here but both callable.
	DeviceRegistry reg;
	FarJumpTable table(reg);
	table.add_export(kStub, kModuleName, kFnid);
	table.add_export(kStub, kModuleName, 0xabcdef01u);

	EXPECT_EQ(table.size(), 1u);
	ASSERT_NE(table.find(kStub), nullptr);
	EXPECT_EQ(table.find(kStub)->fnid, 0xabcdef01u);
}

TEST(FarJump, RemoveDropsTheHalfOpenRange)
{
	DeviceRegistry reg;
	FarJumpTable table(reg);
	for (u32 i = 0; i < 5; ++i)
	{
		table.add_export(kStub + 4 * i, kModuleName, kFnid);
	}
	EXPECT_EQ(table.size(), 5u);

	table.remove(kStub, 8); // [kStub, kStub+8): the first two entries only.

	EXPECT_EQ(table.size(), 3u);
	EXPECT_EQ(table.find(kStub), nullptr);
	EXPECT_EQ(table.find(kStub + 4), nullptr);
	// kStub + 8 is the first address *past* the range and must survive: a
	// half-open range that quietly included its end would take the next stub with
	// it, which is the difference between patching one function out and
	// disconnecting everything after it.
	EXPECT_NE(table.find(kStub + 8), nullptr);
	EXPECT_NE(table.find(kStub + 12), nullptr);
	EXPECT_NE(table.find(kStub + 16), nullptr);
}

TEST(FarJump, RemoveOfZeroLengthRemovesNothing)
{
	// A caller patching out an empty block should not silently unhook the table.
	DeviceRegistry reg;
	FarJumpTable table(reg);
	table.add_export(kStub, kModuleName, kFnid);

	table.remove(kStub, 0);

	EXPECT_EQ(table.size(), 1u);
	EXPECT_NE(table.find(kStub), nullptr);
}

TEST(FarJump, RemoveLeavesFarJumpsBelowTheRangeAlone)
{
	// The range is [entry, entry + size). A stub below it is not collateral, and
	// the end is computed in 64 bits so a range running past the top of the 32-bit
	// space stays a definite interval instead of collapsing to an empty one.
	DeviceRegistry reg;
	FarJumpTable table(reg);
	table.add_export(0u, kModuleName, kFnid);
	table.add_export(kStub, kModuleName, kFnid);

	table.remove(kStub, 0x1000);

	EXPECT_NE(table.find(0u), nullptr);
	EXPECT_EQ(table.find(kStub), nullptr);
}

// ---------------------------------------------------------------------------
// Dispatch: the observable call ABI
// ---------------------------------------------------------------------------

TEST(FarJump, PutsTheResultInR3AndResumesPastTheStub)
{
	WiredExport fx([](const CallContext&, const CallArgs&) { return 0x2au; });

	EXPECT_EQ(fx.table.call(fx.state, 0), ExportCallResult::dispatched);
	EXPECT_EQ(fx.state.gpr[3], 0x2au);
	// Exactly entry + 4. The interpreter must not add its own fall-through
	// advance on top of this.
	EXPECT_EQ(fx.state.nia, kStub + 4);
}

TEST(FarJump, ZeroExtendsAThirtyTwoBitResultIntoR3)
{
	// `bind_result::put_result` assigns a u32 to the 64-bit gpr, so a value with
	// the top bit set must not come back sign-extended.
	WiredExport fx([](const CallContext&, const CallArgs&) { return 0x80000001u; });
	fx.state.gpr[3] = 0xffffffffffffffffull;

	EXPECT_EQ(fx.table.call(fx.state, 0), ExportCallResult::dispatched);
	EXPECT_EQ(fx.state.gpr[3], 0x80000001ull);
}

TEST(FarJump, PassesAllEightArgumentRegistersInOrder)
{
	// BIND_FUNC copies the whole r3..r10 window and does not trim it to the
	// callee's arity, so a handler must not assume r10 is zero.
	std::vector<u64> seen;
	WiredExport fx([&seen](const CallContext&, const CallArgs& a) {
		seen.resize(cellforge::device::kMaxCallArgs);
		for (u32 i = 0; i < cellforge::device::kMaxCallArgs; ++i)
		{
			seen[i] = a.raw(i);
		}
		return 0u;
	});
	for (u32 i = 0; i < cellforge::device::kMaxCallArgs; ++i)
	{
		fx.state.gpr[3 + i] = 0x100 + i;
	}

	EXPECT_EQ(fx.table.call(fx.state, 0), ExportCallResult::dispatched);
	ASSERT_EQ(seen.size(), 8u);
	for (u32 i = 0; i < 8; ++i)
	{
		EXPECT_EQ(seen[i], 0x100 + i) << "argument slot " << i;
	}
}

TEST(FarJump, PassesFloatingArgumentsFromTheSeparateFprWindow)
{
	// A float parameter lives in f1..f13, not in r3..r10. cellAudio's volume
	// argument is the caller that made this necessary: port/source/samples stay
	// in r3/r4/r5 while the level is in f1.
	double got_f64 = 0.0;
	float got_f32 = 0.0f;
	u64 got_int = 0;
	WiredExport fx([&](const CallContext&, const CallArgs& a) {
		got_f64 = a.f64_at(0);
		got_f32 = a.f32_at(1);
		got_int = a.raw(0);
		return 0u;
	});
	fx.state.gpr[3] = 0x1234;
	fx.state.fpr[1] = std::bit_cast<u64>(0.25);
	fx.state.fpr[2] = std::bit_cast<u64>(-1.5);

	EXPECT_EQ(fx.table.call(fx.state, 0), ExportCallResult::dispatched);
	EXPECT_DOUBLE_EQ(got_f64, 0.25);
	EXPECT_FLOAT_EQ(got_f32, -1.5f);
	EXPECT_EQ(got_int, 0x1234u) << "float arguments do not consume integer slots";
}

TEST(FarJump, LeavesLrAndR2Alone)
{
	// The reference saves LR and R2, overwrites both (R2 with opd.rtoc), and
	// restores them in ppu_return_from_far_jump. With no host stub rtoc is zero,
	// so the round trip is the identity and the call must be transparent to both.
	WiredExport fx([](const CallContext&, const CallArgs&) { return 7u; });
	fx.state.lr = 0xdeadbeefull;
	fx.state.gpr[2] = 0x0123456789abcdefull;

	EXPECT_EQ(fx.table.call(fx.state, 0), ExportCallResult::dispatched);
	EXPECT_EQ(fx.state.lr, 0xdeadbeefull);
	EXPECT_EQ(fx.state.gpr[2], 0x0123456789abcdefull);
}

TEST(FarJump, ForwardsTheSuppliedClockRatherThanReadingOne)
{
	// CallContext takes now_ms as a parameter precisely so this is deterministic.
	u64 observed = 0;
	WiredExport fx([&observed](const CallContext& c, const CallArgs&) {
		observed = c.now_ms;
		return 0u;
	});

	EXPECT_EQ(fx.table.call(fx.state, 1234567), ExportCallResult::dispatched);
	EXPECT_EQ(observed, 1234567ull);
}

TEST(FarJump, GivesTheHandlerTheThreadsMemory)
{
	bool got_usable_memory = false;
	WiredExport fx([&got_usable_memory](const CallContext& c, const CallArgs&) {
		got_usable_memory = c.memory != nullptr && c.memory->valid(0, 4);
		return 0u;
	});

	EXPECT_EQ(fx.table.call(fx.state, 0), ExportCallResult::dispatched);
	EXPECT_TRUE(got_usable_memory);
}

TEST(FarJump, CallAtResolvesAnEntryOtherThanNia)
{
	// What a caller resolving a branch target up front would use.
	WiredExport fx([](const CallContext&, const CallArgs&) { return 3u; });
	fx.state.nia = 0x100; // somewhere else entirely

	EXPECT_EQ(fx.table.call_at(kStub, fx.state, 0), ExportCallResult::dispatched);
	EXPECT_EQ(fx.state.gpr[3], 3u);
	EXPECT_EQ(fx.state.nia, kStub + 4);
}

TEST(FarJump, AnUnknownModuleIsReportedNotGuessed)
{
	// The guest called an address it was told was callable, so there is no error
	// code to hand back. Leaving nia alone would run the stub's four bytes as
	// instructions, which is worse than stopping.
	DeviceRegistry reg;
	FarJumpTable table(reg);
	table.add_export(kStub, "noSuchModule", kFnid);
	MemorySpace mem;
	PpuState s{mem};
	s.nia = kStub;
	s.gpr[3] = 0xaaaa;

	EXPECT_EQ(table.call(s, 0), ExportCallResult::unresolved_export);
	EXPECT_EQ(s.nia, kStub);
	EXPECT_EQ(s.gpr[3], 0xaaaau);
}

TEST(FarJump, AnUnknownFnidIsReportedNotGuessed)
{
	WiredExport fx([](const CallContext&, const CallArgs&) { return 0u; });
	// Re-point the stub at an fnid the module does not export.
	fx.table.add_export(kStub, kModuleName, 0xdeadbeefu);

	EXPECT_EQ(fx.table.call(fx.state, 0), ExportCallResult::unresolved_export);
}

TEST(FarJump, AnEmptyModuleNameDoesNotResolve)
{
	// An empty module name is a *code* far jump in the reference (patched guest
	// code, not a host export), and this table only models the export form. It
	// must therefore miss rather than silently dispatch somewhere.
	WiredExport fx([](const CallContext&, const CallArgs&) { return 0u; });
	// Re-point the stub at the empty module name.
	fx.table.add_export(kStub, "", kFnid);

	EXPECT_EQ(fx.table.call(fx.state, 0), ExportCallResult::unresolved_export);
}

// ---------------------------------------------------------------------------
// Through the interpreter: the branch is what gets intercepted
//
// Driven one step at a time rather than with ppu_run, because after the call
// resumes at kStub + 4 the next words are whatever the test left there -- zeroed
// memory, which decodes as an illegal instruction. Two steps is the whole
// story, and stepping explicitly also pins that each consumes exactly one.
// ---------------------------------------------------------------------------

TEST(FarJump, BranchingToAStubCallsTheExport)
{
	WiredExport fx([](const CallContext&, const CallArgs& a) { return a.u32_at(0) + 1u; });
	fx.state.far_jumps = &fx.table;
	fx.state.gpr[3] = 41;
	put_word(fx.mem, 0, b_form(kStub)); // b kStub
	fx.state.nia = 0;

	// Step 1: the branch, landing on the stub.
	ASSERT_TRUE(ppu_step(fx.state));
	EXPECT_EQ(fx.state.nia, kStub);
	EXPECT_EQ(fx.state.gpr[3], 41u);

	// Step 2: the stub, which is the call.
	ASSERT_TRUE(ppu_step(fx.state));
	EXPECT_EQ(fx.state.gpr[3], 42u);
	EXPECT_EQ(fx.state.nia, kStub + 4);
}

TEST(FarJump, TheStubAddressNeedNotBeBackedByMemory)
{
	// The hook runs before the fetch check, so a stub that the loader never wrote
	// is still callable. This is the normal case: on hardware a stub address is
	// not ordinary guest memory either.
	WiredExport fx([](const CallContext&, const CallArgs&) { return 5u; });
	fx.state.far_jumps = &fx.table;

	// Fill the stub area with a trap so a fetch that *did* happen would be loud.
	for (u32 i = 0; i < 16; ++i)
	{
		put_word(fx.mem, kStub + 4 * i, d_form_trap(3, 31, 0, 0));
	}
	put_word(fx.mem, 0, b_form(kStub));
	fx.state.nia = 0;

	ASSERT_TRUE(ppu_step(fx.state));
	ASSERT_TRUE(ppu_step(fx.state)) << "the stub must be intercepted, not fetched";
	EXPECT_FALSE(fx.state.trap);
	EXPECT_EQ(fx.state.gpr[3], 5u);
}

TEST(FarJump, WithoutATableTheStubBytesAreJustInstructions)
{
	// The counterpart to the test above: it pins the requirement to attach a
	// table. Far jumps to module stubs have no encoding of their own, so nothing
	// in the instruction stream marks them.
	WiredExport fx([](const CallContext&, const CallArgs&) { return 0x1234u; });
	ASSERT_EQ(fx.state.far_jumps, nullptr);
	fx.state.gpr[3] = 41;
	put_word(fx.mem, 0, b_form(kStub));
	put_word(fx.mem, kStub, d_form(31, 3, 0, 0)); // addi r3, r0, 0 -> r3 stays 41
	fx.state.nia = 0;

	ASSERT_TRUE(ppu_step(fx.state));
	ASSERT_TRUE(ppu_step(fx.state));
	// The stub's four bytes ran as an ordinary instruction, not as a call.
	EXPECT_EQ(fx.state.gpr[3], 41u);
	EXPECT_EQ(fx.state.nia, kStub + 4);
}

TEST(FarJump, AnUnresolvedStubStopsTheThreadAtTheStub)
{
	WiredExport fx([](const CallContext&, const CallArgs&) { return 0u; });
	fx.state.far_jumps = &fx.table;
	fx.table.add_export(kStub, "noSuchModule", kFnid);
	put_word(fx.mem, 0, b_form(kStub));
	fx.state.nia = 0;

	ASSERT_TRUE(ppu_step(fx.state)); // the branch
	// The call faulted: no instruction was fetched, so no step was consumed.
	EXPECT_FALSE(ppu_step(fx.state));
	EXPECT_TRUE(fx.state.halted);
	EXPECT_TRUE(fx.state.illegal);
	EXPECT_EQ(fx.state.illegal_pc, kStub);
}

TEST(FarJump, ALinkBranchKeepsItsReturnAddressInLr)
{
	// `bl` sets LR to the instruction after the call, and the far jump must not
	// disturb it -- that is what makes the call returnable.
	WiredExport fx([](const CallContext&, const CallArgs&) { return 9u; });
	fx.state.far_jumps = &fx.table;
	put_word(fx.mem, 0, b_form(kStub, false, true)); // bl kStub
	fx.state.nia = 0;

	ASSERT_TRUE(ppu_step(fx.state));
	EXPECT_EQ(fx.state.lr, 4u);
	ASSERT_TRUE(ppu_step(fx.state));
	EXPECT_EQ(fx.state.lr, 4u) << "the call must not overwrite the return address";
	EXPECT_EQ(fx.state.gpr[3], 9u);
	EXPECT_EQ(fx.state.nia, kStub + 4);
}

TEST(FarJump, ImportStubReturnsToLinkRegister)
{
	// A loaded image's `.sceStub.text` entry was reached with `bl`, so LR names
	// the continuation. Resuming at stub + 4 would run whatever stub bytes the
	// loader left there instead of returning to the caller.
	WiredExport fx([](const CallContext&, const CallArgs&) { return 9u; });
	fx.state.far_jumps = &fx.table;
	fx.table.add_import_stub(kStub, kModuleName, kFnid);
	put_word(fx.mem, 0, b_form(kStub, false, true)); // bl kStub
	put_word(fx.mem, 4, d_form(14, 4, 0, 5));        // li r4, 5
	fx.state.nia = 0;

	ASSERT_TRUE(ppu_step(fx.state)); // the branch
	EXPECT_EQ(fx.state.lr, 4u);
	ASSERT_TRUE(ppu_step(fx.state)); // the import call
	EXPECT_EQ(fx.state.gpr[3], 9u);
	EXPECT_EQ(fx.state.nia, 4u) << "must resume at LR, not past the stub";

	ASSERT_TRUE(ppu_step(fx.state)); // the continuation
	EXPECT_EQ(fx.state.gpr[4], 5u);
	EXPECT_EQ(fx.state.nia, 8u);
	EXPECT_EQ(fx.state.lr, 4u);
}

TEST(FarJump, ImportStubSavesTheCallerTocAtStackOffset)
{
	// PSL1GHT import stubs begin with `std r2, 0x28(r1)` and the caller reloads
	// its TOC from there after the call. Interception skips that instruction, so
	// the table has to stand in for it or the caller resumes with r2 = 0.
	WiredExport fx([](const CallContext&, const CallArgs&) { return 0u; });
	fx.table.add_import_stub(kStub, kModuleName, kFnid);
	fx.state.gpr[1] = 0x3000;
	fx.state.gpr[2] = 0x48f00;

	EXPECT_EQ(fx.table.call_at(kStub, fx.state, 0), ExportCallResult::dispatched);

	std::uint64_t saved = 0;
	for (int i = 0; i < 8; ++i)
	{
		saved = (saved << 8) | fx.mem.raw()[0x3000 + 0x28 + i];
	}
	EXPECT_EQ(saved, 0x48f00u);
}

TEST(FarJump, ASynthesizedExportDoesNotTouchTheStack)
{
	// export stubs are entered by a direct branch and have no prologue; writing
	// the TOC save for them would corrupt unrelated stack slots.
	WiredExport fx([](const CallContext&, const CallArgs&) { return 0u; });
	fx.table.add_export(kStub, kModuleName, kFnid);
	fx.state.gpr[1] = 0x3000;
	fx.state.gpr[2] = 0x48f00;

	EXPECT_EQ(fx.table.call_at(kStub, fx.state, 0), ExportCallResult::dispatched);

	for (int i = 0; i < 8; ++i)
	{
		EXPECT_EQ(fx.mem.raw()[0x3000 + 0x28 + i], 0) << "byte " << i;
	}
}

// ---------------------------------------------------------------------------
// End to end through EmulatedDevices
// ---------------------------------------------------------------------------

TEST(FarJump, EmulatedDevicesAttachRoutesRealExports)
{
	// The whole chain: a guest branch reaches the stub, the stub reaches the
	// registry, and the registry reaches the pad model registered against it.
	cellforge::EmulatedDevices devices;
	MemorySpace mem;
	PpuState s{mem};
	devices.attach_to(s);

	ASSERT_NE(s.far_jumps, nullptr);
	ASSERT_EQ(s.far_jumps, &devices.far_jumps());

	const u32 cellpad_init = cellforge::device::generate_fnid("cellPadInit");
	devices.far_jumps().add_export(kStub, "cellPad", cellpad_init);

	// cellPadInit(0) is invalid, so the module's own error code comes back
	// through r3 rather than being silently dropped. Note it is cellPad's
	// 0x8012xxxx code, not the kernel's 0x8001xxxx one.
	s.gpr[3] = 0;
	put_word(mem, 0, b_form(kStub));
	s.nia = 0;

	ASSERT_TRUE(ppu_step(s));
	ASSERT_TRUE(ppu_step(s));
	EXPECT_EQ(s.nia, kStub + 4);
	EXPECT_EQ(static_cast<u32>(s.gpr[3]), cellforge::pad::kErrorInvalidParameter);
}
