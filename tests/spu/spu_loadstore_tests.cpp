#include <cstdint>

#include <gtest/gtest.h>

#include "../../src/spu/mfc.h"
#include "test_helpers.h"

using namespace cellforge::spu;
using namespace cellforge::spu::testutil;

namespace {

VReg from_words(u32 w0, u32 w1, u32 w2, u32 w3)
{
	VReg r;
	r.set_u32(0, w0);
	r.set_u32(1, w1);
	r.set_u32(2, w2);
	r.set_u32(3, w3);
	return r;
}

} // namespace

// ---------------------------------------------------------------------------
// Indexed quad load/store: LQX / STQX
// ---------------------------------------------------------------------------

TEST(SpuLoadStore, IndexedQuadRoundTrip)
{
	SpuState st;
	const VReg pattern = from_words(0x01020304, 0x11121314, 0x21222324, 0x31323334);

	st.r[9] = pattern;
	st.r[10] = VReg::from32r(0x100);
	st.r[11] = VReg::from32r(0x40); // 0x140, quad aligned

	st.ls.write_word(0x00, enc3(SpuOpcode::STQX, 9, 10, 11));
	st.ls.write_word(0x04, enc3(SpuOpcode::LQX, 8, 10, 11));
	st.ls.write_word(0x08, 0x00000001);
	st.pc = 0;
	const SpuRunResult r = spu_run(st, 8);

	EXPECT_TRUE(r.halted);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(st.ls.read_quad(0x140), pattern);
	EXPECT_EQ(st.r[8], pattern);
}

TEST(SpuLoadStore, IndexedQuadWraps)
{
	// (0x3FFF0 + 0x40) overflows the local store and wraps to address 0x30.
	SpuState st;
	const VReg pattern = from_words(0xA1B2C3D4, 0x00000000, 0x00000000, 0xDEADBEEF);

	st.r[9] = pattern;
	st.r[10] = VReg::from32r(0x3FFF0);
	st.r[11] = VReg::from32r(0x40);

	st.ls.write_word(0x00, enc3(SpuOpcode::STQX, 9, 10, 11));
	st.ls.write_word(0x04, enc3(SpuOpcode::LQX, 8, 10, 11));
	st.ls.write_word(0x08, 0x00000001);
	st.pc = 0;
	const SpuRunResult r = spu_run(st, 8);

	EXPECT_TRUE(r.halted);
	EXPECT_EQ(st.ls.read_quad(0x30), pattern);
	EXPECT_EQ(st.r[8], pattern);
}

// ---------------------------------------------------------------------------
// Absolute and displacement forms: LQA/STQA, LQD/STQD
// ---------------------------------------------------------------------------

TEST(SpuLoadStore, AbsoluteQuadRoundTrip)
{
	SpuState st;
	const VReg pattern = from_words(0xFFEEDDCC, 0xBBAA9988, 0x77665544, 0x33221100);

	// i16 0x100 -> address (0 + 0x100 << 2) & 0x3fff0 = 0x400.
	st.r[9] = pattern;
	st.ls.write_word(0x00, enc_ri16(SpuOpcode::STQA, 9, 0x0100));
	st.ls.write_word(0x04, enc_ri16(SpuOpcode::LQA, 8, 0x0100));
	st.ls.write_word(0x08, 0x00000001);
	st.pc = 0;
	const SpuRunResult r = spu_run(st, 8);

	EXPECT_TRUE(r.halted);
	EXPECT_EQ(st.ls.read_quad(0x400), pattern);
	EXPECT_EQ(st.r[8], pattern);
}

TEST(SpuLoadStore, DisplacementQuadRoundTrip)
{
	SpuState st;
	const VReg pattern = from_words(0x00000001, 0x00000002, 0x00000003, 0x00000004);

	// si10 = 3 -> offset 3*16 = 0x30; base 0x1000 -> 0x1030.
	st.r[9] = pattern;
	st.r[10] = VReg::from32r(0x1000);
	st.ls.write_word(0x00, enc_rri(SpuOpcode::STQD, 9, 10, 3, 10));
	st.ls.write_word(0x04, enc_rri(SpuOpcode::LQD, 8, 10, 3, 10));
	st.ls.write_word(0x08, 0x00000001);
	st.pc = 0;
	const SpuRunResult r = spu_run(st, 8);

	EXPECT_TRUE(r.halted);
	EXPECT_EQ(st.ls.read_quad(0x1030), pattern);
	EXPECT_EQ(st.r[8], pattern);
}

