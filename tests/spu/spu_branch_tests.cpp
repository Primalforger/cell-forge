#include <cstdint>
#include <cstring>

#include <gtest/gtest.h>

#include "../../src/memory/memory_space.h"
#include "../../src/spu/mfc.h"
#include "test_helpers.h"

using namespace cellforge::spu;
using namespace cellforge::spu::testutil;
using cellforge::memory::MemorySpace;

namespace {

constexpr u32 kEnableInterrupts = 1u << 18;

u32 stop(u32 signal)
{
	return signal & 0x3fff;
}

} // namespace

// ---------------------------------------------------------------------------
// Relative / absolute control transfer
// ---------------------------------------------------------------------------

TEST(SpuBranch, UnconditionalBranch)
{
	// BR (relative): from pc=0 with imm 0x8 -> 0x20.
	SpuState st;
	st.ls.write_word(0x00, enc_ri16(SpuOpcode::BR, 0, 0x0008));
	st.ls.write_word(0x20, stop(2));
	st.pc = 0;
	const SpuRunResult r = spu_run(st, 8);
	EXPECT_TRUE(r.halted);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.signal, 2u);
	EXPECT_EQ(r.steps, 2u);
	EXPECT_EQ(st.pc, 0x24u);

	// BR is relative to the current pc, not absolute.
	st = SpuState{};
	st.ls.write_word(0x20, enc_ri16(SpuOpcode::BR, 0, 0x0010)); // -> 0x60
	st.ls.write_word(0x60, stop(3));
	st.pc = 0x20;
	const SpuRunResult r2 = spu_run(st, 8);
	EXPECT_TRUE(r2.halted);
	EXPECT_EQ(r2.signal, 3u);
	EXPECT_EQ(st.pc, 0x64u);

	// Negative displacements wrap through the 0x3fffc mask.
	st = SpuState{};
	st.ls.write_word(0x80, enc_ri16(SpuOpcode::BR, 0, 0xFFF0)); // -16 -> 0x40
	st.ls.write_word(0x40, stop(4));
	st.pc = 0x80;
	const SpuRunResult r3 = spu_run(st, 8);
	EXPECT_TRUE(r3.halted);
	EXPECT_EQ(r3.signal, 4u);
	EXPECT_EQ(st.pc, 0x44u);
}

TEST(SpuBranch, AbsoluteBranch)
{
	// BRA ignores the current pc.
	SpuState st;
	st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRA, 0, 0x000C)); // -> 0x30
	st.ls.write_word(0x30, stop(5));
	st.pc = 0;
	const SpuRunResult r = spu_run(st, 8);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 5u);
	EXPECT_EQ(st.pc, 0x34u);
}

// ---------------------------------------------------------------------------
// Conditional branches on register word / halfword
// ---------------------------------------------------------------------------

TEST(SpuBranch, BranchOnWordZero)
{
	// BRZ taken: target 0x40.
	{
		SpuState st;
		st.r[10] = VReg::from32r(0);
		st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRZ, 10, 0x0010));
		st.ls.write_word(0x40, stop(6));
		st.pc = 0;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 6u);
		EXPECT_EQ(st.pc, 0x44u);
	}
	// BRZ not taken on a non-zero word.
	{
		SpuState st;
		st.r[10] = VReg::from32r(1);
		st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRZ, 10, 0x0010));
		st.ls.write_word(0x04, stop(1));
		st.ls.write_word(0x40, stop(6));
		st.pc = 0;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 1u);
		EXPECT_EQ(st.pc, 0x08u);
	}
	// BRNZ is the exact inverse.
	{
		SpuState st;
		st.r[10] = VReg::from32r(0x80000000u);
		st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRNZ, 10, 0x0010));
		st.ls.write_word(0x40, stop(7));
		st.pc = 0;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 7u);
		EXPECT_EQ(st.pc, 0x44u);

		st = SpuState{};
		st.r[10] = VReg::from32r(0);
		st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRNZ, 10, 0x0010));
		st.ls.write_word(0x04, stop(2));
		st.ls.write_word(0x40, stop(7));
		st.pc = 0;
		const SpuRunResult r2 = spu_run(st, 8);
		EXPECT_TRUE(r2.halted);
		EXPECT_EQ(r2.signal, 2u);
		EXPECT_EQ(st.pc, 0x08u);
	}
}

