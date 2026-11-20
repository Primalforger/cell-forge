#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "../../src/kernel/kernel.h"
#include "../../src/memory/memory_space.h"
#include "../../src/ppu/state.h"

using namespace cellforge::kernel;
using namespace cellforge::rsx;
using cellforge::memory::MemorySpace;
using cellforge::ppu::PpuState;

namespace {

constexpr u32 kContextPtr = 0x1000;
constexpr u32 kIoAddr = 0x100000;
constexpr u32 kIoSize = 0x10000;

void put32(std::uint8_t* p, std::uint32_t v)
{
	p[0] = static_cast<std::uint8_t>(v >> 24);
	p[1] = static_cast<std::uint8_t>(v >> 16);
	p[2] = static_cast<std::uint8_t>(v >> 8);
	p[3] = static_cast<std::uint8_t>(v);
}

u32 rd32(const std::uint8_t* p)
{
	return (u32{p[0]} << 24) | (u32{p[1]} << 16) | (u32{p[2]} << 8) | u32{p[3]};
}

u32 make_cmd(u32 reg, u32 count)
{
	return (reg & 0xfffcu) | ((count & 0x7ffu) << 18);
}

void put_cmd(MemorySpace& mem, u32 ea, u32 reg, u32 value)
{
	put32(mem.raw() + ea, make_cmd(reg, 1));
	put32(mem.raw() + ea + 4, value);
}

void setup_syscall(PpuState& st, std::uint32_t id)
{
	st.gpr[11] = id;
	st.syscall = id;
	st.halted = true;
}

} // namespace

TEST(KernelGcm, InitExposesAlignedLabelArea)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};

	ASSERT_EQ(k.cell_gcm_init_body(s, kContextPtr, 0x400, kIoSize, kIoAddr), kCellOk);

	const u32 label1 = k.cell_gcm_get_label_address(1);
	EXPECT_NE(label1, 0u);
	EXPECT_EQ(label1 & 0xfu, 0u);
	EXPECT_EQ(k.cell_gcm_get_label_address(2), label1 + 0x10u);
	EXPECT_EQ(k.cell_gcm_get_label_address(255), label1 + 0xfe0u);
	EXPECT_EQ(rd32(mem.raw() + label1), 0u);
}

TEST(KernelGcm, BackEndReleaseWritesTheGuestVisibleLabel)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};

	ASSERT_EQ(k.cell_gcm_init_body(s, kContextPtr, 0x400, kIoSize, kIoAddr), kCellOk);
	const u32 context = rd32(mem.raw() + kContextPtr);
	ASSERT_NE(context, 0u);

	put_cmd(mem, kIoAddr + 0, kRegSemaphoreOffset4097, 0x20);
	put_cmd(mem, kIoAddr + 8, kRegBackEndWriteSemaphoreRelease, 0x11223344u);
	put32(mem.raw() + context + 8, kIoAddr + 16);

	ASSERT_EQ(k.cell_gcm_callback(s, context, 0), kCellOk);

	const u32 label2 = k.cell_gcm_get_label_address(2);
	EXPECT_EQ(rd32(mem.raw() + label2), 0x11443322u);
}

TEST(KernelGcm, CommandBufferWrapResumesAtBegin)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};

	ASSERT_EQ(k.cell_gcm_init_body(s, kContextPtr, 8, kIoSize, kIoAddr), kCellOk);
	const u32 control = k.cell_gcm_get_control_register();
	ASSERT_NE(control, 0u);

	put_cmd(mem, kIoAddr, kRegSemaphoreOffset4097, 0x20);
	put32(mem.raw() + control + 0, 8);
	s.gpr[3] = 0;
	setup_syscall(s, kSysTimerUsleep);
	ASSERT_TRUE(k.dispatch(s).handled);
	ASSERT_EQ(rd32(mem.raw() + control + 4), 8u);

	put32(mem.raw() + kIoAddr, kFifoNop);
	put32(mem.raw() + control + 0, 4);
	PpuState wrapped{mem};
	wrapped.gpr[3] = 0;
	setup_syscall(wrapped, kSysTimerUsleep);
	ASSERT_TRUE(k.dispatch(wrapped).handled);
	EXPECT_EQ(rd32(mem.raw() + control + 4), 4u);
}