TEST(SpuLoadStore, RelativeQuadRoundTrip)
{
	// STQR/LQR are relative to the current pc; both are placed so their target
	// quad (pc 0x00 vs 0x04 with imm 8) resolves to the same 0x20..0x2F block.
	SpuState st;
	const VReg pattern = from_words(0xCAFEBABE, 0x0DDF00D0, 0x12345678, 0x9ABCDEF0);

	st.r[9] = pattern;
	st.ls.write_word(0x00, enc_ri16(SpuOpcode::STQR, 9, 0x0008));
	st.ls.write_word(0x04, enc_ri16(SpuOpcode::LQR, 8, 0x0008));
	st.ls.write_word(0x08, 0x00000001);
	st.pc = 0;
	const SpuRunResult r = spu_run(st, 8);

	EXPECT_TRUE(r.halted);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(st.r[8], pattern);
	EXPECT_EQ(st.ls.read_quad(0x20), pattern);
	EXPECT_EQ(st.pc, 0x08u);
}

// ---------------------------------------------------------------------------
// Byte/halfword/word/doubleword mask builders
// ---------------------------------------------------------------------------

namespace {

VReg base_mask()
{
	return VReg::from64(0x18191A1B1C1D1E1Full, 0x1011121314151617ull);
}

} // namespace

TEST(SpuLoadStore, MaskBuilders)
{
	// Address words arrive in word 3 of ra/rb; use clean 0x10 + 0x03.
	{
		SpuState st;
		st.r[10] = VRegBuilder().w3(0x10);
		st.r[11] = VRegBuilder().w3(0x03);
		run_inst(st, enc3(SpuOpcode::CBX, 12, 10, 11));
		VReg e = base_mask(); // t = ~(0x13) & 0xF = 0xC
		e.set_byte(0x0C, 0x03);
		EXPECT_EQ(st.r[12], e);
	}
	// CHX: halfword pair index = (~(a+b) & 0xE) >> 1.
	{
		SpuState st;
		st.r[10] = VRegBuilder().w3(0x10);
		st.r[11] = VRegBuilder().w3(0x03);
		run_inst(st, enc3(SpuOpcode::CHX, 12, 10, 11));
		VReg e = base_mask();
		e.set_u16(6, 0x0203);
		EXPECT_EQ(st.r[12], e);
	}
	// CWX: word index = (~(a+b) & 0xC) >> 2.
	{
		SpuState st;
		st.r[10] = VRegBuilder().w3(0x10);
		st.r[11] = VRegBuilder().w3(0x03);
		run_inst(st, enc3(SpuOpcode::CWX, 12, 10, 11));
		VReg e = base_mask();
		e.set_u32(3, 0x00010203);
		EXPECT_EQ(st.r[12], e);
	}
	// CDX: doubleword index = (~(a+b) & 0x8) >> 3.
	{
		SpuState st;
		st.r[10] = VRegBuilder().w3(0x10);
		st.r[11] = VRegBuilder().w3(0x03);
		run_inst(st, enc3(SpuOpcode::CDX, 12, 10, 11));
		VReg e = base_mask();
		e.set_u64(1, 0x0001020304050607ull);
		EXPECT_EQ(st.r[12], e);
	}
}

TEST(SpuLoadStore, MaskBuildersImmediate)
{
	// CBD/CHD/CWD/CDD use an i7 immediate plus ra instead of rb.
	// ra word3 = 0x12, i7 = 0x05 -> sum 0x17.
	{
		SpuState st;
		st.r[10] = VRegBuilder().w3(0x12);
		run_inst(st, enc_rri(SpuOpcode::CBD, 12, 10, 0x05, 7));
		VReg e = base_mask();
		e.set_byte(8, 0x03);
		EXPECT_EQ(st.r[12], e);
	}
	{
		SpuState st;
		st.r[10] = VRegBuilder().w3(0x12);
		run_inst(st, enc_rri(SpuOpcode::CHD, 12, 10, 0x05, 7));
		VReg e = base_mask();
		e.set_u16(4, 0x0203);
		EXPECT_EQ(st.r[12], e);
	}
	{
		SpuState st;
		st.r[10] = VRegBuilder().w3(0x12);
		run_inst(st, enc_rri(SpuOpcode::CWD, 12, 10, 0x05, 7));
		VReg e = base_mask();
		e.set_u32(2, 0x00010203);
		EXPECT_EQ(st.r[12], e);
	}
	{
		SpuState st;
		st.r[10] = VRegBuilder().w3(0x12);
		run_inst(st, enc_rri(SpuOpcode::CDD, 12, 10, 0x05, 7));
		VReg e = base_mask();
		e.set_u64(1, 0x0001020304050607ull);
		EXPECT_EQ(st.r[12], e);
	}
}

