#include <gtest/gtest.h>

#include "fifo.h"
#include "register_file.h"

using namespace cellforge::rsx;

namespace {

// Drains a FIFO into a register file, returning the number of entries applied.
u32 drain(FifoControl& fifo, RegisterFile& regs)
{
	u32 applied = 0;
	for (;;)
	{
		RegisterPair d;
		fifo.read(d);
		if (d.reg & ~0xfffcu)
		{
			break; // control word: nothing more to apply
		}
		if (regs.apply(d))
		{
			applied++;
		}
	}
	return applied;
}

} // namespace

// ---- storage ---------------------------------------------------------------

TEST(RegisterFile, SetAndGetRoundTrips)
{
	RegisterFile r;
	EXPECT_TRUE(r.set(0x1a0, 0x12345678u));
	EXPECT_EQ(r.get(0x1a0), 0x12345678u);
}

TEST(RegisterFile, ByteOffsetIsMaskedToSlotAlignment)
{
	RegisterFile r;
	// The low two bits are not part of the register number.
	r.set(0x1a3, 0xaaaa0000u);
	EXPECT_EQ(r.get(0x1a0), 0xaaaa0000u);
	EXPECT_EQ(r.get(0x1a1), 0xaaaa0000u);
}

TEST(RegisterFile, SlotsAreIndependent)
{
	RegisterFile r;
	r.set(0x100, 1);
	r.set(0x200, 2);
	EXPECT_EQ(r.get(0x100), 1u);
	EXPECT_EQ(r.get(0x200), 2u);
}

TEST(RegisterFile, OutOfRangeWriteIsRejected)
{
	RegisterFile r;
	// 16-bit offsets are the whole space; anything with bits above 15 is not a
	// register at all.
	EXPECT_FALSE(r.set(0x10000, 1));
	EXPECT_FALSE(r.in_range(0x10000));
	EXPECT_TRUE(r.in_range(0xfffc));
}

TEST(RegisterFile, TopOfSpaceIsAddressable)
{
	RegisterFile r;
	EXPECT_TRUE(r.set(0xfffc, 0xdeadbeefu));
	EXPECT_EQ(r.get(0xfffc), 0xdeadbeefu);
}

TEST(RegisterFile, ClearZeroesEverything)
{
	RegisterFile r;
	r.set(0x400, 0x11111111u);
	r.clear();
	EXPECT_EQ(r.get(0x400), 0u);
	EXPECT_FALSE(r.dirty());
}

// ---- the always-ignore list ------------------------------------------------

TEST(RegisterFile, InvalidateRegistersAreIgnored)
{
	RegisterFile r;
	// NV4097_INVALIDATE_L2 and friends are cache hints with no capturable
	// state: the write is dropped.
	EXPECT_TRUE(RegisterFile::is_ignored(0x1fd8));
	EXPECT_TRUE(RegisterFile::is_ignored(0x1710));
	EXPECT_TRUE(RegisterFile::is_ignored(0x0234));

	EXPECT_FALSE(r.set(0x1fd8, 1));
	EXPECT_EQ(r.get(0x1fd8), 0u);
}

TEST(RegisterFile, VertexFileRangeCoversThreeRegisters)
{
	RegisterFile r;
	// NV4097_INVALIDATE_VERTEX_FILE spans three registers.
	EXPECT_TRUE(RegisterFile::is_ignored(0x1714));
	EXPECT_TRUE(RegisterFile::is_ignored(0x1718));
	EXPECT_TRUE(RegisterFile::is_ignored(0x171c));
	EXPECT_FALSE(RegisterFile::is_ignored(0x1720));
}

TEST(RegisterFile, IgnoredWriteDoesNotMakeTheFileDirty)
{
	RegisterFile r;
	r.snapshot(); // clear any dirty range
	ASSERT_FALSE(r.dirty());

	EXPECT_FALSE(r.set(0x1fd8, 1));
	EXPECT_FALSE(r.dirty());
	EXPECT_EQ(r.dirty_low(), 0u);
}

TEST(RegisterFile, OrdinaryRegisterIsNotIgnored)
{
	RegisterFile r;
	EXPECT_FALSE(RegisterFile::is_ignored(0x1a0));
	EXPECT_TRUE(r.set(0x1a0, 1));
	EXPECT_TRUE(r.dirty());
}

// ---- dirty tracking --------------------------------------------------------

TEST(RegisterFile, FreshFileIsNotDirty)
{
	RegisterFile r;
	EXPECT_FALSE(r.dirty());
}

