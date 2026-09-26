#include <gtest/gtest.h>

#include "dma_control.h"
#include "fifo.h"

using namespace cellforge::rsx;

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

// ---- layout ----------------------------------------------------------------

TEST(DmaControl, FieldOffsetsMatchTheStruct)
{
	EXPECT_EQ(kDmaCtrlPut, 0x40u);
	EXPECT_EQ(kDmaCtrlGet, 0x44u);
	EXPECT_EQ(kDmaCtrlRef, 0x48u);
	EXPECT_EQ(kDmaCtrlSize, 0x58u);
}

// ---- put: the guest's publication point ------------------------------------

TEST(DmaControl, WritePutPublishesToTheFifo)
{
	FifoControl fifo;
	DmaControl c(fifo);

	poke(fifo, 0, 0x11111111u);
	c.write_put(4);
	EXPECT_EQ(fifo.put(), 4u);
	EXPECT_EQ(c.put(), 4u);
}

TEST(DmaControl, WritePutWrapsToTheWindow)
{
	FifoControl fifo;
	DmaControl c(fifo);
	// A cursor past the 16 MiB window wraps rather than escaping it.
	c.write_put(kDmaWindowSize + 8);
	EXPECT_EQ(c.put(), 8u);
	EXPECT_EQ(fifo.put(), 8u);
}

TEST(DmaControl, PutReachesThePuller)
{
	FifoControl fifo;
	DmaControl c(fifo);

	poke(fifo, 0, (0x1a0u & 0xfffc) | (1u << 18));
	poke(fifo, 4, 0xaaaa0000u);
	c.write_put(8);

	RegisterPair d;
	fifo.read(d);
	EXPECT_EQ(d.reg, 0x1a0u);
	EXPECT_EQ(d.value, 0xaaaa0000u);
}

// ---- ref/get: the two-sided sync handshake ---------------------------------

TEST(DmaControl, RefWriteArmsAPendingSync)
{
	FifoControl fifo;
	DmaControl c(fifo);
	EXPECT_FALSE(c.sync_pending());
	c.write_ref(1);
	EXPECT_TRUE(c.sync_pending());
	EXPECT_EQ(c.ref(), 1u);
}

TEST(DmaControl, ServiceSyncPublishesThePullerPosition)
{
	FifoControl fifo;
	DmaControl c(fifo);

	// Advance the puller so `get` has something to report.
	poke(fifo, 0, (0x1a0u & 0xfffc) | (1u << 18));
	poke(fifo, 4, 0xaaaa0000u);
	c.write_put(8);
	RegisterPair d;
	fifo.read(d);
	ASSERT_EQ(d.reg, 0x1a0u);

	c.write_ref(7);
	ASSERT_TRUE(c.sync_pending());
	EXPECT_TRUE(c.service_sync());
	EXPECT_FALSE(c.sync_pending());
	// The guest polls `get` to see how far the puller got.
	EXPECT_EQ(c.get(), fifo.get());
	EXPECT_EQ(c.get(), 8u);
}

TEST(DmaControl, ServiceSyncIsANoOpWithoutAPendingRequest)
{
	FifoControl fifo;
	DmaControl c(fifo);
	EXPECT_FALSE(c.service_sync());
}

TEST(DmaControl, RepeatedRefWritesCoalesceIntoOneAnswer)
{
	FifoControl fifo;
	DmaControl c(fifo);
	c.write_ref(1);
	c.write_ref(2);
	// The guest's latest ref wins; only one `get` publication results.
	EXPECT_EQ(c.ref(), 2u);
	EXPECT_TRUE(c.service_sync());
	EXPECT_FALSE(c.service_sync());
}

TEST(DmaControl, GetWriteRewindsThePuller)
{
	FifoControl fifo;
	DmaControl c(fifo);

	poke(fifo, 0, (0x1a0u & 0xfffc) | (1u << 18));
	poke(fifo, 4, 0xaaaa0000u);
	c.write_put(8);
	RegisterPair d;
	fifo.read(d);
	ASSERT_EQ(fifo.get(), 8u);

	// The recovery/rewind hook: put GET back and the word is served again.
	c.write(kDmaCtrlGet, 0);
	EXPECT_EQ(fifo.get(), 0u);
	fifo.read(d);
	EXPECT_EQ(d.reg, 0x1a0u);
}

// ---- raw block access ------------------------------------------------------

TEST(DmaControl, RawWriteAndReadRoundTrip)
{
	FifoControl fifo;
	DmaControl c(fifo);
	ASSERT_TRUE(c.write(kDmaCtrlRef, 0x01020304u));
	EXPECT_EQ(c.read(kDmaCtrlRef), 0x01020304u);
}

TEST(DmaControl, RawWriteOfPutReachesTheFifo)
{
	FifoControl fifo;
	DmaControl c(fifo);
	ASSERT_TRUE(c.write(kDmaCtrlPut, 16));
	EXPECT_EQ(fifo.put(), 16u);
	EXPECT_EQ(c.read(kDmaCtrlPut), 16u);
}

TEST(DmaControl, ReservedRegionReadsAsZero)
{
	FifoControl fifo;
	DmaControl c(fifo);
	EXPECT_EQ(c.read(0x00), 0u);
	EXPECT_EQ(c.read(0x3c), 0u);
}

TEST(DmaControl, ReservedWritesAreCounted)
{
	FifoControl fifo;
	DmaControl c(fifo);
	EXPECT_TRUE(c.write(0x10, 0xffffffffu));
	EXPECT_EQ(c.reserved_writes(), 1u);
	EXPECT_EQ(c.read(0x10), 0u);
}

TEST(DmaControl, OffsetsPastTheBlockAreRejected)
{
	FifoControl fifo;
	DmaControl c(fifo);
	EXPECT_FALSE(c.write(kDmaCtrlSize, 1));
	EXPECT_FALSE(c.write(0x10000, 1));
	// Past-the-end reads are simply zero, not faults.
	EXPECT_EQ(c.read(kDmaCtrlSize), 0u);
}

TEST(DmaControl, TrailingUnknownWordsAreCountedNotRejected)
{
	// 0x4c..0x57 exist in the struct but are unnamed; they are writable
	// reserved space, not out-of-block.
	FifoControl fifo;
	DmaControl c(fifo);
	EXPECT_TRUE(c.write(0x4c, 1));
	EXPECT_TRUE(c.write(0x54, 1));
	EXPECT_EQ(c.reserved_writes(), 2u);
}

// ---- end to end ------------------------------------------------------------

TEST(DmaControl, GuestStagesPublishesAndWaits)
{
	FifoControl fifo;
	DmaControl c(fifo);

	// Guest: stage a begin/end triangle draw, then publish.
	poke(fifo, 0, 0x1808u | (1u << 18));
	poke(fifo, 4, 0x00000005u); // BEGIN triangles
	poke(fifo, 8, 0x1814u | (1u << 18));
	poke(fifo, 12, 0x00000002u); // DRAW_ARRAYS start=0 count=3
	poke(fifo, 16, 0x1808u | (1u << 18));
	poke(fifo, 20, 0x00000000u); // END
	c.write_put(24);

	// Hardware: drain the FIFO. Six words are three packets, and each read
	// yields one (register, value) pair.
	u32 drained = 0;
	for (;;)
	{
		RegisterPair d;
		fifo.read(d);
		if (d.reg & ~0xfffcu)
		{
			break;
		}
		drained++;
	}
	EXPECT_EQ(drained, 3u);

	// Guest: request a sync and learn where the puller got to.
	c.write_ref(1);
	ASSERT_TRUE(c.service_sync());
	EXPECT_EQ(c.get(), 24u);
}
