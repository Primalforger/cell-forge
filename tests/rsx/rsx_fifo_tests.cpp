#include <gtest/gtest.h>

#include "fifo.h"

using namespace cellforge::rsx;

namespace {

// Builds a register command: `count` argument words starting at register
// `reg` (low 16 bits, 4-byte aligned).
u32 make_cmd(u32 reg, u32 count, bool increment = true)
{
	u32 c = (reg & 0xfffc) | ((count & 0x7ff) << 18);
	if (!increment)
	{
		c |= kMethodNonIncrementCmd;
	}
	return c;
}

// Stages a command word at an arbitrary window offset, the way a guest poking
// the mapped DMA window can place a packet anywhere in the ring.
void write_window(FifoControl& f, u32 offset, u32 value)
{
	u8* p = f.window_ptr(offset);
	p[0] = static_cast<u8>(value >> 24);
	p[1] = static_cast<u8>(value >> 16);
	p[2] = static_cast<u8>(value >> 8);
	p[3] = static_cast<u8>(value);
}

} // namespace

// ---- command-word decoding -------------------------------------------------

TEST(RsxFifoDecode, SingleArgumentPacket)
{
	const CommandInfo info = decode_command(make_cmd(0x1a0, 1));
	EXPECT_EQ(info.count, 1u);
	EXPECT_EQ(info.reg, 0x1a0u);
	EXPECT_TRUE(info.increment);
	EXPECT_FALSE(info.flow_control);
	EXPECT_FALSE(info.malformed);
}

TEST(RsxFifoDecode, MultiArgumentPacketCountsWords)
{
	const CommandInfo info = decode_command(make_cmd(0x200, 7));
	EXPECT_EQ(info.count, 7u);
	EXPECT_EQ(info.reg, 0x200u);
}

TEST(RsxFifoDecode, ZeroCountIsNotMalformed)
{
	// A zero-length packet is a legal NOP, not a bad command.
	const CommandInfo info = decode_command(make_cmd(0x40, 0));
	EXPECT_EQ(info.count, 0u);
	EXPECT_FALSE(info.malformed);
}

TEST(RsxFifoDecode, RegisterIsMaskedToFourByteAlignment)
{
	// The low two bits are not part of the register number.
	const CommandInfo info = decode_command((0x1a3u & 0xfffc) | (1u << 18));
	EXPECT_EQ(info.reg, 0x1a0u);
}

TEST(RsxFifoDecode, NonIncrementPacket)
{
	const CommandInfo info = decode_command(make_cmd(0x300, 4, false));
	EXPECT_FALSE(info.increment);
	EXPECT_EQ(info.count, 4u);
}

TEST(RsxFifoDecode, FlowControlWordsPassThrough)
{
	EXPECT_TRUE(decode_command(kMethodOldJumpCmd).flow_control);
	EXPECT_TRUE(decode_command(kMethodNewJumpCmd).flow_control);
	EXPECT_TRUE(decode_command(kMethodCallCmd).flow_control);
	EXPECT_TRUE(decode_command(kMethodReturnCmd).flow_control);
}

TEST(RsxFifoDecode, NonMethodEncodingsAreMalformed)
{
	// A reserved bit pattern that is not one of the flow-control encodings:
	// bit 0 clear, but the non-method mask still set.
	const u32 bogus = 0x00030000u;
	EXPECT_TRUE(decode_command(bogus).malformed);
	EXPECT_FALSE(decode_command(bogus).flow_control);
}

// ---- pushing and the ring --------------------------------------------------

TEST(RsxFifo, PushAdvancesPutByFour)
{
	FifoControl f;
	EXPECT_EQ(f.put(), 0u);
	f.push(make_cmd(0x10, 1));
	EXPECT_EQ(f.put(), 4u);
	EXPECT_EQ(f.get(), 0u);
	EXPECT_TRUE(f.has_data());
}

TEST(RsxFifo, EmptyFifoReportsEmpty)
{
	FifoControl f;
	EXPECT_FALSE(f.has_data());
	RegisterPair d;
	f.read(d);
	EXPECT_EQ(d.reg, kFifoEmpty);
	EXPECT_EQ(f.state(), FifoState::empty);
}

TEST(RsxFifo, ReadingConsumesWords)
{
	FifoControl f;
	f.push(make_cmd(0x10, 1));
	f.push(0xdeadbeefu);
	f.push(make_cmd(0x14, 1));
	f.push(0xcafebabeu);

	RegisterPair d;
	f.read(d);
	EXPECT_EQ(d.reg, 0x10u);
	EXPECT_EQ(d.value, 0xdeadbeefu);
	EXPECT_TRUE(f.has_data());

	f.read(d);
	EXPECT_EQ(d.reg, 0x14u);
	EXPECT_EQ(d.value, 0xcafebabeu);
	EXPECT_FALSE(f.has_data());
}

