#include <cstring>

#include <gtest/gtest.h>

#include "../../src/memory/memory_space.h"
#include "../../src/spu/jit/jit.h"
#include "../../src/spu/mfc.h"
#include "../../src/spu/mmio.h"
#include "test_helpers.h"

using namespace cellforge::spu;
using namespace cellforge::spu::testutil;
using namespace cellforge::memory;
using cellforge::memory::MemorySpace;
namespace memory = cellforge::memory;

namespace {

void write_ram(MemorySpace& mem, u32 ea, const u8* p, u32 n)
{
	std::memcpy(mem.ptr(ea), p, n);
}

void read_ram(MemorySpace& mem, u32 ea, u8* p, u32 n)
{
	std::memcpy(p, mem.cptr(ea), n);
}

void write_be32(MemorySpace& mem, u32 ea, u32 v)
{
	u8* p = mem.ptr(ea);
	p[0] = static_cast<u8>(v >> 24);
	p[1] = static_cast<u8>(v >> 16);
	p[2] = static_cast<u8>(v >> 8);
	p[3] = static_cast<u8>(v);
}

void stage_list_element(MemorySpace& mem, u32 ea, u8 stall, u32 size_bytes, u32 ea_value)
{
	u8* p = mem.ptr(ea);
	p[0] = stall;
	p[1] = 0xFF; // pad
	p[2] = static_cast<u8>(size_bytes >> 8);
	p[3] = static_cast<u8>(size_bytes);
	write_be32(mem, ea + 4, ea_value);
}

void stage_full_stalled_list_queue(SpuState& st, MemorySpace& mem)
{
	for (u32 tag = 0; tag < 16; ++tag)
	{
		const u32 list_ea = 0x5000 + tag * 0x100;
		const u32 target_ea = 0x00100000 + tag * 0x100;
		stage_list_element(mem, list_ea, 0x80, 16, target_ea);
		stage_list_element(mem, list_ea + 8, 0, 16, target_ea + 0x10);
		spu_write_channel(st, spuch::MFC_LSA, 0x3000);
		spu_write_channel(st, spuch::MFC_EAL, list_ea);
		spu_write_channel(st, spuch::MFC_SIZE, 16);
		spu_write_channel(st, spuch::MFC_TAGID, tag);
		spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);
	}
}

void stage_pending_mfc_cmd_write(SpuState& st)
{
	st.r[3] = VRegBuilder().w3(mfccmd::PUT);
	spu_write_channel(st, spuch::MFC_LSA, 0x3100);
	spu_write_channel(st, spuch::MFC_EAL, 0x00300000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 20);
	st.ls.write_word(0x100, enc3(SpuOpcode::WRCH, 3, spuch::MFC_CMD, 0));
	st.pc = 0x100;
}

struct RawSpuWindow
{
	SpuState target;
	SpuControlRegisters device{target, 1};
	MemorySpace mem;

	RawSpuWindow()
	{
		mem.attach_mmio(1, &device);
		mem.attach_local_store(1, target.ls.data.data());
	}

	u32 ls_ea(u32 offset) const
	{
		return memory::kRawSpuBase + memory::kRawSpuOffset + offset;
	}

	u32 reg_ea(u32 offset) const
	{
		return ls_ea(memory::kSpuLsSize + offset);
	}
};

void issue_mfc_transfer(SpuState& st, u32 lsa, u32 eal, u32 size, u8 cmd)
{
	spu_write_channel(st, spuch::MFC_LSA, lsa);
	spu_write_channel(st, spuch::MFC_EAL, eal);
	spu_write_channel(st, spuch::MFC_SIZE, size);
	spu_write_channel(st, spuch::MFC_TAGID, 9);
	spu_write_channel(st, spuch::MFC_CMD, cmd);
}

bool ls_bytes_equal(const LocalStore& ls, u32 off, const u8* p, u32 n)
{
	for (u32 i = 0; i < n; i++)
	{
		if (ls.data[(off + i) & 0x3ffff] != p[i])
		{
			return false;
		}
	}
	return true;
}

void stage_interrupt_vector(SpuState& st, u32 target, u32 signal)
{
	st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRA, 0, target >> 2));
	st.ls.write_word(target, signal);
}

void stage_dec_program(SpuState& st, u32 value, u32 channel, u32 fillers)
{
	st.r[3] = VRegBuilder().w3(value);
	st.ls.write_word(0x100, enc3(SpuOpcode::WRCH, 3, spuch::DEC_W, 0));
	const u32 add = enc3(SpuOpcode::A, 2, 2, 2);
	for (u32 i = 0; i < fillers; i++)
	{
		st.ls.write_word(0x104 + 4 * i, add);
	}
	st.ls.write_word(0x104 + 4 * fillers, enc3(SpuOpcode::RDCH, 11, channel, 0));
	st.ls.write_word(0x108 + 4 * fillers, 6u);
	st.pc = 0x100;
	st.dec_step_ns = 1;
}

void stage_deferred_stall_state(SpuState& st, MemorySpace& mem)
{
	st.attach_memory(&mem);
	u8 data[16];
	for (u32 i = 0; i < 16; i++)
	{
		data[i] = static_cast<u8>(0x40 + i);
	}
	write_ram(mem, 0x00300000, data, 16);
	stage_list_element(mem, 0x00200000, 0x80, 16, 0x00300000);
	stage_interrupt_vector(st, 0x180, 9u);
	st.event_mask = spevent::DMA_CMD_STALL_NOTIFY;
	st.mfc_async_enabled = true;
	st.ls.write_word(0x100, 6u);
	st.pc = 0x100;
	st.interrupt_enabled = true;
	spu_submit_mfc(st, MfcCommand{mfccmd::PUT, 4, 16, 0x1000, 0x00300000, 0});
	spu_submit_mfc(st, MfcCommand{mfccmd::BARRIER_CMD, 0, 0, 0, 0, 0});
	spu_submit_mfc(st, MfcCommand{mfccmd::GETL, 5, 16, 0x1000, 0x00200000, 0});
}

void stage_tag_put_program(SpuState& st)
{
	st.r[3] = VRegBuilder().w3(mfctag::UPDATE_ANY);
	st.r[4] = VRegBuilder().w3(0x1000);
	st.r[5] = VRegBuilder().w3(0x00100000);
	st.r[6] = VRegBuilder().w3(16);
	st.r[7] = VRegBuilder().w3(3);
	st.r[8] = VRegBuilder().w3(mfccmd::PUT);
	st.ls.write_word(0x100, enc3(SpuOpcode::WRCH, 3, spuch::MFC_WR_TAG_UPDATE, 0));
	st.ls.write_word(0x104, enc3(SpuOpcode::WRCH, 4, spuch::MFC_LSA, 0));
	st.ls.write_word(0x108, enc3(SpuOpcode::WRCH, 5, spuch::MFC_EAL, 0));
	st.ls.write_word(0x10c, enc3(SpuOpcode::WRCH, 6, spuch::MFC_SIZE, 0));
	st.ls.write_word(0x110, enc3(SpuOpcode::WRCH, 7, spuch::MFC_TAGID, 0));
	st.ls.write_word(0x114, enc3(SpuOpcode::WRCH, 8, spuch::MFC_CMD, 0));
	st.ls.write_word(0x118, 6u);
	st.pc = 0x100;
}

void stage_signal_put_program(SpuState& st)
{
	st.r[3] = VRegBuilder().w3(0x1000);
	st.r[4] = VRegBuilder().w3(4);
	st.r[5] = VRegBuilder().w3(0xE005400Cu);
	st.r[6] = VRegBuilder().w3(mfccmd::SNDSIG);
	st.ls.write_word(0x100, enc3(SpuOpcode::WRCH, 3, spuch::MFC_LSA, 0));
	st.ls.write_word(0x104, enc3(SpuOpcode::WRCH, 4, spuch::MFC_SIZE, 0));
	st.ls.write_word(0x108, enc3(SpuOpcode::WRCH, 5, spuch::MFC_EAL, 0));
	st.ls.write_word(0x10c, enc3(SpuOpcode::WRCH, 6, spuch::MFC_CMD, 0));
	st.ls.write_word(0x110, 6u);
	st.pc = 0x100;
}

void stage_list_ack_program(SpuState& st, u32 size, u32 tag)
{
	st.r[3] = VRegBuilder().w3(mfctag::UPDATE_ANY);
	st.r[4] = VRegBuilder().w3(0x1000);
	st.r[5] = VRegBuilder().w3(0x00200000);
	st.r[6] = VRegBuilder().w3(size);
	st.r[7] = VRegBuilder().w3(tag);
	st.r[8] = VRegBuilder().w3(mfccmd::GETL);
	st.r[9] = VRegBuilder().w3(tag);
	st.ls.write_word(0x100, enc3(SpuOpcode::WRCH, 3, spuch::MFC_WR_TAG_UPDATE, 0));
	st.ls.write_word(0x104, enc3(SpuOpcode::WRCH, 4, spuch::MFC_LSA, 0));
	st.ls.write_word(0x108, enc3(SpuOpcode::WRCH, 5, spuch::MFC_EAL, 0));
	st.ls.write_word(0x10c, enc3(SpuOpcode::WRCH, 6, spuch::MFC_SIZE, 0));
	st.ls.write_word(0x110, enc3(SpuOpcode::WRCH, 7, spuch::MFC_TAGID, 0));
	st.ls.write_word(0x114, enc3(SpuOpcode::WRCH, 8, spuch::MFC_CMD, 0));
	st.ls.write_word(0x118, enc3(SpuOpcode::WRCH, 9, spuch::MFC_WR_LIST_STALL_ACK, 0));
	st.ls.write_word(0x11c, 6u);
	st.pc = 0x100;
}

} // namespace

// ---------------------------------------------------------------------------
// Bulk DMA: PUT / GET and their S variants
// ---------------------------------------------------------------------------

TEST(SpuMfc, PutTransfersLsaToRam)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xA0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	EXPECT_FALSE(st.mfc_param_valid);
	EXPECT_NE(st.mfc_tag_completed & (1u << 3), 0u);
	EXPECT_FALSE(st.illegal);

	u8 got[16]{};
	read_ram(mem, 0x00100000, got, 16);
	EXPECT_EQ(std::memcmp(got, pat, 16), 0);
}

TEST(SpuMfc, GetTransfersRamToLsa)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 pat[32];
	for (u32 i = 0; i < 32; i++)
	{
		pat[i] = static_cast<u8>(i);
	}
	write_ram(mem, 0x00200040, pat, 32);

	spu_write_channel(st, spuch::MFC_LSA, 0x0100);
	spu_write_channel(st, spuch::MFC_EAL, 0x00200040);
	spu_write_channel(st, spuch::MFC_SIZE, 32);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GET);

	EXPECT_FALSE(st.illegal);
	EXPECT_TRUE(ls_bytes_equal(st.ls, 0x0100, pat, 32));
}

TEST(SpuMfc, AsyncCompletionIsDisabledByDefault)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xA0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	EXPECT_FALSE(st.mfc_async_enabled);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	u8 got[16]{};
	read_ram(mem, 0x00100000, got, 16);
	EXPECT_EQ(std::memcmp(got, pat, 16), 0);
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);
	EXPECT_NE(st.mfc_tag_completed & (1u << 3), 0u);
}

TEST(SpuMfc, AsyncCommandIssueDoesNotCompleteImmediately)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xA0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	EXPECT_EQ(spu_pending_mfc_count(st), 1u);
	EXPECT_EQ(st.mfc_tag_completed, 0u);
	EXPECT_FALSE(st.mfc_param_valid);

	u8 got[16]{};
	read_ram(mem, 0x00100000, got, 16);
	u8 zero[16]{};
	EXPECT_EQ(std::memcmp(got, zero, 16), 0);
}

TEST(SpuMfc, AsyncProgressDrainsOnePendingTransfer)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xB0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	EXPECT_EQ(spu_progress_mfc(st, 1), 1u);
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);

	u8 got[16]{};
	read_ram(mem, 0x00100000, got, 16);
	EXPECT_EQ(std::memcmp(got, pat, 16), 0);
	EXPECT_EQ(st.mfc_tag_completed, 1u << 3);
}

TEST(SpuMfc, AsyncProgressDrainsPendingTransfersInFifoOrder)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	u8 first[16];
	u8 second[16];
	for (u32 i = 0; i < 16; i++)
	{
		first[i] = static_cast<u8>(0x10 + i);
		second[i] = static_cast<u8>(0x20 + i);
	}
	st.ls.copy_in(0x1000, first, 16);
	st.ls.copy_in(0x1100, second, 16);

	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 1);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	spu_write_channel(st, spuch::MFC_LSA, 0x1100);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100100);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 2);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	EXPECT_EQ(spu_pending_mfc_count(st), 2u);
	EXPECT_EQ(spu_progress_mfc(st, 1), 1u);

	u8 got[16]{};
	read_ram(mem, 0x00100000, got, 16);
	EXPECT_EQ(std::memcmp(got, first, 16), 0);
	u8 zero[16]{};
	read_ram(mem, 0x00100100, got, 16);
	EXPECT_EQ(std::memcmp(got, zero, 16), 0);
	EXPECT_EQ(st.mfc_tag_completed, 1u << 1);

	EXPECT_EQ(spu_progress_mfc(st, 1), 1u);
	read_ram(mem, 0x00100100, got, 16);
	EXPECT_EQ(std::memcmp(got, second, 16), 0);
	EXPECT_EQ(st.mfc_tag_completed, (1u << 1) | (1u << 2));
}

TEST(SpuMfc, AsyncProgressPublishesArmedTagUpdate)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;
	st.mfc_tag_update = mfctag::UPDATE_ANY;

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xC0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	EXPECT_FALSE(st.mfc_tag_stat_valid);
	EXPECT_EQ(spu_progress_mfc(st), 1u);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 1u << 3);
	EXPECT_EQ(st.mfc_tag_update, mfctag::UPDATE_IMMEDIATE);
}

TEST(SpuMfc, AsyncProgressIsANoopWithoutPendingCommands)
{
	SpuState st;
	st.mfc_async_enabled = true;

	EXPECT_EQ(spu_progress_mfc(st), 0u);
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);
	EXPECT_FALSE(st.illegal);
	EXPECT_FALSE(st.channel_waiting(SpuChannelWaitKind::MfcCmd));
}

TEST(SpuMfc, AsyncPendingCommandsShareMfcCmdQueueSpace)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	for (u32 tag = 0; tag < 15; ++tag)
	{
		const u32 list_ea = 0x5000 + tag * 0x100;
		const u32 target_ea = 0x00100000 + tag * 0x100;
		stage_list_element(mem, list_ea, 0x80, 16, target_ea);
		stage_list_element(mem, list_ea + 8, 0, 16, target_ea + 0x10);
		spu_write_channel(st, spuch::MFC_LSA, 0x3000);
		spu_write_channel(st, spuch::MFC_EAL, list_ea);
		spu_write_channel(st, spuch::MFC_SIZE, 16);
		spu_write_channel(st, spuch::MFC_TAGID, tag);
		spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);
	}

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xD0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00200000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 20);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	EXPECT_EQ(st.mfc_size, 15u);
	EXPECT_EQ(spu_pending_mfc_count(st), 1u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 0u);

	stage_pending_mfc_cmd_write(st);
	EXPECT_FALSE(spu_step(st));
	EXPECT_TRUE(st.channel_waiting());
	EXPECT_EQ(st.pc, 0x100u);
	EXPECT_TRUE(st.channel_waiting(SpuChannelWaitKind::MfcCmd));
	EXPECT_TRUE(st.mfc_param_valid);
	EXPECT_EQ(spu_pending_mfc_count(st), 1u);

	EXPECT_EQ(spu_progress_mfc(st), 1u);
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 1u);
	EXPECT_FALSE(st.channel_waiting(SpuChannelWaitKind::MfcCmd));
}

TEST(SpuMfc, AsyncTagStatReadDrainsPendingPut)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xE0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	EXPECT_EQ(spu_pending_mfc_count(st), 1u);
	EXPECT_FALSE(st.mfc_tag_stat_valid);

	const u32 stat = spu_read_channel(st, spuch::MFC_RD_TAG_STAT);
	EXPECT_EQ(stat, 1u << 3);
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);
	EXPECT_FALSE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_update, mfctag::UPDATE_IMMEDIATE);

	u8 got[16]{};
	read_ram(mem, 0x00100000, got, 16);
	EXPECT_EQ(std::memcmp(got, pat, 16), 0);
}

TEST(SpuMfc, AsyncTagStatRdchDrainsPendingPut)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xF0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 4);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	EXPECT_EQ(spu_pending_mfc_count(st), 1u);
	st.ls.write_word(0, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_TAG_STAT, 0));
	st.pc = 0;
	spu_run(st, 1);
	EXPECT_EQ(st.r[11].u32(3), 1u << 4);
	EXPECT_FALSE(st.channel_waiting(SpuChannelWaitKind::TagStat));
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);

	u8 got[16]{};
	read_ram(mem, 0x00100000, got, 16);
	EXPECT_EQ(std::memcmp(got, pat, 16), 0);
}

TEST(SpuMfc, AsyncRchcntDoesNotDrainPendingPut)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xA0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 5);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	st.ls.write_word(0, enc3(SpuOpcode::RCHCNT, 12, spuch::MFC_RD_TAG_STAT, 0));
	st.pc = 0;
	EXPECT_TRUE(spu_step(st));
	EXPECT_EQ(st.r[12].u32(3), 0u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_RD_TAG_STAT), 0u);
	EXPECT_EQ(spu_pending_mfc_count(st), 1u);
	EXPECT_FALSE(st.mfc_tag_stat_valid);

	u8 got[16]{};
	read_ram(mem, 0x00100000, got, 16);
	u8 zero[16]{};
	EXPECT_EQ(std::memcmp(got, zero, 16), 0);
}

TEST(SpuMfc, AsyncRunDrainsPendingPut)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0x40 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	st.ls.write_word(0, 0u);
	st.pc = 0;
	const SpuRunResult result = spu_run(st, 1);
	EXPECT_EQ(result.steps, 1u);
	EXPECT_FALSE(result.channel_wait);
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 1u << 3);

	u8 got[16]{};
	read_ram(mem, 0x00100000, got, 16);
	EXPECT_EQ(std::memcmp(got, pat, 16), 0);
}

