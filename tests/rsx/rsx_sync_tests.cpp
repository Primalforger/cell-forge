#include <gtest/gtest.h>

#include "command_processor.h"

using namespace cellforge::rsx;

namespace {

RegisterPair reg(u32 offset, u32 value)
{
	RegisterPair pair;
	pair.set(offset, value);
	return pair;
}

} // namespace

TEST(RsxSync, BackEndReleaseSwapsValueAndWritesLabel)
{
	CommandProcessor p;
	p.submit(reg(kRegSemaphoreOffset4097, 0x20));
	p.submit(reg(kRegBackEndWriteSemaphoreRelease, 0x11223344u));

	const std::vector<SyncEvent> events = p.take_sync_events();
	ASSERT_EQ(events.size(), 1u);
	EXPECT_EQ(events[0].type, SyncEventType::label_write);
	EXPECT_EQ(events[0].offset, 0x20u);
	EXPECT_EQ(events[0].value, 0x11443322u);
	EXPECT_TRUE(p.take_sync_events().empty());
}

TEST(RsxSync, SemaphoreReleaseWritesRawLabelValue)
{
	CommandProcessor p;
	p.submit(reg(kRegSemaphoreOffset406e, 0x10));
	p.submit(reg(kRegSemaphoreRelease406e, 0xdeadbeefu));

	const std::vector<SyncEvent> events = p.take_sync_events();
	ASSERT_EQ(events.size(), 1u);
	EXPECT_EQ(events[0].type, SyncEventType::label_write);
	EXPECT_EQ(events[0].offset, 0x10u);
	EXPECT_EQ(events[0].value, 0xdeadbeefu);
}

TEST(RsxSync, AcquireAndReleasePreserveStreamOrder)
{
	CommandProcessor p;
	p.submit(reg(kRegSemaphoreOffset406e, 0x10));
	p.submit(reg(kRegSemaphoreAcquire406e, 0));
	p.submit(reg(kRegSemaphoreRelease406e, 5));
	p.submit(reg(kRegSemaphoreAcquire406e, 5));

	const std::vector<SyncEvent> events = p.take_sync_events();
	ASSERT_EQ(events.size(), 3u);
	EXPECT_EQ(events[0].type, SyncEventType::semaphore_acquire);
	EXPECT_EQ(events[0].value, 0u);
	EXPECT_EQ(events[1].type, SyncEventType::label_write);
	EXPECT_EQ(events[1].value, 5u);
	EXPECT_EQ(events[2].type, SyncEventType::semaphore_acquire);
	EXPECT_EQ(events[2].value, 5u);
}

TEST(RsxSync, TextureReadReleaseWritesRawLabelValue)
{
	CommandProcessor p;
	p.submit(reg(kRegSemaphoreOffset4097, 0x30));
	p.submit(reg(kRegTextureReadSemaphoreRelease, 0xaabbccddu));

	const std::vector<SyncEvent> events = p.take_sync_events();
	ASSERT_EQ(events.size(), 1u);
	EXPECT_EQ(events[0].offset, 0x30u);
	EXPECT_EQ(events[0].value, 0xaabbccddu);
}

TEST(RsxSync, UnalignedReleasesAreIgnored)
{
	CommandProcessor p;
	p.submit(reg(kRegSemaphoreOffset4097, 0x24));
	p.submit(reg(kRegBackEndWriteSemaphoreRelease, 1));
	p.submit(reg(kRegSemaphoreOffset406e, 0x6));
	p.submit(reg(kRegSemaphoreRelease406e, 2));

	EXPECT_TRUE(p.take_sync_events().empty());
}