// ---------------------------------------------------------------------------
// Channel operations
// ---------------------------------------------------------------------------

TEST(SpuLoadStore, ChannelsFollowRealSemantics)
{
	SpuState st;

	// Event mask determines the masked view of the latched event status. The
	// latched status is set *before* the mask so the mask write refreshes the
	// pending flag `rchcnt` reports (`set_events`/mask path, SPUThread.cpp:6387).
	st.event_status = 0x00000201; // signal-1 event + tag-status-update event
	st.r[10] = VRegBuilder().w3(0x000000FF);
	run_inst(st, enc3(SpuOpcode::WRCH, 10, spuch::EVENT_MASK_W, 0));

	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::EVENT_STAT, 0));
	EXPECT_EQ(st.r[12].u32(3), 1u);
	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::EVENT_STAT, 0));
	EXPECT_EQ(st.r[11].u32(3), 0x00000001u); // only the masked bit is visible

	st.r[10] = VRegBuilder().w3(0x00000001);
	run_inst(st, enc3(SpuOpcode::WRCH, 10, spuch::EVENT_ACK, 0));
	EXPECT_EQ(st.event_status, 0x00000200u); // masked-out event stays latched

	// Outbound mailbox: writable while empty, not while holding a word.
	EXPECT_EQ(spu_channel_count(st, spuch::OUT_MAILBOX), 1u);
	st.r[10] = VRegBuilder().w3(0xCAFEBABE);
	run_inst(st, enc3(SpuOpcode::WRCH, 10, spuch::OUT_MAILBOX, 0));
	EXPECT_EQ(st.out_mbox[0], 0xCAFEBABEu);
	EXPECT_EQ(spu_channel_count(st, spuch::OUT_MAILBOX), 0u);
	st.r[10] = VRegBuilder().w3(0x1111FFFF);
	run_inst(st, enc3(SpuOpcode::WRCH, 10, spuch::OUT_MAILBOX, 0));
	EXPECT_TRUE(st.channel_waiting());
	EXPECT_EQ(st.out_mbox[0], 0xCAFEBABEu);
	u32 popped = 0;
	ASSERT_TRUE(st.pop_out_mailbox(popped));
	EXPECT_EQ(popped, 0xCAFEBABEu);
	run_inst(st, enc3(SpuOpcode::WRCH, 10, spuch::OUT_MAILBOX, 0));
	EXPECT_EQ(st.out_mbox[0], 0x1111FFFFu);

	st.r[10] = VRegBuilder().w3(0x00000200 | spevent::SPU_MAILBOX_WRITTEN);
	run_inst(st, enc3(SpuOpcode::WRCH, 10, spuch::EVENT_ACK, 0));
	EXPECT_EQ(st.event_status, 0u);

	// Inbound mailbox: count tracks pending words, RDCH pops FIFO order.
	ASSERT_TRUE(st.push_in_mailbox(0x11111111));
	ASSERT_TRUE(st.push_in_mailbox(0x22222222));
	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::IN_MAILBOX, 0));
	EXPECT_EQ(st.r[12].u32(3), 2u);
	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::IN_MAILBOX, 0));
	EXPECT_EQ(st.r[11].u32(3), 0x11111111u);
	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::IN_MAILBOX, 0));
	EXPECT_EQ(st.r[12].u32(3), 1u);

	// Signal notification: read-only channel fed by the host; count mirrors data.
	st.set_signal_notify(false, 0x00AA00AA);
	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::SIG_NOTIFY_1, 0));
	EXPECT_EQ(st.r[12].u32(3), 1u);
	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::SIG_NOTIFY_1, 0));
	EXPECT_EQ(st.r[11].u32(3), 0x00AA00AAu);
	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::SIG_NOTIFY_1, 0));
	EXPECT_EQ(st.r[12].u32(3), 0u);

	// Machine status / reserved channels.
	st.interrupt_enabled = true;
	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::MACH_STAT, 0));
	EXPECT_EQ(st.r[11].u32(3), 1u);
	run_inst(st, enc3(SpuOpcode::RDCH, 11, 31, 0));
	EXPECT_EQ(st.r[11].u32(3), 0u); // reserved channel reads as zero
}