TEST(SpuMfc, AsyncRunDrainsPendingGet)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0x50 + i);
	}
	write_ram(mem, 0x00100000, pat, 16);

	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);
	spu_write_channel(st, spuch::MFC_LSA, 0x1100);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 6);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GET);

	st.ls.write_word(0, 0u);
	st.pc = 0;
	const SpuRunResult result = spu_run(st, 1);
	EXPECT_EQ(result.steps, 1u);
	EXPECT_FALSE(result.channel_wait);
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 1u << 6);
	EXPECT_TRUE(ls_bytes_equal(st.ls, 0x1100, pat, 16));
}

TEST(SpuMfc, AsyncTagStatWaitWakesOnRunDrain)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	st.ls.write_word(0, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_TAG_STAT, 0));
	st.pc = 0;
	spu_run(st, 1);
	EXPECT_TRUE(st.channel_waiting(SpuChannelWaitKind::TagStat));
	EXPECT_EQ(st.pc, 0u);

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0x60 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 7);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	const SpuRunResult result = spu_run(st, 1);
	EXPECT_FALSE(result.channel_wait);
	EXPECT_EQ(result.steps, 1u);
	EXPECT_EQ(st.r[11].u32(3), 1u << 7);
	EXPECT_EQ(st.pc, 4u);
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);
	EXPECT_FALSE(st.channel_waiting(SpuChannelWaitKind::TagStat));

	u8 got[16]{};
	read_ram(mem, 0x00100000, got, 16);
	EXPECT_EQ(std::memcmp(got, pat, 16), 0);
}

TEST(SpuMfc, StalledListTagHidesCompletedTagFromUpdateAny)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0x70 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 2);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	ASSERT_NE(st.mfc_tag_completed & (1u << 2), 0u);

	stage_list_element(mem, 0x5000, 0x80, 16, 0x00100020);
	stage_list_element(mem, 0x5008, 0, 16, 0x00100030);
	st.ls.copy_in(0x3000, pat, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 2);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);
	ASSERT_TRUE(st.mfc_list_stalled);

	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);
	EXPECT_FALSE(st.mfc_tag_stat_valid);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_RD_TAG_STAT), 0u);

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 2);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 1u << 2);
}

TEST(SpuMfc, StalledListTagHidesCompletedTagFromUpdateAll)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0x80 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 1);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100010);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 2);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	stage_list_element(mem, 0x5000, 0x80, 16, 0x00100020);
	stage_list_element(mem, 0x5008, 0, 16, 0x00100030);
	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 1);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);
	ASSERT_TRUE(st.mfc_list_stalled);

	spu_write_channel(st, spuch::MFC_WR_TAG_MASK, (1u << 1) | (1u << 2));
	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ALL);
	EXPECT_FALSE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_update, mfctag::UPDATE_ALL);
	EXPECT_EQ(st.mfc_tag_completed, (1u << 1) | (1u << 2));

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 1);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, (1u << 1) | (1u << 2));
}

TEST(SpuMfc, AsyncPendingPutHidesCompletedTagFromImmediateUpdate)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0x90 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	ASSERT_NE(st.mfc_tag_completed & (1u << 3), 0u);

	st.mfc_async_enabled = true;
	st.ls.copy_in(0x1100, pat, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x1100);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100010);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	ASSERT_EQ(spu_pending_mfc_count(st), 1u);

	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_IMMEDIATE);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 0u);
	EXPECT_EQ(spu_pending_mfc_count(st), 1u);

	EXPECT_EQ(spu_progress_mfc(st), 1u);
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);
	EXPECT_EQ(st.mfc_tag_stat, 0u);
	EXPECT_NE(st.mfc_tag_completed & (1u << 3), 0u);

	u8 got[16]{};
	read_ram(mem, 0x00100010, got, 16);
	EXPECT_EQ(std::memcmp(got, pat, 16), 0);
}

TEST(SpuMfc, ArmedMaskWriteWithPendingPutDoesNotFireUntilDrain)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xA0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 4);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	st.mfc_async_enabled = true;
	st.ls.copy_in(0x1100, pat, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x1100);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100010);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 4);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	ASSERT_EQ(spu_pending_mfc_count(st), 1u);

	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);
	spu_write_channel(st, spuch::MFC_WR_TAG_MASK, 1u << 4);
	EXPECT_FALSE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_update, mfctag::UPDATE_ANY);

	spu_progress_mfc(st);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 1u << 4);
}

TEST(SpuMfc, RchcntTagStatStillNonDrainingWithPendingPut)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xB0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 5);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	ASSERT_EQ(spu_pending_mfc_count(st), 1u);

	st.ls.write_word(0, enc3(SpuOpcode::RCHCNT, 12, spuch::MFC_RD_TAG_STAT, 0));
	st.pc = 0;
	EXPECT_TRUE(spu_step(st));
	EXPECT_EQ(st.r[12].u32(3), 0u);
	EXPECT_EQ(st.pc, 4u);
	EXPECT_EQ(spu_pending_mfc_count(st), 1u);
	EXPECT_FALSE(st.mfc_tag_stat_valid);
}

TEST(SpuMfc, AsyncListStallReadDrainsPendingPut)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xC0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 2);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	ASSERT_EQ(spu_pending_mfc_count(st), 1u);

	st.mfc_stall_stat_valid = true;
	st.mfc_stall_stat = 1u << 2;
	st.ls.write_word(0, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_LIST_STALL, 0));
	st.pc = 0;
	EXPECT_TRUE(spu_step(st));
	EXPECT_EQ(st.r[11].u32(3), 1u << 2);
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);
	EXPECT_FALSE(st.mfc_stall_stat_valid);

	u8 got[16]{};
	read_ram(mem, 0x00100000, got, 16);
	EXPECT_EQ(std::memcmp(got, pat, 16), 0);
}

TEST(SpuMfc, AsyncAtomicStatRdchDrainsPendingPut)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xD0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100010);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	ASSERT_EQ(spu_pending_mfc_count(st), 1u);

	st.mfc_atomic_stat_valid = true;
	st.mfc_atomic_stat = mfcatomic::GETLLAR_SUCCESS;
	st.ls.write_word(0, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_ATOMIC_STAT, 0));
	st.pc = 0;
	EXPECT_TRUE(spu_step(st));
	EXPECT_EQ(st.r[11].u32(3), mfcatomic::GETLLAR_SUCCESS);
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);
	EXPECT_FALSE(st.mfc_atomic_stat_valid);

	u8 got[16]{};
	read_ram(mem, 0x00100010, got, 16);
	EXPECT_EQ(std::memcmp(got, pat, 16), 0);
}

TEST(SpuMfc, AsyncTagMaskRdchDrainsPendingPut)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xE0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	spu_write_channel(st, spuch::MFC_WR_TAG_MASK, 0xA5u);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100020);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 4);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	ASSERT_EQ(spu_pending_mfc_count(st), 1u);

	st.ls.write_word(0, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_TAG_MASK, 0));
	st.pc = 0;
	EXPECT_TRUE(spu_step(st));
	EXPECT_EQ(st.r[11].u32(3), 0xA5u);
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);

	u8 got[16]{};
	read_ram(mem, 0x00100020, got, 16);
	EXPECT_EQ(std::memcmp(got, pat, 16), 0);
}

TEST(SpuMfc, RchcntMfcStatusReadsRemainNonDraining)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xF0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	spu_write_channel(st, spuch::MFC_WR_TAG_MASK, 0x5Au);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100030);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 5);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	ASSERT_EQ(spu_pending_mfc_count(st), 1u);

	EXPECT_EQ(spu_channel_count(st, spuch::MFC_RD_LIST_STALL), 0u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_RD_ATOMIC_STAT), 0u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_RD_TAG_MASK), 1u);
	EXPECT_EQ(spu_pending_mfc_count(st), 1u);

	u8 got[16]{};
	read_ram(mem, 0x00100030, got, 16);
	u8 zero[16]{};
	EXPECT_EQ(std::memcmp(got, zero, 16), 0);
}

TEST(SpuMfc, BarrierCommandReservesQueueSlotAndHidesAllTagCompletions)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_tag_completed = (1u << 1) | (1u << 2);

	stage_list_element(mem, 0x5000, 0x80, 16, 0x00100000);
	stage_list_element(mem, 0x5008, 0, 16, 0x00100010);
	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0x10 + i);
	}
	st.ls.copy_in(0x3000, pat, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);
	ASSERT_TRUE(st.mfc_list_stalled);

	spu_write_channel(st, spuch::MFC_LSA, 0);
	spu_write_channel(st, spuch::MFC_EAL, 0);
	spu_write_channel(st, spuch::MFC_SIZE, 0);
	spu_write_channel(st, spuch::MFC_TAGID, 4);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::BARRIER_CMD);
	ASSERT_EQ(st.mfc_size, 2u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 14u);

	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);
	EXPECT_FALSE(st.mfc_tag_stat_valid);

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 3);
	EXPECT_EQ(st.mfc_size, 1u);
	EXPECT_FALSE(st.mfc_tag_stat_valid);

	EXPECT_EQ(spu_progress_mfc(st, 1), 1u);
	EXPECT_EQ(st.mfc_size, 0u);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4));
}

TEST(SpuMfc, BarrierCommandBlocksLaterWriteUntilDrain)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	stage_list_element(mem, 0x5000, 0x80, 16, 0x00100000);
	stage_list_element(mem, 0x5008, 0, 16, 0x00100010);
	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0x20 + i);
	}
	st.ls.copy_in(0x3000, pat, 16);
	st.ls.copy_in(0x1000, pat, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);

	spu_write_channel(st, spuch::MFC_LSA, 0);
	spu_write_channel(st, spuch::MFC_EAL, 0);
	spu_write_channel(st, spuch::MFC_SIZE, 0);
	spu_write_channel(st, spuch::MFC_TAGID, 4);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::BARRIER_CMD);

	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100020);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 5);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	ASSERT_EQ(spu_pending_mfc_count(st), 1u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 13u);

	u8 zero[16]{};
	u8 before[16]{};
	read_ram(mem, 0x00100020, before, 16);
	EXPECT_EQ(std::memcmp(before, zero, 16), 0);

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 3);
	EXPECT_EQ(spu_progress_mfc(st, 2), 2u);
	EXPECT_EQ(st.mfc_size, 0u);
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);

	u8 got[16]{};
	read_ram(mem, 0x00100020, got, 16);
	EXPECT_EQ(std::memcmp(got, pat, 16), 0);
}

TEST(SpuMfc, BarrierCommandWaitsForOlderPendingCommands)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_async_enabled = true;

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0x30 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 6);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	ASSERT_EQ(spu_pending_mfc_count(st), 1u);

	spu_write_channel(st, spuch::MFC_LSA, 0);
	spu_write_channel(st, spuch::MFC_EAL, 0);
	spu_write_channel(st, spuch::MFC_SIZE, 0);
	spu_write_channel(st, spuch::MFC_TAGID, 7);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::BARRIER_CMD);
	ASSERT_EQ(st.mfc_size, 1u);
	EXPECT_FALSE(st.mfc_list_stalled);

	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);
	EXPECT_EQ(spu_progress_mfc(st, 1), 1u);
	EXPECT_EQ(spu_pending_mfc_count(st), 0u);
	EXPECT_EQ(st.mfc_size, 1u);
	EXPECT_FALSE(st.mfc_tag_stat_valid);
	EXPECT_NE(st.mfc_tag_completed & (1u << 6), 0u);

	EXPECT_EQ(spu_progress_mfc(st, 1), 1u);
	EXPECT_EQ(st.mfc_size, 0u);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, (1u << 6) | (1u << 7));
}

TEST(SpuMfc, BarrierCommandWaitsForOlderStalledListBeforeDrain)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	stage_list_element(mem, 0x5000, 0x80, 16, 0x00100000);
	stage_list_element(mem, 0x5008, 0, 16, 0x00100010);
	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0x40 + i);
	}
	st.ls.copy_in(0x3000, pat, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);

	spu_write_channel(st, spuch::MFC_LSA, 0);
	spu_write_channel(st, spuch::MFC_EAL, 0);
	spu_write_channel(st, spuch::MFC_SIZE, 0);
	spu_write_channel(st, spuch::MFC_TAGID, 4);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::BARRIER_CMD);

	EXPECT_EQ(spu_progress_mfc(st, 1), 0u);
	EXPECT_EQ(st.mfc_size, 2u);

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 3);
	EXPECT_EQ(st.mfc_size, 1u);
	EXPECT_EQ(spu_progress_mfc(st, 1), 1u);
	EXPECT_EQ(st.mfc_size, 0u);
}

TEST(SpuMfc, DmaCountersRecordBytesTransfersAndFaults)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0x40 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	EXPECT_TRUE(spu_dma_transfer(st, false, 0x1000, 0x00100000, 16));
	EXPECT_TRUE(spu_dma_transfer(st, true, 0x2000, 0x00200000, 32));
	EXPECT_TRUE(spu_dma_zero(st, 0x00300000, 8));
	EXPECT_FALSE(spu_dma_transfer(st, true, 0x100, 0x0FFFFFF8, 16));

	EXPECT_EQ(st.dma_counters.get_bytes, 32u);
	EXPECT_EQ(st.dma_counters.put_bytes, 16u);
	EXPECT_EQ(st.dma_counters.zero_bytes, 8u);
	EXPECT_EQ(st.dma_counters.transfers, 3u);
	EXPECT_EQ(st.dma_counters.faults, 1u);
}

TEST(SpuMfc, PutAcceptsMaximumDmaSize)
{
	u8 pat[0x4000]{};
	pat[0] = 0x5A;
	pat[sizeof(pat) - 1] = 0xA5;

	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.ls.copy_in(0x1000, pat, sizeof(pat));

	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 0x4000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	EXPECT_FALSE(st.illegal);
	EXPECT_FALSE(st.memory_fault);
	EXPECT_EQ(st.dma_counters.transfers, 1u);
	EXPECT_EQ(st.dma_counters.put_bytes, 0x4000u);

	u8 got[0x4000]{};
	read_ram(mem, 0x00100000, got, sizeof(got));
	EXPECT_EQ(std::memcmp(got, pat, sizeof(pat)), 0);
}

TEST(SpuMfc, DmaCommandsRejectSizesAboveReferenceLimit)
{
	const u8 ram_before[16] = {0xD0, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7,
	                           0xD8, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF};
	for (const u8 command : {mfccmd::PUT, mfccmd::PUTS, mfccmd::GET, mfccmd::GETF, mfccmd::PUTL, mfccmd::GETL})
	{
		for (const u32 size : {0x4001u, 0xffffu})
		{
			SpuState st;
			MemorySpace mem;
			st.attach_memory(&mem);
			write_ram(mem, 0x00100000, ram_before, sizeof(ram_before));
			st.ls.copy_in(0x1000, ram_before, sizeof(ram_before));

			spu_write_channel(st, spuch::MFC_LSA, 0x1000);
			spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
			spu_write_channel(st, spuch::MFC_SIZE, size);
			spu_write_channel(st, spuch::MFC_CMD, command);

			EXPECT_TRUE(st.illegal);
			EXPECT_FALSE(st.memory_fault);
			EXPECT_FALSE(st.mfc_param_valid);
			EXPECT_EQ(st.mfc_tag_completed, 0u);
			EXPECT_EQ(st.dma_counters.transfers, 0u);

			u8 ram_after[16]{};
			read_ram(mem, 0x00100000, ram_after, sizeof(ram_after));
			EXPECT_EQ(std::memcmp(ram_after, ram_before, sizeof(ram_before)), 0);
			EXPECT_TRUE(ls_bytes_equal(st.ls, 0x1000, ram_before, sizeof(ram_before)));
		}
	}
}

TEST(SpuMfc, PutSByteGranular)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	const u8 pat[9] = {'C', 'E', 'L', 'L', 'F', 'O', 'R', 'G', 'E'};
	st.ls.copy_in(0x2000, pat, 9);

	spu_write_channel(st, spuch::MFC_LSA, 0x2000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00008000);
	spu_write_channel(st, spuch::MFC_SIZE, 9);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTS);

	EXPECT_FALSE(st.illegal);
	u8 got[9]{};
	read_ram(mem, 0x00008000, got, 9);
	EXPECT_EQ(std::memcmp(got, pat, 9), 0);
}

TEST(SpuMfc, GetF)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	const u8 pat[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
	write_ram(mem, 0x00090000, pat, 16);

	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00090000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETF);

	EXPECT_FALSE(st.illegal);
	EXPECT_TRUE(ls_bytes_equal(st.ls, 0x3000, pat, 16));
}

TEST(SpuMfc, OutOfRangeEaFaults)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x0FFFFFFF);
	spu_write_channel(st, spuch::MFC_SIZE, 0x200);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	EXPECT_TRUE(st.illegal);
	EXPECT_TRUE(st.halted);
}

// ---------------------------------------------------------------------------
// Command-queue / parameter channels
// ---------------------------------------------------------------------------

TEST(SpuMfc, MfcCommandParameterCounts)
{
	SpuState st;
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 16u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_LSA), 1u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_SIZE), 1u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_TAGID), 1u);
}

TEST(SpuMfc, BenchmarkAndPmChannelCounts)
{
	SpuState st;
	EXPECT_EQ(spu_channel_count(st, spuch::SPU_SET_BKMK_TAG), 1u);
	EXPECT_EQ(spu_channel_count(st, spuch::SPU_PM_START_EV), 1u);
	EXPECT_EQ(spu_channel_count(st, spuch::SPU_PM_STOP_EV), 1u);

	spu_write_channel(st, spuch::SPU_SET_BKMK_TAG, 0u);
	spu_write_channel(st, spuch::SPU_PM_START_EV, 1u);
	spu_write_channel(st, spuch::SPU_PM_STOP_EV, 1u);
	EXPECT_FALSE(st.halted);
	EXPECT_EQ(spu_channel_count(st, spuch::SPU_SET_BKMK_TAG), 1u);
	EXPECT_EQ(spu_channel_count(st, spuch::SPU_PM_START_EV), 1u);
	EXPECT_EQ(spu_channel_count(st, spuch::SPU_PM_STOP_EV), 1u);
}

