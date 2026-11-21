#pragma once

#include <array>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "../../src/spu/jit/jit.h"
#include "../common/differential_harness.h"
#include "test_helpers.h"

namespace cellforge::spu {
namespace testutil {

constexpr u32 kDifferentialProg = 0x10000;

struct SpuDifferentialRun
{
	cellforge::testutil::DifferentialRun<SpuState, SpuRunResult> run;
};

inline void write_program(SpuState& state, const std::vector<u32>& words)
{
	for (u32 i = 0; i < words.size(); ++i)
	{
		state.ls.write_word(kDifferentialProg + 4 * i, words[i]);
	}
}

inline std::vector<u32> arithmetic_program(u32 length)
{
	std::vector<u32> words;
	words.reserve(length + 1);
	for (u32 i = 0; i < length; ++i)
	{
		const u32 rt = (i + 1) % 128;
		const u32 ra = (i + 7) % 128;
		const u32 rb = (i + 19) % 128;
		switch (i % 4)
		{
		case 0:
			words.push_back(enc_ri16(SpuOpcode::IL, rt, 0x1234));
			break;
		case 1:
			words.push_back(enc_rri(SpuOpcode::AI, rt, ra, 0x0123, 10));
			break;
		case 2:
			words.push_back(enc3(SpuOpcode::A, rt, ra, rb));
			break;
		default:
			words.push_back(enc3(SpuOpcode::CGT, rt, ra, rb));
			break;
		}
	}
	words.push_back(0);
	return words;
}

inline void seed_mfc(MfcCommand& command, std::mt19937_64& rng)
{
	command.cmd = static_cast<u8>(rng());
	command.tag = static_cast<u8>(rng());
	command.size = static_cast<u16>(rng());
	command.lsa = static_cast<u32>(rng());
	command.eal = static_cast<u32>(rng());
	command.eah = static_cast<u32>(rng());
}

inline void seed_states(SpuState& interpreter, SpuState& candidate, const std::vector<u32>& words,
                        std::uint64_t seed)
{
	std::mt19937_64 rng(seed);
	write_program(interpreter, words);
	write_program(candidate, words);

	for (u32 reg = 0; reg < 128; ++reg)
	{
		interpreter.r[reg].set_u64(0, rng());
		interpreter.r[reg].set_u64(1, rng());
		candidate.r[reg] = interpreter.r[reg];
	}

	interpreter.pc = candidate.pc = kDifferentialProg;
	interpreter.halted = candidate.halted = false;
	interpreter.illegal = candidate.illegal = false;
	interpreter.illegal_pc = candidate.illegal_pc = 0;
	interpreter.signal_code = candidate.signal_code = static_cast<u32>(rng());
	interpreter.interrupt_enabled = candidate.interrupt_enabled = (rng() & 1) != 0;
	interpreter.srr0 = candidate.srr0 = static_cast<u32>(rng());
	interpreter.memory = candidate.memory = nullptr;
	interpreter.event_status = candidate.event_status = static_cast<u32>(rng());
	interpreter.event_mask = candidate.event_mask = static_cast<u32>(rng());
	interpreter.event_count = candidate.event_count = (rng() & 1) != 0;
	interpreter.sig_notify_1 = candidate.sig_notify_1 = static_cast<u32>(rng());
	interpreter.sig_notify_1_ready = candidate.sig_notify_1_ready = (rng() & 1) != 0;
	interpreter.sig_notify_2 = candidate.sig_notify_2 = static_cast<u32>(rng());
	interpreter.sig_notify_2_ready = candidate.sig_notify_2_ready = (rng() & 1) != 0;
	interpreter.dec_value = candidate.dec_value = static_cast<u32>(rng());
	interpreter.dec_start_time = candidate.dec_start_time = rng();
	interpreter.dec_now = candidate.dec_now = rng();
	interpreter.dec_frozen = candidate.dec_frozen = (rng() & 1) != 0;
	seed_mfc(interpreter.mfc_param, rng);
	candidate.mfc_param = interpreter.mfc_param;
	interpreter.mfc_param_valid = candidate.mfc_param_valid = (rng() & 1) != 0;
	interpreter.mfc_tag_mask = candidate.mfc_tag_mask = static_cast<u32>(rng());
	interpreter.mfc_tag_update = candidate.mfc_tag_update = static_cast<u32>(rng());
	interpreter.mfc_tag_completed = candidate.mfc_tag_completed = static_cast<u32>(rng());
	interpreter.mfc_tag_stat = candidate.mfc_tag_stat = static_cast<u32>(rng());
	interpreter.mfc_tag_stat_valid = candidate.mfc_tag_stat_valid = (rng() & 1) != 0;
	interpreter.mfc_atomic_stat = candidate.mfc_atomic_stat = static_cast<u32>(rng());
	interpreter.mfc_atomic_stat_valid = candidate.mfc_atomic_stat_valid = (rng() & 1) != 0;
	interpreter.mfc_list_stalled = candidate.mfc_list_stalled = (rng() & 1) != 0;
	interpreter.mfc_stall_stat_valid = candidate.mfc_stall_stat_valid = (rng() & 1) != 0;
	interpreter.mfc_stall_ea = candidate.mfc_stall_ea = static_cast<u32>(rng());
	interpreter.mfc_stall_lsa = candidate.mfc_stall_lsa = static_cast<u32>(rng());
	interpreter.mfc_stall_bytes_left = candidate.mfc_stall_bytes_left = static_cast<u32>(rng());
	seed_mfc(interpreter.mfc_stall_cmd, rng);
	candidate.mfc_stall_cmd = interpreter.mfc_stall_cmd;
	for (u32 i = 0; i < 4; ++i)
	{
		interpreter.in_mbox[i] = candidate.in_mbox[i] = static_cast<u32>(rng());
		interpreter.out_mbox[i] = candidate.out_mbox[i] = static_cast<u32>(rng());
		interpreter.out_intr_mbox[i] = candidate.out_intr_mbox[i] = static_cast<u32>(rng());
	}
	interpreter.in_mbox_count = candidate.in_mbox_count = static_cast<u32>(rng());
	interpreter.out_mbox_count = candidate.out_mbox_count = static_cast<u32>(rng());
	interpreter.out_intr_mbox_count = candidate.out_intr_mbox_count = static_cast<u32>(rng());
	interpreter.status = candidate.status = 0;
	interpreter.npc = candidate.npc = 0;
	interpreter.run_ctrl = candidate.run_ctrl = 0;
	interpreter.stop_requested = candidate.stop_requested = false;
	interpreter.mfc_prxy_mask = candidate.mfc_prxy_mask = static_cast<u32>(rng());
	seed_mfc(interpreter.mfc_prxy_cmd, rng);
	candidate.mfc_prxy_cmd = interpreter.mfc_prxy_cmd;
	interpreter.mfc_prxy_write_state = candidate.mfc_prxy_write_state = static_cast<u8>(rng());
	interpreter.trace = candidate.trace = nullptr;
	interpreter.trace_slot = candidate.trace_slot = 0;
	interpreter.memory_fault = candidate.memory_fault = false;
}

inline SpuRunResult run_reference(SpuState& state, std::uint64_t max_steps)
{
	return spu_run(state, max_steps);
}

inline SpuRunResult run_candidate(SpuState& state, std::uint64_t max_steps)
{
	return spu_run_jit(state, max_steps);
}

inline SpuDifferentialRun run(SpuState& interpreter, SpuState& candidate, std::uint64_t max_steps)
{
	return {cellforge::testutil::run_differential<SpuState, SpuRunResult>(
	    interpreter, candidate, run_reference, run_candidate, max_steps)};
}

inline void compare_mfc(cellforge::testutil::DifferentialReport& report, const char* field,
                        const MfcCommand& interpreter, const MfcCommand& candidate)
{
	report.value((std::string(field) + ".cmd").c_str(), interpreter.cmd, candidate.cmd);
	report.value((std::string(field) + ".tag").c_str(), interpreter.tag, candidate.tag);
	report.value((std::string(field) + ".size").c_str(), interpreter.size, candidate.size);
	report.value((std::string(field) + ".lsa").c_str(), interpreter.lsa, candidate.lsa);
	report.value((std::string(field) + ".eal").c_str(), interpreter.eal, candidate.eal);
	report.value((std::string(field) + ".eah").c_str(), interpreter.eah, candidate.eah);
}

inline cellforge::testutil::DifferentialReport compare(const SpuDifferentialRun& differential)
{
	cellforge::testutil::DifferentialReport report;
	const SpuRunResult& ri = differential.run.reference;
	const SpuRunResult& rj = differential.run.candidate;
	const SpuState& si = differential.run.reference_state;
	const SpuState& sj = differential.run.candidate_state;

	report.value("result.halted", ri.halted, rj.halted);
	report.value("result.illegal", ri.illegal, rj.illegal);
	report.value("result.memory_fault", ri.memory_fault, rj.memory_fault);
	report.value("result.step_limit", ri.step_limit, rj.step_limit);
	report.value("result.stop_requested", ri.stop_requested, rj.stop_requested);
	report.value("result.signal", ri.signal, rj.signal);
	report.value("result.illegal_pc", ri.illegal_pc, rj.illegal_pc);
	report.value("result.steps", ri.steps, rj.steps);
	report.value("state.pc", si.pc, sj.pc);
	report.value("state.halted", si.halted, sj.halted);
	report.value("state.illegal", si.illegal, sj.illegal);
	report.value("state.memory_fault", si.memory_fault, sj.memory_fault);
	report.value("state.illegal_pc", si.illegal_pc, sj.illegal_pc);
	report.value("state.signal_code", si.signal_code, sj.signal_code);
	report.value("state.interrupt_enabled", si.interrupt_enabled, sj.interrupt_enabled);
	report.value("state.srr0", si.srr0, sj.srr0);
	report.value("state.event_status", si.event_status, sj.event_status);
	report.value("state.event_mask", si.event_mask, sj.event_mask);
	report.value("state.event_count", si.event_count, sj.event_count);
	report.value("state.sig_notify_1", si.sig_notify_1, sj.sig_notify_1);
	report.value("state.sig_notify_1_ready", si.sig_notify_1_ready, sj.sig_notify_1_ready);
	report.value("state.sig_notify_2", si.sig_notify_2, sj.sig_notify_2);
	report.value("state.sig_notify_2_ready", si.sig_notify_2_ready, sj.sig_notify_2_ready);
	report.value("state.dec_value", si.dec_value, sj.dec_value);
	report.value("state.dec_start_time", si.dec_start_time, sj.dec_start_time);
	report.value("state.dec_now", si.dec_now, sj.dec_now);
	report.value("state.dec_frozen", si.dec_frozen, sj.dec_frozen);
	report.value("state.mfc_param_valid", si.mfc_param_valid, sj.mfc_param_valid);
	report.value("state.mfc_tag_mask", si.mfc_tag_mask, sj.mfc_tag_mask);
	report.value("state.mfc_tag_update", si.mfc_tag_update, sj.mfc_tag_update);
	report.value("state.mfc_tag_completed", si.mfc_tag_completed, sj.mfc_tag_completed);
	report.value("state.mfc_tag_stat", si.mfc_tag_stat, sj.mfc_tag_stat);
	report.value("state.mfc_tag_stat_valid", si.mfc_tag_stat_valid, sj.mfc_tag_stat_valid);
	report.value("state.mfc_atomic_stat", si.mfc_atomic_stat, sj.mfc_atomic_stat);
	report.value("state.mfc_atomic_stat_valid", si.mfc_atomic_stat_valid, sj.mfc_atomic_stat_valid);
	report.value("state.mfc_list_stalled", si.mfc_list_stalled, sj.mfc_list_stalled);
	report.value("state.mfc_stall_stat_valid", si.mfc_stall_stat_valid, sj.mfc_stall_stat_valid);
	report.value("state.mfc_stall_ea", si.mfc_stall_ea, sj.mfc_stall_ea);
	report.value("state.mfc_stall_lsa", si.mfc_stall_lsa, sj.mfc_stall_lsa);
	report.value("state.mfc_stall_bytes_left", si.mfc_stall_bytes_left, sj.mfc_stall_bytes_left);
	report.value("state.in_mbox_count", si.in_mbox_count, sj.in_mbox_count);
	report.value("state.out_mbox_count", si.out_mbox_count, sj.out_mbox_count);
	report.value("state.out_intr_mbox_count", si.out_intr_mbox_count, sj.out_intr_mbox_count);
	report.value("state.status", si.status, sj.status);
	report.value("state.npc", si.npc, sj.npc);
	report.value("state.run_ctrl", si.run_ctrl, sj.run_ctrl);
	report.value("state.stop_requested", si.stop_requested, sj.stop_requested);
	report.value("state.mfc_prxy_mask", si.mfc_prxy_mask, sj.mfc_prxy_mask);
	report.value("state.mfc_prxy_write_state", si.mfc_prxy_write_state, sj.mfc_prxy_write_state);
	report.value("state.trace_slot", si.trace_slot, sj.trace_slot);
	compare_mfc(report, "state.mfc_param", si.mfc_param, sj.mfc_param);
	compare_mfc(report, "state.mfc_stall_cmd", si.mfc_stall_cmd, sj.mfc_stall_cmd);
	compare_mfc(report, "state.mfc_prxy_cmd", si.mfc_prxy_cmd, sj.mfc_prxy_cmd);
	report.bytes("state.in_mbox", si.in_mbox.data(), sj.in_mbox.data(), sizeof(si.in_mbox));
	report.bytes("state.out_mbox", si.out_mbox.data(), sj.out_mbox.data(), sizeof(si.out_mbox));
	report.bytes("state.out_intr_mbox", si.out_intr_mbox.data(), sj.out_intr_mbox.data(),
	             sizeof(si.out_intr_mbox));
	report.bytes("state.r", si.r.data(), sj.r.data(), sizeof(si.r));
	report.bytes("state.ls", si.ls.data.data(), sj.ls.data.data(), sizeof(si.ls.data));
	return report;
}

}
}