TEST(SpuLoadStore, RdchInMboxBlocksUntilMailboxWrite)
{
	SpuState st;
	st.r[3] = VRegBuilder().w3(0xDEADBEEFu);
	st.ls.write_word(0, enc3(SpuOpcode::RDCH, 3, spuch::IN_MAILBOX, 0));
	st.ls.write_word(4, opcode_field(SpuOpcode::NOP) << 21);
	st.ls.write_word(8, 0x00000001u);
	st.pc = 0;

	const SpuRunResult blocked = spu_run(st, 16);
	EXPECT_TRUE(blocked.channel_wait);
	EXPECT_FALSE(blocked.stopped());
	EXPECT_EQ(blocked.steps, 0u);
	EXPECT_EQ(st.pc, 0u);
	EXPECT_EQ(st.r[3].u32(3), 0xDEADBEEFu);
	EXPECT_TRUE(st.channel_waiting());
	EXPECT_NE(st.status & kSpuStatusRunning, 0u);

	ASSERT_TRUE(st.push_in_mailbox(0x12345678u));
	EXPECT_FALSE(st.channel_waiting());
	EXPECT_EQ(st.pc, 0u);

	const SpuRunResult resumed = spu_run(st, 16);
	EXPECT_FALSE(resumed.channel_wait);
	EXPECT_TRUE(resumed.halted);
	EXPECT_EQ(resumed.steps, 3u);
	EXPECT_EQ(st.r[3].u32(3), 0x12345678u);
	EXPECT_EQ(st.pc, 8u);
}

TEST(SpuLoadStore, RdchSigNotify1BlocksUntilValueArrives)
{
	SpuState st;
	st.r[3] = VRegBuilder().w3(0xDEADBEEFu);
	st.ls.write_word(0, enc3(SpuOpcode::RDCH, 3, spuch::SIG_NOTIFY_1, 0));
	st.ls.write_word(4, opcode_field(SpuOpcode::NOP) << 21);
	st.ls.write_word(8, 0x00000001u);
	st.pc = 0;

	const SpuRunResult blocked = spu_run(st, 16);
	EXPECT_TRUE(blocked.channel_wait);
	EXPECT_FALSE(blocked.stopped());
	EXPECT_EQ(blocked.steps, 0u);
	EXPECT_EQ(st.pc, 0u);
	EXPECT_EQ(st.r[3].u32(3), 0xDEADBEEFu);
	EXPECT_TRUE(st.channel_waiting(SpuChannelWaitKind::SigNotify1));
	EXPECT_NE(st.status & kSpuStatusRunning, 0u);

	st.set_signal_notify(false, 0x12345678u);
	EXPECT_FALSE(st.channel_waiting());
	EXPECT_TRUE(st.sig_notify_1_ready);
	EXPECT_NE(st.event_status & spevent::SIGNAL_1, 0u);

	const SpuRunResult resumed = spu_run(st, 16);
	EXPECT_FALSE(resumed.channel_wait);
	EXPECT_TRUE(resumed.halted);
	EXPECT_EQ(resumed.steps, 3u);
	EXPECT_EQ(st.r[3].u32(3), 0x12345678u);
	EXPECT_EQ(st.pc, 8u);
	EXPECT_FALSE(st.sig_notify_1_ready);
}

TEST(SpuLoadStore, WrchOutMboxBlocksUntilMailboxRead)
{
	SpuState st;
	ASSERT_TRUE(st.push_out_mailbox(0xCAFEBABEu));
	st.r[3] = VRegBuilder().w3(0x11111111u);
	st.ls.write_word(0, enc3(SpuOpcode::WRCH, 3, spuch::OUT_MAILBOX, 0));
	st.ls.write_word(4, opcode_field(SpuOpcode::NOP) << 21);
	st.ls.write_word(8, 0x00000001u);
	st.pc = 0;

	const SpuRunResult blocked = spu_run(st, 16);
	EXPECT_TRUE(blocked.channel_wait);
	EXPECT_FALSE(blocked.stopped());
	EXPECT_EQ(blocked.steps, 0u);
	EXPECT_EQ(st.pc, 0u);
	EXPECT_EQ(st.r[3].u32(3), 0x11111111u);
	EXPECT_EQ(st.out_mbox[0], 0xCAFEBABEu);
	EXPECT_TRUE(st.channel_waiting(SpuChannelWaitKind::OutMailbox));

	u32 popped = 0;
	ASSERT_TRUE(st.pop_out_mailbox(popped));
	EXPECT_EQ(popped, 0xCAFEBABEu);
	EXPECT_FALSE(st.channel_waiting());

	const SpuRunResult resumed = spu_run(st, 16);
	EXPECT_FALSE(resumed.channel_wait);
	EXPECT_TRUE(resumed.halted);
	EXPECT_EQ(resumed.steps, 3u);
	EXPECT_EQ(st.out_mbox[0], 0x11111111u);
	EXPECT_EQ(st.pc, 8u);
}