TEST(SpuMfc, MachStatReportsInterruptAndIsolatedBits)
{
	SpuState st;
	EXPECT_EQ(spu_channel_count(st, spuch::MACH_STAT), 1u);
	EXPECT_EQ(spu_read_channel(st, spuch::MACH_STAT), 0u);

	st.interrupt_enabled = true;
	EXPECT_EQ(spu_read_channel(st, spuch::MACH_STAT), 1u);

	st.status |= kSpuStatusIsIsolated;
	EXPECT_EQ(spu_read_channel(st, spuch::MACH_STAT), 3u);
	EXPECT_EQ(spu_read_channel(st, spuch::MACH_STAT), 3u);

	st.interrupt_enabled = false;
	EXPECT_EQ(spu_read_channel(st, spuch::MACH_STAT), 2u);
	EXPECT_EQ(spu_channel_count(st, spuch::MACH_STAT), 1u);
	EXPECT_FALSE(st.halted);
}

TEST(SpuMfc, MfcCommandCountReflectsStalledList)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	stage_list_element(mem, 0x5000, 0x80, 16, 0x00100000);
	stage_list_element(mem, 0x5008, 0, 16, 0x00100010);

	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 16u);

	spu_write_channel(st, spuch::MFC_LSA, 0x100);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);
	ASSERT_TRUE(st.mfc_list_stalled);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 15u);

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 3);
	EXPECT_FALSE(st.mfc_list_stalled);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 16u);
}

TEST(SpuMfc, MfcCommandCountReflectsQueuedStalledLists)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	stage_list_element(mem, 0x5000, 0x80, 16, 0x00100000);
	stage_list_element(mem, 0x5008, 0, 16, 0x00100010);
	stage_list_element(mem, 0x6000, 0x80, 16, 0x00200000);
	stage_list_element(mem, 0x6008, 0, 16, 0x00200010);

	auto issue = [&](u32 list_ea, u32 tag) {
		spu_write_channel(st, spuch::MFC_LSA, 0x3000);
		spu_write_channel(st, spuch::MFC_EAL, list_ea);
		spu_write_channel(st, spuch::MFC_SIZE, 16);
		spu_write_channel(st, spuch::MFC_TAGID, tag);
		spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);
	};

	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 16u);
	issue(0x5000, 3);
	EXPECT_EQ(st.mfc_size, 1u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 15u);
	EXPECT_EQ(st.mfc_stall_mask, 1u << 3);
	issue(0x6000, 4);
	EXPECT_EQ(st.mfc_size, 2u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 14u);
	EXPECT_EQ(st.mfc_stall_mask, (1u << 3) | (1u << 4));
	EXPECT_EQ(st.mfc_stall_stat & ((1u << 3) | (1u << 4)), (1u << 3) | (1u << 4));

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 3);
	EXPECT_EQ(st.mfc_size, 1u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 15u);
	EXPECT_EQ(st.mfc_stall_mask, 1u << 4);
	EXPECT_NE(st.mfc_tag_completed & (1u << 3), 0u);
	EXPECT_EQ(st.mfc_tag_completed & (1u << 4), 0u);

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 4);
	EXPECT_EQ(st.mfc_size, 0u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 16u);
	EXPECT_EQ(st.mfc_stall_mask, 0u);
	EXPECT_FALSE(st.mfc_list_stalled);
	EXPECT_NE(st.mfc_tag_completed & (1u << 4), 0u);
}

TEST(SpuMfc, MfcCmdWrchBlocksWhenQueueFull)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	stage_full_stalled_list_queue(st, mem);
	stage_pending_mfc_cmd_write(st);
	ASSERT_EQ(st.mfc_size, 16u);
	ASSERT_EQ(spu_channel_count(st, spuch::MFC_CMD), 0u);

	const SpuRunResult result = spu_run(st, 8);
	EXPECT_TRUE(result.channel_wait);
	EXPECT_EQ(result.steps, 0u);
	EXPECT_EQ(st.pc, 0x100u);
	EXPECT_TRUE(st.channel_waiting(SpuChannelWaitKind::MfcCmd));
	EXPECT_EQ(st.mfc_size, 16u);
	EXPECT_TRUE(st.mfc_param_valid);
	EXPECT_EQ(st.mfc_tag_completed & (1u << 20), 0u);
}

TEST(SpuMfc, MfcCmdWrchWaitClearsOnStallAckVacancy)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	stage_full_stalled_list_queue(st, mem);
	stage_pending_mfc_cmd_write(st);
	ASSERT_EQ(spu_run(st, 8).steps, 0u);
	ASSERT_TRUE(st.channel_waiting(SpuChannelWaitKind::MfcCmd));

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 5);
	EXPECT_EQ(st.mfc_size, 15u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 1u);
	EXPECT_FALSE(st.channel_waiting(SpuChannelWaitKind::MfcCmd));

	const SpuRunResult result = spu_run(st, 1);
	EXPECT_FALSE(result.channel_wait);
	EXPECT_EQ(result.steps, 1u);
	EXPECT_EQ(st.pc, 0x104u);
	EXPECT_FALSE(st.mfc_param_valid);
	EXPECT_NE(st.mfc_tag_completed & (1u << 20), 0u);
}

TEST(SpuMfc, MfcCmdWrchWaitIgnoresWrongTagAck)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	stage_full_stalled_list_queue(st, mem);
	stage_pending_mfc_cmd_write(st);
	ASSERT_EQ(spu_run(st, 8).steps, 0u);
	ASSERT_TRUE(st.channel_waiting(SpuChannelWaitKind::MfcCmd));

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 31);
	EXPECT_EQ(st.mfc_size, 16u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 0u);
	EXPECT_TRUE(st.channel_waiting(SpuChannelWaitKind::MfcCmd));
	EXPECT_EQ(spu_run(st, 8).steps, 0u);
}

TEST(SpuMfc, MfcPutToRawSpuLocalStoreWritesTargetSlot)
{
	RawSpuWindow window;
	SpuState st;
	st.attach_memory(&window.mem);
	const u8 pattern[16] = {0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
	                        0x98, 0xA9, 0xBA, 0xCB, 0xDC, 0xED, 0xFE, 0x0F};
	for (u32 i = 0; i < 16; ++i)
	{
		st.ls.data[0x200 + i] = pattern[i];
	}
	window.mem.raw()[0x1000] = 0x5A;

	issue_mfc_transfer(st, 0x200, window.ls_ea(0x1000), 16, mfccmd::PUT);
	EXPECT_FALSE(st.halted);
	EXPECT_EQ(std::memcmp(window.target.ls.data.data() + 0x1000, pattern, 16), 0);
	EXPECT_EQ(window.mem.raw()[0x1000], 0x5A);
	EXPECT_EQ(st.dma_counters.put_bytes, 16u);
}

TEST(SpuMfc, MfcGetFromRawSpuLocalStoreReadsTargetSlot)
{
	RawSpuWindow window;
	SpuState st;
	st.attach_memory(&window.mem);
	const u8 pattern[16] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF,
	                        0xFE, 0xDC, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x10};
	std::memcpy(window.target.ls.data.data() + 0x1800, pattern, 16);

	issue_mfc_transfer(st, 0x300, window.ls_ea(0x1800), 16, mfccmd::GET);
	EXPECT_FALSE(st.halted);
	EXPECT_TRUE(ls_bytes_equal(st.ls, 0x300, pattern, 16));
	EXPECT_EQ(st.dma_counters.get_bytes, 16u);
}

TEST(SpuMfc, MfcTransferCrossingRawSpuLsBoundaryFaults)
{
	RawSpuWindow window;
	SpuState st;
	st.attach_memory(&window.mem);

	issue_mfc_transfer(st, 0x200, window.ls_ea(memory::kSpuLsSize - 2), 4, mfccmd::PUT);
	EXPECT_TRUE(st.halted);
	EXPECT_TRUE(st.memory_fault);
	EXPECT_EQ(st.dma_counters.faults, 1u);
}

TEST(SpuMfc, MfcPutFourBytesToRawSpuInboundMailboxWakesTargetWait)
{
	RawSpuWindow window;
	SpuState st;
	st.attach_memory(&window.mem);
	window.target.set_channel_wait(SpuChannelWaitKind::InMailbox);
	st.ls.write_word(0x200, 0xAABBCCDDu);

	issue_mfc_transfer(st, 0x200, window.reg_ea(reg::kSpuInMbox), 4, mfccmd::PUT);
	EXPECT_FALSE(st.halted);
	EXPECT_EQ(window.target.in_mbox_count, 1u);
	EXPECT_EQ(window.target.in_mbox[0], 0xAABBCCDDu);
	EXPECT_FALSE(window.target.channel_waiting(SpuChannelWaitKind::InMailbox));
}

TEST(SpuMfc, MfcGetFourBytesFromRawSpuStatusUsesMmioRead)
{
	RawSpuWindow window;
	SpuState st;
	st.attach_memory(&window.mem);
	window.target.status = kSpuStatusRunning;

	issue_mfc_transfer(st, 0x300, window.reg_ea(reg::kSpuStatus), 4, mfccmd::GET);
	EXPECT_FALSE(st.halted);
	EXPECT_EQ(st.ls.read_word(0x300), kSpuStatusRunning);
}

TEST(SpuMfc, MfcPutNonFourByteToRawSpuRegisterFaults)
{
	RawSpuWindow window;
	SpuState st;
	st.attach_memory(&window.mem);

	issue_mfc_transfer(st, 0x200, window.reg_ea(reg::kSpuInMbox), 8, mfccmd::PUT);
	EXPECT_TRUE(st.halted);
	EXPECT_TRUE(st.memory_fault);
	EXPECT_EQ(st.dma_counters.faults, 1u);
	EXPECT_EQ(window.target.in_mbox_count, 0u);
}

TEST(SpuMfc, SdcrzZeroesRawSpuLocalStoreWindow)
{
	RawSpuWindow window;
	SpuState st;
	st.attach_memory(&window.mem);
	std::memset(window.target.ls.data.data() + 0x2000, 0xA5, 8);

	spu_write_channel(st, spuch::MFC_EAL, window.ls_ea(0x2000));
	spu_write_channel(st, spuch::MFC_SIZE, 8);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::SDCRZ);
	EXPECT_FALSE(st.halted);
	for (u32 i = 0; i < 8; ++i)
	{
		EXPECT_EQ(window.target.ls.data[0x2000 + i], 0u);
	}
	EXPECT_EQ(st.dma_counters.zero_bytes, 8u);
}

TEST(SpuMfc, SizeRegisterClamped)
{
	SpuState st;
	spu_write_channel(st, spuch::MFC_SIZE, 0x10000);
	EXPECT_EQ(st.mfc_param.size, 0xFFFFu);
	spu_write_channel(st, spuch::MFC_TAGID, 0x7F);
	EXPECT_EQ(st.mfc_param.tag, 0x1Fu);
}

// ---------------------------------------------------------------------------
// DMA lists (PUTL / GETL)
// ---------------------------------------------------------------------------

TEST(SpuMfc, PutListMultipleElements)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	// Data lives in the LS; the list (in RAM at 0x5000) points the DMA back
	// into EA. PUT lists copy LS -> EA.
	u8 src0[16], src1[32];
	for (u32 i = 0; i < 16; i++)
	{
		src0[i] = static_cast<u8>(0x10 + i);
	}
	for (u32 i = 0; i < 32; i++)
	{
		src1[i] = static_cast<u8>(0x40 + i);
	}
	st.ls.copy_in(0x3000, src0, 16);
	st.ls.copy_in(0x3010, src1, 32);

	stage_list_element(mem, 0x5000, 0, 16, 0x00100000);
	stage_list_element(mem, 0x5008, 0, 32, 0x00100020);

	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 16); // bytes of list
	spu_write_channel(st, spuch::MFC_TAGID, 1);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);

	EXPECT_FALSE(st.illegal);
	EXPECT_FALSE(st.mfc_list_stalled);
	EXPECT_NE(st.mfc_tag_completed & (1u << 1), 0u);

	u8 got0[16]{}, got1[32]{};
	read_ram(mem, 0x00100000, got0, 16);
	read_ram(mem, 0x00100020, got1, 32);
	EXPECT_EQ(std::memcmp(got0, src0, 16), 0);
	EXPECT_EQ(std::memcmp(got1, src1, 32), 0);
}

TEST(SpuMfc, GetList)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	// List lives in RAM; data is written by a direct PUT into the same buffer.
	const u8 data[24] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24};
	write_ram(mem, 0x00001000, data, 16);
	write_ram(mem, 0x00001020, data + 16, 8);

	stage_list_element(mem, 0x9000, 0, 16, 0x00001000);
	stage_list_element(mem, 0x9008, 0, 8, 0x00001020);

	spu_write_channel(st, spuch::MFC_LSA, 0x0200);
	spu_write_channel(st, spuch::MFC_EAL, 0x9000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 5);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETL);

	EXPECT_FALSE(st.illegal);
	EXPECT_TRUE(ls_bytes_equal(st.ls, 0x0200, data, 16));
	EXPECT_TRUE(ls_bytes_equal(st.ls, 0x0210, data + 16, 8));
}

TEST(SpuMfc, PutListStallAndNotify)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 src0[16], src1[32];
	for (u32 i = 0; i < 16; i++)
	{
		src0[i] = static_cast<u8>(0xA0 + i);
	}
	for (u32 i = 0; i < 32; i++)
	{
		src1[i] = static_cast<u8>(0xE0 + i);
	}
	st.ls.copy_in(0x3000, src0, 16);
	st.ls.copy_in(0x3010, src1, 32);

	// First element carries stall-and-notify; the second is a plain element.
	stage_list_element(mem, 0x5000, 0x80, 16, 0x00100000); // stall-and-notify
	stage_list_element(mem, 0x5008, 0, 32, 0x00100020);

	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 2);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);

	// Paused after the first element; its transfer has already been issued.
	EXPECT_TRUE(st.mfc_list_stalled);
	EXPECT_EQ(st.mfc_stall_ea, 0x5008u); // resume point = following element
	EXPECT_NE(st.event_status & spevent::DMA_CMD_STALL_NOTIFY, 0u);
	u8 got0[16]{};
	read_ram(mem, 0x00100000, got0, 16);
	EXPECT_EQ(std::memcmp(got0, src0, 16), 0);

	// The pending command has not been marked complete.
	EXPECT_EQ(st.mfc_tag_completed & (1u << 2), 0u);

	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_LIST_STALL), 1u << 2);
	EXPECT_TRUE(st.mfc_list_stalled);

	// Acknowledge by tag -> the list resumes and finishes.
	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 2);
	EXPECT_FALSE(st.mfc_list_stalled);
	EXPECT_NE(st.mfc_tag_completed & (1u << 2), 0u);

	u8 got1[32]{};
	read_ram(mem, 0x00100020, got1, 32);
	EXPECT_EQ(std::memcmp(got1, src1, 32), 0);
}

TEST(SpuMfc, TheStallStatusReadConsumesThePendingFlagOnARunningSpu)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	stage_list_element(mem, 0x5000, 0x80, 16, 0x00100000); // stall-and-notify
	stage_list_element(mem, 0x5008, 0, 16, 0x00100020);

	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 2);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);
	ASSERT_TRUE(st.mfc_list_stalled);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 15u);

	// A running SPU sees the pending status through `RCHCNT`/`RDCH`, not just the
	// host-side channel API. `RCHCNT` mirrors `ch_stall_stat.get_count()`
	// (SPUThread.cpp:5362).
	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::MFC_RD_LIST_STALL, 0));
	EXPECT_EQ(st.r[12].u32(3), 1u);

	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_LIST_STALL, 0));
	EXPECT_EQ(st.r[11].u32(3), 1u << 2);

	// The read consumes the value-present count (`set_value(0, false)`,
	// SPUThread.cpp:5522) even though the stall itself stays active until the
	// acknowledge.
	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::MFC_RD_LIST_STALL, 0));
	EXPECT_EQ(st.r[12].u32(3), 0u);
	EXPECT_TRUE(st.mfc_list_stalled);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_CMD), 15u);

	// Acknowledging by tag clears the stall for good.
	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 2);
	EXPECT_FALSE(st.mfc_list_stalled);
}

TEST(SpuMfc, ListStallRdchBlocksUntilStatusIsPublished)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	stage_list_element(mem, 0x5000, 0x80, 16, 0x00100000);
	stage_list_element(mem, 0x5008, 0, 16, 0x00100020);

	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::MFC_RD_LIST_STALL, 0));
	EXPECT_EQ(st.r[12].u32(3), 0u);
	EXPECT_FALSE(st.channel_waiting());

	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_LIST_STALL, 0));
	EXPECT_TRUE(st.channel_waiting(SpuChannelWaitKind::ListStall));
	EXPECT_EQ(st.pc, 0u);
	EXPECT_EQ(st.r[11].u32(3), 0u);

	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 2);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);
	EXPECT_FALSE(st.channel_waiting());
	EXPECT_TRUE(st.mfc_list_stalled);
	EXPECT_TRUE(st.mfc_stall_stat_valid);

	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_LIST_STALL, 0));
	EXPECT_EQ(st.r[11].u32(3), 1u << 2);
	EXPECT_FALSE(st.channel_waiting());
	EXPECT_FALSE(st.mfc_stall_stat_valid);
	EXPECT_TRUE(st.mfc_list_stalled);
}

TEST(SpuMfc, ListStallAckDoesNotWakeAnUnreadStatusWait)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	stage_list_element(mem, 0x5000, 0x80, 16, 0x00100000);
	stage_list_element(mem, 0x5008, 0, 16, 0x00100020);

	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 2);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);
	ASSERT_TRUE(st.mfc_stall_stat_valid);

	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_LIST_STALL, 0));
	ASSERT_EQ(st.r[11].u32(3), 1u << 2);
	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_LIST_STALL, 0));
	ASSERT_TRUE(st.channel_waiting(SpuChannelWaitKind::ListStall));

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 2);
	EXPECT_FALSE(st.mfc_list_stalled);
	EXPECT_TRUE(st.channel_waiting(SpuChannelWaitKind::ListStall));
}

TEST(SpuMfc, TheTagStatusReadIsPinnedThroughRdch)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 pat[16]{};
	st.ls.copy_in(0x1000, pat, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00004000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	spu_write_channel(st, spuch::MFC_WR_TAG_MASK, 1u << 3);
	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);

	// The completed-tag mask a running SPU reads back is the one `complete_command`
	// latched; the read clears it (`SPUThread.cpp:5475-5488`).
	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::MFC_RD_TAG_STAT, 0));
	EXPECT_EQ(st.r[12].u32(3), 1u);
	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_TAG_STAT, 0));
	EXPECT_EQ(st.r[11].u32(3), 1u << 3);
	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::MFC_RD_TAG_STAT, 0));
	EXPECT_EQ(st.r[12].u32(3), 0u);
}