TEST(SpuBranch, BranchOnHalfwordZero)
{
	// BRHZ tests halfword 6 (bytes 12..13).
	{
		SpuState st;
		st.r[10] = VRegBuilder().w3(0x00000000);
		st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRHZ, 10, 0x0010));
		st.ls.write_word(0x40, stop(8));
		st.pc = 0;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 8u);
		EXPECT_EQ(st.pc, 0x44u);

		// Non-zero halfword 6 -> fall through. Low halfword is irrelevant.
		st = SpuState{};
		st.r[10] = VRegBuilder().w3(0x00050000); // u16(6) = 0x0005
		st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRHZ, 10, 0x0010));
		st.ls.write_word(0x04, stop(3));
		st.ls.write_word(0x40, stop(8));
		st.pc = 0;
		const SpuRunResult r2 = spu_run(st, 8);
		EXPECT_TRUE(r2.halted);
		EXPECT_EQ(r2.signal, 3u);
		EXPECT_EQ(st.pc, 0x08u);

		// BRHNZ: taken when halfword 6 is non-zero.
		st = SpuState{};
		st.r[10] = VRegBuilder().w3(0x00050000);
		st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRHNZ, 10, 0x0010));
		st.ls.write_word(0x40, stop(9));
		st.pc = 0;
		const SpuRunResult r3 = spu_run(st, 8);
		EXPECT_TRUE(r3.halted);
		EXPECT_EQ(r3.signal, 9u);
		EXPECT_EQ(st.pc, 0x44u);
	}
}

// ---------------------------------------------------------------------------
// Branch and link
// ---------------------------------------------------------------------------

TEST(SpuBranch, BranchAndLink)
{
	// BRSL r10, +8 at pc=0: target 0x20, link = branch_target(pc + 4) = 4.
	{
		SpuState st;
		st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRSL, 10, 0x0008));
		st.ls.write_word(0x20, stop(1));
		st.pc = 0;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 1u);
		EXPECT_EQ(st.r[10], VReg::from32r(4));
		EXPECT_EQ(st.pc, 0x24u);
	}
	// BRASL: same, but the target is absolute.
	{
		SpuState st;
		st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRASL, 11, 0x0024)); // target 0x90
		st.ls.write_word(0x90, stop(2));
		st.pc = 0;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 2u);
		EXPECT_EQ(st.r[11], VReg::from32r(4));
		EXPECT_EQ(st.pc, 0x94u);
	}
}

// ---------------------------------------------------------------------------
// Indirect branches
// ---------------------------------------------------------------------------

TEST(SpuBranch, IndirectBranch)
{
	// BI: pc = branch_target(ra.word3).
	{
		SpuState st;
		st.r[10] = VRegBuilder().w3(0x30);
		st.ls.write_word(0x00, enc3(SpuOpcode::BI, 0, 10, 0));
		st.ls.write_word(0x30, stop(3));
		st.pc = 0;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 3u);
		EXPECT_EQ(st.pc, 0x34u);
	}
	// BISL: also writes the link.
	{
		SpuState st;
		st.r[10] = VRegBuilder().w3(0x40);
		st.ls.write_word(0x00, enc3(SpuOpcode::BISL, 11, 10, 0));
		st.ls.write_word(0x40, stop(4));
		st.pc = 0;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 4u);
		EXPECT_EQ(st.r[11], VReg::from32r(4));
		EXPECT_EQ(st.pc, 0x44u);
	}
	// IRET: pc = srr0.
	{
		SpuState st;
		st.srr0 = 0x50;
		st.ls.write_word(0x00, enc3(SpuOpcode::IRET, 0, 0, 0));
		st.ls.write_word(0x50, stop(5));
		st.pc = 0;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 5u);
		EXPECT_EQ(st.pc, 0x54u);
	}
	// BISLED: no pending events -> always falls through, link still written.
	{
		SpuState st;
		st.r[10] = VRegBuilder().w3(0x60); // would branch to 0x60
		st.ls.write_word(0x00, enc3(SpuOpcode::BISLED, 11, 10, 0));
		st.ls.write_word(0x04, stop(6));
		st.pc = 0;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 6u);
		EXPECT_EQ(st.r[11], VReg::from32r(4));
		EXPECT_EQ(st.pc, 0x08u);
	}
}