TEST(SpuLoadStore, WrchOutIntrMboxBlocksUntilInterruptMailboxRead)
{
	SpuState st;
	ASSERT_TRUE(st.push_out_intr_mailbox(0xCAFEBABEu));
	st.r[3] = VRegBuilder().w3(0x11111111u);
	st.ls.write_word(0, enc3(SpuOpcode::WRCH, 3, spuch::OUT_INTR_MAILBOX, 0));
	st.ls.write_word(4, opcode_field(SpuOpcode::NOP) << 21);
	st.ls.write_word(8, 0x00000001u);
	st.pc = 0;

	const SpuRunResult blocked = spu_run(st, 16);
	EXPECT_TRUE(blocked.channel_wait);
	EXPECT_FALSE(blocked.stopped());
	EXPECT_EQ(blocked.steps, 0u);
	EXPECT_EQ(st.pc, 0u);
	EXPECT_EQ(st.r[3].u32(3), 0x11111111u);
	EXPECT_EQ(st.out_intr_mbox[0], 0xCAFEBABEu);
	EXPECT_EQ(st.event_status, 0u);
	EXPECT_TRUE(st.channel_waiting(SpuChannelWaitKind::OutIntrMailbox));

	u32 popped = 0;
	ASSERT_TRUE(st.pop_out_intr_mailbox(popped));
	EXPECT_EQ(popped, 0xCAFEBABEu);
	EXPECT_FALSE(st.channel_waiting());

	const SpuRunResult resumed = spu_run(st, 16);
	EXPECT_FALSE(resumed.channel_wait);
	EXPECT_TRUE(resumed.halted);
	EXPECT_EQ(resumed.steps, 3u);
	EXPECT_EQ(st.out_intr_mbox[0], 0x11111111u);
	EXPECT_EQ(st.event_status, spevent::PU_INT_MAILBOX_AVAIL);
	EXPECT_EQ(st.pc, 8u);
}

TEST(SpuLoadStore, SpecialRegistersAreNoopsForNow)
{
	SpuState st;
	st.srr0 = 0x1234;

	// MTSPR is a no-op in v0.1: the write is dropped, srr0 unchanged.
	st.r[10] = VReg::from32r(0x5678);
	run_inst(st, enc3(SpuOpcode::MTSPR, 10, 0, 0));
	EXPECT_EQ(st.srr0, 0x1234u);

	// MFSPR reads nothing yet and clears the destination.
	run_inst(st, enc3(SpuOpcode::MFSPR, 11, 0, 0));
	EXPECT_EQ(st.r[11], VReg{});
}

// ---------------------------------------------------------------------------
// Immediate constant loads
// ---------------------------------------------------------------------------

TEST(SpuLoadStore, ImmediateLoads)
{
	SpuState st;

	// IL sign-extends the 16-bit value.
	run_inst(st, enc_ri16(SpuOpcode::IL, 10, 0x7FFF));
	EXPECT_EQ(st.r[10], VReg::from32r(0x00007FFF));

	run_inst(st, enc_ri16(SpuOpcode::IL, 10, 0xFFFE)); // -2
	EXPECT_EQ(st.r[10], VReg::from32r(0xFFFFFFFE));

	// ILH loads the 16-bit immediate into every halfword.
	run_inst(st, enc_ri16(SpuOpcode::ILH, 10, 0xCDEF));
	EXPECT_EQ(st.r[10], VReg::from64(0xCDEFCDEFCDEFCDEFull, 0xCDEFCDEFCDEFCDEFull));

	// ILHU shifts the immediate into the top half of every word.
	run_inst(st, enc_ri16(SpuOpcode::ILHU, 10, 0xCDEF));
	EXPECT_EQ(st.r[10], VReg::from32r(0xCDEF0000));

	// ILA: 18-bit zero-extended.
	run_inst(st, enc_ri(SpuOpcode::ILA, 10, 0x2ABCD, 18));
	EXPECT_EQ(st.r[10], VReg::from32r(0x0002ABCD));

	run_inst(st, enc_ri(SpuOpcode::ILA, 10, 0x3FFFF, 18));
	EXPECT_EQ(st.r[10], VReg::from32r(0x0003FFFF));

	// IOHL ORs a 16-bit immediate into every word (sequenced after IL).
	SpuState prog;
	prog.ls.write_word(0x00, enc_ri16(SpuOpcode::IL, 10, 0x1234));
	prog.ls.write_word(0x04, enc_ri16(SpuOpcode::IOHL, 10, 0x5678));
	prog.ls.write_word(0x08, 0x00000001);
	prog.pc = 0;
	const SpuRunResult r = spu_run(prog, 8);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(prog.r[10], VReg::from32r(0x0000567C)); // 0x1234 | 0x5678
}