// ---------------------------------------------------------------------------
// Tags / event status
// ---------------------------------------------------------------------------

TEST(SpuMfc, TagMaskReadIsNonConsuming)
{
	SpuState st;
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_RD_TAG_MASK), 1u);
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_TAG_MASK), 0u);

	spu_write_channel(st, spuch::MFC_WR_TAG_MASK, 0xA5u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_RD_TAG_MASK), 1u);
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_TAG_MASK), 0xA5u);
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_TAG_MASK), 0xA5u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_RD_TAG_MASK), 1u);
	EXPECT_FALSE(st.channel_waiting());
}

TEST(SpuMfc, TagUpdateAnyFillsTagStat)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0x30 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00004000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 6);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);

	spu_write_channel(st, spuch::MFC_WR_TAG_MASK, 1u << 6);
	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);

	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 1u << 6);
	EXPECT_EQ(st.event_status, 0u);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_RD_TAG_STAT), 1u);

	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_TAG_STAT), 1u << 6);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_RD_TAG_STAT), 0u);
}

TEST(SpuMfc, TagUpdateAllWaitsForWholeMask)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	// The mask covers tags 0 and 1; the update mode is established before any
	// command runs so the first completion cannot fire an UPDATE_ANY.
	spu_write_channel(st, spuch::MFC_WR_TAG_MASK, 0x3);
	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ALL);

	// Command with tag 0 only completes; mask is unsatisfied.
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00004000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 0);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	EXPECT_FALSE(st.mfc_tag_stat_valid);

	// Second command completes the mask -> tag status updates.
	spu_write_channel(st, spuch::MFC_TAGID, 1);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 0x3u);
}

TEST(SpuMfc, EventMaskAndAck)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::SIGNAL_1);
	st.event_status = spevent::SIGNAL_1 | spevent::SIGNAL_2;
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::SIGNAL_1);
	// Acknowledge the signal-2 event that isn't even exposed by the mask.
	spu_write_channel(st, spuch::EVENT_ACK, spevent::SIGNAL_2);
	EXPECT_EQ(st.event_status, spevent::SIGNAL_1);
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_MASK_R), spevent::SIGNAL_1);
}

// ---------------------------------------------------------------------------
// Signal notifications
// ---------------------------------------------------------------------------

TEST(SpuMfc, SndSigUsesSignalNotifyEalAndLocalStoreWord)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	st.ls.write_word(0x40, 0x12345678u);
	spu_write_channel(st, spuch::MFC_LSA, 0x40);
	spu_write_channel(st, spuch::MFC_SIZE, 4);
	spu_write_channel(st, spuch::MFC_EAL, 0xE005400Cu);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::SNDSIG);
	EXPECT_TRUE(st.sig_notify_1_ready);
	EXPECT_EQ(st.sig_notify_1, 0x12345678u);
	EXPECT_NE(st.event_status & spevent::SIGNAL_1, 0u);
	EXPECT_EQ(st.event_status & spevent::SIGNAL_2, 0u);

	spu_write_channel(st, spuch::EVENT_ACK, spevent::SIGNAL_1);
	st.ls.write_word(0x80, 0xABCDEF01u);
	spu_write_channel(st, spuch::MFC_LSA, 0x80);
	spu_write_channel(st, spuch::MFC_SIZE, 4);
	spu_write_channel(st, spuch::MFC_EAL, 0xF005C00Cu);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::SNDSIG);
	EXPECT_TRUE(st.sig_notify_2_ready);
	EXPECT_EQ(st.sig_notify_2, 0xABCDEF01u);
	EXPECT_NE(st.event_status & spevent::SIGNAL_2, 0u);
	EXPECT_EQ(st.event_status & spevent::SIGNAL_1, 0u);
}

TEST(SpuMfc, SndSigHonorsSignalNotifyConfig)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.snr_config = 1ull << 1;

	st.ls.write_word(0x40, 0x0A0A0000u);
	spu_write_channel(st, spuch::MFC_LSA, 0x40);
	spu_write_channel(st, spuch::MFC_SIZE, 4);
	spu_write_channel(st, spuch::MFC_EAL, 0xF005C00Cu);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::SNDSIG);
	spu_write_channel(st, spuch::EVENT_ACK, spevent::SIGNAL_2);

	st.ls.write_word(0x80, 0x00005050u);
	spu_write_channel(st, spuch::MFC_LSA, 0x80);
	spu_write_channel(st, spuch::MFC_SIZE, 4);
	spu_write_channel(st, spuch::MFC_EAL, 0xF005C00Cu);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::SNDSIG);
	EXPECT_EQ(st.sig_notify_2, 0x0A0A5050u);
	EXPECT_EQ(st.event_status & spevent::SIGNAL_2, 0u);
	EXPECT_EQ(st.event_status & spevent::SIGNAL_1, 0u);
}

TEST(SpuMfc, SndSigWithNonSignalEalDoesNormalPut)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	st.ls.write_word(0x40, 0xDEADBEEFu);
	spu_write_channel(st, spuch::MFC_LSA, 0x40);
	spu_write_channel(st, spuch::MFC_SIZE, 4);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::SNDSIG);

	u32 value = 0;
	EXPECT_EQ(mem.read_u32(0x00100000, value), cellforge::memory::AccessResult::ok);
	EXPECT_EQ(value, 0xDEADBEEFu);
	EXPECT_FALSE(st.sig_notify_1_ready);
	EXPECT_FALSE(st.sig_notify_2_ready);
	EXPECT_EQ(st.event_status, 0u);
}

TEST(SpuMfc, SndSigRejectsSizesOtherThanFour)
{
	const u8 ram_before[16] = {0xD0, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7,
	                           0xD8, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF};
	for (const u32 size : {0u, 2u, 3u, 5u, 8u})
	{
		for (const u32 eal : {0xE005400Cu, 0x00100000u})
		{
			SpuState st;
			MemorySpace mem;
			st.attach_memory(&mem);
			write_ram(mem, 0x00100000, ram_before, sizeof(ram_before));
			st.ls.copy_in(0x40, ram_before, sizeof(ram_before));

			spu_write_channel(st, spuch::MFC_LSA, 0x40);
			spu_write_channel(st, spuch::MFC_EAL, eal);
			spu_write_channel(st, spuch::MFC_SIZE, size);
			spu_write_channel(st, spuch::MFC_CMD, mfccmd::SNDSIG);

			EXPECT_TRUE(st.illegal);
			EXPECT_FALSE(st.memory_fault);
			EXPECT_FALSE(st.mfc_param_valid);
			EXPECT_EQ(st.mfc_tag_completed, 0u);
			EXPECT_FALSE(st.sig_notify_1_ready);
			EXPECT_FALSE(st.sig_notify_2_ready);
			EXPECT_EQ(st.event_status, 0u);

			u8 ram_after[16]{};
			read_ram(mem, 0x00100000, ram_after, sizeof(ram_after));
			EXPECT_EQ(std::memcmp(ram_after, ram_before, sizeof(ram_before)), 0);
			EXPECT_TRUE(ls_bytes_equal(st.ls, 0x40, ram_before, sizeof(ram_before)));
		}
	}
}

// ---------------------------------------------------------------------------
// Atomics (LLR)
// ---------------------------------------------------------------------------

TEST(SpuMfc, GetLlarThenPutLlc)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 orig[16];
	for (u32 i = 0; i < 16; i++)
	{
		orig[i] = static_cast<u8>(i + 1);
	}
	write_ram(mem, 0x00008000, orig, 16);

	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00008000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);

	EXPECT_TRUE(mem.reservation_valid(st.trace_slot));
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_ATOMIC_STAT), mfcatomic::GETLLAR_SUCCESS);
	EXPECT_TRUE(ls_bytes_equal(st.ls, 0x3000, orig, 16));

	// Mutate the LS copy, then write it back with PUTLLC.
	const u8 newv[16] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
	st.ls.copy_in(0x3000, newv, 16);

	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTLLC);
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_ATOMIC_STAT), mfcatomic::PUTLLC_SUCCESS);
	EXPECT_FALSE(mem.reservation_valid(st.trace_slot));
	u8 got[16]{};
	read_ram(mem, 0x00008000, got, 16);
	EXPECT_EQ(std::memcmp(got, newv, 16), 0);
}

TEST(SpuMfc, PutLlcFailsWhenMemoryTouched)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	const u8 orig[16] = {0xFF, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
	write_ram(mem, 0x00008000, orig, 16);

	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00008000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);
	EXPECT_TRUE(mem.reservation_valid(st.trace_slot));

	const u8 changed[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
	write_ram(mem, 0x00008000, changed, 16);
	EXPECT_FALSE(mem.reservation_matches(st.trace_slot));

	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTLLC);
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_ATOMIC_STAT), mfcatomic::PUTLLC_FAILURE);
	EXPECT_NE(st.event_status & spevent::LLR_LOST, 0u);
	u8 got[16]{};
	read_ram(mem, 0x00008000, got, 16);
	EXPECT_EQ(got[0], 0); // write suppressed
}

TEST(SpuMfc, ALostReservationIsReportedOnTheNextEventStatRead)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	const u8 orig[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
	write_ram(mem, 0x00008000, orig, 16);

	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::LLR_LOST);
	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00008000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);
	ASSERT_TRUE(mem.reservation_valid(st.trace_slot));

	// An external writer moves the reserved line. No PUTLLC happens, so nothing
	// latches the event on the write path -- the reference derives it from the
	// reservation snapshot when the SPU next collects events (`get_events`,
	// SPUThread.cpp:5261-5269), and so must this.
	const u8 changed[16] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
	write_ram(mem, 0x00008000, changed, 16);

	const u32 v = spu_read_channel(st, spuch::EVENT_STAT);
	EXPECT_NE(v & spevent::LLR_LOST, 0u);
	// Collecting it drops the reservation (`raddr = 0`, SPUThread.cpp:5267).
	EXPECT_FALSE(mem.reservation_valid(st.trace_slot));
}

TEST(SpuMfc, AnIntactReservationIsNotReportedOnTheEventStatRead)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	const u8 orig[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
	write_ram(mem, 0x00008000, orig, 16);

	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::LLR_LOST);
	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00008000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);

	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT) & spevent::LLR_LOST, 0u);
	// An intact reservation is kept, not consumed.
	EXPECT_TRUE(mem.reservation_valid(st.trace_slot));
}

TEST(SpuMfc, ALostReservationIsNotCollectedWhileTheMaskHidesIt)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	const u8 orig[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
	write_ram(mem, 0x00008000, orig, 16);

	// Mask away every event, including LR.
	spu_write_channel(st, spuch::EVENT_MASK_W, 0);
	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00008000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);

	const u8 changed[16] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
	write_ram(mem, 0x00008000, changed, 16);

	// The collection is gated on the hint; with LR unmasked nothing is collected
	// and the reservation is left alone (SPUThread.cpp:5262).
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), 0u);
	EXPECT_TRUE(mem.reservation_valid(st.trace_slot));

	// Enabling the mask collects against the union of the new value and the old
	// mask (`SPU_WrEventMask`, SPUThread.cpp:6381), so the lost line surfaces now.
	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::LLR_LOST);
	EXPECT_NE(spu_read_channel(st, spuch::EVENT_STAT) & spevent::LLR_LOST, 0u);
	EXPECT_FALSE(mem.reservation_valid(st.trace_slot));
}

// ---------------------------------------------------------------------------
// The decrementer and its SPU_EVENT_TM underflow
// ---------------------------------------------------------------------------

TEST(SpuMfc, TheDecrementerCountsDownAgainstTheInjectedClock)
{
	SpuState st;
	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::DECREMENTER);
	spu_write_channel(st, spuch::DEC_W, 5000);

	// The write stamps the current timebase as the start, so at the same instant
	// the countdown reads back exactly what was written (`read_dec`, SPUThread.cpp
	// :5245-5249).
	EXPECT_EQ(spu_read_channel(st, spuch::DEC_R), 5000u);

	st.dec_now = 2000; // the virtual clock advances 2000 ns
	EXPECT_EQ(spu_read_channel(st, spuch::DEC_R), 3000u);
}

TEST(SpuMfc, DecRRdchDoesNotBlock)
{
	SpuState st;
	spu_write_channel(st, spuch::DEC_W, 5000);

	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::DEC_R, 0));
	EXPECT_EQ(st.r[12].u32(3), 1u);

	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::DEC_R, 0));
	EXPECT_FALSE(st.channel_waiting());
	EXPECT_EQ(st.pc, 4u);
	EXPECT_EQ(st.r[11].u32(3), 5000u);
}

TEST(SpuMfc, TheDecrementerReportsTmWhenItRunsPastZero)
{
	SpuState st;
	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::DECREMENTER);
	spu_write_channel(st, spuch::DEC_W, 5000);

	// Run 1000 ns past zero: the high word of the countdown is the underflow
	// (`read_dec().second`, SPUThread.cpp:5274).
	st.dec_now = 6000;
	const u32 v = spu_read_channel(st, spuch::EVENT_STAT);
	EXPECT_NE(v & spevent::DECREMENTER, 0u);

	// Collecting moves the start back by the elapsed overflows so the countdown is
	// continuous rather than re-firing immediately (`:5277`).
	EXPECT_EQ(st.read_dec() >> 32, 0u);
}

TEST(SpuMfc, TheTmEventIsNotCollectedWhileTheMaskHidesIt)
{
	SpuState st;
	spu_write_channel(st, spuch::EVENT_MASK_W, 0); // mask away every event
	spu_write_channel(st, spuch::DEC_W, 5000);
	st.dec_now = 6000;

	// The collection is gated on the mask hint, so a fresh underflow stays latent
	// and the countdown is left running (SPUThread.cpp:5273-5275).
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), 0u);
	EXPECT_NE(st.read_dec() >> 32, 0u);

	// Enabling the mask collects against the union of the new value and the old
	// mask (`SPU_WrEventMask`, SPUThread.cpp:6381), so the underflow surfaces now.
	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::DECREMENTER);
	EXPECT_NE(spu_read_channel(st, spuch::EVENT_STAT) & spevent::DECREMENTER, 0u);
}

TEST(SpuMfc, AcknowledgingTmWhileMaskedFreezesTheDecrementer)
{
	SpuState st;
	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::DECREMENTER);
	spu_write_channel(st, spuch::DEC_W, 5000);
	st.dec_now = 6000;
	EXPECT_NE(spu_read_channel(st, spuch::EVENT_STAT) & spevent::DECREMENTER, 0u);

	// Acknowledge `SPU_EVENT_TM` while it is masked: the reference freezes the
	// decrementer at its current count (`SPU_WrEventAck`, SPUThread.cpp:6417,
	// `:6428-6432`).
	spu_write_channel(st, spuch::EVENT_MASK_W, 0);
	spu_write_channel(st, spuch::EVENT_ACK, spevent::DECREMENTER);
	ASSERT_TRUE(st.dec_frozen);

	const u32 frozen = spu_read_channel(st, spuch::DEC_R);
	st.dec_now = 100000; // time passes but the frozen decrementer does not move
	EXPECT_EQ(spu_read_channel(st, spuch::DEC_R), frozen);

	// A fresh write restarts and unfreezes it (`SPU_WrDec`, SPUThread.cpp:6373-6375).
	spu_write_channel(st, spuch::DEC_W, 100);
	EXPECT_FALSE(st.dec_frozen);
	EXPECT_EQ(spu_read_channel(st, spuch::DEC_R), 100u);
}

TEST(SpuMfc, RetiredInstructionsDecrementSpuDecWithoutManualDecNow)
{
	SpuState st;
	stage_dec_program(st, 8u, spuch::DEC_R, 3);

	const SpuRunResult r = spu_run(st, 16);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 6u);
	EXPECT_EQ(r.steps, 6u);
	EXPECT_EQ(st.r[11].u32(3), 4u);
	EXPECT_EQ(st.dec_now, 6u);
	EXPECT_EQ(st.dec_start_time, 0u);
}

TEST(SpuMfc, RetiredInstructionsRaiseTmOnEventStat)
{
	SpuState st;
	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::DECREMENTER);
	stage_dec_program(st, 4u, spuch::EVENT_STAT, 4);

	const SpuRunResult r = spu_run(st, 16);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 6u);
	EXPECT_EQ(st.r[11].u32(3) & spevent::DECREMENTER, spevent::DECREMENTER);
	EXPECT_NE(st.event_status & spevent::DECREMENTER, 0u);
	EXPECT_EQ(st.dec_now, 7u);
}

TEST(SpuMfc, PublishTimebaseDoesNotRewindAdvancedDecrementer)
{
	SpuState st;
	st.reset_dec(100u);
	st.dec_step_ns = 1;
	st.advance_timebase(5);
	st.publish_timebase(101u);

	EXPECT_EQ(st.dec_now, 105u);
	st.publish_timebase(104u);
	EXPECT_EQ(st.dec_now, 105u);
	st.reset_dec(7u);
	EXPECT_EQ(st.dec_now, 7u);
}

TEST(SpuMfc, FrozenDecrementerIgnoresRetiredStepAdvance)
{
	SpuState st;
	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::DECREMENTER);
	spu_write_channel(st, spuch::DEC_W, 5000);
	st.dec_now = 6000;
	ASSERT_NE(spu_read_channel(st, spuch::EVENT_STAT) & spevent::DECREMENTER, 0u);
	spu_write_channel(st, spuch::EVENT_MASK_W, 0);
	spu_write_channel(st, spuch::EVENT_ACK, spevent::DECREMENTER);
	ASSERT_TRUE(st.dec_frozen);
	const u32 frozen = spu_read_channel(st, spuch::DEC_R);

	st.ls.write_word(0x100, enc3(SpuOpcode::A, 2, 2, 2));
	st.ls.write_word(0x104, enc3(SpuOpcode::RDCH, 11, spuch::DEC_R, 0));
	st.ls.write_word(0x108, 6u);
	st.pc = 0x100;
	st.dec_step_ns = 1;

	const SpuRunResult r = spu_run(st, 8);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 6u);
	EXPECT_EQ(st.r[11].u32(3), frozen);
	EXPECT_EQ(st.dec_now, 6003u);
}

// ---------------------------------------------------------------------------
// Interpreter integration: real instructions issue DMA
// ---------------------------------------------------------------------------

