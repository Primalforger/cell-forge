#pragma once

#include <array>
#include <cstdint>
#include <random>
#include <vector>

#include "../../src/memory/memory_space.h"
#include "../../src/ppu/jit/jit.h"
#include "../common/differential_harness.h"
#include "test_helpers.h"

namespace cellforge::ppu {
namespace testutil {

constexpr u32 kDifferentialProg = 0x1000;

struct PpuDifferentialRun
{
	cellforge::testutil::DifferentialRun<PpuState, PpuRunResult> run;
};

inline void write_program(memory::MemorySpace& mem, const std::vector<u32>& words)
{
	auto* p = mem.ptr(kDifferentialProg);
	for (u32 word : words)
	{
		p[0] = static_cast<u8>(word >> 24);
		p[1] = static_cast<u8>(word >> 16);
		p[2] = static_cast<u8>(word >> 8);
		p[3] = static_cast<u8>(word);
		p += 4;
	}
}

inline std::vector<u32> arithmetic_program(u32 length)
{
	std::vector<u32> words;
	words.reserve(length + 1);
	for (u32 i = 0; i < length; ++i)
	{
		switch (i % 4)
		{
		case 0:
			words.push_back(d_form(14, (i + 1) % 32, i % 32, 0x1234));
			break;
		case 1:
			words.push_back(x_form(0x10A, (i + 2) % 32, (i + 1) % 32, i % 32, false, true));
			break;
		case 2:
			words.push_back(d_form_cmp(11, i % 8, false, i % 32, 0x0007));
			break;
		default:
			words.push_back(x_form_cmp(0x000, i % 8, false, (i + 1) % 32, (i + 2) % 32));
			break;
		}
	}
	words.push_back(sc_form());
	return words;
}

inline void seed_states(PpuState& interpreter, PpuState& candidate, const std::vector<u32>& words,
                        std::uint64_t seed, std::uint64_t ctr_seed)
{
	std::mt19937_64 rng(seed);
	write_program(interpreter.mem, words);
	write_program(candidate.mem, words);
	interpreter.clear();
	candidate.clear();

	for (u32 reg = 0; reg < 32; ++reg)
	{
		interpreter.gpr[reg] = rng();
		interpreter.fpr[reg] = rng();
		interpreter.vr[reg] = {rng(), rng()};
	}
	candidate.gpr = interpreter.gpr;
	candidate.fpr = interpreter.fpr;
	candidate.vr = interpreter.vr;

	interpreter.lr = candidate.lr = rng();
	interpreter.ctr = candidate.ctr = ctr_seed;
	interpreter.cr = candidate.cr = static_cast<u32>(rng());
	interpreter.xer = candidate.xer = static_cast<u32>(rng());
	interpreter.fpscr = candidate.fpscr = static_cast<u32>(rng());
	interpreter.msr = candidate.msr = static_cast<u32>(rng());
	interpreter.srr0 = candidate.srr0 = static_cast<u32>(rng());
	interpreter.srr1 = candidate.srr1 = static_cast<u32>(rng());
	interpreter.dar = candidate.dar = static_cast<u32>(rng());
	interpreter.dsisr = candidate.dsisr = static_cast<u32>(rng());
	interpreter.dec = candidate.dec = rng();
	interpreter.vrsave = candidate.vrsave = static_cast<u32>(rng());
	interpreter.timebase = candidate.timebase = rng();
	interpreter.syscall = candidate.syscall = 0;
	interpreter.nia = candidate.nia = kDifferentialProg;
	interpreter.trap = candidate.trap = false;
	interpreter.fetch_fault = candidate.fetch_fault = false;
	interpreter.memory_fault = candidate.memory_fault = false;
	interpreter.illegal_word = candidate.illegal_word = 0;
	interpreter.now_ms = candidate.now_ms = rng();
	interpreter.far_jumps = candidate.far_jumps = nullptr;
	interpreter.kernel = candidate.kernel = nullptr;
}

inline PpuRunResult run_reference(PpuState& state, std::uint64_t max_steps)
{
	return ppu_run(state, max_steps);
}

inline PpuRunResult run_candidate(PpuState& state, std::uint64_t max_steps)
{
	return ppu_run_jit(state, max_steps);
}

inline PpuDifferentialRun run(PpuState& interpreter, PpuState& candidate, std::uint64_t max_steps)
{
	return {cellforge::testutil::run_differential<PpuState, PpuRunResult>(
	    interpreter, candidate, run_reference, run_candidate, max_steps)};
}

inline cellforge::testutil::DifferentialReport compare(const PpuDifferentialRun& differential)
{
	cellforge::testutil::DifferentialReport report;
	const PpuRunResult& ri = differential.run.reference;
	const PpuRunResult& rj = differential.run.candidate;
	const PpuState& si = differential.run.reference_state;
	const PpuState& sj = differential.run.candidate_state;

	report.value("result.halted", ri.halted, rj.halted);
	report.value("result.illegal", ri.illegal, rj.illegal);
	report.value("result.blocked", ri.blocked, rj.blocked);
	report.value("result.step_limit", ri.step_limit, rj.step_limit);
	report.value("result.fetch_fault", ri.fetch_fault, rj.fetch_fault);
	report.value("result.memory_fault", ri.memory_fault, rj.memory_fault);
	report.value("result.illegal_pc", ri.illegal_pc, rj.illegal_pc);
	report.value("result.illegal_word", ri.illegal_word, rj.illegal_word);
	report.value("result.steps", ri.steps, rj.steps);
	report.value("state.halted", si.halted, sj.halted);
	report.value("state.illegal", si.illegal, sj.illegal);
	report.value("state.trap", si.trap, sj.trap);
	report.value("state.fetch_fault", si.fetch_fault, sj.fetch_fault);
	report.value("state.memory_fault", si.memory_fault, sj.memory_fault);
	report.value("state.illegal_pc", si.illegal_pc, sj.illegal_pc);
	report.value("state.illegal_word", si.illegal_word, sj.illegal_word);
	report.value("state.nia", si.nia, sj.nia);
	report.value("state.syscall", si.syscall, sj.syscall);
	report.value("state.lr", si.lr, sj.lr);
	report.value("state.ctr", si.ctr, sj.ctr);
	report.value("state.cr", si.cr, sj.cr);
	report.value("state.xer", si.xer, sj.xer);
	report.value("state.fpscr", si.fpscr, sj.fpscr);
	report.value("state.msr", si.msr, sj.msr);
	report.value("state.srr0", si.srr0, sj.srr0);
	report.value("state.srr1", si.srr1, sj.srr1);
	report.value("state.dar", si.dar, sj.dar);
	report.value("state.dsisr", si.dsisr, sj.dsisr);
	report.value("state.dec", si.dec, sj.dec);
	report.value("state.vrsave", si.vrsave, sj.vrsave);
	report.value("state.timebase", si.timebase, sj.timebase);
	report.bytes("state.gpr", si.gpr.data(), sj.gpr.data(), sizeof(si.gpr));
	report.bytes("state.fpr", si.fpr.data(), sj.fpr.data(), sizeof(si.fpr));
	report.bytes("state.vr", si.vr.data(), sj.vr.data(), sizeof(si.vr));
	report.bytes("mem.program", si.mem.ptr(kDifferentialProg), sj.mem.ptr(kDifferentialProg), 256);
	return report;
}

}
}