TEST(RegisterFile, DirtyRangeTracksLowAndHigh)
{
	RegisterFile r;
	r.set(0x800, 1); // slot 0x200
	r.set(0x400, 2); // slot 0x100
	EXPECT_TRUE(r.dirty());
	EXPECT_EQ(r.dirty_low(), 0x100u);
	EXPECT_EQ(r.dirty_high(), 0x200u);
}

TEST(RegisterFile, SnapshotClearsTheDirtyRange)
{
	RegisterFile r;
	r.set(0x400, 0xaaaa0000u);
	ASSERT_TRUE(r.dirty());

	r.snapshot();
	EXPECT_FALSE(r.dirty());

	// A later write starts a fresh range rather than extending the old one.
	r.set(0x800, 0xbbbb0000u);
	EXPECT_EQ(r.dirty_low(), 0x200u);
	EXPECT_EQ(r.dirty_high(), 0x200u);
}

// ---- snapshots -------------------------------------------------------------

TEST(RegisterFile, SnapshotRoundTrips)
{
	RegisterFile r;
	r.set(0x100, 0x11111111u);
	r.set(0x900, 0x22222222u);
	const RegisterSnapshot snap = r.snapshot();

	// Scramble the live file, then put it back.
	r.set(0x100, 0);
	r.set(0x900, 0);
	r.set(0x500, 0x33333333u);
	ASSERT_EQ(r.get(0x100), 0u);

	r.restore(snap);
	EXPECT_EQ(r.get(0x100), 0x11111111u);
	EXPECT_EQ(r.get(0x900), 0x22222222u);
	// Restoring also rolls back writes made after the snapshot.
	EXPECT_EQ(r.get(0x500), 0u);
	EXPECT_FALSE(r.dirty());
}

TEST(RegisterFile, SnapshotCarriesTheDirtyRange)
{
	RegisterFile r;
	r.set(0x400, 1);
	r.set(0x800, 2);
	const RegisterSnapshot snap = r.snapshot();
	EXPECT_TRUE(snap.has_dirty);
	EXPECT_EQ(snap.dirty_low, 0x100u);
	EXPECT_EQ(snap.dirty_high, 0x200u);
	EXPECT_EQ(snap.values.size(), kRegisterCount);
}

// ---- control words are not registers ---------------------------------------

TEST(RegisterFile, ControlWordsAreNotApplied)
{
	RegisterFile r;
	RegisterPair d;
	d.set(kFifoNop, 0);
	EXPECT_FALSE(r.apply(d));
	d.set(kFifoError, 0);
	EXPECT_FALSE(r.apply(d));
	d.set(kMethodOldJumpCmd, 0);
	EXPECT_FALSE(r.apply(d));
	EXPECT_FALSE(r.dirty());
}

// ---- FIFO -> register file -------------------------------------------------

TEST(RegisterFile, FifoPacketLandsInRegisterFile)
{
	FifoControl fifo;
	RegisterFile regs;

	// One packet writing three consecutive registers.
	fifo.push((0x200u & 0xfffc) | (3u << 18));
	fifo.push(0xaaaa0000u);
	fifo.push(0xbbbb0000u);
	fifo.push(0xcccc0000u);

	EXPECT_EQ(drain(fifo, regs), 3u);
	EXPECT_EQ(regs.get(0x200), 0xaaaa0000u);
	EXPECT_EQ(regs.get(0x204), 0xbbbb0000u);
	EXPECT_EQ(regs.get(0x208), 0xcccc0000u);
}

TEST(RegisterFile, MultiplePacketsAccumulate)
{
	FifoControl fifo;
	RegisterFile regs;

	fifo.push((0x300u & 0xfffc) | (1u << 18));
	fifo.push(0x11111111u);
	fifo.push((0x304u & 0xfffc) | (1u << 18));
	fifo.push(0x22222222u);

	EXPECT_EQ(drain(fifo, regs), 2u);
	EXPECT_EQ(regs.get(0x300), 0x11111111u);
	EXPECT_EQ(regs.get(0x304), 0x22222222u);
	EXPECT_TRUE(regs.dirty());
}

TEST(RegisterFile, DrainStopsAtTheFifoControlWord)
{
	FifoControl fifo;
	RegisterFile regs;

	fifo.push((0x300u & 0xfffc) | (1u << 18));
	fifo.push(0x11111111u);

	// `drain` reports only applied writes, so it must count the one real
	// register and stop when the FIFO runs dry.
	EXPECT_EQ(drain(fifo, regs), 1u);
	EXPECT_EQ(regs.get(0x300), 0x11111111u);
}