TEST(SpuMfc, InterpreterIssuesPutRoundTrip)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0x11 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);

	st.r[10] = VRegBuilder().w3(0x1000);
	st.r[11] = VRegBuilder().w3(0x00030000);
	st.r[12] = VRegBuilder().w3(0x0010);
	st.r[13] = VRegBuilder().w3(mfccmd::PUT);

	st.ls.write_word(0, enc3(SpuOpcode::WRCH, 10, spuch::MFC_LSA, 0));
	st.ls.write_word(4, enc3(SpuOpcode::WRCH, 11, spuch::MFC_EAL, 0));
	st.ls.write_word(8, enc3(SpuOpcode::WRCH, 12, spuch::MFC_SIZE, 0));
	st.ls.write_word(12, enc3(SpuOpcode::WRCH, 13, spuch::MFC_CMD, 0));
	st.pc = 0;
	spu_run(st, 4);

	EXPECT_FALSE(st.illegal);
	EXPECT_EQ(st.pc, 16u);
	u8 got[16]{};
	read_ram(mem, 0x00030000, got, 16);
	EXPECT_EQ(std::memcmp(got, pat, 16), 0);
}

// ---------------------------------------------------------------------------
// Barrier commands are order-preserving no-ops in the synchronous model
// ---------------------------------------------------------------------------

TEST(SpuMfc, BarrierIsNoOp)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	spu_write_channel(st, spuch::MFC_CMD, mfccmd::BARRIER_CMD);
	EXPECT_FALSE(st.illegal);
	EXPECT_FALSE(st.mfc_param_valid);
}

TEST(SpuMfc, InvalidCommandFaults)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	spu_write_channel(st, spuch::MFC_CMD, 0x0F);
	EXPECT_TRUE(st.illegal);
}

TEST(SpuMfc, SdcrCommandsAreAcceptedNoOps)
{
	const u8 ram_before[16] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
	                           0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF};
	const u8 ls_before[16] = {0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7,
	                          0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF};

	for (const u8 cmd : {mfccmd::SDCRT, mfccmd::SDCRTST})
	{
		SpuState st;
		MemorySpace mem;
		st.attach_memory(&mem);
		write_ram(mem, 0x00100000, ram_before, sizeof(ram_before));
		st.ls.copy_in(0x1000, ls_before, sizeof(ls_before));

		spu_write_channel(st, spuch::MFC_LSA, 0x1000);
		spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
		spu_write_channel(st, spuch::MFC_SIZE, 16);
		spu_write_channel(st, spuch::MFC_TAGID, 3);
		spu_write_channel(st, spuch::MFC_CMD, cmd);

		EXPECT_FALSE(st.illegal);
		EXPECT_FALSE(st.memory_fault);
		EXPECT_FALSE(st.mfc_param_valid);
		EXPECT_EQ(st.mfc_tag_completed, 1u << 3);
		EXPECT_EQ(st.event_status, 0u);
		EXPECT_FALSE(st.sig_notify_1_ready);
		EXPECT_FALSE(st.sig_notify_2_ready);

		u8 ram_after[16]{};
		read_ram(mem, 0x00100000, ram_after, sizeof(ram_after));
		EXPECT_EQ(std::memcmp(ram_after, ram_before, sizeof(ram_before)), 0);
		EXPECT_TRUE(ls_bytes_equal(st.ls, 0x1000, ls_before, sizeof(ls_before)));
	}

	for (const u8 cmd : {u8{0x82}, u8{0x88}})
	{
		SpuState st;
		MemorySpace mem;
		st.attach_memory(&mem);
		spu_write_channel(st, spuch::MFC_CMD, cmd);
		EXPECT_TRUE(st.illegal);
	}
}

TEST(SpuMfc, SdcrzZeroFillsMemory)
{
	const u8 ram_before[32] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
	                           0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF,
	                           0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7,
	                           0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF};
	const u8 ls_before[16] = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7,
	                          0xC8, 0xC9, 0xCA, 0xCB, 0xCC, 0xCD, 0xCE, 0xCF};
	const u8 zero[16]{};

	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	write_ram(mem, 0x00100000, ram_before, sizeof(ram_before));
	st.ls.copy_in(0x1000, ls_before, sizeof(ls_before));

	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::SDCRZ);

	EXPECT_FALSE(st.illegal);
	EXPECT_FALSE(st.memory_fault);
	EXPECT_FALSE(st.mfc_param_valid);
	EXPECT_EQ(st.mfc_tag_completed, 1u << 3);
	EXPECT_FALSE(st.mfc_atomic_stat_valid);
	EXPECT_EQ(st.dma_counters.transfers, 1u);
	EXPECT_EQ(st.dma_counters.zero_bytes, 16u);

	u8 got[16]{};
	u8 tail[16]{};
	read_ram(mem, 0x00100000, got, sizeof(got));
	read_ram(mem, 0x00100010, tail, sizeof(tail));
	EXPECT_EQ(std::memcmp(got, zero, sizeof(got)), 0);
	EXPECT_EQ(std::memcmp(tail, ram_before + 16, sizeof(tail)), 0);
	EXPECT_TRUE(ls_bytes_equal(st.ls, 0x1000, ls_before, sizeof(ls_before)));

	SpuState big;
	MemorySpace bigmem;
	big.attach_memory(&bigmem);
	write_ram(bigmem, 0, ram_before, 16);
	spu_write_channel(big, spuch::MFC_LSA, 0x1000);
	spu_write_channel(big, spuch::MFC_EAL, 0);
	spu_write_channel(big, spuch::MFC_SIZE, 0x4001);
	spu_write_channel(big, spuch::MFC_CMD, mfccmd::SDCRZ);

	EXPECT_TRUE(big.illegal);
	EXPECT_FALSE(big.memory_fault);
	EXPECT_FALSE(big.mfc_param_valid);
	EXPECT_EQ(big.dma_counters.transfers, 0u);
	u8 big_after[16]{};
	read_ram(bigmem, 0, big_after, sizeof(big_after));
	EXPECT_EQ(std::memcmp(big_after, ram_before, sizeof(big_after)), 0);
}

TEST(SpuMfc, DmaWithoutMemoryFaults)
{
	SpuState st; // memory not attached
	spu_write_channel(st, spuch::MFC_LSA, 0x1000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00004000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	EXPECT_TRUE(st.illegal);
}
TEST(SpuMfc, GetListStallAndNotify)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	// Data in RAM
	const u8 data0[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
	const u8 data1[8]  = {17,18,19,20,21,22,23,24};
	write_ram(mem, 0x1000, data0, 16);
	write_ram(mem, 0x1020, data1, 8);

	stage_list_element(mem, 0x9000, 0x80, 16, 0x1000);
	stage_list_element(mem, 0x9008, 0, 8, 0x1020);

	spu_write_channel(st, spuch::MFC_LSA, 0x200);
	spu_write_channel(st, spuch::MFC_EAL, 0x9000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETL);

	EXPECT_TRUE(st.mfc_list_stalled);
	EXPECT_EQ(st.mfc_stall_ea, 0x9008u);
	EXPECT_TRUE(ls_bytes_equal(st.ls, 0x200, data0, 16));
	EXPECT_FALSE(ls_bytes_equal(st.ls, 0x210, data1, 8));

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 3);
	EXPECT_FALSE(st.mfc_list_stalled);
	EXPECT_TRUE(ls_bytes_equal(st.ls, 0x210, data1, 8));
}

TEST(SpuMfc, PutListHandlesUnalignedEal)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 src[8];
	for (u32 i=0;i<8;i++) src[i]=0x5a+i;
	st.ls.copy_in(0x4000, src, 8);

	// List elements at 0x5001 (misaligned EA of list head) - but list pointer should be aligned by 8?
	// stage_list_element writes at ea; process_list does ea = list_ea & ~7
	stage_list_element(mem, 0x5000, 0, 8, 0x1000);
	spu_write_channel(st, spuch::MFC_LSA, 0x4000);
	spu_write_channel(st, spuch::MFC_EAL, 0x5001); // unaligned list EA
	spu_write_channel(st, spuch::MFC_SIZE, 8);
	spu_write_channel(st, spuch::MFC_TAGID, 0);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);

	EXPECT_FALSE(st.illegal);
	u8 got[8]{};
	read_ram(mem, 0x1000, got, 8);
	EXPECT_EQ(memcmp(got,src,8),0);
}

TEST(SpuMfc, AtomicGetLlarEstablishesReservation)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 buf[16];
	for(int i=0;i<16;i++) buf[i]=0x11+i;
	write_ram(mem, 0x4000, buf, 16);

	spu_write_channel(st, spuch::MFC_LSA, 0x100);
	spu_write_channel(st, spuch::MFC_EAL, 0x4000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);

	EXPECT_FALSE(st.illegal);
	EXPECT_TRUE(st.mfc_atomic_stat_valid);
	EXPECT_EQ(st.mfc_atomic_stat, mfcatomic::GETLLAR_SUCCESS);
	EXPECT_TRUE(ls_bytes_equal(st.ls, 0x100, buf, 16));
	EXPECT_TRUE(mem.reservation_valid(st.trace_slot));
}

TEST(SpuMfc, AtomicPutLlcSucceedsWithMatchingReservation)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	// establish reservation
	u8 buf[16]; for(int i=0;i<16;i++) buf[i]=0x11+i;
	write_ram(mem, 0x5000, buf, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x200);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);

	// put new data
	u8 newd[16]; for(int i=0;i<16;i++) newd[i]=0x22+i;
	st.ls.copy_in(0x300, reinterpret_cast<const u8*>(newd), 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x300);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTLLC);

	EXPECT_FALSE(st.illegal);
	EXPECT_EQ(st.mfc_atomic_stat, mfcatomic::PUTLLC_SUCCESS);
	u8 got[16]{};
	read_ram(mem, 0x5000, got, 16);
	EXPECT_EQ(memcmp(got,newd,16),0);
}

TEST(SpuMfc, AtomicPutLlcFailsWhenReservationLost)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 buf[16]; for(int i=0;i<16;i++) buf[i]=0x11+i;
	write_ram(mem, 0x5000, buf, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x200);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);

	// break reservation
	write_be32(mem, 0x5004, 0xdeadbeef);

	u8 newd[16]; for(int i=0;i<16;i++) newd[i]=0x22+i;
	st.ls.copy_in(0x300, reinterpret_cast<const u8*>(newd), 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x300);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTLLC);

	EXPECT_EQ(st.mfc_atomic_stat, mfcatomic::PUTLLC_FAILURE);
	EXPECT_NE(st.event_status & spevent::LLR_LOST, 0u);
}

TEST(SpuMfc, AtomicPutLlucWritesUnconditionally)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 buf[16]; for(int i=0;i<16;i++) buf[i]=0x11+i;
	write_ram(mem, 0x5000, buf, 16);
	// establish reservation (may be broken after write? putlluc overwrites anyway)
	spu_write_channel(st, spuch::MFC_LSA, 0x200);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);

	// break it
	write_be32(mem, 0x5004, 0xdeadbeef);

	u8 newd[16]; for(int i=0;i<16;i++) newd[i]=0x33+i;
	st.ls.copy_in(0x300, reinterpret_cast<const u8*>(newd), 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x300);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTLLUC);

	EXPECT_EQ(st.mfc_atomic_stat, mfcatomic::PUTLLUC_SUCCESS);
	u8 got[16]{};
	read_ram(mem, 0x5000, got, 16);
	EXPECT_EQ(memcmp(got,newd,16),0);
}

TEST(SpuMfc, AtomicPutQllucWritesUnconditionally)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 buf[16]; for(int i=0;i<16;i++) buf[i]=0x11+i;
	write_ram(mem, 0x5000, buf, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x200);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_ATOMIC_STAT), mfcatomic::GETLLAR_SUCCESS);

	write_be32(mem, 0x5008, 0xdeadbeef); // break reservation mid-line

	u8 newd[16]; for(int i=0;i<16;i++) newd[i]=0x44+i;
	st.ls.copy_in(0x300, reinterpret_cast<const u8*>(newd), 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x300);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTQLLUC);

	EXPECT_FALSE(st.mfc_atomic_stat_valid);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_RD_ATOMIC_STAT), 0u);
	u8 got[16]{};
	read_ram(mem, 0x5000, got, 16);
	EXPECT_EQ(memcmp(got,newd,16),0);
}

TEST(SpuMfc, AtomicStatReadClearsValidFlag)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 buf[16]; for(int i=0;i<16;i++) buf[i]=0x11+i;
	write_ram(mem, 0x5000, buf, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x200);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);

	EXPECT_TRUE(st.mfc_atomic_stat_valid);
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_ATOMIC_STAT), mfcatomic::GETLLAR_SUCCESS);
	EXPECT_FALSE(st.mfc_atomic_stat_valid);
}

TEST(SpuMfc, MailboxInReadDecrementsCount)
{
	SpuState st;
	st.in_mbox[0]=0x12345678; st.in_mbox[1]=0xabcdef01; st.in_mbox_count=2;
	EXPECT_EQ(spu_read_channel(st, spuch::IN_MAILBOX), 0x12345678u);
	EXPECT_EQ(st.in_mbox_count, 1u);
	EXPECT_EQ(spu_read_channel(st, spuch::IN_MAILBOX), 0xabcdef01u);
	EXPECT_EQ(st.in_mbox_count, 0u);
	EXPECT_EQ(spu_read_channel(st, spuch::IN_MAILBOX), 0u);
}

TEST(SpuMfc, SignalNotifyReadClearsReady)
{
	SpuState st;
	st.sig_notify_1 = 0xCAFEBABE; st.sig_notify_1_ready = true;
	st.sig_notify_2 = 0x12345678; st.sig_notify_2_ready = true;
	EXPECT_EQ(spu_read_channel(st, spuch::SIG_NOTIFY_1), 0xCAFEBABE);
	EXPECT_FALSE(st.sig_notify_1_ready);
	EXPECT_EQ(spu_read_channel(st, spuch::SIG_NOTIFY_1), 0u);
	EXPECT_EQ(spu_read_channel(st, spuch::SIG_NOTIFY_2), 0x12345678);
	EXPECT_FALSE(st.sig_notify_2_ready);
}

TEST(SpuMfc, OutMailboxWriteSetsEventAndPushes)
{
	SpuState st;
	spu_write_channel(st, spuch::OUT_MAILBOX, 0xDEADBEEF);
	EXPECT_EQ(st.event_status, 0u);
	EXPECT_EQ(st.out_mbox_count, 1u);
	EXPECT_EQ(st.out_mbox[0], 0xDEADBEEF);
}

TEST(SpuMfc, EventMaskFiltersEventStat)
{
	SpuState st;
	st.event_status = spevent::SIGNAL_1 | spevent::SIGNAL_2;
	st.event_mask = spevent::SIGNAL_1;
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::SIGNAL_1);
	st.event_mask = 0;
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), 0u);
	st.event_mask = spevent::IMPLEMENTED;
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::SIGNAL_1 | spevent::SIGNAL_2);
}

TEST(SpuMfc, OutMailboxFullBehavior)
{
	SpuState st;
	// fill mailbox
	for(int i=0;i<4;i++) { st.out_mbox[i]=u32(i+1); st.out_mbox_count=std::size_t(i+1); }
	EXPECT_FALSE(st.push_out_mailbox(0x12345678));
	EXPECT_EQ(st.out_mbox_count, 4u);
	EXPECT_EQ(st.out_mbox[0], 1u);
}

TEST(SpuMfc, Srr0ReadWrite)
{
	SpuState st;
	st.srr0 = 0;
	spu_write_channel(st, spuch::SRR0_W, 0x12345678);
	EXPECT_EQ(st.srr0, 0x12345678u & 0x3FFFCu);
	EXPECT_EQ(spu_read_channel(st, spuch::SRR0_R), st.srr0);
}

TEST(SpuMfc, TagStatusUpdateOnAny)
{
	SpuState st;
	st.mfc_tag_update = cellforge::spu::mfctag::UPDATE_ANY;
	st.mfc_tag_completed = 0x3;
	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, cellforge::spu::mfctag::UPDATE_ANY);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 0x3u);
}


TEST(SpuMfc, TagStatusUpdateOnAll)
{
	SpuState st;
	st.mfc_tag_update = cellforge::spu::mfctag::UPDATE_ALL;
	st.mfc_tag_completed = 0x1 | 0x2;
	st.mfc_tag_mask = 0x3;
	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, cellforge::spu::mfctag::UPDATE_ALL);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 0x3u);
}

TEST(SpuMfc, RdTagStatReturnsValidValue)
{
	SpuState st;
	st.mfc_tag_stat = 0x5;
	st.mfc_tag_stat_valid = true;
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_TAG_STAT), 0x5u);
	EXPECT_FALSE(st.mfc_tag_stat_valid);
}

TEST(SpuMfc, TagStatRdchBlocksUntilPublished)
{
	SpuState st;
	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::MFC_RD_TAG_STAT, 0));
	EXPECT_EQ(st.r[12].u32(3), 0u);
	EXPECT_FALSE(st.channel_waiting());

	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_TAG_STAT, 0));
	EXPECT_TRUE(st.channel_waiting(SpuChannelWaitKind::TagStat));
	EXPECT_EQ(st.pc, 0u);

	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_IMMEDIATE);
	EXPECT_FALSE(st.channel_waiting());
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 0u);

	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_TAG_STAT, 0));
	EXPECT_EQ(st.r[11].u32(3), 0u);
	EXPECT_FALSE(st.channel_waiting());
	EXPECT_FALSE(st.mfc_tag_stat_valid);
}

TEST(SpuMfc, ImmediateTagUpdatePublishesZero)
{
	SpuState st;
	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_IMMEDIATE);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 0u);
	EXPECT_EQ(st.mfc_tag_update, mfctag::UPDATE_IMMEDIATE);

	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::MFC_RD_TAG_STAT, 0));
	EXPECT_EQ(st.r[12].u32(3), 1u);
	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_TAG_STAT, 0));
	EXPECT_EQ(st.r[11].u32(3), 0u);
	EXPECT_FALSE(st.mfc_tag_stat_valid);
}