TEST(SpuBranch, InterruptDelivery)
{
	{
		SpuState st;
		st.event_mask = spevent::SIGNAL_1;
		st.set_event(spevent::SIGNAL_1);
		st.r[10] = VRegBuilder().w3(0x60);
		st.ls.write_word(0x00, enc3(SpuOpcode::BISLED, 11, 10, 0));
		st.ls.write_word(0x04, stop(6));
		st.ls.write_word(0x60, stop(7));
		st.pc = 0;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 7u);
		EXPECT_EQ(st.r[11], VReg::from32r(4));
		EXPECT_EQ(st.pc, 0x64u);
		EXPECT_EQ(st.srr0, 0u);
		EXPECT_FALSE(st.interrupt_enabled);
	}
	{
		SpuState st;
		st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRA, 0, 0x20));
		st.ls.write_word(0x60, stop(7));
		st.ls.write_word(0x80, stop(8));
		st.ls.write_word(0x100, enc3(SpuOpcode::BISLED, 11, 10, 0) | kEnableInterrupts);
		st.r[10] = VRegBuilder().w3(0x60);
		st.event_mask = spevent::DMA_CMD_STALL_NOTIFY;
		st.set_event(spevent::DMA_CMD_STALL_NOTIFY);
		st.pc = 0x100;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 8u);
		EXPECT_EQ(st.r[11], VReg::from32r(0x104));
		EXPECT_EQ(st.pc, 0x84u);
		EXPECT_EQ(st.srr0, 0x60u);
		EXPECT_FALSE(st.interrupt_enabled);
	}
	{
		SpuState st;
		st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRA, 0, 0x20));
		st.ls.write_word(0x60, stop(7));
		st.ls.write_word(0x80, stop(8));
		st.ls.write_word(0x100, enc3(SpuOpcode::IRET, 0, 0, 0) | kEnableInterrupts);
		st.srr0 = 0x60;
		st.event_mask = spevent::DMA_CMD_STALL_NOTIFY;
		st.set_event(spevent::DMA_CMD_STALL_NOTIFY);
		st.pc = 0x100;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 8u);
		EXPECT_EQ(st.pc, 0x84u);
		EXPECT_EQ(st.srr0, 0x60u);
		EXPECT_FALSE(st.interrupt_enabled);
	}
	{
		SpuState st;
		st.event_status = spevent::SIGNAL_1;
		st.event_count = false;
		st.r[10] = VRegBuilder().w3(0x60);
		st.ls.write_word(0x00, enc3(SpuOpcode::BISLED, 11, 10, 0) | kEnableInterrupts);
		st.ls.write_word(0x04, stop(6));
		st.ls.write_word(0x60, stop(7));
		st.pc = 0;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 6u);
		EXPECT_EQ(st.r[11], VReg::from32r(4));
		EXPECT_EQ(st.pc, 0x08u);
	EXPECT_EQ(st.srr0, 0u);
	EXPECT_FALSE(st.interrupt_enabled);
	}
}

TEST(SpuBranch, BisledCollectsLostReservationEvents)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	const u8 orig[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
	std::memcpy(mem.ptr(0x00008000), orig, sizeof(orig));
	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::LLR_LOST);
	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00008000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);
	ASSERT_TRUE(mem.reservation_valid());

	const u8 changed[16] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
	std::memcpy(mem.ptr(0x00008000), changed, sizeof(changed));
	st.r[10] = VRegBuilder().w3(0x60);
	st.ls.write_word(0x00, enc3(SpuOpcode::BISLED, 11, 10, 0));
	st.ls.write_word(0x04, stop(6));
	st.ls.write_word(0x60, stop(7));
	st.pc = 0;

	const SpuRunResult r = spu_run(st, 8);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 7u);
	EXPECT_EQ(st.r[11], VReg::from32r(4));
	EXPECT_EQ(st.pc, 0x64u);
	EXPECT_NE(st.event_status & spevent::LLR_LOST, 0u);
	EXPECT_FALSE(mem.reservation_valid());
}

TEST(SpuBranch, BisledCollectsDecrementerUnderflowEvents)
{
	SpuState st;
	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::DECREMENTER);
	spu_write_channel(st, spuch::DEC_W, 5000);
	st.dec_now = 6000;
	st.r[10] = VRegBuilder().w3(0x60);
	st.ls.write_word(0x00, enc3(SpuOpcode::BISLED, 11, 10, 0));
	st.ls.write_word(0x04, stop(6));
	st.ls.write_word(0x60, stop(7));
	st.pc = 0;

	const SpuRunResult r = spu_run(st, 8);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 7u);
	EXPECT_EQ(st.r[11], VReg::from32r(4));
	EXPECT_EQ(st.pc, 0x64u);
	EXPECT_NE(st.event_status & spevent::DECREMENTER, 0u);
	EXPECT_EQ(st.read_dec() >> 32, 0u);
}