TEST(KernelGcm, FlipCompletionClearsLabelOne)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};

	ASSERT_EQ(k.cell_gcm_init_body(s, kContextPtr, 0x400, 0, 0), kCellOk);
	const u32 label1 = k.cell_gcm_get_label_address(1);
	put32(mem.raw() + label1, 0xdeadbeefu);

	ASSERT_EQ(k.cell_gcm_set_flip_command(s, 0, 0), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + label1), 0u);
	EXPECT_EQ(k.cell_gcm_get_flip_status(), 0u);
	EXPECT_EQ(k.cell_gcm_flip_count(), 1u);
	EXPECT_NE(k.cell_gcm_stats_json().find("\"flip_count\":1"), std::string::npos);
}

TEST(KernelGcm, FlipPublishesDisplayFrameToHostCallback)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};

	ASSERT_EQ(k.cell_gcm_init_body(s, kContextPtr, 0x400, 0, 0), kCellOk);
	ASSERT_EQ(k.cell_gcm_set_display_buffer(3, 0x200000, 0x500, 640, 360), kCellOk);

	std::vector<GcmFrame> published;
	k.set_frame_callback([&](const GcmFrame& frame) {
		published.push_back(frame);
		return true;
	});

	ASSERT_EQ(k.cell_gcm_set_flip_command(s, 0, 3), kCellOk);
	ASSERT_EQ(published.size(), 1u);
	EXPECT_EQ(published[0].number, 1u);
	EXPECT_EQ(published[0].display_id, 3u);
	EXPECT_EQ(published[0].offset, 0x200000u);
	EXPECT_EQ(published[0].pitch, 0x500u);
	EXPECT_EQ(published[0].width, 640u);
	EXPECT_EQ(published[0].height, 360u);
	EXPECT_EQ(published[0].rgba8, nullptr);
	EXPECT_EQ(published[0].image_width, 0u);
	EXPECT_FALSE(k.stop_requested());

	k.set_frame_callback([](const GcmFrame&) { return false; });
	ASSERT_EQ(k.cell_gcm_set_flip_command(s, 0, 3), kCellOk);
	EXPECT_TRUE(k.stop_requested());
}

TEST(KernelGcm, FlipHostStopQueuesSysutilExitSequence)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};

	ASSERT_EQ(k.cell_gcm_init_body(s, kContextPtr, 0x400, 0, 0), kCellOk);
	ASSERT_EQ(k.cell_gcm_set_display_buffer(3, 0x200000, 0x500, 640, 360), kCellOk);
	ASSERT_EQ(k.cell_sysutil_register_callback(0, 0x3000, 0), kCellOk);

	std::size_t frame = 0;
	k.set_frame_callback([&](const GcmFrame&) { return frame++ == 0; });

	ASSERT_EQ(k.cell_gcm_set_flip_command(s, 0, 3), kCellOk);
	EXPECT_EQ(k.sysutil_pending_statuses(), std::vector<u64>{kCellSysutilDrawingBegin});

	ASSERT_EQ(k.cell_gcm_set_flip_command(s, 0, 3), kCellOk);
	EXPECT_TRUE(k.stop_requested());
	EXPECT_EQ(k.sysutil_pending_statuses(),
	          (std::vector<u64>{kCellSysutilDrawingBegin, kCellSysutilDrawingEnd}));
}

TEST(KernelGcm, FlipWithWaitLabelAlsoCompletesLabelOne)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};

	ASSERT_EQ(k.cell_gcm_init_body(s, kContextPtr, 0x400, 0, 0), kCellOk);
	const u32 label1 = k.cell_gcm_get_label_address(1);
	put32(mem.raw() + label1, 0x12345678u);

	ASSERT_EQ(k.cell_gcm_set_flip_command_with_wait_label(s, 0, 0, 1, 0), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + label1), 0u);
}