TEST(SpuMfc, EventStatRdchBlocksUntilMaskedEvent)
{
	SpuState st;
	st.event_mask = spevent::SIGNAL_1;
	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::EVENT_STAT, 0));
	EXPECT_EQ(st.r[12].u32(3), 0u);
	EXPECT_FALSE(st.channel_waiting());

	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::EVENT_STAT, 0));
	EXPECT_TRUE(st.channel_waiting(SpuChannelWaitKind::EventStat));
	EXPECT_EQ(st.pc, 0u);
	EXPECT_EQ(st.r[11].u32(3), 0u);

	st.set_event(spevent::SIGNAL_1);
	EXPECT_FALSE(st.channel_waiting());
	EXPECT_TRUE(st.event_count);

	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::EVENT_STAT, 0));
	EXPECT_EQ(st.r[11].u32(3), spevent::SIGNAL_1);
	EXPECT_FALSE(st.channel_waiting());
	EXPECT_FALSE(st.event_count);
	EXPECT_NE(st.event_status & spevent::SIGNAL_1, 0u);
}

TEST(SpuMfc, EventStatUnmaskedEventDoesNotWakeRdch)
{
	SpuState st;
	st.event_mask = 0;

	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::EVENT_STAT, 0));
	ASSERT_TRUE(st.channel_waiting(SpuChannelWaitKind::EventStat));

	st.set_event(spevent::SIGNAL_1);
	EXPECT_TRUE(st.channel_waiting(SpuChannelWaitKind::EventStat));
	EXPECT_FALSE(st.event_count);

	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::SIGNAL_1);
	EXPECT_FALSE(st.channel_waiting());
	EXPECT_TRUE(st.event_count);

	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::EVENT_STAT, 0));
	EXPECT_EQ(st.r[11].u32(3), spevent::SIGNAL_1);
	EXPECT_FALSE(st.event_count);
	EXPECT_NE(st.event_status & spevent::SIGNAL_1, 0u);
}

TEST(SpuMfc, EventAckClearsEvents)
{
	SpuState st;
	st.event_mask = spevent::SIGNAL_1 | spevent::SIGNAL_2;
	st.event_status = spevent::SIGNAL_1 | spevent::SIGNAL_2;
	spu_write_channel(st, spuch::EVENT_ACK, spevent::SIGNAL_2);
	EXPECT_EQ(st.event_status, spevent::SIGNAL_1);
	spu_write_channel(st, spuch::EVENT_ACK, spevent::SIGNAL_1);
	EXPECT_EQ(st.event_status, 0u);
}

TEST(SpuMfc, RdListStallStatReturnsStalledTagBit)
{
	SpuState st;
	st.mfc_list_stalled = true;
	st.mfc_stall_stat_valid = true;
	st.mfc_stall_stat = 1u << 5;
	st.mfc_stall_ea = 0x5000;
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_LIST_STALL), 1u << 5);
	// The read consumes the value-present flag, so a second read reports zero even
	// though the stall is still active.
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_LIST_STALL), 0u);
	EXPECT_TRUE(st.mfc_list_stalled);
}

TEST(SpuMfc, TagUpdateTriggeredOnPutComplete)
{
	SpuState st;
	st.attach_memory(new MemorySpace());
	st.event_status = 0;
	st.mfc_tag_update = cellforge::spu::mfctag::UPDATE_ANY;
	spu_write_channel(st, spuch::MFC_LSA, 0x200);
	spu_write_channel(st, spuch::MFC_EAL, 0x4000);
	spu_write_channel(st, spuch::MFC_SIZE, 16);
	spu_write_channel(st, spuch::MFC_TAGID, 1);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUT);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 1u << 1);
}

TEST(SpuMfc, TagUpdateTriggeredOnGetComplete)
{
	SpuState st;
	st.attach_memory(new MemorySpace());
	st.event_status = 0;
	st.mfc_tag_update = cellforge::spu::mfctag::UPDATE_ANY;
	spu_write_channel(st, spuch::MFC_LSA, 0x100);
	spu_write_channel(st, spuch::MFC_EAL, 0x3000);
	spu_write_channel(st, spuch::MFC_SIZE, 4);
	spu_write_channel(st, spuch::MFC_TAGID, 2);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GET);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 1u << 2);
}

TEST(SpuMfc, AtomicGetLlarSetsEventOnTagUpdate)
{
	SpuState st;
	st.attach_memory(new MemorySpace());
	st.event_status = 0;
	st.mfc_tag_update = cellforge::spu::mfctag::UPDATE_ANY;
	spu_write_channel(st, spuch::MFC_LSA, 0x100);
	spu_write_channel(st, spuch::MFC_EAL, 0x2000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 1u);
}

TEST(SpuMfc, AtomicPutLlcTagUpdate)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.event_status = 0;
	st.mfc_tag_update = cellforge::spu::mfctag::UPDATE_ANY;
	// establish reservation
	spu_write_channel(st, spuch::MFC_LSA, 0x200);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);
	// putllc
	spu_write_channel(st, spuch::MFC_LSA, 0x300);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTLLC);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 1u);
}

TEST(SpuMfc, AtomicPutLlucTagUpdate)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.event_status = 0;
	st.mfc_tag_update = cellforge::spu::mfctag::UPDATE_ANY;
	spu_write_channel(st, spuch::MFC_LSA, 0x300);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTLLUC);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 1u);
}

TEST(SpuMfc, AtomicPutQllucTagUpdate)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.event_status = 0;
	st.mfc_tag_update = cellforge::spu::mfctag::UPDATE_ANY;
	spu_write_channel(st, spuch::MFC_LSA, 0x300);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTQLLUC);
	EXPECT_FALSE(st.mfc_atomic_stat_valid);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 1u);
}


TEST(SpuMfc, AtomicPutLlcFailsWhenReservationLostAtDifferentOffset)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	u8 buf[16]; for(int i=0;i<16;i++) buf[i]=0x11+i;
	write_ram(mem, 0x5000, buf, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x200);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);
	write_be32(mem, 0x5008, 0xdeadbeef);
	spu_write_channel(st, spuch::MFC_LSA, 0x300);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTLLC);
	EXPECT_EQ(st.mfc_atomic_stat, mfcatomic::PUTLLC_FAILURE);
	EXPECT_TRUE(st.event_status & spevent::LLR_LOST);
}

TEST(SpuMfc, AtomicPutLlcFailsWhenReservationLostAtDifferentAddress)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	u8 buf[16]; for(int i=0;i<16;i++) buf[i]=0x11+i;
	write_ram(mem, 0x5000, buf, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x200);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);
	// write to different offset on same reservation line (5000-507F)
	write_be32(mem, 0x5010, 0xdeadbeef);
	spu_write_channel(st, spuch::MFC_LSA, 0x300);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTLLC);
	EXPECT_EQ(st.mfc_atomic_stat, mfcatomic::PUTLLC_FAILURE);
}


TEST(SpuMfc, AtomicPutLlucUnconditionalAfterReservationLost)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	u8 buf[16]; for(int i=0;i<16;i++) buf[i]=0x11+i;
	write_ram(mem, 0x5000, buf, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x200);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);
	write_be32(mem, 0x5004, 0xdeadbeef);
	u8 newd[16]; for(int i=0;i<16;i++) newd[i]=0x55+i;
	st.ls.copy_in(0x300, reinterpret_cast<const u8*>(newd), 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x300);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTLLUC);
	EXPECT_EQ(st.mfc_atomic_stat, mfcatomic::PUTLLUC_SUCCESS);
	u8 got[16]{}; read_ram(mem, 0x5000, got, 16);
	EXPECT_EQ(memcmp(got,newd,16),0);
}

TEST(SpuMfc, ListStallAckResumes)
{
	SpuState st;
	st.attach_memory(new MemorySpace());
	st.mfc_list_stalled = true;
	st.mfc_stall_ea = 0x8000;
	st.mfc_stall_lsa = 0x100;
	st.mfc_stall_bytes_left = 8;
	st.mfc_stall_cmd.cmd = mfccmd::PUT;
	st.mfc_stall_cmd.tag = 3;
	st.mfc_stall_cmd.size = 8;
	st.mfc_stall_cmd.lsa = 0x100;
	st.mfc_stall_cmd.eal = 0x8000;
	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 3);
	EXPECT_FALSE(st.mfc_list_stalled);
}

TEST(SpuMfc, ListStallAckWithWrongTagIgnored)
{
	SpuState st;
	st.mfc_list_stalled = true;
	st.mfc_stall_cmd.tag = 5;
	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 1);
	EXPECT_TRUE(st.mfc_list_stalled);
}

TEST(SpuMfc, PutListWithSingleElementCompletes)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	spu_write_channel(st, spuch::MFC_LSA, 0x100);
	spu_write_channel(st, spuch::MFC_EAH, 0);
	spu_write_channel(st, spuch::MFC_EAL, 0x2000);
	spu_write_channel(st, spuch::MFC_SIZE, 8);
	spu_write_channel(st, spuch::MFC_TAGID, 5);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);
}


TEST(SpuMfc, AtomicPutQllucUnconditionalAfterLost)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	u8 buf[16]; for(int i=0;i<16;i++) buf[i]=0x11+i;
	write_ram(mem, 0x5000, buf, 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x200);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_ATOMIC_STAT), mfcatomic::GETLLAR_SUCCESS);
	write_be32(mem, 0x500c, 0xdeadbeef);
	u8 newd[16]; for(int i=0;i<16;i++) newd[i]=0x66+i;
	st.ls.copy_in(0x300, reinterpret_cast<const u8*>(newd), 16);
	spu_write_channel(st, spuch::MFC_LSA, 0x300);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTQLLUC);
	EXPECT_FALSE(st.mfc_atomic_stat_valid);
	EXPECT_EQ(spu_channel_count(st, spuch::MFC_RD_ATOMIC_STAT), 0u);
	u8 got[16]{}; read_ram(mem, 0x5000, got, 16);
	EXPECT_EQ(memcmp(got,newd,16),0);
}

TEST(SpuMfc, AtomicStatValidReadClearedByPutLlc)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	spu_write_channel(st, spuch::MFC_LSA, 0x200);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);
	EXPECT_TRUE(st.mfc_atomic_stat_valid);
	spu_write_channel(st, spuch::MFC_LSA, 0x300);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTLLC);
	EXPECT_TRUE(st.mfc_atomic_stat_valid);
	(void)spu_read_channel(st, spuch::MFC_RD_ATOMIC_STAT);
	EXPECT_FALSE(st.mfc_atomic_stat_valid);
}

TEST(SpuMfc, MfcRdAtomicStatReturnsValueWhenValid)
{
	SpuState st;
	st.mfc_atomic_stat = mfcatomic::PUTLLC_SUCCESS;
	st.mfc_atomic_stat_valid = true;
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_ATOMIC_STAT), mfcatomic::PUTLLC_SUCCESS);
	EXPECT_FALSE(st.mfc_atomic_stat_valid);
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_ATOMIC_STAT), 0u);
}

TEST(SpuMfc, AtomicStatRdchBlocksUntilAtomicCommandPublishes)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::MFC_RD_ATOMIC_STAT, 0));
	EXPECT_EQ(st.r[12].u32(3), 0u);
	EXPECT_FALSE(st.channel_waiting());

	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_ATOMIC_STAT, 0));
	EXPECT_TRUE(st.channel_waiting(SpuChannelWaitKind::AtomicStat));
	EXPECT_EQ(st.pc, 0u);
	EXPECT_EQ(st.r[11].u32(3), 0u);

	spu_write_channel(st, spuch::MFC_LSA, 0x200);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);
	EXPECT_FALSE(st.channel_waiting());
	EXPECT_TRUE(st.mfc_atomic_stat_valid);
	EXPECT_EQ(st.mfc_atomic_stat, mfcatomic::GETLLAR_SUCCESS);

	run_inst(st, enc3(SpuOpcode::RCHCNT, 12, spuch::MFC_RD_ATOMIC_STAT, 0));
	EXPECT_EQ(st.r[12].u32(3), 1u);
	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_ATOMIC_STAT, 0));
	EXPECT_EQ(st.r[11].u32(3), mfcatomic::GETLLAR_SUCCESS);
	EXPECT_FALSE(st.channel_waiting());
	EXPECT_FALSE(st.mfc_atomic_stat_valid);
}

TEST(SpuMfc, AtomicStatRdchReadsValidZeroWithoutWaiting)
{
	SpuState st;
	st.mfc_atomic_stat = mfcatomic::PUTLLC_SUCCESS;
	st.mfc_atomic_stat_valid = true;

	run_inst(st, enc3(SpuOpcode::RDCH, 11, spuch::MFC_RD_ATOMIC_STAT, 0));
	EXPECT_FALSE(st.channel_waiting());
	EXPECT_EQ(st.r[11].u32(3), 0u);
	EXPECT_FALSE(st.mfc_atomic_stat_valid);
}

TEST(SpuMfc, EventStatMaskedCorrectly)
{
	SpuState st;
	st.event_status = spevent::SIGNAL_1 | spevent::SIGNAL_2;
	st.event_mask = spevent::SIGNAL_1;
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::SIGNAL_1);
	st.event_mask = spevent::SIGNAL_2;
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::SIGNAL_2);
}

TEST(SpuMfc, EventStatCountIsAvailabilityNotAPopcount)
{
	SpuState st;

	// Two masked events are pending at once. The reference reports the *pending*
	// flag (`count_ch_value`: `get_events().count`, SPUThread.cpp:5367), so this is
	// one, not the number of set bits in the masked status.
	st.event_mask = spevent::SIGNAL_1 | spevent::SIGNAL_2;
	st.set_event(spevent::SIGNAL_1);
	st.set_event(spevent::SIGNAL_2);
	EXPECT_EQ(st.event_status & st.event_mask,
	          spevent::SIGNAL_1 | spevent::SIGNAL_2);
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 1u);

	// Draining the two bits through the normal path does not change the answer.
	spu_write_channel(st, spuch::EVENT_ACK, spevent::SIGNAL_1 | spevent::SIGNAL_2);
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 1u); // flag is sticky until read
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), 0u);
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 0u);
}

TEST(SpuMfc, EventStatCountCollectsHiddenLostReservation)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	const u8 orig[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
	write_ram(mem, 0x00008000, orig, sizeof(orig));
	spu_write_channel(st, spuch::EVENT_MASK_W, 0);
	spu_write_channel(st, spuch::MFC_LSA, 0x3000);
	spu_write_channel(st, spuch::MFC_EAL, 0x00008000);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETLLAR);
	ASSERT_TRUE(mem.reservation_valid(st.trace_slot));

	const u8 changed[16] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
	write_ram(mem, 0x00008000, changed, sizeof(changed));

	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 0u);
	EXPECT_FALSE(mem.reservation_valid(st.trace_slot));
	EXPECT_NE(st.event_status & spevent::LLR_LOST, 0u);

	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::LLR_LOST);
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 1u);
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::LLR_LOST);
}

TEST(SpuMfc, EventStatCountCollectsHiddenDecrementerUnderflow)
{
	SpuState st;
	spu_write_channel(st, spuch::EVENT_MASK_W, 0);
	spu_write_channel(st, spuch::DEC_W, 5000);
	st.dec_now = 6000;

	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 0u);
	EXPECT_NE(st.event_status & spevent::DECREMENTER, 0u);
	EXPECT_EQ(st.read_dec() >> 32, 0u);

	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::DECREMENTER);
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 1u);
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::DECREMENTER);
}

TEST(SpuMfc, ReadingEventStatClearsThePendingFlagButKeepsTheLatch)
{
	SpuState st;
	st.event_mask = spevent::SIGNAL_1;
	st.set_event(spevent::SIGNAL_1);

	// Reading SPU_RdEventStat clears the pending count (`get_events(..., reading=true)`,
	// SPUThread.cpp:5294), so `rchcnt` reports zero afterwards even though the bit is
	// still latched and would be returned by another read.
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::SIGNAL_1);
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 0u);
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::SIGNAL_1);

	spu_write_channel(st, spuch::EVENT_ACK, spevent::SIGNAL_1);
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), 0u);
}

TEST(SpuMfc, AnAcknowledgeRebuildsThePendingFlagForRemainingEvents)
{
	SpuState st;
	st.event_mask = spevent::SIGNAL_1 | spevent::SIGNAL_2;
	st.set_event(spevent::SIGNAL_1);
	st.set_event(spevent::SIGNAL_2);

	// Drain the pending flag, then acknowledge only one of the two latched events.
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::SIGNAL_1 | spevent::SIGNAL_2);
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 0u);

	spu_write_channel(st, spuch::EVENT_ACK, spevent::SIGNAL_1);
	// SIGNAL_2 is still latched and masked, so the acknowledge sets the flag again
	// (`SPUThread.cpp:6419-6421`).
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 1u);
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::SIGNAL_2);
}

TEST(SpuMfc, WrEventMaskRedispatchesWhenItUnmasksALatchedEvent)
{
	SpuState st;
	st.event_status = spevent::SIGNAL_1;
	st.event_mask = 0;
	st.event_count = false;
	st.interrupt_enabled = true;
	st.r[3] = VRegBuilder().w3(spevent::SIGNAL_1);
	st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRA, 0, 0x20));
	st.ls.write_word(0x80, 9u);
	st.ls.write_word(0x100, enc3(SpuOpcode::WRCH, 3, spuch::EVENT_MASK_W, 0));
	st.ls.write_word(0x104, 6u);
	st.pc = 0x100;

	const SpuRunResult r = spu_run(st, 16);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 9u);
	EXPECT_EQ(r.steps, 2u);
	EXPECT_EQ(st.pc, 0x84u);
	EXPECT_EQ(st.srr0, 0x104u);
	EXPECT_FALSE(st.interrupt_enabled);
	EXPECT_EQ(st.event_status, spevent::SIGNAL_1);
	EXPECT_EQ(st.event_mask, spevent::SIGNAL_1);
	EXPECT_TRUE(st.event_count);
}

TEST(SpuMfc, WrEventAckRedispatchesWhenAnotherEventRemains)
{
	SpuState st;
	st.event_mask = spevent::SIGNAL_1 | spevent::SIGNAL_2;
	st.set_event(spevent::SIGNAL_1);
	st.set_event(spevent::SIGNAL_2);
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::SIGNAL_1 | spevent::SIGNAL_2);
	st.interrupt_enabled = true;
	st.r[3] = VRegBuilder().w3(spevent::SIGNAL_1);
	st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRA, 0, 0x20));
	st.ls.write_word(0x80, 9u);
	st.ls.write_word(0x100, enc3(SpuOpcode::WRCH, 3, spuch::EVENT_ACK, 0));
	st.ls.write_word(0x104, 6u);
	st.pc = 0x100;

	const SpuRunResult r = spu_run(st, 16);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 9u);
	EXPECT_EQ(r.steps, 2u);
	EXPECT_EQ(st.pc, 0x84u);
	EXPECT_EQ(st.srr0, 0x104u);
	EXPECT_FALSE(st.interrupt_enabled);
	EXPECT_EQ(st.event_status, spevent::SIGNAL_2);
	EXPECT_TRUE(st.event_count);
}