TEST(SpuBranch, BisledDoesNotBranchOnCollectedButMaskedEvents)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	const u8 orig[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
	std::memcpy(mem.ptr(0x00008000), orig, sizeof(orig));
	spu_write_channel(st, spuch::EVENT_MASK_W, 0);
	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00008000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);
	ASSERT_TRUE(mem.reservation_valid());

	const u8 changed[16] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
	std::memcpy(mem.ptr(0x00008000), changed, sizeof(changed));
	st.r[10] = VRegBuilder().w3(0x60);
	st.ls.write_word(0x00, enc3(SpuOpcode::BISLED, 11, 10, 0));
	st.ls.write_word(0x04, stop(6));
	st.ls.write_word(0x60, stop(7));
	st.pc = 0;

	const SpuRunResult r = spu_run(st, 8);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 6u);
	EXPECT_EQ(st.r[11], VReg::from32r(4));
	EXPECT_EQ(st.pc, 0x08u);
	EXPECT_NE(st.event_status & spevent::LLR_LOST, 0u);
	EXPECT_FALSE(st.event_count);
	EXPECT_FALSE(mem.reservation_valid());
}

TEST(SpuBranch, IndirectConditionalBranch)

{
	// BIZ taken: rt word 0, ra word3 gives the target.
	{
		SpuState st;
		st.r[10] = VReg::from32r(0);
		st.r[11] = VRegBuilder().w3(0x28);
		st.ls.write_word(0x00, enc3(SpuOpcode::BIZ, 10, 11, 0));
		st.ls.write_word(0x28, stop(7));
		st.pc = 0;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 7u);
		EXPECT_EQ(st.pc, 0x2Cu);

		// BIZ not taken: word non-zero.
		st = SpuState{};
		st.r[10] = VReg::from32r(1);
		st.r[11] = VRegBuilder().w3(0x28);
		st.ls.write_word(0x00, enc3(SpuOpcode::BIZ, 10, 11, 0));
		st.ls.write_word(0x04, stop(2));
		st.ls.write_word(0x28, stop(7));
		st.pc = 0;
		const SpuRunResult r2 = spu_run(st, 8);
		EXPECT_TRUE(r2.halted);
		EXPECT_EQ(r2.signal, 2u);
		EXPECT_EQ(st.pc, 0x08u);

		// BINZ taken: word non-zero.
		st = SpuState{};
		st.r[10] = VReg::from32r(1);
		st.r[11] = VRegBuilder().w3(0x28);
		st.ls.write_word(0x00, enc3(SpuOpcode::BINZ, 10, 11, 0));
		st.ls.write_word(0x28, stop(7));
		st.pc = 0;
		const SpuRunResult r3 = spu_run(st, 8);
		EXPECT_TRUE(r3.halted);
		EXPECT_EQ(r3.signal, 7u);
		EXPECT_EQ(st.pc, 0x2Cu);
	}
	// BIHZ/BIHNZ operate on halfword 6.
	{
		SpuState st;
		st.r[10] = VRegBuilder().w3(0x00000000);
		st.r[11] = VRegBuilder().w3(0x38);
		st.ls.write_word(0x00, enc3(SpuOpcode::BIHZ, 10, 11, 0));
		st.ls.write_word(0x38, stop(8));
		st.pc = 0;
		const SpuRunResult r = spu_run(st, 8);
		EXPECT_TRUE(r.halted);
		EXPECT_EQ(r.signal, 8u);
		EXPECT_EQ(st.pc, 0x3Cu);

		st = SpuState{};
		st.r[10] = VRegBuilder().w3(0x00050000);
		st.r[11] = VRegBuilder().w3(0x38);
		st.ls.write_word(0x00, enc3(SpuOpcode::BIHNZ, 10, 11, 0));
		st.ls.write_word(0x38, stop(9));
		st.pc = 0;
		const SpuRunResult r2 = spu_run(st, 8);
		EXPECT_TRUE(r2.halted);
		EXPECT_EQ(r2.signal, 9u);
		EXPECT_EQ(st.pc, 0x3Cu);
	}
}

TEST(SpuBranch, BranchHintsAreNoops)
{
	// HBR/HBRA/HBRR hint signals don't change control flow in this reference.
	SpuState st;
	st.ls.write_word(0x00, enc3(SpuOpcode::HBR, 0, 0, 0));
	st.ls.write_word(0x04, enc_ri16(SpuOpcode::HBRA, 0, 0x0100));
	st.ls.write_word(0x08, enc_ri16(SpuOpcode::HBRR, 0, 0x0100));
	st.ls.write_word(0x0C, stop(1));
	st.pc = 0;
	const SpuRunResult r = spu_run(st, 8);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 1u);
	EXPECT_EQ(r.steps, 4u);
	EXPECT_EQ(st.pc, 0x10u);
}