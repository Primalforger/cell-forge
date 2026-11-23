#include <gtest/gtest.h>

#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

#include "../../src/debug/trace.h"
#include "../../src/emulator/emulator.h"
#include "../../src/kernel/kernel.h"
#include "../../src/memory/memory_space.h"
#include "../../src/ppu/interpreter.h"
#include "../../src/ppu/state.h"
#include "../../src/spu/interpreter.h"
#include "../../src/spu/mfc.h"
#include "../../src/spu/mmio.h"
#include "../../src/spu/state.h"
#include "../spu/test_helpers.h"

namespace {

using cellforge::debug::Stream;
using cellforge::debug::TraceConfig;
using cellforge::debug::TraceField;
using cellforge::debug::TraceFilter;
using cellforge::debug::TraceRecorder;

std::uint32_t li(std::uint32_t rt, std::int16_t imm)
{
	return (14u << 26) | (rt << 21) | (static_cast<std::uint32_t>(imm) & 0xffffu);
}

std::uint32_t sc_inst()
{
	return 17u << 26;
}

void put32(std::uint8_t* p, std::uint32_t v)
{
	p[0] = static_cast<std::uint8_t>(v >> 24);
	p[1] = static_cast<std::uint8_t>(v >> 16);
	p[2] = static_cast<std::uint8_t>(v >> 8);
	p[3] = static_cast<std::uint8_t>(v);
}

void program(cellforge::memory::MemorySpace& mem, std::uint32_t ea,
             std::initializer_list<std::uint32_t> words)
{
	std::uint32_t at = ea;
	for (std::uint32_t word : words)
	{
		put32(mem.raw() + at, word);
		at += 4;
	}
}

bool contains(const std::string& text, const std::string& needle)
{
	return text.find(needle) != std::string::npos;
}

TraceFilter numeric_filter(TraceField field, std::uint32_t min, std::uint32_t max)
{
	TraceFilter filter;
	filter.field = field;
	filter.has_min = true;
	filter.has_max = true;
	filter.min = min;
	filter.max = max;
	return filter;
}

TraceFilter detail_filter(const std::string& text)
{
	TraceFilter filter;
	filter.field = TraceField::Detail;
	filter.text = text;
	return filter;
}

std::vector<std::uint8_t> read_sample(const std::string& path)
{
	std::ifstream file(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

}

TEST(DebugTrace, BufferIsBoundedAndCountsDrops)
{
	TraceConfig config;
	config.dma = true;
	config.entries = 2;
	TraceRecorder trace(config);

	trace.record(Stream::Dma, 1, 0x100, 0x200, 16, "first");
	trace.record(Stream::Dma, 1, 0x104, 0x204, 16, "second");
	trace.record(Stream::Dma, 1, 0x108, 0x208, 16, "third");

	const auto& entries = trace.buffer(Stream::Dma).entries();
	ASSERT_EQ(entries.size(), 2u);
	EXPECT_EQ(trace.buffer(Stream::Dma).total(), 3u);
	EXPECT_EQ(trace.buffer(Stream::Dma).dropped(), 1u);
	EXPECT_EQ(entries[0].seq, 1u);
	EXPECT_EQ(entries[1].seq, 2u);
	EXPECT_EQ(entries[1].detail, "third");
	EXPECT_TRUE(contains(trace.to_json(), "\"dropped\":1"));
}

TEST(DebugTrace, DisabledStreamsIgnoreRecords)
{
	TraceRecorder trace;
	trace.record(Stream::Ppu, 0x100, 1, 0, 0);
	trace.record(Stream::Spu, 0x100, 2, 0, 0);
	trace.record(Stream::Dma, 1, 0x100, 0x200, 16);
	trace.record(Stream::Mailbox, 1, 7, 0, 1);
	trace.record(Stream::Syscall, 1, 0x100, 0, 1);

	EXPECT_TRUE(trace.buffer(Stream::Ppu).entries().empty());
	EXPECT_TRUE(trace.buffer(Stream::Spu).entries().empty());
	EXPECT_TRUE(trace.buffer(Stream::Dma).entries().empty());
	EXPECT_TRUE(trace.buffer(Stream::Mailbox).entries().empty());
	EXPECT_TRUE(trace.buffer(Stream::Syscall).entries().empty());
	EXPECT_FALSE(trace.config().any());
}

TEST(DebugTrace, PpuInstructionRecordsPcAndWord)
{
	using cellforge::ppu::PpuState;
	cellforge::memory::MemorySpace mem;
	const std::uint32_t first = li(3, 1);
	const std::uint32_t second = li(4, 2);
	program(mem, 0x100, {first, second});
	PpuState state{mem};
	state.nia = 0x100;

	TraceConfig config;
	config.ppu = true;
	TraceRecorder trace(config);
	cellforge::ppu::ppu_run(state, 2, &trace, 9);

	const auto& entries = trace.buffer(Stream::Ppu).entries();
	ASSERT_EQ(entries.size(), 2u);
	EXPECT_EQ(entries[0].a, 0x100u);
	EXPECT_EQ(entries[0].b, first);
	EXPECT_EQ(entries[0].c, 9u);
	EXPECT_EQ(entries[1].a, 0x104u);
	EXPECT_EQ(entries[1].b, second);
	EXPECT_EQ(entries[1].c, 9u);
}

TEST(DebugTrace, SpuInstructionRecordsPcWordAndSlot)
{
	using namespace cellforge::spu;
	using cellforge::spu::testutil::opcode_field;
	SpuState state;
	const std::uint32_t word = opcode_field(SpuOpcode::NOP) << 21;
	state.ls.write_word(0, word);
	state.ls.write_word(4, word);

	TraceConfig config;
	config.spu = true;
	TraceRecorder trace(config);
	spu_run(state, 2, &trace, 5);

	const auto& entries = trace.buffer(Stream::Spu).entries();
	ASSERT_EQ(entries.size(), 2u);
	EXPECT_EQ(entries[0].a, 0u);
	EXPECT_EQ(entries[0].b, word);
	EXPECT_EQ(entries[0].c, 5u);
	EXPECT_EQ(entries[1].a, 4u);
}

TEST(DebugTrace, HandEncodedSpuChannelWaitGoldenTrace)
{
	using namespace cellforge::spu;
	using cellforge::spu::testutil::enc3;
	using cellforge::spu::testutil::enc_ri16;
	using cellforge::spu::testutil::opcode_field;

	SpuState state;
	const u32 load_mask = enc_ri16(SpuOpcode::IL, 3, spevent::SIGNAL_1);
	const u32 write_mask = enc3(SpuOpcode::WRCH, 3, spuch::EVENT_MASK_W, 0);
	const u32 read_event = enc3(SpuOpcode::RDCH, 4, spuch::EVENT_STAT, 0);
	const u32 nop = opcode_field(SpuOpcode::NOP) << 21;
	state.ls.write_word(0, load_mask);
	state.ls.write_word(4, write_mask);
	state.ls.write_word(8, read_event);
	state.ls.write_word(12, nop);

	TraceConfig config;
	config.spu = true;
	TraceRecorder trace(config);
	state.trace = &trace;
	state.trace_slot = 11;

	spu_run(state, 4, &trace, 11);
	ASSERT_TRUE(state.channel_waiting(SpuChannelWaitKind::EventStat));
	state.set_event(spevent::SIGNAL_1);
	spu_run(state, 2, &trace, 11);

	const auto& entries = trace.buffer(Stream::Spu).entries();
	ASSERT_EQ(entries.size(), 10u);
	EXPECT_EQ(entries[0].a, 0u);
	EXPECT_EQ(entries[0].b, load_mask);
	EXPECT_EQ(entries[1].a, 4u);
	EXPECT_EQ(entries[1].b, write_mask);
	EXPECT_EQ(entries[2].detail, "event-mask");
	EXPECT_EQ(entries[2].b, spevent::SIGNAL_1);
	EXPECT_EQ(entries[2].d, 0u);
	EXPECT_EQ(entries[3].a, 8u);
	EXPECT_EQ(entries[3].b, read_event);
	EXPECT_EQ(entries[4].detail, "channel-wait");
	EXPECT_EQ(entries[4].b, spuch::EVENT_STAT);
	EXPECT_EQ(entries[4].d, 0u);
	EXPECT_EQ(entries[5].detail, "channel-wake");
	EXPECT_EQ(entries[5].b, spuch::EVENT_STAT);
	EXPECT_EQ(entries[5].d, 1u);
	EXPECT_EQ(entries[6].detail, "event-set");
	EXPECT_EQ(entries[6].b, spevent::SIGNAL_1);
	EXPECT_EQ(entries[7].a, 8u);
	EXPECT_EQ(entries[7].b, read_event);
	EXPECT_EQ(entries[8].detail, "event-read");
	EXPECT_EQ(entries[8].b, spevent::SIGNAL_1);
	EXPECT_EQ(entries[9].a, 12u);
}

TEST(DebugTrace, DmaIssueAndTransferAreRecorded)
{
	using namespace cellforge::spu;
	cellforge::memory::MemorySpace mem;
	SpuState state;
	state.attach_memory(&mem);
	for (std::uint32_t i = 0; i < 16; ++i)
	{
		state.ls.data[0x1000 + i] = static_cast<std::uint8_t>(0xa0 + i);
	}

	TraceConfig config;
	config.dma = true;
	TraceRecorder trace(config);
	state.trace = &trace;
	state.trace_slot = 2;

	spu_write_channel(state, spuch::MFC_LSA, 0x1000);
	spu_write_channel(state, spuch::MFC_EAL, 0x100000);
	spu_write_channel(state, spuch::MFC_SIZE, 16);
	spu_write_channel(state, spuch::MFC_TAGID, 3);
	spu_write_channel(state, spuch::MFC_CMD, mfccmd::PUT);

	const auto& entries = trace.buffer(Stream::Dma).entries();
	ASSERT_GE(entries.size(), 2u);
	EXPECT_EQ(entries.front().detail, "issue");
	EXPECT_EQ(entries.back().detail, "put");
	EXPECT_EQ(entries.back().a, 0u);
	EXPECT_EQ(entries.back().b, 0x100000u);
	EXPECT_EQ(entries.back().c, 0x1000u);
	EXPECT_EQ(entries.back().d, 16u);
}

TEST(DebugTrace, MailboxPushAndPopAreRecorded)
{
	using namespace cellforge::spu;
	SpuState state;

	TraceConfig config;
	config.mailbox = true;
	TraceRecorder trace(config);
	state.trace = &trace;
	state.trace_slot = 3;

	ASSERT_TRUE(state.push_in_mailbox(0x1111));
	spu_write_channel(state, spuch::OUT_MAILBOX, 0x2222);
	std::uint32_t value = 0;
	ASSERT_TRUE(state.pop_out_mailbox(value));

	EXPECT_EQ(value, 0x2222u);
	EXPECT_EQ(state.in_mbox_count, 1u);
	EXPECT_EQ(state.out_mbox_count, 0u);
	const auto& entries = trace.buffer(Stream::Mailbox).entries();
	ASSERT_GE(entries.size(), 3u);
	EXPECT_EQ(entries[0].a, 0u);
	EXPECT_EQ(entries[0].b, 0x1111u);
	EXPECT_EQ(entries[0].c, 3u);
	EXPECT_EQ(entries[1].a, 1u);
	EXPECT_EQ(entries[1].b, 0x2222u);
	EXPECT_EQ(entries.back().a, 3u);
	EXPECT_EQ(entries.back().detail, "pop");
}

TEST(DebugTrace, InboundMailboxWakeIsRecorded)
{
	using namespace cellforge::spu;
	SpuState state;

	TraceConfig config;
	config.mailbox = true;
	TraceRecorder trace(config);
	state.trace = &trace;
	state.trace_slot = 3;
	SpuControlRegisters device(state, 0);

	state.status = kSpuStatusRunning;
	state.set_channel_wait(SpuChannelWaitKind::InMailbox);
	const std::uint32_t ea = cellforge::memory::kRawSpuBase + cellforge::memory::kSpuLsSize +
	                         reg::kSpuInMbox;
	ASSERT_TRUE(device.write_reg(ea, 0x1234u));
	EXPECT_FALSE(state.channel_waiting());

	const auto& entries = trace.buffer(Stream::Mailbox).entries();
	ASSERT_GE(entries.size(), 1u);
	EXPECT_EQ(entries.back().a, 0u);
	EXPECT_EQ(entries.back().b, 0x1234u);
	EXPECT_EQ(entries.back().c, 3u);
	EXPECT_EQ(entries.back().d, 1u);
	EXPECT_EQ(entries.back().detail, "wake");
}

TEST(DebugTrace, OutboundMailboxWakeIsRecorded)
{
	using namespace cellforge::spu;
	SpuState state;

	TraceConfig config;
	config.mailbox = true;
	TraceRecorder trace(config);
	state.trace = &trace;
	state.trace_slot = 3;
	SpuControlRegisters device(state, 0);

	state.status = kSpuStatusRunning;
	state.set_channel_wait(SpuChannelWaitKind::OutMailbox);
	ASSERT_TRUE(state.push_out_mailbox(0x2222u));
	const std::uint32_t ea = cellforge::memory::kRawSpuBase + cellforge::memory::kSpuLsSize +
	                         reg::kSpuOutMbox;
	std::uint32_t value = 0;
	ASSERT_TRUE(device.read_reg(ea, value));
	EXPECT_EQ(value, 0x2222u);
	EXPECT_FALSE(state.channel_waiting());

	const auto& entries = trace.buffer(Stream::Mailbox).entries();
	ASSERT_GE(entries.size(), 2u);
	EXPECT_EQ(entries.back().a, 1u);
	EXPECT_EQ(entries.back().b, 0x2222u);
	EXPECT_EQ(entries.back().c, 3u);
	EXPECT_EQ(entries.back().d, 1u);
	EXPECT_EQ(entries.back().detail, "wake");
}

TEST(DebugTrace, OutboundInterruptMailboxWakeIsRecorded)
{
	using namespace cellforge::spu;
	SpuState state;

	TraceConfig config;
	config.mailbox = true;
	TraceRecorder trace(config);
	state.trace = &trace;
	state.trace_slot = 3;

	state.status = kSpuStatusRunning;
	state.set_channel_wait(SpuChannelWaitKind::OutIntrMailbox);
	ASSERT_TRUE(state.push_out_intr_mailbox(0x3333u));
	u32 value = 0;
	ASSERT_TRUE(state.pop_out_intr_mailbox(value));
	EXPECT_EQ(value, 0x3333u);
	EXPECT_FALSE(state.channel_waiting());

	const auto& entries = trace.buffer(Stream::Mailbox).entries();
	ASSERT_GE(entries.size(), 3u);
	EXPECT_EQ(entries.back().a, 2u);
	EXPECT_EQ(entries.back().b, 0x3333u);
	EXPECT_EQ(entries.back().c, 3u);
	EXPECT_EQ(entries.back().d, 1u);
	EXPECT_EQ(entries.back().detail, "wake");
}

TEST(DebugTrace, SignalNotifyWakeIsRecorded)
{
	using namespace cellforge::spu;
	SpuState state;

	TraceConfig config;
	config.mailbox = true;
	TraceRecorder trace(config);
	state.trace = &trace;
	state.trace_slot = 3;

	state.status = kSpuStatusRunning;
	state.set_channel_wait(SpuChannelWaitKind::SigNotify1);
	state.set_signal_notify(false, 0x4444u);
	EXPECT_FALSE(state.channel_waiting());

	const auto& entries = trace.buffer(Stream::Mailbox).entries();
	ASSERT_GE(entries.size(), 1u);
	EXPECT_EQ(entries.back().a, 6u);
	EXPECT_EQ(entries.back().b, 0x4444u);
	EXPECT_EQ(entries.back().c, 3u);
	EXPECT_EQ(entries.back().d, 1u);
	EXPECT_EQ(entries.back().detail, "wake");
}

TEST(DebugTrace, SyscallDispatchIsRecorded)
{
	using cellforge::kernel::KernelDebugOptions;
	using cellforge::kernel::KernelRunResult;
	using cellforge::kernel::PpuKernel;
	using cellforge::ppu::PpuState;
	cellforge::memory::MemorySpace mem;
	program(mem, 0x100, {li(11, 1), li(3, 0x1234), li(4, 0x5678), sc_inst()});
	PpuState state{mem};
	state.nia = 0x100;

	KernelDebugOptions debug;
	debug.trace.syscall = true;
	PpuKernel kernel;
	kernel.set_debug_options(debug);

	const KernelRunResult run = kernel.run(state, 16);
	const auto& entries = kernel.debug_trace().buffer(Stream::Syscall).entries();
	ASSERT_GE(entries.size(), 1u);
	EXPECT_EQ(entries[0].a, 1u);
	EXPECT_EQ(entries[0].b, 0x10cu);
	EXPECT_EQ(entries[0].d, 1u);
	EXPECT_TRUE(contains(entries[0].detail, "getpid"));
	EXPECT_TRUE(run.steps >= 4u);
}

TEST(DebugTrace, BootResultExposesConfiguredTraceJson)
{
	const std::string path = std::string(CELLFORGE_PPU_TEST_DATA_DIR) + "/homebrew.elf";
	const std::vector<std::uint8_t> elf = read_sample(path);
	ASSERT_FALSE(elf.empty()) << path;

	cellforge::DebugOptions debug;
	debug.trace.ppu = true;
	debug.trace.entries = 8;
	const cellforge::BootResult r =
	    cellforge::boot_elf(elf.data(), elf.size(), 4, nullptr, 0, 0, 0, 0, debug);

	ASSERT_TRUE(r.ok) << r.error;
	EXPECT_FALSE(r.debug_trace_json.empty());
	EXPECT_TRUE(contains(r.debug_trace_json, "\"ppu\""));
	EXPECT_TRUE(contains(r.debug_trace_json, "\"total\":4"));
}

TEST(DebugTrace, RsxJsonIsEmbeddedOnlyWhenEnabled)
{
	TraceConfig config;
	config.rsx = true;
	TraceRecorder enabled(config);
	EXPECT_TRUE(contains(enabled.to_json("{\"schema\":9}"),
	                     "\"rsx\":{\"schema\":9}"));

	TraceConfig disabled_config;
	TraceRecorder disabled(disabled_config);
	EXPECT_FALSE(contains(disabled.to_json("{\"schema\":9}"),
	                      "\"rsx\":{\"schema\":9}"));
}

TEST(DebugTrace, NumericFilterKeepsMatchingRecordsAndCountsSkips)
{
	TraceConfig config;
	config.dma = true;
	config.filters.push_back(numeric_filter(TraceField::B, 0x104, 0x108));
	TraceRecorder trace(config);

	trace.record(Stream::Dma, 1, 0x100, 0x200, 16, "first");
	trace.record(Stream::Dma, 1, 0x104, 0x204, 16, "second");
	trace.record(Stream::Dma, 1, 0x108, 0x208, 16, "third");
	trace.record(Stream::Dma, 1, 0x10c, 0x20c, 16, "fourth");

	const auto& entries = trace.buffer(Stream::Dma).entries();
	ASSERT_EQ(entries.size(), 2u);
	EXPECT_EQ(entries[0].detail, "second");
	EXPECT_EQ(entries[1].detail, "third");
	EXPECT_EQ(trace.buffer(Stream::Dma).filtered(), 2u);
	EXPECT_TRUE(contains(trace.to_json(), "\"filtered\":2"));
	EXPECT_TRUE(contains(trace.to_json(), "\"filters\":[\"b=0x104:0x108\"]"));
}

TEST(DebugTrace, FiltersAreAndedWithDetailSubstring)
{
	TraceConfig config;
	config.dma = true;
	config.filters.push_back(detail_filter("put"));
	config.filters.push_back(numeric_filter(TraceField::D, 16, 16));
	TraceRecorder trace(config);

	trace.record(Stream::Dma, 1, 0x100, 0x200, 16, "put");
	trace.record(Stream::Dma, 1, 0x104, 0x204, 16, "get");
	trace.record(Stream::Dma, 1, 0x108, 0x208, 8, "put");
	trace.record(Stream::Dma, 1, 0x10c, 0x20c, 16, "proxy put");

	const auto& entries = trace.buffer(Stream::Dma).entries();
	ASSERT_EQ(entries.size(), 2u);
	EXPECT_EQ(entries[0].detail, "put");
	EXPECT_EQ(entries[1].detail, "proxy put");
	EXPECT_EQ(trace.buffer(Stream::Dma).filtered(), 2u);
	EXPECT_TRUE(contains(trace.to_json(), "\"filters\":[\"detail=put\",\"d=0x10\"]"));
}

TEST(DebugTrace, PpuRangeFilterUsesPcField)
{
	using cellforge::ppu::PpuState;
	cellforge::memory::MemorySpace mem;
	program(mem, 0x100, {li(3, 1), li(4, 2), li(5, 3)});
	PpuState state{mem};
	state.nia = 0x100;

	TraceConfig config;
	config.ppu = true;
	config.filters.push_back(numeric_filter(TraceField::A, 0x104, 0x108));
	TraceRecorder trace(config);
	cellforge::ppu::ppu_run(state, 3, &trace, 7);

	const auto& entries = trace.buffer(Stream::Ppu).entries();
	ASSERT_EQ(entries.size(), 2u);
	EXPECT_EQ(entries[0].seq, 0u);
	EXPECT_EQ(entries[0].a, 0x104u);
	EXPECT_EQ(entries[1].seq, 1u);
	EXPECT_EQ(entries[1].a, 0x108u);
	EXPECT_EQ(trace.buffer(Stream::Ppu).filtered(), 1u);
}
