#include "emulator.h"
#include "execution_evidence.h"

#include "devices.h"
#include "system_loop.h"

#include "../debug/replay.h"
#include "../kernel/gcm_frame.h"
#include "../memory/memory_dump.h"
#include "../memory/memory_space.h"
#include "../ppu/ppu_differential_harness.h"
#include "../spu/interpreter.h"
#include "../spu/loader.h"
#include "../spu/mfc.h"
#include "../spu/state.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <span>
#include <string>
#include <vector>

namespace {

using cellforge::ExecutionEvidenceDomain;
using cellforge::ExecutionEvidenceRecord;
using cellforge::debug::ReplayMode;
using cellforge::memory::MemorySpace;
using cellforge::ppu::PpuState;
using cellforge::spu::SpuState;

struct Prod05PpuEvidence
{
	bool parity = false;
	bool halted = false;
	std::uint64_t steps = 0;
	std::uint32_t nia = 0;
	std::string observation;
	ExecutionEvidenceRecord record;
};

struct Prod05SpuFixtureEvidence
{
	bool loaded = false;
	bool halted = false;
	bool illegal = false;
	bool step_limit = false;
	std::uint32_t signal = 0;
	std::uint64_t steps = 0;
	std::uint32_t pc = 0;
};

struct Prod05SpuDmaMemoryEvidence
{
	bool spu_ok = false;
	bool dma_ok = false;
	bool memory_ok = false;
	std::string spu_observation;
	std::string dma_observation;
	std::string memory_observation;
	std::array<ExecutionEvidenceRecord, 3> records;
};

struct Prod05KernelEvidence
{
	bool ok = false;
	bool replay_ok = false;
	std::uint64_t digest = 0;
	std::string observation;
	ExecutionEvidenceRecord record;
};

struct Prod05RsxEvidence
{
	bool ok = false;
	cellforge::BootResult result;
	cellforge::SystemLoop::Stats stats;
	std::uint64_t frame_callbacks = 0;
	std::string stats_json;
	std::string performance_json;
	std::string observation;
	ExecutionEvidenceRecord record;
};

std::vector<std::uint8_t> read_binary(const std::string& path)
{
	std::ifstream file(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

template <typename T>
void append_hex(std::ostringstream& out, T value)
{
	out << std::hex << value << std::dec << ':';
}

Prod05PpuEvidence run_ppu_evidence()
{
	using namespace cellforge::ppu::testutil;

	Prod05PpuEvidence evidence;
	const std::vector<std::uint32_t> words = arithmetic_program(8);
	MemorySpace reference_memory;
	MemorySpace candidate_memory;
	PpuState reference{reference_memory};
	PpuState candidate{candidate_memory};
	seed_states(reference, candidate, words, 0x505u, 3);

	const PpuDifferentialRun differential = run(reference, candidate, 64);
	const cellforge::testutil::DifferentialReport report = compare(differential);
	evidence.parity = report.empty();
	evidence.halted = differential.run.reference.halted && differential.run.candidate.halted;
	evidence.steps = differential.run.reference.steps;
	evidence.nia = reference.nia;

	std::ostringstream out;
	append_hex(out, evidence.steps);
	append_hex(out, evidence.nia);
	append_hex(out, reference.gpr[0]);
	append_hex(out, reference.gpr[31]);
	append_hex(out, candidate.gpr[0]);
	append_hex(out, candidate.gpr[31]);
	const std::uint8_t* program = reference.mem.cptr(kDifferentialProg);
	for (std::size_t i = 0; i < 32; ++i)
	{
		out << static_cast<unsigned int>(program[i]) << ',';
	}
	evidence.observation = out.str();
	const bool observed = evidence.parity && evidence.halted &&
	                      evidence.steps == differential.run.candidate.steps &&
	                      reference.nia == candidate.nia;
	evidence.record = cellforge::make_execution_evidence_record(
	    ExecutionEvidenceDomain::ppu, "PpuJitDifferential", "arithmetic_program(8)",
	    evidence.observation, observed);
	return evidence;
}

Prod05SpuFixtureEvidence run_spu_fixture(const char* name, std::uint64_t max_steps)
{
	Prod05SpuFixtureEvidence evidence;
	const std::string path = std::string(CELLFORGE_TEST_DATA_DIR) + "/" + name;
	const std::vector<std::uint8_t> elf = read_binary(path);
	if (elf.empty())
	{
		return evidence;
	}

	SpuState state;
	const cellforge::spu::SpuLoadResult load =
	    cellforge::spu::spu_load_elf(state, elf.data(), elf.size());
	evidence.loaded = load.ok;
	if (!load.ok)
	{
		return evidence;
	}

	const cellforge::spu::SpuRunResult run = cellforge::spu::spu_run(state, max_steps);
	evidence.halted = run.halted;
	evidence.illegal = run.illegal;
	evidence.step_limit = run.step_limit;
	evidence.signal = run.signal;
	evidence.steps = run.steps;
	evidence.pc = state.pc;
	return evidence;
}

Prod05SpuDmaMemoryEvidence run_spu_dma_memory_evidence()
{
	Prod05SpuDmaMemoryEvidence evidence;
	const Prod05SpuFixtureEvidence prog1 = run_spu_fixture("prog1.elf", 64);
	const Prod05SpuFixtureEvidence prog2 = run_spu_fixture("prog2.elf", 100000);
	evidence.spu_ok = prog1.loaded && prog1.halted && !prog1.illegal && !prog1.step_limit &&
	                  prog1.signal == 0x210u && prog1.steps == 6u &&
	                  prog2.loaded && prog2.halted && !prog2.illegal && !prog2.step_limit &&
	                  prog2.signal == 0u && prog2.steps == 16u && prog2.pc == 0x10u;

	std::ostringstream spu_out;
	append_hex(spu_out, prog1.signal);
	append_hex(spu_out, prog1.steps);
	append_hex(spu_out, prog1.pc);
	append_hex(spu_out, prog2.signal);
	append_hex(spu_out, prog2.steps);
	append_hex(spu_out, prog2.pc);
	evidence.spu_observation = spu_out.str();

	std::array<std::uint8_t, 16> put_pattern{};
	std::array<std::uint8_t, 16> get_pattern{};
	for (std::size_t i = 0; i < put_pattern.size(); ++i)
	{
		put_pattern[i] = static_cast<std::uint8_t>(0xA0u + i);
		get_pattern[i] = static_cast<std::uint8_t>(0x40u + i);
	}

	SpuState state;
	MemorySpace memory;
	state.attach_memory(&memory);
	state.ls.copy_in(0x1000, put_pattern.data(), static_cast<std::uint32_t>(put_pattern.size()));
	std::memcpy(memory.ptr(0x00200000), get_pattern.data(), get_pattern.size());

	const bool put_ok = cellforge::spu::spu_dma_transfer(
	    state, false, 0x1000, 0x00100000, static_cast<std::uint32_t>(put_pattern.size()));
	const bool get_ok = cellforge::spu::spu_dma_transfer(
	    state, true, 0x2000, 0x00200000, static_cast<std::uint32_t>(get_pattern.size()));
	std::array<std::uint8_t, 16> got_put{};
	std::memcpy(got_put.data(), memory.cptr(0x00100000), got_put.size());
	evidence.dma_ok = put_ok && get_ok && !state.illegal && got_put == put_pattern &&
	                  state.dma_counters.put_bytes == 16u &&
	                  state.dma_counters.get_bytes == 16u &&
	                  state.dma_counters.transfers == 2u && state.dma_counters.faults == 0u;

	std::ostringstream dma_out;
	append_hex(dma_out, state.dma_counters.put_bytes);
	append_hex(dma_out, state.dma_counters.get_bytes);
	append_hex(dma_out, state.dma_counters.transfers);
	append_hex(dma_out, state.dma_counters.faults);
	for (std::uint8_t byte : got_put)
	{
		dma_out << static_cast<unsigned int>(byte) << ',';
	}
	evidence.dma_observation = dma_out.str();

	MemorySpace dump_memory;
	std::memcpy(dump_memory.ptr(0x00300000), put_pattern.data(), put_pattern.size());
	const std::string dump = cellforge::memory::memory_dump(dump_memory, 0x00300000, 16);
	std::ostringstream memory_out;
	append_hex(memory_out, cellforge::debug::replay_hash(dump));
	memory_out << dump.size() << ':';
	evidence.memory_observation = memory_out.str();
	evidence.memory_ok = !dump.empty() &&
	                     dump.find("memory: start=0x00300000 bytes=16") != std::string::npos;

	evidence.records[0] = cellforge::make_execution_evidence_record(
	    ExecutionEvidenceDomain::spu, "RealSpuFixtures", "prog1.elf,prog2.elf",
	    evidence.spu_observation, evidence.spu_ok);
	evidence.records[1] = cellforge::make_execution_evidence_record(
	    ExecutionEvidenceDomain::dma, "MfcBulkTransfer", "spu_dma_transfer",
	    evidence.dma_observation, evidence.dma_ok);
	evidence.records[2] = cellforge::make_execution_evidence_record(
	    ExecutionEvidenceDomain::memory, "AnnotatedMemoryDump", "0x00300000:16",
	    evidence.memory_observation, evidence.memory_ok);
	return evidence;
}

Prod05KernelEvidence run_kernel_evidence()
{
	Prod05KernelEvidence evidence;
	const std::string image = std::string(CELLFORGE_PPU_TEST_DATA_DIR) + "/homebrew.elf";

	cellforge::DebugOptions options;
	options.trace.ppu = true;
	options.trace.dma = true;
	options.trace.syscall = true;
	options.trace.entries = 128;
	options.replay.mode = ReplayMode::Record;
	options.replay.session.id = "prod05";
	options.replay.session.image = image;
	options.replay.session.max_steps = 16;
	options.replay.session.engine_version = "prod05";
	options.replay.session.backend = "cpu-interpreter";
	options.replay.session.workload_id = "prod05";

	const cellforge::BootResult recorded =
	    cellforge::boot_image(image, 16, nullptr, 0, 0, 0, 0, options);
	evidence.ok = recorded.ok && recorded.replay_session_valid && !recorded.illegal &&
	              !recorded.step_limit && !recorded.syscall_unhandled && !recorded.deadlock &&
	              recorded.replay_session.expected.trace_digest != 0u;

	options.replay.mode = ReplayMode::Playback;
	options.replay.session = recorded.replay_session;
	const cellforge::BootResult replayed =
	    cellforge::boot_image(image, 16, nullptr, 0, 0, 0, 0, options);
	evidence.replay_ok = replayed.ok && replayed.replay_session_valid &&
	                     replayed.replay_mismatch.empty() &&
	                     replayed.replay_session.expected.digest ==
	                         recorded.replay_session.expected.digest;
	evidence.digest = recorded.replay_session.expected.digest;

	std::ostringstream out;
	append_hex(out, recorded.steps);
	append_hex(out, recorded.final_pc);
	append_hex(out, evidence.digest);
	append_hex(out, recorded.replay_session.expected.trace_digest);
	append_hex(out, recorded.debug_trace_json.size());
	append_hex(out, recorded.memory_dump.size());
	evidence.observation = out.str();
	evidence.record = cellforge::make_execution_evidence_record(
	    ExecutionEvidenceDomain::kernel, "ReplayRecordPlayback", "homebrew.elf",
	    evidence.observation, evidence.ok && evidence.replay_ok);
	return evidence;
}

Prod05RsxEvidence run_rsx_evidence()
{
	Prod05RsxEvidence evidence;
	const std::string path = std::string(CELLFORGE_GCM_TEST_DATA_DIR) + "/gs_gcm_tetris.elf";
	const std::vector<std::uint8_t> elf = read_binary(path);
	if (elf.empty())
	{
		return evidence;
	}

	cellforge::EmulatedDevices devices;
	cellforge::SystemLoop::Config config;
	config.max_frames = 2;
	config.pace = false;
	cellforge::SystemLoop loop(config);
	devices.set_frame_callback([&](const cellforge::kernel::GcmFrame& frame) {
		++evidence.frame_callbacks;
		cellforge::FrameView view;
		view.number = frame.number;
		view.width = frame.image_width != 0 ? frame.image_width : frame.width;
		view.height = frame.image_height != 0 ? frame.image_height : frame.height;
		view.guest_ns = frame.guest_ns;
		if (frame.rgba8 != nullptr && frame.image_width != 0 && frame.image_height != 0)
		{
			const std::size_t bytes =
			    static_cast<std::size_t>(frame.image_width) * frame.image_height * 4u;
			view.rgba8 = std::span<const std::uint8_t>(frame.rgba8, bytes);
		}
		return loop.on_frame(view);
	});

	evidence.result = cellforge::boot_elf(elf.data(), elf.size(), 1ull << 28, &devices);
	evidence.stats = loop.stats();
	evidence.stats_json = loop.stats_json();
	evidence.performance_json = cellforge::to_performance_stats_json(evidence.result.performance);
	evidence.ok = evidence.result.ok && evidence.result.loaded && !evidence.result.illegal &&
	              evidence.result.unresolved_import.empty() && !evidence.result.step_limit &&
	              evidence.result.stopped && evidence.result.rsx_draw_calls >= 2u &&
	              evidence.result.rsx_flip_count >= 2u && evidence.frame_callbacks >= 2u &&
	              evidence.stats.frames == 2u && loop.stop_requested();

	std::ostringstream out;
	append_hex(out, evidence.result.imports);
	append_hex(out, evidence.result.rsx_draw_calls);
	append_hex(out, evidence.result.rsx_flip_count);
	append_hex(out, evidence.frame_callbacks);
	append_hex(out, cellforge::debug::replay_hash(evidence.stats_json));
	evidence.observation = out.str();
	evidence.record = cellforge::make_execution_evidence_record(
	    ExecutionEvidenceDomain::rsx, "TwoFrameGcmPresentation", "gs_gcm_tetris.elf",
	    evidence.observation, evidence.ok);
	return evidence;
}

std::array<ExecutionEvidenceRecord, 6> collect_evidence()
{
	const Prod05PpuEvidence ppu = run_ppu_evidence();
	const Prod05SpuDmaMemoryEvidence spu_dma_memory = run_spu_dma_memory_evidence();
	const Prod05KernelEvidence kernel = run_kernel_evidence();
	const Prod05RsxEvidence rsx = run_rsx_evidence();
	return {ppu.record, spu_dma_memory.records[0], spu_dma_memory.records[1],
	        spu_dma_memory.records[2], kernel.record, rsx.record};
}

}

TEST(Emulator, Prod05EvidenceReportRequiresAllSixSubsystems)
{
	const std::array<ExecutionEvidenceRecord, 6> records = collect_evidence();
	ASSERT_TRUE(cellforge::execution_evidence_complete(records));

	const std::string json = cellforge::to_execution_evidence_json(records);
	EXPECT_EQ(json, cellforge::to_execution_evidence_json(records));
	EXPECT_NE(json.find("\"schema\":1"), std::string::npos);
	EXPECT_NE(json.find("\"complete\":true"), std::string::npos);
	EXPECT_NE(json.find("\"domain\":\"ppu\""), std::string::npos);
	EXPECT_NE(json.find("\"domain\":\"spu\""), std::string::npos);
	EXPECT_NE(json.find("\"domain\":\"dma\""), std::string::npos);
	EXPECT_NE(json.find("\"domain\":\"memory\""), std::string::npos);
	EXPECT_NE(json.find("\"domain\":\"kernel\""), std::string::npos);
	EXPECT_NE(json.find("\"domain\":\"rsx\""), std::string::npos);
	EXPECT_NE(json.find("\"gaps\":\"\""), std::string::npos);

	std::array<ExecutionEvidenceRecord, 6> reversed = records;
	std::reverse(reversed.begin(), reversed.end());
	EXPECT_EQ(json, cellforge::to_execution_evidence_json(reversed));

	std::array<ExecutionEvidenceRecord, 5> missing{records[0], records[1], records[2], records[3],
	                                               records[4]};
	EXPECT_FALSE(cellforge::execution_evidence_complete(missing));

	std::array<ExecutionEvidenceRecord, 6> unobserved = records;
	unobserved[0].observed = false;
	EXPECT_FALSE(cellforge::execution_evidence_complete(unobserved));

	std::array<ExecutionEvidenceRecord, 6> nondeterministic = records;
	nondeterministic[1].deterministic = false;
	EXPECT_FALSE(cellforge::execution_evidence_complete(nondeterministic));

	std::array<ExecutionEvidenceRecord, 6> gap = records;
	gap[2].gaps = "not covered";
	EXPECT_FALSE(cellforge::execution_evidence_complete(gap));

	std::array<ExecutionEvidenceRecord, 6> stale = records;
	stale[3].digest ^= 1u;
	EXPECT_FALSE(cellforge::execution_evidence_complete(stale));

	std::array<ExecutionEvidenceRecord, 6> duplicate = records;
	duplicate[1].domain = ExecutionEvidenceDomain::ppu;
	EXPECT_FALSE(cellforge::execution_evidence_complete(duplicate));
}

TEST(Emulator, Prod05PpuDifferentialEvidenceIsReproducible)
{
	const Prod05PpuEvidence first = run_ppu_evidence();
	const Prod05PpuEvidence second = run_ppu_evidence();
	EXPECT_TRUE(first.parity);
	EXPECT_TRUE(first.halted);
	EXPECT_GT(first.steps, 0u);
	EXPECT_TRUE(first.record.observed);
	EXPECT_EQ(first.observation, second.observation);
	EXPECT_EQ(first.record.digest, second.record.digest);
	EXPECT_EQ(first.steps, second.steps);
	EXPECT_EQ(first.nia, second.nia);
}

TEST(Emulator, Prod05SpuDmaMemoryEvidenceIsReproducible)
{
	const Prod05SpuDmaMemoryEvidence first = run_spu_dma_memory_evidence();
	const Prod05SpuDmaMemoryEvidence second = run_spu_dma_memory_evidence();
	EXPECT_TRUE(first.spu_ok);
	EXPECT_TRUE(first.dma_ok);
	EXPECT_TRUE(first.memory_ok);
	EXPECT_EQ(first.spu_observation, second.spu_observation);
	EXPECT_EQ(first.dma_observation, second.dma_observation);
	EXPECT_EQ(first.memory_observation, second.memory_observation);
	for (std::size_t i = 0; i < first.records.size(); ++i)
	{
		EXPECT_TRUE(first.records[i].observed);
		EXPECT_EQ(first.records[i].digest, second.records[i].digest);
	}
}

TEST(Emulator, Prod05KernelReplayEvidenceIsReproducible)
{
	const Prod05KernelEvidence first = run_kernel_evidence();
	const Prod05KernelEvidence second = run_kernel_evidence();
	EXPECT_TRUE(first.ok);
	EXPECT_TRUE(first.replay_ok);
	EXPECT_NE(first.digest, 0u);
	EXPECT_TRUE(first.record.observed);
	EXPECT_EQ(first.observation, second.observation);
	EXPECT_EQ(first.record.digest, second.record.digest);
	EXPECT_EQ(first.digest, second.digest);
}

TEST(Emulator, Prod05RsxEvidenceAndStableReport)
{
	const Prod05RsxEvidence first = run_rsx_evidence();
	const Prod05RsxEvidence second = run_rsx_evidence();
	ASSERT_TRUE(first.ok) << first.result.error;
	ASSERT_TRUE(second.ok) << second.result.error;
	EXPECT_EQ(first.result.loaded, second.result.loaded);
	EXPECT_EQ(first.result.imports, second.result.imports);
	EXPECT_EQ(first.result.rsx_draw_calls, second.result.rsx_draw_calls);
	EXPECT_EQ(first.result.rsx_flip_count, second.result.rsx_flip_count);
	EXPECT_EQ(first.frame_callbacks, second.frame_callbacks);
	EXPECT_EQ(first.stats_json, second.stats_json);
	EXPECT_EQ(first.observation, second.observation);
	EXPECT_EQ(first.record.digest, second.record.digest);

	const std::array<ExecutionEvidenceRecord, 6> records = collect_evidence();
	ASSERT_TRUE(cellforge::execution_evidence_complete(records));
	const std::string json = cellforge::to_execution_evidence_json(records);
	EXPECT_EQ(json, cellforge::to_execution_evidence_json(records));
	EXPECT_NE(json.find("\"complete\":true"), std::string::npos);
}