TEST(SpuMfc, WrEventAckDoesNotRedispatchWhenConsumedCountHasNoRemainingEvent)
{
	SpuState st;
	st.event_mask = spevent::SIGNAL_1;
	st.set_event(spevent::SIGNAL_1);
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::SIGNAL_1);
	st.interrupt_enabled = true;
	st.r[3] = VRegBuilder().w3(spevent::SIGNAL_1);
	st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRA, 0, 0x20));
	st.ls.write_word(0x80, 9u);
	st.ls.write_word(0x100, enc3(SpuOpcode::WRCH, 3, spuch::EVENT_ACK, 0));
	st.ls.write_word(0x104, 6u);
	st.pc = 0x100;

	const SpuRunResult r = spu_run(st, 16);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 6u);
	EXPECT_EQ(r.steps, 2u);
	EXPECT_EQ(st.pc, 0x108u);
	EXPECT_EQ(st.srr0, 0u);
	EXPECT_TRUE(st.interrupt_enabled);
	EXPECT_EQ(st.event_status, 0u);
	EXPECT_FALSE(st.event_count);
}

TEST(SpuMfc, WrEventMaskDoesNotRedispatchWhenInterruptsAreDisabled)
{
	SpuState st;
	st.event_status = spevent::DMA_CMD_STALL_NOTIFY;
	st.event_mask = 0;
	st.event_count = false;
	st.interrupt_enabled = false;
	st.r[3] = VRegBuilder().w3(spevent::DMA_CMD_STALL_NOTIFY);
	st.ls.write_word(0x00, enc_ri16(SpuOpcode::BRA, 0, 0x20));
	st.ls.write_word(0x80, 9u);
	st.ls.write_word(0x100, enc3(SpuOpcode::WRCH, 3, spuch::EVENT_MASK_W, spevent::DMA_CMD_STALL_NOTIFY));
	st.ls.write_word(0x104, 6u);
	st.pc = 0x100;

	const SpuRunResult r = spu_run(st, 16);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 6u);
	EXPECT_EQ(r.steps, 2u);
	EXPECT_EQ(st.pc, 0x108u);
	EXPECT_EQ(st.srr0, 0u);
	EXPECT_FALSE(st.interrupt_enabled);
	EXPECT_TRUE(st.event_count);
}

TEST(SpuMfc, MfcCommandCompletionRedispatchesOnTagEvent)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xA0 + i);
	}
	st.ls.copy_in(0x1000, pat, 16);
	stage_interrupt_vector(st, 0x180, 9u);
	stage_signal_put_program(st);
	st.event_mask = spevent::SIGNAL_1;
	st.interrupt_enabled = true;

	const SpuRunResult r = spu_run(st, 16);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 9u);
	EXPECT_EQ(r.steps, 5u);
	EXPECT_EQ(st.pc, 0x184u);
	EXPECT_EQ(st.srr0, 0x110u);
	EXPECT_FALSE(st.interrupt_enabled);
	EXPECT_NE(st.event_status & spevent::SIGNAL_1, 0u);
	EXPECT_TRUE(st.event_count);
	EXPECT_TRUE(st.sig_notify_1_ready);
	EXPECT_EQ(st.sig_notify_1, 0xA0A1A2A3u);
}

TEST(SpuMfc, MfcCommandListStallRedispatches)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 data[16];
	for (u32 i = 0; i < 16; i++)
	{
		data[i] = static_cast<u8>(0x40 + i);
	}
	write_ram(mem, 0x00300000, data, 16);
	stage_list_element(mem, 0x00200000, 0x80, 16, 0x00300000);
	stage_interrupt_vector(st, 0x180, 9u);
	st.event_mask = spevent::DMA_CMD_STALL_NOTIFY;

	st.r[3] = VRegBuilder().w3(0x1000);
	st.r[4] = VRegBuilder().w3(0x00200000);
	st.r[5] = VRegBuilder().w3(16);
	st.r[6] = VRegBuilder().w3(4);
	st.r[7] = VRegBuilder().w3(mfccmd::GETL);
	st.ls.write_word(0x100, enc3(SpuOpcode::WRCH, 3, spuch::MFC_LSA, 0));
	st.ls.write_word(0x104, enc3(SpuOpcode::WRCH, 4, spuch::MFC_EAL, 0));
	st.ls.write_word(0x108, enc3(SpuOpcode::WRCH, 5, spuch::MFC_SIZE, 0));
	st.ls.write_word(0x10c, enc3(SpuOpcode::WRCH, 6, spuch::MFC_TAGID, 0));
	st.ls.write_word(0x110, enc3(SpuOpcode::WRCH, 7, spuch::MFC_CMD, 0));
	st.ls.write_word(0x114, 6u);
	st.pc = 0x100;
	st.interrupt_enabled = true;

	const SpuRunResult r = spu_run(st, 16);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 9u);
	EXPECT_EQ(r.steps, 6u);
	EXPECT_EQ(st.pc, 0x184u);
	EXPECT_EQ(st.srr0, 0x114u);
	EXPECT_FALSE(st.interrupt_enabled);
	EXPECT_NE(st.event_status & spevent::DMA_CMD_STALL_NOTIFY, 0u);
	EXPECT_TRUE(st.event_count);
	EXPECT_TRUE(st.mfc_list_stalled);
	EXPECT_EQ(st.mfc_stall_ea, 0x00200008u);
	EXPECT_EQ(st.mfc_stall_lsa, 0x1010u);
	EXPECT_EQ(st.mfc_stall_bytes_left, 8u);
	EXPECT_EQ(st.mfc_tag_completed & (1u << 4), 0u);
}

TEST(SpuMfc, MfcCommandDoesNotRedispatchWhenInterruptsAreDisabled)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	stage_interrupt_vector(st, 0x180, 9u);
	stage_signal_put_program(st);
	st.event_mask = spevent::SIGNAL_1;
	st.interrupt_enabled = false;

	const SpuRunResult r = spu_run(st, 16);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 6u);
	EXPECT_EQ(r.steps, 5u);
	EXPECT_EQ(st.pc, 0x114u);
	EXPECT_EQ(st.srr0, 0u);
	EXPECT_FALSE(st.interrupt_enabled);
	EXPECT_NE(st.event_status & spevent::SIGNAL_1, 0u);
	EXPECT_TRUE(st.event_count);
}

TEST(SpuMfc, MfcCommandDoesNotRedispatchWhenEventIsMaskedOff)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	stage_interrupt_vector(st, 0x180, 9u);
	stage_signal_put_program(st);
	st.event_mask = 0;
	st.interrupt_enabled = true;

	const SpuRunResult r = spu_run(st, 16);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 6u);
	EXPECT_EQ(r.steps, 5u);
	EXPECT_EQ(st.pc, 0x114u);
	EXPECT_EQ(st.srr0, 0u);
	EXPECT_TRUE(st.interrupt_enabled);
	EXPECT_NE(st.event_status & spevent::SIGNAL_1, 0u);
	EXPECT_FALSE(st.event_count);
}

TEST(SpuMfc, FaultedMfcCommandDoesNotRedispatch)
{
	SpuState st;
	stage_interrupt_vector(st, 0x180, 9u);
	stage_tag_put_program(st);
	st.event_mask = spevent::DMA_CMD_STALL_NOTIFY;
	st.set_event(spevent::DMA_CMD_STALL_NOTIFY);
	st.interrupt_enabled = true;

	const SpuRunResult r = spu_run(st, 16);
	EXPECT_TRUE(r.halted);
	EXPECT_TRUE(r.illegal);
	EXPECT_TRUE(st.memory_fault);
	EXPECT_EQ(r.signal, 0u);
	EXPECT_EQ(r.steps, 6u);
	EXPECT_EQ(st.pc, 0x118u);
	EXPECT_EQ(st.illegal_pc, 0x114u);
	EXPECT_EQ(st.srr0, 0u);
	EXPECT_TRUE(st.interrupt_enabled);
	EXPECT_TRUE(st.event_count);
}

TEST(SpuMfc, ListStallAckRedispatchesWhenCompletionRaisesTagEvent)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 data[16];
	for (u32 i = 0; i < 16; i++)
	{
		data[i] = static_cast<u8>(0x50 + i);
	}
	write_ram(mem, 0x00300000, data, 16);
	write_ram(mem, 0x00300010, data, 16);
	stage_list_element(mem, 0x00200000, 0x80, 16, 0x00300000);
	stage_list_element(mem, 0x00200008, 0, 16, 0x00300010);
	stage_interrupt_vector(st, 0x180, 9u);
	stage_list_ack_program(st, 16, 4);
	st.event_mask = spevent::DMA_CMD_STALL_NOTIFY;
	st.interrupt_enabled = false;

	const SpuRunResult first = spu_run(st, 6);
	EXPECT_TRUE(st.mfc_list_stalled);
	EXPECT_EQ(first.steps, 6u);
	st.interrupt_enabled = true;

	const SpuRunResult r = spu_run(st, 16);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 9u);
	EXPECT_EQ(first.steps + r.steps, 8u);
	EXPECT_EQ(st.pc, 0x184u);
	EXPECT_EQ(st.srr0, 0x11cu);
	EXPECT_FALSE(st.interrupt_enabled);
	EXPECT_NE(st.event_status & spevent::DMA_CMD_STALL_NOTIFY, 0u);
	EXPECT_TRUE(st.event_count);
	EXPECT_FALSE(st.mfc_list_stalled);
	EXPECT_EQ(st.mfc_tag_stat, 1u << 4);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
}

TEST(SpuMfc, ListStallAckDoesNotRedispatchWhenListStallsAgain)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 data[16];
	for (u32 i = 0; i < 16; i++)
	{
		data[i] = static_cast<u8>(0x60 + i);
	}
	write_ram(mem, 0x00300000, data, 16);
	write_ram(mem, 0x00300010, data, 16);
	stage_list_element(mem, 0x00200000, 0x80, 16, 0x00300000);
	stage_list_element(mem, 0x00200008, 0x80, 16, 0x00300010);
	stage_list_element(mem, 0x00200010, 0, 16, 0x00300020);
	stage_interrupt_vector(st, 0x180, 9u);
	stage_list_ack_program(st, 24, 4);
	st.event_mask = 0;
	st.interrupt_enabled = true;

	const SpuRunResult r = spu_run(st, 16);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 6u);
	EXPECT_EQ(r.steps, 8u);
	EXPECT_EQ(st.pc, 0x120u);
	EXPECT_EQ(st.srr0, 0u);
	EXPECT_TRUE(st.interrupt_enabled);
	EXPECT_NE(st.event_status & spevent::DMA_CMD_STALL_NOTIFY, 0u);
	EXPECT_FALSE(st.event_count);
	EXPECT_TRUE(st.mfc_list_stalled);
	EXPECT_EQ(st.mfc_stall_ea, 0x00200010u);
	EXPECT_EQ(st.mfc_tag_completed & (1u << 4), 0u);
}

TEST(SpuMfc, PutListStallResumeMultipleElements)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 list[24] = { 0 };
	// Element 0: no stall
	list[2] = 0x00; list[3] = 0x08;
	list[4] = 0x00; list[5] = 0x00; list[6] = 0x40; list[7] = 0x00;
	// Element 1: stall
	list[8] = 0x80; list[9] = 0x00; list[10] = 0x00; list[11] = 0x08;
	list[12] = 0x00; list[13] = 0x00; list[14] = 0x40; list[15] = 0x10;
	// Element 2: no stall (final)
	list[16] = 0x00; list[17] = 0x00; list[18] = 0x00; list[19] = 0x08;
	list[20] = 0x00; list[21] = 0x00; list[22] = 0x40; list[23] = 0x20;
	write_ram(mem, 0x5000, list, 24);
	std::fill_n(st.ls.data.data(), 0x40000, 0xAA);

	st.event_mask = spevent::IMPLEMENTED;
	spu_write_channel(st, spuch::MFC_LSA, 0x100);
	spu_write_channel(st, spuch::MFC_EAH, 0);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 24);
	spu_write_channel(st, spuch::MFC_TAGID, 4);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);

	EXPECT_TRUE(st.mfc_list_stalled);
	EXPECT_EQ(st.mfc_stall_ea, 0x5010);
	EXPECT_NE(st.event_status & spevent::DMA_CMD_STALL_NOTIFY, 0u);

	st.event_status = 0;
	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 4);
	EXPECT_FALSE(st.mfc_list_stalled);
}


TEST(SpuMfc, GetListStallResume2)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 data0[8] = {1,2,3,4,5,6,7,8};
	u8 data1[8] = {9,10,11,12,13,14,15,16};
	write_ram(mem, 0x4000, data0, 8);
	write_ram(mem, 0x4010, data1, 8);
	write_ram(mem, 0x4020, data0, 8);

	u8 list[24] = {0};
	list[2] = 0x00; list[3] = 0x08;
	list[4] = 0x00; list[5] = 0x00; list[6] = 0x40; list[7] = 0x00;
	list[8] = 0x80; list[9] = 0x00; list[10] = 0x00; list[11] = 0x08;
	list[12] = 0x00; list[13] = 0x00; list[14] = 0x40; list[15] = 0x10;
	list[16] = 0x00; list[17] = 0x00; list[18] = 0x00; list[19] = 0x08;
	list[20] = 0x00; list[21] = 0x00; list[22] = 0x40; list[23] = 0x20;
	write_ram(mem, 0x5000, list, 24);

	st.event_mask = spevent::IMPLEMENTED;
	spu_write_channel(st, spuch::MFC_LSA, 0x100);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 24);
	spu_write_channel(st, spuch::MFC_TAGID, 2);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::GETL);

	EXPECT_TRUE(st.mfc_list_stalled);
	u8 ls0[8]; st.ls.copy_out(0x100, ls0, 8);
	EXPECT_EQ(memcmp(ls0, data0, 8), 0);

	st.event_status = 0;
	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 2);
	EXPECT_FALSE(st.mfc_list_stalled);
	u8 ls1[8]; st.ls.copy_out(0x110, ls1, 8);
	EXPECT_EQ(memcmp(ls1, data1, 8), 0);
}

// A stall on the final element is dropped: the list is exhausted, so there is
// no following element to pause before.
TEST(SpuMfc, ListStallOnFinalElementIsIgnored)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 list[8] = {0};
	list[0] = 0x80; list[1] = 0x00; list[2] = 0x00; list[3] = 0x08;
	list[4] = 0x00; list[5] = 0x00; list[6] = 0x40; list[7] = 0x00;
	write_ram(mem, 0x5000, list, 8);

	st.event_mask = spevent::IMPLEMENTED;
	spu_write_channel(st, spuch::MFC_LSA, 0x100);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 8);
	spu_write_channel(st, spuch::MFC_TAGID, 1);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);

	EXPECT_FALSE(st.mfc_list_stalled);
}

// A stalled list has not completed, so its tag is not folded into the
// completion set until the stall is acknowledged.
TEST(SpuMfc, StalledListDoesNotCompleteTag)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	u8 list[24] = {0};
	list[2] = 0x00; list[3] = 0x08; list[4] = 0x00; list[5] = 0x00; list[6] = 0x40; list[7] = 0x00;
	list[8] = 0x80; list[9] = 0x00; list[10] = 0x00; list[11] = 0x08; list[12] = 0x00; list[13] = 0x00; list[14] = 0x40; list[15] = 0x10;
	list[16] = 0x00; list[17] = 0x00; list[18] = 0x00; list[19] = 0x08; list[20] = 0x00; list[21] = 0x00; list[22] = 0x40; list[23] = 0x20;
	write_ram(mem, 0x5000, list, 24);

	st.event_mask = spevent::IMPLEMENTED;
	spu_write_channel(st, spuch::MFC_LSA, 0x100);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 24);
	spu_write_channel(st, spuch::MFC_TAGID, 3);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);

	EXPECT_TRUE(st.mfc_list_stalled);
	EXPECT_EQ(st.mfc_tag_completed & (1u << 3), 0u);

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 3);
	EXPECT_FALSE(st.mfc_list_stalled);
	EXPECT_NE(st.mfc_tag_completed & (1u << 3), 0u);
}

// UPDATE_ALL with an incomplete mask must not fire; it arms the mode instead.
TEST(SpuMfc, TagUpdateAllIncompleteArmsWithoutFiring)
{
	SpuState st;
	st.event_mask = spevent::IMPLEMENTED;
	st.mfc_tag_completed = 0x1;
	st.mfc_tag_mask = 0x3;
	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, cellforge::spu::mfctag::UPDATE_ALL);
	EXPECT_EQ(st.event_status, 0u);
	EXPECT_EQ(st.mfc_tag_update, cellforge::spu::mfctag::UPDATE_ALL);
	EXPECT_EQ(st.mfc_tag_completed, 0x1u);
}

// A mode written while nothing has completed is remembered rather than acted on.
TEST(SpuMfc, TagUpdateWithNothingCompletedArmsMode)
{
	SpuState st;
	st.event_mask = spevent::IMPLEMENTED;
	st.mfc_tag_completed = 0;
	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);
	EXPECT_EQ(st.event_status, 0u);
	EXPECT_EQ(st.mfc_tag_update, mfctag::UPDATE_ANY);
}

TEST(SpuMfc, InvalidTagUpdateLeavesArmedModeIntact)
{
	SpuState st;
	st.event_mask = spevent::IMPLEMENTED;
	st.mfc_tag_update = mfctag::UPDATE_ANY;
	st.mfc_tag_completed = 0x8u;
	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, 3u);
	EXPECT_EQ(st.mfc_tag_update, mfctag::UPDATE_ANY);
	EXPECT_EQ(st.mfc_tag_completed, 0x8u);
	EXPECT_FALSE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.event_status, 0u);
}

TEST(SpuMfc, InvalidTagUpdateWithNothingCompletedDoesNotArm)
{
	SpuState st;
	st.event_mask = spevent::IMPLEMENTED;
	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, 3u);
	EXPECT_EQ(st.mfc_tag_update, mfctag::UPDATE_IMMEDIATE);
	EXPECT_EQ(st.event_status, 0u);
}