TEST(RsxFifo, PushWrapsAtWindowEnd)
{
	FifoControl f;
	// Walk PUT up to the last two words of the window.
	for (u32 i = 0; i < (kDmaWindowSize - 8) / 4; i++)
	{
		f.push(0);
	}
	EXPECT_EQ(f.put(), kDmaWindowSize - 8);

	f.push(0x11111111u);
	EXPECT_EQ(f.put(), kDmaWindowSize - 4);
	f.push(0x22222222u);
	EXPECT_EQ(f.put(), 0u); // wrapped back to the start
}

TEST(RsxFifo, PacketStraddlingTheWindowEndIsReadInOrder)
{
	FifoControl f;
	// A two-argument packet whose arguments straddle the window end: the
	// command sits in the last word, the arguments in the first two.
	write_window(f, kDmaWindowSize - 4, make_cmd(0x20, 2));
	write_window(f, 0, 0xaaaaaaaa);
	write_window(f, 4, 0xbbbbbbbb);
	f.set_put(8);
	f.set_get(kDmaWindowSize - 4);

	RegisterPair d;
	f.read(d);
	EXPECT_EQ(d.reg, 0x20u);
	EXPECT_EQ(d.value, 0xaaaaaaaau);
	f.read(d);
	EXPECT_EQ(d.reg, 0x24u);
	EXPECT_EQ(d.value, 0xbbbbbbbbu);
	EXPECT_FALSE(f.has_data());
}

TEST(RsxFifo, WindowBoundsCheck)
{
	FifoControl f;
	EXPECT_TRUE(f.window_valid(0, 4));
	EXPECT_TRUE(f.window_valid(kDmaWindowSize - 4, 4));
	EXPECT_FALSE(f.window_valid(kDmaWindowSize - 4, 8));
	// Half-open interval: a zero-length access at the end is still in range.
	EXPECT_TRUE(f.window_valid(kDmaWindowSize, 0));
	EXPECT_FALSE(f.window_valid(kDmaWindowSize, 1));
}

// ---- packet decoding -------------------------------------------------------

TEST(RsxFifo, MultiArgumentPacketWalksRegisters)
{
	FifoControl f;
	// A three-word packet at register 0x200: arguments land at 0x200, 0x204,
	// 0x208.
	f.push(make_cmd(0x200, 3));
	f.push(0xaaaa0000u);
	f.push(0xbbbb0000u);
	f.push(0xcccc0000u);

	RegisterPair d;
	f.read(d);
	EXPECT_EQ(d.reg, 0x200u);
	EXPECT_EQ(d.value, 0xaaaa0000u);

	f.read(d);
	EXPECT_EQ(d.reg, 0x204u);
	EXPECT_EQ(d.value, 0xbbbb0000u);

	f.read(d);
	EXPECT_EQ(d.reg, 0x208u);
	EXPECT_EQ(d.value, 0xcccc0000u);

	EXPECT_FALSE(f.has_data());
}

TEST(RsxFifo, NonIncrementPacketHoldsRegister)
{
	FifoControl f;
	f.push(make_cmd(0x300, 3, false));
	f.push(0x11111111u);
	f.push(0x22222222u);
	f.push(0x33333333u);

	RegisterPair d;
	f.read(d);
	EXPECT_EQ(d.reg, 0x300u);
	f.read(d);
	EXPECT_EQ(d.reg, 0x300u); // does not advance
	f.read(d);
	EXPECT_EQ(d.reg, 0x300u);
}

TEST(RsxFifo, ZeroLengthPacketIsNop)
{
	FifoControl f;
	f.push(make_cmd(0x40, 0));
	f.push(make_cmd(0x44, 1));
	f.push(0xabcd0000u);

	RegisterPair d;
	f.read(d);
	EXPECT_EQ(d.reg, kFifoNop);
	EXPECT_EQ(f.state(), FifoState::nop);
	// The NOP still consumed its word, so the next read is the real packet.
	f.read(d);
	EXPECT_EQ(d.reg, 0x44u);
}

TEST(RsxFifo, MalformedCommandReportsError)
{
	FifoControl f;
	f.push(0x00030000u); // reserved, not flow control
	RegisterPair d;
	f.read(d);
	EXPECT_EQ(d.reg, kFifoError);
}