TEST(KernelGcm, BindZcullStoresAndPacksTheRegistration)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};

	ASSERT_EQ(k.cell_gcm_init_body(s, kContextPtr, 0x400, kIoSize, kIoAddr), kCellOk);
	ASSERT_EQ(k.cell_gcm_bind_zcull(2, 0x400000, 0x100, 0x200, 0x1234, 1, 2, 1, 3, 5,
	                                0x55, 0xaa),
	          kCellOk);

	const GcmZcullInfo& zcull = k.cell_gcm_zculls()[2];
	EXPECT_TRUE(zcull.bound);
	EXPECT_EQ(zcull.offset, 0x400000u);
	EXPECT_EQ(zcull.s_mask, 0xaau);

	const std::array<u32, 6> packed = zcull.pack();
	EXPECT_EQ(packed[0], 0x211u);
	EXPECT_EQ(packed[1], 0x01000200u);
	EXPECT_EQ(packed[2], 0x1000u);
	EXPECT_EQ(packed[3], 0x400000u);
	EXPECT_EQ(packed[4], 0xaa55500eu);
	EXPECT_EQ(packed[5], 0x00202000u);

	ASSERT_EQ(k.cell_gcm_unbind_zcull(2), kCellOk);
	EXPECT_FALSE(k.cell_gcm_zculls()[2].bound);
}

TEST(KernelGcm, ZcullIndicesOutsideTheHardwareSetAreRejected)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};

	ASSERT_EQ(k.cell_gcm_init_body(s, kContextPtr, 0x400, kIoSize, kIoAddr), kCellOk);
	EXPECT_EQ(k.cell_gcm_bind_zcull(8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
	          kCellGcmErrorInvalidValue);
	EXPECT_EQ(k.cell_gcm_unbind_zcull(8), kCellGcmErrorInvalidValue);
}

TEST(KernelGcm, MapMainMemoryAssignsIoOffsetsAfterTheReservedIoRegion)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};

	constexpr u32 kOffsetEa = 0x2000;
	ASSERT_EQ(k.cell_gcm_init_body(s, kContextPtr, 0x400, kIoSize, kIoAddr), kCellOk);
	ASSERT_EQ(k.cell_gcm_map_main_memory(s, 0x40000000, 0x200000, kOffsetEa), kCellOk);

	EXPECT_EQ(rd32(mem.raw() + kOffsetEa), 0x100000u);
	ASSERT_EQ(k.cell_gcm_main_mappings().size(), 1u);
	EXPECT_EQ(k.cell_gcm_main_mappings()[0].ea, 0x40000000u);

	u32 offset = 0xdeadbeefu;
	ASSERT_EQ(k.cell_gcm_address_to_offset(s, 0x40100000, kOffsetEa + 4), kCellOk);
	offset = rd32(mem.raw() + kOffsetEa + 4);
	EXPECT_EQ(offset, 0x200000u);

	EXPECT_EQ(k.cell_gcm_address_to_offset(s, 0x50000000, kOffsetEa + 4),
	          kCellGcmErrorFailure);
}

TEST(KernelGcm, MapMainMemoryRejectsUnalignedAndOverlappingRanges)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};

	constexpr u32 kOffsetEa = 0x2000;
	ASSERT_EQ(k.cell_gcm_init_body(s, kContextPtr, 0x400, kIoSize, kIoAddr), kCellOk);
	EXPECT_EQ(k.cell_gcm_map_main_memory(s, 0x40000000, 0x1000, kOffsetEa),
	          kCellGcmErrorFailure);
	EXPECT_EQ(k.cell_gcm_map_main_memory(s, 0x40001000, 0x100000, kOffsetEa),
	          kCellGcmErrorFailure);
	EXPECT_EQ(k.cell_gcm_map_main_memory(s, 0x40000000, 0, kOffsetEa),
	          kCellGcmErrorFailure);

	ASSERT_EQ(k.cell_gcm_map_main_memory(s, 0x40000000, 0x100000, kOffsetEa), kCellOk);
	EXPECT_EQ(k.cell_gcm_map_main_memory(s, 0x40080000, 0x100000, kOffsetEa),
	          kCellGcmErrorFailure);
}