TEST(SpuMfc, TagStatReadPreservesCompletedForUpdateAny)
{
	SpuState st;
	st.mfc_tag_update = mfctag::UPDATE_ANY;
	st.mfc_tag_completed = 0x1u;
	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_TAG_STAT), 0x1u);
	EXPECT_EQ(st.mfc_tag_completed, 0x1u);

	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 0x1u);
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_TAG_STAT), 0x1u);
	EXPECT_EQ(st.mfc_tag_completed, 0x1u);
}

TEST(SpuMfc, TagStatReadPreservesCompletedForUpdateAll)
{
	SpuState st;
	st.mfc_tag_update = mfctag::UPDATE_ALL;
	st.mfc_tag_completed = 0x3u;
	st.mfc_tag_mask = 0x3u;
	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ALL);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_TAG_STAT), 0x3u);
	EXPECT_EQ(st.mfc_tag_completed, 0x3u);

	spu_write_channel(st, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ALL);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 0x3u);
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_TAG_STAT), 0x3u);
	EXPECT_EQ(st.mfc_tag_update, mfctag::UPDATE_IMMEDIATE);
	EXPECT_EQ(st.mfc_tag_completed, 0x3u);
}

TEST(SpuMfc, TagMaskWriteAfterTagStatReadRepublishesCompleted)
{
	SpuState st;
	st.mfc_tag_update = mfctag::UPDATE_ANY;
	st.mfc_tag_completed = 0x8u;
	st.mfc_tag_mask = 0x10u;
	spu_write_channel(st, spuch::MFC_WR_TAG_MASK, 0x10u);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_TAG_STAT), 0x8u);
	EXPECT_EQ(st.mfc_tag_completed, 0x8u);

	st.mfc_tag_update = mfctag::UPDATE_ANY;
	spu_write_channel(st, spuch::MFC_WR_TAG_MASK, 0x10u);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 0x8u);
	EXPECT_EQ(st.mfc_tag_completed, 0x8u);
	EXPECT_EQ(st.mfc_tag_update, mfctag::UPDATE_IMMEDIATE);
}

TEST(SpuMfc, TagMaskWriteFiresArmedUpdateAny)
{
	SpuState st;
	st.event_mask = spevent::IMPLEMENTED;
	st.mfc_tag_update = mfctag::UPDATE_ANY;
	st.mfc_tag_completed = 0x8u;
	spu_write_channel(st, spuch::MFC_WR_TAG_MASK, 0x10u);
	EXPECT_EQ(st.mfc_tag_mask, 0x10u);
	EXPECT_TRUE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_stat, 0x8u);
	EXPECT_EQ(st.mfc_tag_completed, 0x8u);
	EXPECT_EQ(st.mfc_tag_update, mfctag::UPDATE_IMMEDIATE);
	EXPECT_EQ(st.event_status, 0u);
}

TEST(SpuMfc, TagMaskWriteKeepsArmedAllOnMaskMismatch)
{
	SpuState st;
	st.event_mask = spevent::IMPLEMENTED;
	st.mfc_tag_update = mfctag::UPDATE_ALL;
	st.mfc_tag_completed = 0x3u;
	spu_write_channel(st, spuch::MFC_WR_TAG_MASK, 0x1u);
	EXPECT_EQ(st.mfc_tag_mask, 0x1u);
	EXPECT_FALSE(st.mfc_tag_stat_valid);
	EXPECT_EQ(st.mfc_tag_completed, 0x3u);
	EXPECT_EQ(st.mfc_tag_update, mfctag::UPDATE_ALL);
	EXPECT_EQ(st.event_status, 0u);
}


// A failing PUTLLC still reports a command completion for tag purposes.
TEST(SpuMfc, FailedPutLlcCompletesTag)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	st.mfc_tag_completed = 0;
	spu_write_channel(st, spuch::MFC_LSA, 0x100);
	spu_write_channel(st, spuch::MFC_EAL, 0x4000);
	spu_write_channel(st, spuch::MFC_TAGID, 4);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTLLC);
	EXPECT_EQ(st.mfc_atomic_stat, mfcatomic::PUTLLC_FAILURE);
	EXPECT_NE(st.mfc_tag_completed & (1u << 4), 0u);
}

// Two consecutive stall elements pause the list twice: the first ack resumes
// into the second stall, and only the second ack finishes the command.
TEST(SpuMfc, ListStallsTwiceInARow)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);

	// Element 0 stalls, element 1 stalls, element 2 is final.
	u8 list[24] = {0};
	list[0] = 0x80; list[1] = 0x00; list[2] = 0x00; list[3] = 0x08;
	list[4] = 0x00; list[5] = 0x00; list[6] = 0x40; list[7] = 0x00;
	list[8] = 0x80; list[9] = 0x00; list[10] = 0x00; list[11] = 0x08;
	list[12] = 0x00; list[13] = 0x00; list[14] = 0x40; list[15] = 0x10;
	list[16] = 0x00; list[17] = 0x00; list[18] = 0x00; list[19] = 0x08;
	list[20] = 0x00; list[21] = 0x00; list[22] = 0x40; list[23] = 0x20;
	write_ram(mem, 0x5000, list, 24);

	st.event_mask = spevent::IMPLEMENTED;
	spu_write_channel(st, spuch::MFC_LSA, 0x100);
	spu_write_channel(st, spuch::MFC_EAL, 0x5000);
	spu_write_channel(st, spuch::MFC_SIZE, 24);
	spu_write_channel(st, spuch::MFC_TAGID, 5);
	spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);

	EXPECT_TRUE(st.mfc_list_stalled);
	EXPECT_EQ(st.mfc_stall_ea, 0x5008);

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 5);
	EXPECT_TRUE(st.mfc_list_stalled);
	EXPECT_EQ(st.mfc_stall_ea, 0x5010);
	EXPECT_EQ(st.mfc_tag_completed & (1u << 5), 0u);

	spu_write_channel(st, spuch::MFC_WR_LIST_STALL_ACK, 5);
	EXPECT_FALSE(st.mfc_list_stalled);
	EXPECT_NE(st.mfc_tag_completed & (1u << 5), 0u);
}

TEST(SpuMfc, UnsupportedEventMaskIsStoredRawAndRejectedOnCollection)
{
	const u32 raw = spevent::SIGNAL_1 | (1u << 31);
	for (u32 path = 0; path < 3; ++path)
	{
		SpuState st;
		spu_write_channel(st, spuch::EVENT_MASK_W, raw);
		EXPECT_EQ(spu_read_channel(st, spuch::EVENT_MASK_R), raw);
		EXPECT_FALSE(st.illegal);
		EXPECT_FALSE(st.halted);

		if (path == 0)
		{
			(void)spu_read_channel(st, spuch::EVENT_STAT);
		}
		else if (path == 1)
		{
			(void)spu_channel_count(st, spuch::EVENT_STAT);
		}
		else
		{
			spu_write_channel(st, spuch::EVENT_ACK, spevent::SIGNAL_1);
		}

		EXPECT_TRUE(st.illegal);
		EXPECT_TRUE(st.halted);
	}
}

TEST(SpuMfc, EbitEnableRejectsBusyCheckMasks)
{
	constexpr u32 kEnableInterrupts = 1u << 18;
	SpuState st;
	st.event_mask = spevent::LLR_LOST | spevent::SIGNAL_1;
	st.ls.write_word(0x100, enc3(SpuOpcode::IRET, 0, 0, 0) | kEnableInterrupts);
	st.pc = 0x100;
	st.srr0 = 0x200;

	const SpuRunResult r = spu_run(st, 4);
	EXPECT_TRUE(r.illegal);
	EXPECT_TRUE(st.halted);
	EXPECT_FALSE(st.interrupt_enabled);
	EXPECT_EQ(st.illegal_pc, 0x200u);
}

TEST(SpuMfc, EbitEnableAllowsStallNotifyMask)
{
	constexpr u32 kEnableInterrupts = 1u << 18;
	SpuState st;
	st.event_mask = spevent::DMA_CMD_STALL_NOTIFY;
	st.ls.write_word(0x100, enc3(SpuOpcode::IRET, 0, 0, 0) | kEnableInterrupts);
	st.ls.write_word(0x200, 6u);
	st.pc = 0x100;
	st.srr0 = 0x200;

	const SpuRunResult r = spu_run(st, 4);
	EXPECT_FALSE(r.illegal);
	EXPECT_TRUE(st.halted);
	EXPECT_EQ(r.signal, 6u);
	EXPECT_TRUE(st.interrupt_enabled);
	EXPECT_EQ(st.pc, 0x204u);
}

TEST(SpuMfc, ClearRestoresReferenceEventResetState)
{
	SpuState st;
	st.event_status = spevent::SIGNAL_1 | spevent::DECREMENTER;
	st.event_mask = spevent::SIGNAL_1;
	st.event_count = true;
	st.int_mask[0] = 0x11;
	st.int_mask[1] = int2::kMailbox;
	st.int_stat[0] = 0x22;
	st.int_stat[1] = int2::kMailbox;
	st.dec_frozen = true;
	st.dec_value = 123;
	st.dec_now = 500;
	st.dec_step_ns = 7;

	st.clear();

	EXPECT_EQ(st.event_mask, 0u);
	EXPECT_EQ(st.event_status, 0u);
	EXPECT_FALSE(st.event_count);
	EXPECT_EQ(st.int_mask[0], 0u);
	EXPECT_EQ(st.int_mask[1], 0u);
	EXPECT_EQ(st.int_stat[0], 0u);
	EXPECT_EQ(st.int_stat[1], 0u);
	EXPECT_FALSE(st.dec_frozen);
	EXPECT_EQ(st.dec_value, 0u);
	EXPECT_EQ(st.dec_start_time, 0u);
	EXPECT_EQ(st.dec_now, 0u);
	EXPECT_EQ(st.dec_step_ns, 0u);
	EXPECT_FALSE(st.dec_timebase_published);
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), 0u);
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 0u);
	EXPECT_FALSE(st.illegal);
	EXPECT_FALSE(st.halted);
}

TEST(SpuMfc, StallNotifyEventRearmsOnlyAfterStallStatIsRead)
{
	SpuState st;
	MemorySpace mem;
	st.attach_memory(&mem);
	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::DMA_CMD_STALL_NOTIFY);

	auto issue_stalled_list = [&](u32 list_ea, u32 tag) {
		const u32 target = 0x00100000u + tag * 0x100u;
		stage_list_element(mem, list_ea, 0x80, 16, target);
		stage_list_element(mem, list_ea + 8, 0, 16, target + 0x10u);
		spu_write_channel(st, spuch::MFC_LSA, 0x3000);
		spu_write_channel(st, spuch::MFC_EAL, list_ea);
		spu_write_channel(st, spuch::MFC_SIZE, 16);
		spu_write_channel(st, spuch::MFC_TAGID, tag);
		spu_write_channel(st, spuch::MFC_CMD, mfccmd::PUTL);
	};

	issue_stalled_list(0x5000, 2);
	ASSERT_TRUE(st.mfc_list_stalled);
	ASSERT_NE(st.event_status & spevent::DMA_CMD_STALL_NOTIFY, 0u);
	ASSERT_TRUE(st.event_count);

	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::DMA_CMD_STALL_NOTIFY);
	EXPECT_FALSE(st.event_count);
	EXPECT_EQ(st.event_status & spevent::DMA_CMD_STALL_NOTIFY, spevent::DMA_CMD_STALL_NOTIFY);

	issue_stalled_list(0x5100, 3);
	EXPECT_EQ(st.mfc_stall_stat, (1u << 2) | (1u << 3));
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 0u);
	EXPECT_FALSE(st.event_count);

	EXPECT_EQ(spu_read_channel(st, spuch::MFC_RD_LIST_STALL), (1u << 2) | (1u << 3));
	EXPECT_FALSE(st.mfc_stall_stat_valid);

	issue_stalled_list(0x5200, 4);
	EXPECT_EQ(st.mfc_stall_stat, 1u << 4);
	EXPECT_TRUE(st.event_count);
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 1u);
}

TEST(SpuMfc, ResetStampsDecrementerAtCurrentTimebase)
{
	SpuState st;
	st.reset_dec(1000);
	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::DECREMENTER);

	EXPECT_EQ(st.dec_start_time, 1000u);
	EXPECT_EQ(st.dec_now, 1000u);
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 0u);
	EXPECT_EQ(spu_read_channel(st, spuch::DEC_R), 0u);

	spu_write_channel(st, spuch::DEC_W, 100);
	st.publish_timebase(1050);
	EXPECT_EQ(st.dec_now, 1050u);
	EXPECT_EQ(spu_read_channel(st, spuch::DEC_R), 50u);
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 0u);
}

TEST(SpuMfc, PublishTimebaseStampsFirstObservationWithoutReset)
{
	SpuState st;
	st.publish_timebase(700);

	EXPECT_TRUE(st.dec_timebase_published);
	EXPECT_EQ(st.dec_start_time, 700u);
	EXPECT_EQ(st.dec_now, 700u);

	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::DECREMENTER);
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 0u);
}

TEST(SpuMfc, ResetCanSeedDecrementerFromTimebase)
{
	SpuState st;
	constexpr u64 now = 0x12345678ull;
	constexpr u32 seeded = ~static_cast<u32>(now);

	st.reset_dec(now, true);

	EXPECT_EQ(st.dec_value, seeded);
	EXPECT_EQ(spu_read_channel(st, spuch::DEC_R), seeded);

	st.publish_timebase(now + 1);
	EXPECT_EQ(spu_read_channel(st, spuch::DEC_R), seeded - 1u);
}

TEST(SpuMfc, DecRReadsWrappedCountWithoutLatchingTm)
{
	SpuState st;
	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::DECREMENTER);
	spu_write_channel(st, spuch::DEC_W, 5000);
	st.dec_now = 6000;

	constexpr u32 wrapped = 0xffff'fc18u;
	EXPECT_EQ(spu_read_channel(st, spuch::DEC_R), wrapped);
	EXPECT_EQ(st.event_status & spevent::DECREMENTER, 0u);
	EXPECT_FALSE(st.event_count);

	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 1u);
	EXPECT_EQ(st.event_status & spevent::DECREMENTER, spevent::DECREMENTER);
	EXPECT_EQ(spu_read_channel(st, spuch::DEC_R), wrapped);
	EXPECT_EQ(st.read_dec() >> 32, 0u);
}

TEST(SpuMfc, MultipleDecrementerOverflowsReArmByWholePeriods)
{
	SpuState st;
	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::DECREMENTER);
	spu_write_channel(st, spuch::DEC_W, 10);

	const u64 period = 1ull << 32;
	st.dec_now = 10 + 3 * period - 7;

	const u64 raw = st.read_dec();
	EXPECT_EQ(raw >> 32, 0xffff'fffdu);
	EXPECT_EQ(static_cast<u32>(raw), 7u);

	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 1u);
	EXPECT_EQ(st.read_dec() >> 32, 0u);
	EXPECT_EQ(static_cast<u32>(st.read_dec()), 7u);
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 1u);
	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::DECREMENTER);
	EXPECT_EQ(spu_channel_count(st, spuch::EVENT_STAT), 0u);
}

TEST(SpuMfc, TmFreezeUsesPostCollectionCountAndWrDecUnfreezes)
{
	SpuState st;
	spu_write_channel(st, spuch::EVENT_MASK_W, spevent::DECREMENTER);
	spu_write_channel(st, spuch::DEC_W, 5000);
	st.dec_now = 6000;

	EXPECT_EQ(spu_read_channel(st, spuch::EVENT_STAT), spevent::DECREMENTER);

	spu_write_channel(st, spuch::EVENT_MASK_W, 0);
	spu_write_channel(st, spuch::EVENT_ACK, spevent::DECREMENTER);

	ASSERT_TRUE(st.dec_frozen);
	EXPECT_EQ(st.dec_value, 0xffff'fc18u);
	EXPECT_EQ(st.event_status & spevent::DECREMENTER, 0u);
	EXPECT_FALSE(st.event_count);

	st.dec_now = 100000;
	EXPECT_EQ(spu_read_channel(st, spuch::DEC_R), 0xffff'fc18u);

	spu_write_channel(st, spuch::DEC_W, 100);
	EXPECT_FALSE(st.dec_frozen);
	EXPECT_EQ(st.event_status & spevent::DECREMENTER, 0u);
	EXPECT_EQ(spu_read_channel(st, spuch::DEC_R), 100u);
}

TEST(SpuMfc, DeferredMfcProgressRedispatchesInterrupt)
{
	SpuState st;
	MemorySpace mem;
	stage_deferred_stall_state(st, mem);

	const SpuRunResult r = spu_run(st, 16);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.signal, 9u);
	EXPECT_EQ(st.pc, 0x184u);
	EXPECT_EQ(st.srr0, 0x100u);
	EXPECT_FALSE(st.interrupt_enabled);
	EXPECT_NE(st.event_status & spevent::DMA_CMD_STALL_NOTIFY, 0u);
	EXPECT_TRUE(st.event_count);
	EXPECT_TRUE(st.mfc_list_stalled);
}

TEST(SpuMfc, DeferredMfcProgressInterruptMatchesJit)
{
	SpuState interp;
	MemorySpace interp_mem;
	stage_deferred_stall_state(interp, interp_mem);
	SpuState jit;
	MemorySpace jit_mem;
	stage_deferred_stall_state(jit, jit_mem);

	const SpuRunResult ri = spu_run(interp, 16);
	const SpuRunResult rj = spu_run_jit(jit, 16);
	EXPECT_EQ(ri.halted, rj.halted);
	EXPECT_EQ(ri.signal, rj.signal);
	EXPECT_EQ(ri.steps, rj.steps);
	EXPECT_EQ(interp.pc, jit.pc);
	EXPECT_EQ(interp.srr0, jit.srr0);
	EXPECT_EQ(interp.interrupt_enabled, jit.interrupt_enabled);
	EXPECT_EQ(interp.event_status, jit.event_status);
	EXPECT_EQ(interp.event_count, jit.event_count);
	EXPECT_EQ(interp.event_mask, jit.event_mask);
	EXPECT_EQ(interp.mfc_list_stalled, jit.mfc_list_stalled);
	EXPECT_EQ(interp.mfc_stall_ea, jit.mfc_stall_ea);
	EXPECT_EQ(interp.mfc_stall_lsa, jit.mfc_stall_lsa);
	EXPECT_EQ(interp.mfc_stall_bytes_left, jit.mfc_stall_bytes_left);
}