TEST(RsxFifo, FlowControlWordIsHandedBackVerbatim)
{
	FifoControl f;
	f.push(kMethodOldJumpCmd);
	f.push(make_cmd(0x50, 1));
	f.push(0x12345678u);

	RegisterPair d;
	f.read(d);
	EXPECT_EQ(d.reg, kMethodOldJumpCmd);
	// The puller consumed the jump word; the packet behind it is still intact.
	f.read(d);
	EXPECT_EQ(d.reg, 0x50u);
	EXPECT_EQ(d.value, 0x12345678u);
}

// ---- partial packets -------------------------------------------------------

TEST(RsxFifo, CommandWithoutArgumentParksMidPacket)
{
	FifoControl f;
	// Command word only: neither argument has arrived.
	f.push(make_cmd(0x80, 2));

	RegisterPair d;
	f.read(d);
	EXPECT_EQ(d.reg, kFifoEmpty);
	// The whole packet is still owed, not just the remainder.
	EXPECT_EQ(f.remaining_commands(), 2u);

	// The arguments arrive; the read resumes at the register the packet
	// started on rather than at a half-advanced cursor.
	f.push(0x55555555u);
	f.push(0x66666666u);
	f.read(d);
	EXPECT_EQ(d.reg, 0x80u);
	EXPECT_EQ(d.value, 0x55555555u);
	EXPECT_EQ(f.remaining_commands(), 1u);

	f.read(d);
	EXPECT_EQ(d.reg, 0x84u);
	EXPECT_EQ(d.value, 0x66666666u);
	EXPECT_EQ(f.remaining_commands(), 0u);
}

TEST(RsxFifo, AbortDropsPartialPacket)
{
	FifoControl f;
	f.push(make_cmd(0x80, 2));
	RegisterPair d;
	f.read(d);
	ASSERT_EQ(f.remaining_commands(), 2u);

	f.abort();
	EXPECT_EQ(f.remaining_commands(), 0u);
}

TEST(RsxFifo, SkipMethodsBatchesArguments)
{
	FifoControl f;
	f.push(make_cmd(0x100, 4));
	f.push(0x1u);
	f.push(0x2u);
	f.push(0x3u);
	f.push(0x4u);

	RegisterPair d;
	f.read(d); // first argument
	ASSERT_EQ(f.remaining_commands(), 3u);

	EXPECT_TRUE(f.skip_methods(2));
	EXPECT_EQ(f.remaining_commands(), 1u);

	f.read(d);
	EXPECT_EQ(d.reg, 0x10cu); // 0x100 + 3 * 4
	EXPECT_EQ(d.value, 0x4u);
}

TEST(RsxFifo, SkipMethodsBeyondRemainderReportsPartial)
{
	FifoControl f;
	f.push(make_cmd(0x100, 2));
	f.push(0x1u);
	f.push(0x2u);

	RegisterPair d;
	f.read(d);
	ASSERT_EQ(f.remaining_commands(), 1u);

	// Asking for more than is left consumes the rest and reports failure so the
	// caller falls back to word-at-a-time reads.
	EXPECT_FALSE(f.skip_methods(5));
	EXPECT_EQ(f.remaining_commands(), 0u);
	EXPECT_FALSE(f.has_data());
}

// ---- guest synchronization -------------------------------------------------

TEST(RsxFifo, ReadPutExposesTheGuestCursor)
{
	FifoControl f;
	f.push(0);
	EXPECT_EQ(f.read_put(), 4u);
}

TEST(RsxFifo, SetGetRewindsThePuller)
{
	FifoControl f;
	f.push(make_cmd(0x10, 1));
	f.push(0xaaaaaaaa);
	RegisterPair d;
	f.read(d);
	ASSERT_EQ(f.get(), 8u);

	f.set_get(0);
	EXPECT_EQ(f.get(), 0u);
	// The word is still in the window, so it reads again.
	f.read(d);
	EXPECT_EQ(d.reg, 0x10u);
}

namespace {

// Writes a big-endian word into the DMA window, the way the guest would.
void poke(FifoControl& f, u32 offset, u32 value)
{
	u8* p = f.window_ptr(offset);
	p[0] = static_cast<u8>(value >> 24);
	p[1] = static_cast<u8>(value >> 16);
	p[2] = static_cast<u8>(value >> 8);
	p[3] = static_cast<u8>(value);
}

} // namespace

TEST(RsxFifo, SpinArmsOnlyWhenPullerIsAlreadyParked)
{
	FifoControl f;
	// GET starts at 0, so naming address 0 arms the sentinel.
	f.set_get(0, kFifoPacketBegin);
	EXPECT_TRUE(f.spinning());

	// Naming an address the puller is not on cannot arm anything: GET would
	// have to move to get there, which is just the non-spinning case.
	FifoControl g;
	g.set_get(4, kFifoPacketBegin);
	EXPECT_FALSE(g.spinning());
	EXPECT_EQ(g.get(), 4u);
}

TEST(RsxFifo, SpinHoldsThePullerWhileTheSentinelRemains)
{
	FifoControl f;
	poke(f, 0, kFifoPacketBegin); // guest writes the sentinel where GET sits
	f.set_put(4);
	f.set_get(0, kFifoPacketBegin);

	RegisterPair d;
	f.read(d);
	EXPECT_EQ(d.reg, kFifoEmpty);
	EXPECT_EQ(f.state(), FifoState::spinning);
	// The puller has not consumed the word.
	EXPECT_EQ(f.get(), 0u);
}

TEST(RsxFifo, SpinReleasesWhenTheGuestOverwritesTheSentinel)
{
	FifoControl f;
	poke(f, 0, kFifoPacketBegin);
	f.set_put(4);
	f.set_get(0, kFifoPacketBegin);

	RegisterPair d;
	f.read(d);
	ASSERT_EQ(d.reg, kFifoEmpty);

	// The guest overwrites the sentinel with a real command and its argument.
	poke(f, 0, (0x1a0u & 0xfffc) | (1u << 18));
	poke(f, 4, 0xaaaa0000u);
	f.set_put(8);
	f.read(d);
	EXPECT_EQ(d.reg, 0x1a0u);
	EXPECT_EQ(d.value, 0xaaaa0000u);
	EXPECT_EQ(f.get(), 8u);
}

TEST(RsxFifo, SpinCompareIsTheWholeWord)
{
	FifoControl f;
	// A valid zero-length method whose high half differs from the sentinel:
	// bits 31/29 must be clear for a non-"non-method" word, so bit 30 is used
	// to change the high half without changing the meaning.
	poke(f, 0, 0x40000000u | 0x1a0u);
	f.set_put(4);
	f.set_get(0, kFifoPacketBegin);
	ASSERT_TRUE(f.memwatch_armed());

	RegisterPair d;
	f.read(d);
	// The puller consumed the word instead of parking on it.
	EXPECT_EQ(d.reg, kFifoNop);
	EXPECT_FALSE(f.spinning());
	EXPECT_FALSE(f.memwatch_armed());
	EXPECT_EQ(f.get(), 4u);
}

TEST(RsxFifo, SpinIsOneShot)
{
	FifoControl f;
	poke(f, 0, kFifoPacketBegin);
	f.set_put(4);
	f.set_get(0, kFifoPacketBegin);

	RegisterPair d;
	f.read(d);
	ASSERT_EQ(d.reg, kFifoEmpty);
	ASSERT_TRUE(f.memwatch_armed());

	// Overwrite, so the puller resumes and the arm is spent.
	poke(f, 0, (0x1a0u & 0xfffc) | (1u << 18));
	poke(f, 4, 0xaaaa0000u);
	f.set_put(8);
	f.read(d);
	ASSERT_EQ(d.reg, 0x1a0u);
	EXPECT_FALSE(f.memwatch_armed());

	// Putting the sentinel back must not re-park the puller.
	poke(f, 8, kFifoPacketBegin);
	f.set_put(12);
	f.read(d);
	EXPECT_NE(d.reg, kFifoEmpty);
	EXPECT_EQ(f.get(), 12u);
}

TEST(RsxFifo, SpinDoesNotFireMidPacket)
{
	FifoControl f;
	f.push((0x1a0u & 0xfffc) | (2u << 18));
	f.push(0xaaaa0000u);
	f.push(0xbbbb0000u);
	f.set_put(f.put());

	RegisterPair d;
	f.read(d);
	ASSERT_EQ(d.reg, 0x1a0u);

	// Arm on the second argument's address, mid-packet.
	f.set_get(f.get(), kFifoPacketBegin);
	// The sentinel is not actually sitting there, so the read proceeds.
	f.read(d);
	EXPECT_EQ(d.reg, 0x1a4u);
}

TEST(RsxFifo, ResetClearsCursorsAndState)
{
	FifoControl f;
	f.push(0);
	RegisterPair d;
	f.read(d);
	f.set_state(FifoState::paused);

	f.reset();
	EXPECT_EQ(f.put(), 0u);
	EXPECT_EQ(f.get(), 0u);
	EXPECT_EQ(f.remaining_commands(), 0u);
	EXPECT_EQ(f.state(), FifoState::running);
}
