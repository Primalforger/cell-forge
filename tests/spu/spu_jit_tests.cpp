#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

#include <gtest/gtest.h>

#include "../../src/memory/memory_space.h"
#include "../../src/spu/jit/jit.h"
#include "../../src/spu/mfc.h"
#include "test_helpers.h"

#include <cstdio>

using namespace cellforge::spu;
using namespace cellforge::spu::testutil;
using cellforge::memory::MemorySpace;

namespace {

constexpr u32 kProg = 0x10000;

// ---------------------------------------------------------------------------
// Differential harness: run identical programs through spu_run and spu_run_jit
// and require byte-identical results, including the register file and the
// entire local store.
// ---------------------------------------------------------------------------

void write_prog(SpuState& s, const std::vector<u32>& words)
{
	for (u32 i = 0; i < words.size(); i++)
	{
		s.ls.write_word(kProg + 4 * i, words[i]);
	}
}

void stage_list_element(MemorySpace& mem, u32 ea, u8 stall, u32 size, u32 ea_value)
{
	u8 element[8] = {stall, 0xFF, static_cast<u8>(size >> 8), static_cast<u8>(size),
	                 static_cast<u8>(ea_value >> 24), static_cast<u8>(ea_value >> 16),
	                 static_cast<u8>(ea_value >> 8), static_cast<u8>(ea_value)};
	std::memcpy(mem.ptr(ea), element, sizeof(element));
}

void expect_same(const char* tag, const SpuRunResult& i, const SpuRunResult& j, const SpuState& si,
                 const SpuState& sj)
{
	EXPECT_EQ(i.halted, j.halted) << tag;
	EXPECT_EQ(i.illegal, j.illegal) << tag;
	EXPECT_EQ(i.step_limit, j.step_limit) << tag;
	EXPECT_EQ(i.channel_wait, j.channel_wait) << tag;
	EXPECT_EQ(i.illegal_pc, j.illegal_pc) << tag;
	EXPECT_EQ(i.signal, j.signal) << tag;
	EXPECT_EQ(i.steps, j.steps) << tag;
	EXPECT_EQ(si.pc, sj.pc) << tag;
	EXPECT_EQ(si.halted, sj.halted) << tag;
	EXPECT_EQ(si.illegal, sj.illegal) << tag;
	EXPECT_EQ(si.illegal_pc, sj.illegal_pc) << tag;
	EXPECT_EQ(si.signal_code, sj.signal_code) << tag;
	EXPECT_EQ(si.interrupt_enabled, sj.interrupt_enabled) << tag;
	EXPECT_EQ(si.srr0, sj.srr0) << tag;
	EXPECT_EQ(si.event_status, sj.event_status) << tag;
	EXPECT_EQ(si.event_mask, sj.event_mask) << tag;
	EXPECT_EQ(si.event_count, sj.event_count) << tag;
	EXPECT_EQ(si.channel_wait_kind, sj.channel_wait_kind) << tag;
	for (u32 reg = 0; reg < 128; reg++)
	{
		for (u32 b = 0; b < 16; b++)
		{
			EXPECT_EQ(si.r[reg].byte(b), sj.r[reg].byte(b)) << tag << " r" << reg << "." << b;
		}
	}
	for (u32 i = 0; i < spu_ls_size; i++)
	{
		EXPECT_EQ(si.ls.data[i], sj.ls.data[i]) << tag << " ls@" << std::hex << i;
	}
}

// Seeds two independent states with identical non-deterministic contents.
void seed_states(SpuState& a, SpuState& b, const std::vector<u32>& words, u64 seed)
{
	std::mt19937_64 rng(seed);
	write_prog(a, words);
	write_prog(b, words);

	for (u32 reg = 0; reg < 128; reg++)
	{
		const u64 w = rng();
		const u32 x = static_cast<u32>(rng());
		a.r[reg].set_u64(0, w);
		a.r[reg].set_u64(1, x | (static_cast<u64>(rng()) << 32));
		b.r[reg] = a.r[reg];
	}
	a.pc = b.pc = kProg;
	a.halted = b.halted = false;
	a.illegal = b.illegal = false;
	a.illegal_pc = b.illegal_pc = 0;
	a.signal_code = b.signal_code = 0;
	a.interrupt_enabled = b.interrupt_enabled = false;
	a.srr0 = b.srr0 = 0;
}

// ---------------------------------------------------------------------------
// Instruction generators for the still-inlined subset only. Every emitted word
// decodes to a SpuOpcode the JIT can translate, so a random straight sequence
// exercises pure block execution; branches additionally stress the take /
// fall-through / stub machinery.
// ---------------------------------------------------------------------------

constexpr u32 stop_word()
{
	return 0x0; // STOP (signal code 0)
}

u32 gen_arith(std::mt19937_64& r)
{
	const u32 rt = r() % 128, ra = r() % 128, rb = r() % 128;
	const u32 imm16 = r() & 0xffff;
	const u32 imm18 = r() & 0x3ffff;
	const u32 imm10 = r() & 0x3ff;
	switch (r() % 26)
	{
	case 0: return enc_ri16(SpuOpcode::IL, rt, imm16);
	case 1: return enc_ri16(SpuOpcode::ILH, rt, imm16);
	case 2: return enc_ri16(SpuOpcode::ILHU, rt, imm16);
	case 3: return enc_ri(SpuOpcode::ILA, rt, imm18, 18);
	case 4: return enc_ri16(SpuOpcode::IOHL, rt, imm16);
	case 5: return enc_rri(SpuOpcode::AI, rt, ra, imm10, 10);
	case 6: return enc_rri(SpuOpcode::SFI, rt, ra, imm10, 10);
	case 7: return enc_rri(SpuOpcode::ANDI, rt, ra, imm10, 10);
	case 8: return enc_rri(SpuOpcode::ORI, rt, ra, imm10, 10);
	case 9: return enc_rri(SpuOpcode::XORI, rt, ra, imm10, 10);
	case 10: return enc_rri(SpuOpcode::CGTI, rt, ra, imm10, 10);
	case 11: return enc_rri(SpuOpcode::CLGTI, rt, ra, imm10, 10);
	case 12: return enc_rri(SpuOpcode::CEQI, rt, ra, imm10, 10);
	case 13: return enc3(SpuOpcode::A, rt, ra, rb);
	case 14: return enc3(SpuOpcode::SF, rt, ra, rb);
	case 15: return enc3(SpuOpcode::AND, rt, ra, rb);
	case 16: return enc3(SpuOpcode::OR, rt, ra, rb);
	case 17: return enc3(SpuOpcode::XOR, rt, ra, rb);
	case 18: return enc3(SpuOpcode::NAND, rt, ra, rb);
	case 19: return enc3(SpuOpcode::NOR, rt, ra, rb);
	case 20: return enc3(SpuOpcode::EQV, rt, ra, rb);
	case 21: return enc3(SpuOpcode::ANDC, rt, ra, rb);
	case 22: return enc3(SpuOpcode::ORC, rt, ra, rb);
	case 23: return enc3(SpuOpcode::CGT, rt, ra, rb);
	case 24: return enc3(SpuOpcode::CLGT, rt, ra, rb);
	default: return enc3(SpuOpcode::CEQ, rt, ra, rb);
	}
}

// 16-bit PIR-relative displacement (in words) from instruction `from` (EA
// kProg + 4*from_idx) to target instruction at `to_idx`.
u32 disp16_to(int from_idx, int to_idx)
{
	return static_cast<u32>((static_cast<s64>(to_idx) - static_cast<s64>(from_idx)) & 0xffff);
}

std::vector<u32> gen_straight(u64 seed, u32 n)
{
	std::mt19937_64 r(seed);
	std::vector<u32> out;
	out.reserve(n + 1);
	for (u32 i = 0; i < n; i++)
	{
		out.push_back(gen_arith(r));
	}
	out.push_back(stop_word());
	return out;
}

std::vector<u32> gen_branchy(u64 seed, u32 n)
{
	std::mt19937_64 r(seed);
	std::vector<u32> out;
	out.reserve(n + 1);
	for (u32 i = 0; i < n; i++)
	{
		const u32 pick = r() % 100;
		if (pick < 8)
		{
			const u32 target = r() % (n + 1);
			out.push_back(enc_ri16(SpuOpcode::BR, 0, disp16_to(static_cast<int>(i), static_cast<int>(target))));
		}
		else if (pick < 16)
		{
			const u32 rt = r() % 128;
			const u32 target = r() % (n + 1);
			const SpuOpcode op = pick < 12 ? SpuOpcode::BRZ
			                            : (pick < 14 ? SpuOpcode::BRNZ
			                                         : (pick < 15 ? SpuOpcode::BRHZ : SpuOpcode::BRHNZ));
			out.push_back(enc_ri16(op, rt, disp16_to(static_cast<int>(i), static_cast<int>(target))));
		}
		else if (pick < 20)
		{
			const u32 target = r() % (n + 1);
			const SpuOpcode op = pick < 18 ? SpuOpcode::BRA : SpuOpcode::BRSL;
			// Absolute (aa) form: target = (i16u << 2) & 0x3fffc, so pick the
			// i16u whose scaled value equals the instruction EA.
			out.push_back(enc_ri16(op, r() % 128, ((kProg + 4 * target) >> 2) & 0xffff));
		}
		else
		{
			out.push_back(gen_arith(r));
		}
	}
	out.push_back(stop_word());
	return out;
}

} // namespace

// ---------------------------------------------------------------------------
// Offset validation: the JIT hardcodes byte offsets into the SpuState spill
// image, so they must be pinned to the real member layout.
// ---------------------------------------------------------------------------

TEST(SpuJit, StateOffsetsAreExact)
{
	SpuState s;
	const u8* base = reinterpret_cast<const u8*>(&s);
	EXPECT_EQ(jit_off::ls, static_cast<u32>(reinterpret_cast<const u8*>(&s.ls) - base));
	EXPECT_EQ(jit_off::r, static_cast<u32>(reinterpret_cast<const u8*>(&s.r) - base));
	EXPECT_EQ(jit_off::pc, static_cast<u32>(reinterpret_cast<const u8*>(&s.pc) - base));
	EXPECT_EQ(jit_off::halted, static_cast<u32>(reinterpret_cast<const u8*>(&s.halted) - base));
	EXPECT_EQ(jit_off::illegal, static_cast<u32>(reinterpret_cast<const u8*>(&s.illegal) - base));
	EXPECT_EQ(jit_off::halted_by_halt,
	          static_cast<u32>(reinterpret_cast<const u8*>(&s.halted_by_halt) - base));
	EXPECT_EQ(jit_off::illegal_pc, static_cast<u32>(reinterpret_cast<const u8*>(&s.illegal_pc) - base));
	EXPECT_EQ(jit_off::signal_code, static_cast<u32>(reinterpret_cast<const u8*>(&s.signal_code) - base));
	EXPECT_EQ(jit_off::interrupt_enabled,
	          static_cast<u32>(reinterpret_cast<const u8*>(&s.interrupt_enabled) - base));
	EXPECT_EQ(jit_off::srr0, static_cast<u32>(reinterpret_cast<const u8*>(&s.srr0) - base));
}

// ---------------------------------------------------------------------------
// Fault handling: the JIT must reproduce the interpreter's fetch-side faults
// (misaligned / out-of-range) and its step budgeting exactly.
// ---------------------------------------------------------------------------

TEST(SpuJit, MisalignedFetchFaults)
{
	SpuState a;
	SpuState b;
	const auto words = gen_straight(7u, 3u);
	write_prog(a, words);
	a.pc = kProg + 2; // misaligned fetch
	write_prog(b, words);
	b.pc = kProg + 2;

	const auto ri = spu_run(a, 64);
	const auto rj = spu_run_jit(b, 64);
	expect_same("misaligned", ri, rj, a, b);
	EXPECT_TRUE(ri.illegal);
	EXPECT_EQ(kProg + 2, ri.illegal_pc);
	EXPECT_EQ(0u, ri.steps);
}

TEST(SpuJit, OutOfRangeFetchFaults)
{
	SpuState a;
	SpuState b;
	const auto words = gen_straight(7u, 3u);
	write_prog(a, words);
	a.pc = 0x14000000; // beyond the 256 KiB local store
	write_prog(b, words);
	b.pc = 0x14000000;

	const auto ri = spu_run(a, 64);
	const auto rj = spu_run_jit(b, 64);
	expect_same("ooth", ri, rj, a, b);
	EXPECT_TRUE(ri.illegal);
	EXPECT_EQ(0x14000000u, ri.illegal_pc);
	EXPECT_EQ(0u, ri.steps);
}

// ---------------------------------------------------------------------------
// Step-limit sweep across the block/interpreter boundary.
// ---------------------------------------------------------------------------

TEST(SpuJit, StepLimitSweep)
{
	// 5 inlined instructions then STOP (interpreter single step that halts).
	const std::vector<u32> prog = {enc_rri(SpuOpcode::AI, 3, 3, 1, 10), enc_rri(SpuOpcode::AI, 4, 4, 2, 10),
	                               enc_ri16(SpuOpcode::IL, 5, 0x1234), enc3(SpuOpcode::A, 6, 3, 4),
	                               enc_rri(SpuOpcode::CEQI, 7, 5, 0x1234, 10), stop_word()};
	for (u32 lim = 0; lim <= 9; lim++)
	{
		SpuState a;
		SpuState b;
		write_prog(a, prog);
		write_prog(b, prog);
		a.pc = b.pc = kProg;
		a.halted = b.halted = false;
		a.illegal = b.illegal = false;

		const auto ri = spu_run(a, lim);
		const auto rj = spu_run_jit(b, lim);
		expect_same("sweep", ri, rj, a, b);
		EXPECT_EQ(std::min(lim, 6u), ri.steps) << "lim=" << lim;
		EXPECT_EQ(lim < 6u, ri.step_limit) << "lim=" << lim;
		EXPECT_EQ(lim >= 6u, ri.halted) << "lim=" << lim;
	}
}

// ---------------------------------------------------------------------------
// Interpreter fallback for unsupported instructions (single-stepped).
// ---------------------------------------------------------------------------

TEST(SpuJit, UnsupportedFirstInstruction)
{
	// ah r1, r1, r2 (not in the inline subset) then supported instructions and
	// a STOP. The JIT must not build any block over the halfword add.
	const std::vector<u32> prog = {enc3(SpuOpcode::AH, 1, 1, 2), enc_rri(SpuOpcode::AI, 7, 7, 9, 10),
	                               stop_word()};
	for (u64 seed : {1u, 2u, 3u})
	{
		SpuState a;
		SpuState b;
		seed_states(a, b, prog, seed);
		const auto ri = spu_run(a, 64);
		const auto rj = spu_run_jit(b, 64);
		expect_same("unsupported-first", ri, rj, a, b);
		EXPECT_TRUE(ri.halted);
		EXPECT_EQ(3u, ri.steps);
	}
}

TEST(SpuJit, UnsupportedInMiddle)
{
	const std::vector<u32> prog = {enc_rri(SpuOpcode::AI, 2, 2, 5, 10), // block 1
	                               enc3(SpuOpcode::AH, 5, 6, 7),       // interpreter
	                               enc_rri(SpuOpcode::AI, 7, 7, 9, 10), // block 2
	                               stop_word()};
	for (u64 seed : {11u, 12u, 13u})
	{
		SpuState a;
		SpuState b;
		seed_states(a, b, prog, seed);
		const auto ri = spu_run(a, 64);
		const auto rj = spu_run_jit(b, 64);
		expect_same("unsupported-middle", ri, rj, a, b);
		EXPECT_TRUE(ri.halted);
	}
}

// ---------------------------------------------------------------------------
// Differential tests: identical seeded programs through both engines.
// ---------------------------------------------------------------------------

TEST(SpuJit, DifferentialStraightLine)
{
	for (u64 seed = 0; seed < 96; seed++)
	{
		const auto words = gen_straight(seed, 32 + (seed % 40));
		SpuState a;
		SpuState b;
		seed_states(a, b, words, seed);
		const auto ri = spu_run(a, 1ull << 22);
		const auto rj = spu_run_jit(b, 1ull << 22);
		expect_same("straight", ri, rj, a, b);
		EXPECT_TRUE(ri.halted) << "seed=" << seed;
		EXPECT_EQ(words.size(), ri.steps) << "seed=" << seed;
	}
}

// ---------------------------------------------------------------------------
// Branchy differential: taken branches, fall-throughs and loops across the
// JIT/interpreter boundary, checked by expect_same over the whole local store.
// ---------------------------------------------------------------------------

TEST(SpuJit, DifferentialBranches)
{
	for (u64 seed = 0; seed < 64; seed++)
	{
		const auto words = gen_branchy(seed, 24 + (seed % 32));
		SpuState a;
		SpuState b;
		seed_states(a, b, words, seed);
		const auto ri = spu_run(a, 1ull << 18);
		const auto rj = spu_run_jit(b, 1ull << 18);
		expect_same("branchy", ri, rj, a, b);
	}
}

TEST(SpuJit, DifferentialBranchesStepLimited)
{
	for (u64 seed = 0; seed < 64; seed++)
	{
		const auto words = gen_branchy(seed, 24 + (seed % 32));
		SpuState a;
		SpuState b;
		seed_states(a, b, words, seed);
		const u64 lim = 1 + (seed * 977) % 5000;
		const auto ri = spu_run(a, lim);
		const auto rj = spu_run_jit(b, lim);
		expect_same("branchy-limited", ri, rj, a, b);
		EXPECT_LE(ri.steps, lim) << "seed=" << seed;
	}
}

// ---------------------------------------------------------------------------
// A small count-to-5 loop that exercises the taken-branch exit stub and spans
// the JIT/interpreter boundary (STOP is not inlined).
// ---------------------------------------------------------------------------

TEST(SpuJit, CountLoopAcrossBoundary)
{
	// ai r3,r3,1 / clgti r4,r3,5 / brz r4,-2 / stop
	const std::vector<u32> prog = {enc_rri(SpuOpcode::AI, 3, 3, 1, 10), enc_rri(SpuOpcode::CLGTI, 4, 3, 5, 10),
	                               enc_ri16(SpuOpcode::BRZ, 4, 0xFFFE), stop_word()};
	for (u64 seed : {0u, 1u, 2u})
	{
		SpuState a;
		SpuState b;
		seed_states(a, b, prog, seed);
		a.r[3].set_u32(3, static_cast<u32>(seed));
		b.r[3].set_u32(3, static_cast<u32>(seed));
		const auto ri = spu_run(a, 1ull << 22);
		const auto rj = spu_run_jit(b, 1ull << 22);
		expect_same("countloop", ri, rj, a, b);
		EXPECT_TRUE(ri.halted) << "seed=" << seed;
		EXPECT_EQ(3u * (6u - seed) + 1u, ri.steps) << "seed=" << seed;
		EXPECT_EQ(6u, a.r[3].u32(3)) << "seed=" << seed;
	}
}

// ---------------------------------------------------------------------------
// Quadword load/store differential (byte order and addressing parity across
// the whole local store, checked by expect_same).
// ---------------------------------------------------------------------------

TEST(SpuJit, DifferentialLoadStore)
{
	const u32 scratch = 0x30000;
	const auto words = [&]() {
		std::vector<u32> v;
		v.push_back(enc_ri16(SpuOpcode::ILHU, 1, 3));                                     // r1 = 0x30000
		v.push_back(enc_ri16(SpuOpcode::IL, 2, 0x1234567));                                // data
		v.push_back(enc_rri(SpuOpcode::AI, 9, 9, 0, 10));                                  // r9 = 0
		v.push_back(enc_rri(SpuOpcode::STQD, 2, 1, (scratch + 0x20 - scratch) / 16, 10));  // stqd r2,2(r1)
		v.push_back(enc_rri(SpuOpcode::LQD, 3, 1, (scratch + 0x20 - scratch) / 16, 10));   // lqd r3,2(r1)
		v.push_back(enc3(SpuOpcode::CEQ, 4, 2, 3));                                        // mask if equal
		v.push_back(enc_ri16(SpuOpcode::LQA, 5, (scratch >> 2) & 0xffff));                 // lqa r5, 0x30000
		v.push_back(enc_ri16(SpuOpcode::IL, 6, 0xFFFFF));                                  // data
		v.push_back(enc_ri16(SpuOpcode::STQR, 6, ((scratch + 0x30 - (kProg + 0x20)) >> 2) & 0xffff)); // stqr
		v.push_back(enc_ri16(SpuOpcode::LQR, 7, ((scratch + 0x30 - (kProg + 0x24)) >> 2) & 0xffff));  // lqr
		v.push_back(enc3(SpuOpcode::LQX, 8, 1, 9));                                        // lqx r8, r1, r9 -> 0x30000
		v.push_back(stop_word());
		return v;
	}();

	for (u64 seed : {0u, 1u, 2u})
	{
		SpuState a;
		SpuState b;
		seed_states(a, b, words, seed);
		const auto ri = spu_run(a, 1ull << 22);
		const auto rj = spu_run_jit(b, 1ull << 22);
		expect_same("loadstore", ri, rj, a, b);
		EXPECT_TRUE(ri.halted) << "seed=" << seed;
	}
}

// ---------------------------------------------------------------------------
// Signed/unsigned parity spots for the value-compare instructions.
// ---------------------------------------------------------------------------

TEST(SpuJit, DifferentialSignedParity)
{
	const std::vector<u32> prog = {enc3(SpuOpcode::CGT, 3, 1, 2), enc3(SpuOpcode::CLGT, 4, 1, 2),
	                               enc_rri(SpuOpcode::CGTI, 5, 1, 0x1FF, 10),      // vs -1
	                               enc_rri(SpuOpcode::CLGTI, 6, 1, 0x1FF, 10),     // vs -1 unsigned
	                               enc_rri(SpuOpcode::CEQI, 7, 1, 0x1FF, 10),      // vs -1
	                               enc3(SpuOpcode::HEQ, 8, 1, 1),                  // halt when equal
	                               stop_word()};
	for (u64 seed : {0u, 1u, 2u, 3u})
	{
		SpuState a;
		SpuState b;
		seed_states(a, b, prog, seed);
		// Pin r1 to the two's-complement -1 so signed reads see -1 while the
		// unsigned ones read 0xFFFFFFFF.
		a.r[1].set_u32(3, 0xFFFFFFFFu);
		b.r[1].set_u32(3, 0xFFFFFFFFu);
		const auto ri = spu_run(a, 1ull << 22);
		const auto rj = spu_run_jit(b, 1ull << 22);
		expect_same("signed", ri, rj, a, b);
		EXPECT_TRUE(ri.halted) << "seed=" << seed;
	}
}

// ---------------------------------------------------------------------------
// Self-modifying code: a STQD rewrites a later block every pass, so the cached
// block at the patch site must be rebuilt (hash mismatch) on the next visit.
// Program layout (kProg = 0x10000, patch site = 0x10020):
//   0x10000 ilhu r1, 0x1            r1 = 0x10000
	//   0x10004 ai r2, r2, 1            counter++ (also run when branching back at 0x10000)
	//   0x10008 stqd r5, 0x2(r1)        store patch quad at 0x10020
	//   0x1000C ai r5, r5, 8            grow every patched immediate (word add)
	//   0x10010 clgti r6, r2, 4
	//   0x10014 brnz r6, <0x10020>
	//   0x10018 br <0x10004>            loop (keeps bypassing the ilhu)
	//   0x1001C br <0x10008>            dead slot
	//   0x10020 .. 0x1002C  patched quad: 4x AI r3,r3,<k> (all supported; k grows)
	//   0x10030 il r4, r4, 0
	//   0x10034 heqi r2, 6              halt on the 6th pass
	//   0x10038 br <0x10000>
// ---------------------------------------------------------------------------

TEST(SpuJit, SelfModifyingCodeRebuildsBlock)
{
	std::vector<u32> prog;
	prog.push_back(enc_ri16(SpuOpcode::ILHU, 1, 0x1));   // 0x10000
	prog.push_back(enc_rri(SpuOpcode::AI, 2, 2, 1, 10)); // 0x10004
	prog.push_back(enc_rri(SpuOpcode::STQD, 5, 1, 0x2, 10)); // 0x10008
	prog.push_back(enc_rri(SpuOpcode::AI, 5, 5, 8, 10)); // 0x1000C
	prog.push_back(enc_rri(SpuOpcode::CLGTI, 6, 2, 4, 10)); // 0x10010
	prog.push_back(enc_ri16(SpuOpcode::BRNZ, 6, ((0x10020 - 0x10014) >> 2) & 0xffff)); // 0x10014
	prog.push_back(enc_ri16(SpuOpcode::BR, 0, ((0x10004 - 0x10018) >> 2) & 0xffff));   // 0x10018
	prog.push_back(enc_ri16(SpuOpcode::BR, 0, ((0x10008 - 0x1001C) >> 2) & 0xffff));   // 0x1001C
	// patch site (4 words overwritten by stqd each pass)
	prog.push_back(enc_rri(SpuOpcode::AI, 3, 3, 1, 10));   // 0x10020 word 0
	prog.push_back(enc_rri(SpuOpcode::AI, 3, 3, 2, 10));   // 0x10024 word 1
	prog.push_back(enc_rri(SpuOpcode::AI, 3, 3, 14, 10));  // 0x10028 word 2
	prog.push_back(enc_rri(SpuOpcode::AI, 3, 3, 15, 10));  // 0x1002C word 3
	prog.push_back(enc_ri16(SpuOpcode::IL, 4, 0));         // 0x10030
	prog.push_back(enc_rri(SpuOpcode::HEQI, 2, 2, 6, 10)); // 0x10034 halt when counter hits 6
	prog.push_back(enc_ri16(SpuOpcode::BR, 0, ((0x10000 - 0x10038) >> 2) & 0xffff));   // 0x10038

	for (u64 seed : {0u, 1u, 2u})
	{
		SpuState a;
		SpuState b;
		seed_states(a, b, prog, seed);
		// r5 = the four patch AI immediates (1, 2, 14, 15) before any growth.
		a.r[5].set_u32(0, 1);
		a.r[5].set_u32(1, 2);
		a.r[5].set_u32(2, 14);
		a.r[5].set_u32(3, 15);
		b.r[5] = a.r[5];
		// The halt depends on the AI counter heading for exactly HEQI 6, so
		// seed the counter at zero for both engines rather than at random.
		a.r[2].set_u32(0, 0);
		a.r[2].set_u32(1, 0);
		a.r[2].set_u32(2, 0);
		a.r[2].set_u32(3, 0);
		b.r[2] = a.r[2];
		a.srr0 = b.srr0 = 0;

		const auto ri = spu_run(a, 1ull << 22);
		const auto rj = spu_run_jit(b, 1ull << 22);
		expect_same("selfmod", ri, rj, a, b);
		EXPECT_TRUE(ri.halted) << "seed=" << seed;
		EXPECT_EQ(5u, a.r[2].u32(3)) << "seed=" << seed;
		// r5 grew +8 once per pass; word3 was seeded 15 and 5 passes ran.
		EXPECT_EQ(15u + 40u, a.r[5].u32(3)) << "seed=" << seed;
	}
}

// ---------------------------------------------------------------------------
// Halt-if instructions (HGT/HLGT/HEQ and the immediate forms) integrated into
// a small straight-line program: they must set the halted flag and consume
// exactly one step, matching the interpreter.
// ---------------------------------------------------------------------------

TEST(SpuJit, HaltConditionParity)
{
	const std::vector<u32> prog = {enc3(SpuOpcode::HLGT, 3, 1, 2),        // halt if u32(1) > u32(2)
	                               enc_rri(SpuOpcode::HGTI, 3, 1, 7, 10), // halt if s32(1) > 7
	                               enc3(SpuOpcode::HGT, 3, 2, 1),         // halt if s32(2) > s32(1)
	                               enc_rri(SpuOpcode::HEQI, 3, 1, 7, 10), // halt if r1 == 7
	                               stop_word()};
	for (u64 seed : {0u, 1u, 2u})
	{
		SpuState a;
		SpuState b;
		seed_states(a, b, prog, seed);
		// r1.word3 = 1, r2.word3 = 7 â†’ the first four halt-conditions are all
		// false, and the 3rd instruction (s32 7 > s32 1) is what halts.
		a.r[1].set_u32(3, 1);
		a.r[2].set_u32(3, 7);
		b.r[1].set_u32(3, 1);
		b.r[2].set_u32(3, 7);
		const auto ri = spu_run(a, 64);
		const auto rj = spu_run_jit(b, 64);
		expect_same("halt", ri, rj, a, b);
		EXPECT_TRUE(ri.halted) << "seed=" << seed;
		EXPECT_EQ(3u, ri.steps) << "seed=" << seed;
		EXPECT_EQ(kProg + 4 * 3u, a.pc) << "seed=" << seed;
	}
}

TEST(SpuJit, ChannelWaitParity)
{
	const std::vector<u32> prog = {enc3(SpuOpcode::RDCH, 3, spuch::IN_MAILBOX, 0),
	                               opcode_field(SpuOpcode::NOP) << 21, stop_word()};
	SpuState a;
	SpuState b;
	write_prog(a, prog);
	write_prog(b, prog);
	a.pc = kProg;
	b.pc = kProg;

	const SpuRunResult ri = spu_run(a, 16);
	const SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("wait", ri, rj, a, b);
	EXPECT_TRUE(ri.channel_wait);
	EXPECT_EQ(0u, ri.steps);
	EXPECT_EQ(kProg, a.pc);

	ASSERT_TRUE(a.push_in_mailbox(0x12345678u));
	ASSERT_TRUE(b.push_in_mailbox(0x12345678u));
	const SpuRunResult ri2 = spu_run(a, 16);
	const SpuRunResult rj2 = spu_run_jit(b, 16);
	expect_same("wake", ri2, rj2, a, b);
	EXPECT_FALSE(ri2.channel_wait);
	EXPECT_TRUE(ri2.halted);
	EXPECT_EQ(3u, ri2.steps);
	EXPECT_EQ(0x12345678u, a.r[3].u32(3));
}

TEST(SpuJit, SignalNotifyChannelWaitParity)
{
	const std::vector<u32> prog = {enc3(SpuOpcode::RDCH, 3, spuch::SIG_NOTIFY_1, 0),
	                               opcode_field(SpuOpcode::NOP) << 21, stop_word()};
	SpuState a;
	SpuState b;
	write_prog(a, prog);
	write_prog(b, prog);
	a.pc = kProg;
	b.pc = kProg;
	a.r[3].set_u32(3, 0xDEADBEEFu);
	b.r[3].set_u32(3, 0xDEADBEEFu);

	const SpuRunResult ri = spu_run(a, 16);
	const SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("snr-wait", ri, rj, a, b);
	EXPECT_TRUE(ri.channel_wait);
	EXPECT_EQ(0u, ri.steps);
	EXPECT_EQ(SpuChannelWaitKind::SigNotify1, a.channel_wait_kind);

	a.set_signal_notify(false, 0x12345678u);
	b.set_signal_notify(false, 0x12345678u);
	const SpuRunResult ri2 = spu_run(a, 16);
	const SpuRunResult rj2 = spu_run_jit(b, 16);
	expect_same("snr-wake", ri2, rj2, a, b);
	EXPECT_FALSE(ri2.channel_wait);
	EXPECT_TRUE(ri2.halted);
	EXPECT_EQ(3u, ri2.steps);
	EXPECT_EQ(0x12345678u, a.r[3].u32(3));
	EXPECT_FALSE(a.sig_notify_1_ready);
	EXPECT_NE(a.event_status & spevent::SIGNAL_1, 0u);
}

TEST(SpuJit, DifferentialSignalNotifyConfigOr)
{
	const std::vector<u32> prog = {enc3(SpuOpcode::WRCH, 3, spuch::MFC_LSA, 0),
	                               enc3(SpuOpcode::WRCH, 4, spuch::MFC_SIZE, 0),
	                               enc3(SpuOpcode::WRCH, 5, spuch::MFC_EAL, 0),
	                               enc3(SpuOpcode::WRCH, 6, spuch::MFC_CMD, 0),
	                               enc3(SpuOpcode::WRCH, 7, spuch::EVENT_ACK, 0),
	                               enc3(SpuOpcode::WRCH, 9, spuch::MFC_LSA, 0),
	                               enc3(SpuOpcode::WRCH, 4, spuch::MFC_SIZE, 0),
	                               enc3(SpuOpcode::WRCH, 5, spuch::MFC_EAL, 0),
	                               enc3(SpuOpcode::WRCH, 6, spuch::MFC_CMD, 0),
	                               enc3(SpuOpcode::RDCH, 8, spuch::SIG_NOTIFY_1, 0), opcode_field(SpuOpcode::NOP) << 21,
	                               stop_word()};
	SpuState a;
	SpuState b;
	for (SpuState* s : {&a, &b})
	{
		write_prog(*s, prog);
		s->pc = kProg;
		s->snr_config = 1ull;
		s->ls.write_word(0x1000, 0xF0F00000u);
		s->ls.write_word(0x1100, 0x00005555u);
		s->r[3] = VRegBuilder().w3(0x1000);
		s->r[4] = VRegBuilder().w3(4);
		s->r[5] = VRegBuilder().w3(0xE005400Cu);
		s->r[6] = VRegBuilder().w3(mfccmd::SNDSIG);
		s->r[7] = VRegBuilder().w3(spevent::SIGNAL_1);
		s->r[9] = VRegBuilder().w3(0x1100);
	}

	const SpuRunResult ri = spu_run(a, 32);
	const SpuRunResult rj = spu_run_jit(b, 32);
	expect_same("snr-config-or", ri, rj, a, b);
	EXPECT_TRUE(ri.halted);
	EXPECT_FALSE(ri.channel_wait);
	EXPECT_EQ(12u, ri.steps);
	EXPECT_EQ(0xF0F05555u, a.r[8].u32(3));
	EXPECT_EQ(0xF0F05555u, b.r[8].u32(3));
	EXPECT_EQ(a.event_status & spevent::SIGNAL_1, 0u);
	EXPECT_EQ(b.event_status & spevent::SIGNAL_1, 0u);
}

TEST(SpuJit, OutboundChannelWaitParity)
{
	const std::vector<u32> prog = {enc3(SpuOpcode::WRCH, 3, spuch::OUT_MAILBOX, 0),
	                               opcode_field(SpuOpcode::NOP) << 21, stop_word()};
	SpuState a;
	SpuState b;
	write_prog(a, prog);
	write_prog(b, prog);
	a.pc = kProg;
	b.pc = kProg;
	ASSERT_TRUE(a.push_out_mailbox(0xCAFEBABEu));
	ASSERT_TRUE(b.push_out_mailbox(0xCAFEBABEu));
	a.r[3].set_u32(3, 0x11111111u);
	b.r[3].set_u32(3, 0x11111111u);

	const SpuRunResult ri = spu_run(a, 16);
	const SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("out-wait", ri, rj, a, b);
	EXPECT_TRUE(ri.channel_wait);
	EXPECT_EQ(0u, ri.steps);
	EXPECT_EQ(kProg, a.pc);

	u32 ai = 0;
	u32 aj = 0;
	ASSERT_TRUE(a.pop_out_mailbox(ai));
	ASSERT_TRUE(b.pop_out_mailbox(aj));
	EXPECT_EQ(ai, aj);
	const SpuRunResult ri2 = spu_run(a, 16);
	const SpuRunResult rj2 = spu_run_jit(b, 16);
	expect_same("out-wake", ri2, rj2, a, b);
	EXPECT_FALSE(ri2.channel_wait);
	EXPECT_TRUE(ri2.halted);
	EXPECT_EQ(3u, ri2.steps);
	EXPECT_EQ(a.out_mbox[0], b.out_mbox[0]);
	EXPECT_EQ(0x11111111u, a.out_mbox[0]);
}

TEST(SpuJit, EventRedispatchParity)
{
	const u32 vector = kProg + 0x80;
	SpuState a;
	SpuState b;
	for (SpuState* s : {&a, &b})
	{
		s->ls.write_word(0x00, enc_ri16(SpuOpcode::BRA, 0, vector >> 2));
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::EVENT_MASK_W, 0), 6u});
		s->ls.write_word(vector, 8u);
		s->event_status = spevent::SIGNAL_1;
		s->event_mask = 0;
		s->event_count = false;
		s->interrupt_enabled = true;
		s->r[3] = VRegBuilder().w3(spevent::SIGNAL_1);
		s->pc = kProg;
	}

	const SpuRunResult ri = spu_run(a, 16);
	const SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("event-redispatch", ri, rj, a, b);
	EXPECT_EQ(8u, ri.signal);
	EXPECT_EQ(kProg + 4, a.srr0);
	EXPECT_EQ(vector + 4, a.pc);
	EXPECT_FALSE(a.interrupt_enabled);
	EXPECT_TRUE(a.event_count);
}

TEST(SpuJit, MfcCommandRedispatchParity)
{
	const u32 vector = kProg + 0x80;
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	u8 pat[16];
	for (u32 i = 0; i < 16; i++)
	{
		pat[i] = static_cast<u8>(0xA0 + i);
	}

	for (SpuState* s : {&a, &b})
	{
		s->attach_memory(s == &a ? &ma : &mb);
		s->ls.copy_in(0x1000, pat, 16);
		s->ls.write_word(0x00, enc_ri16(SpuOpcode::BRA, 0, vector >> 2));
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::MFC_LSA, 0),
		                enc3(SpuOpcode::WRCH, 4, spuch::MFC_EAL, 0),
		                enc3(SpuOpcode::WRCH, 5, spuch::MFC_SIZE, 0),
		                enc3(SpuOpcode::WRCH, 6, spuch::MFC_CMD, 0), 6u});
		s->ls.write_word(vector, 8u);
		s->r[3] = VRegBuilder().w3(0x1000);
		s->r[4] = VRegBuilder().w3(0xE005400Cu);
		s->r[5] = VRegBuilder().w3(4);
		s->r[6] = VRegBuilder().w3(mfccmd::SNDSIG);
		s->event_mask = spevent::SIGNAL_1;
		s->interrupt_enabled = true;
		s->pc = kProg;
	}

	const SpuRunResult ri = spu_run(a, 16);
	const SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("mfc-redispatch", ri, rj, a, b);
	EXPECT_EQ(8u, ri.signal);
	EXPECT_EQ(kProg + 0x10, a.srr0);
	EXPECT_EQ(vector + 4, a.pc);
	EXPECT_FALSE(a.interrupt_enabled);
	EXPECT_NE(a.event_status & spevent::SIGNAL_1, 0u);
	EXPECT_TRUE(a.sig_notify_1_ready);
	EXPECT_EQ(a.sig_notify_1, 0xA0A1A2A3u);
}

TEST(SpuJit, TagMaskWriteParity)
{
	SpuState a;
	SpuState b;
	for (SpuState* s : {&a, &b})
	{
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::MFC_WR_TAG_MASK, 0), 6u});
		s->r[3] = VRegBuilder().w3(0x3u);
		s->mfc_tag_update = mfctag::UPDATE_ALL;
		s->mfc_tag_completed = 0x3u;
		s->pc = kProg;
	}

	const SpuRunResult ri = spu_run(a, 16);
	const SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("tag-mask-write", ri, rj, a, b);
	EXPECT_TRUE(a.mfc_tag_stat_valid);
	EXPECT_TRUE(b.mfc_tag_stat_valid);
	EXPECT_EQ(a.mfc_tag_stat, 0x3u);
	EXPECT_EQ(b.mfc_tag_stat, 0x3u);
	EXPECT_EQ(a.mfc_tag_completed, 0x3u);
	EXPECT_EQ(b.mfc_tag_completed, 0x3u);
	EXPECT_EQ(a.mfc_tag_update, mfctag::UPDATE_IMMEDIATE);
	EXPECT_EQ(b.mfc_tag_update, mfctag::UPDATE_IMMEDIATE);
	EXPECT_EQ(a.event_status, 0u);
	EXPECT_EQ(b.event_status, 0u);
}

TEST(SpuJit, InvalidTagUpdateParity)
{
	SpuState a;
	SpuState b;
	for (SpuState* s : {&a, &b})
	{
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::MFC_WR_TAG_UPDATE, 0),
		                enc3(SpuOpcode::WRCH, 4, spuch::MFC_WR_TAG_MASK, 0), 6u});
		s->r[3] = VRegBuilder().w3(3u);
		s->r[4] = VRegBuilder().w3(0x10u);
		s->mfc_tag_update = mfctag::UPDATE_ANY;
		s->mfc_tag_completed = 0x8u;
		s->pc = kProg;
	}

	const SpuRunResult ri = spu_run(a, 16);
	const SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("invalid-tag-update", ri, rj, a, b);
	EXPECT_TRUE(a.mfc_tag_stat_valid);
	EXPECT_TRUE(b.mfc_tag_stat_valid);
	EXPECT_EQ(a.mfc_tag_stat, 0x8u);
	EXPECT_EQ(b.mfc_tag_stat, 0x8u);
	EXPECT_EQ(a.mfc_tag_update, mfctag::UPDATE_IMMEDIATE);
	EXPECT_EQ(b.mfc_tag_update, mfctag::UPDATE_IMMEDIATE);
}

TEST(SpuJit, TagStatRdchBlockParity)
{
	SpuState a;
	SpuState b;
	for (SpuState* s : {&a, &b})
	{
		write_prog(*s, {enc3(SpuOpcode::RDCH, 3, spuch::MFC_RD_TAG_STAT, 0), 6u});
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 4);
	SpuRunResult rj = spu_run_jit(b, 4);
	expect_same("tag-stat-block", ri, rj, a, b);
	EXPECT_TRUE(ri.channel_wait);
	EXPECT_TRUE(rj.channel_wait);
	EXPECT_TRUE(a.channel_waiting(SpuChannelWaitKind::TagStat));
	EXPECT_TRUE(b.channel_waiting(SpuChannelWaitKind::TagStat));

	spu_write_channel(a, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_IMMEDIATE);
	spu_write_channel(b, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_IMMEDIATE);
	ri = spu_run(a, 4);
	rj = spu_run_jit(b, 4);
	expect_same("tag-stat-wake", ri, rj, a, b);
	EXPECT_EQ(a.r[3].u32(3), 0u);
	EXPECT_EQ(b.r[3].u32(3), 0u);
	EXPECT_FALSE(a.mfc_tag_stat_valid);
	EXPECT_FALSE(b.mfc_tag_stat_valid);
}

TEST(SpuJit, DifferentialAsyncTagStatRdchDrain)
{
	const u8 pat[16] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
	                    0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F};
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		s->ls.copy_in(0x1000, pat, sizeof(pat));
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::MFC_WR_TAG_UPDATE, 0),
		                enc3(SpuOpcode::WRCH, 4, spuch::MFC_LSA, 0),
		                enc3(SpuOpcode::WRCH, 5, spuch::MFC_EAL, 0),
		                enc3(SpuOpcode::WRCH, 6, spuch::MFC_SIZE, 0),
		                enc3(SpuOpcode::WRCH, 7, spuch::MFC_TAGID, 0),
		                enc3(SpuOpcode::WRCH, 8, spuch::MFC_CMD, 0),
		                enc3(SpuOpcode::RDCH, 9, spuch::MFC_RD_TAG_STAT, 0), 6u});
		s->mfc_async_enabled = true;
		s->r[3] = VRegBuilder().w3(mfctag::UPDATE_ANY);
		s->r[4] = VRegBuilder().w3(0x1000);
		s->r[5] = VRegBuilder().w3(0x00100000);
		s->r[6] = VRegBuilder().w3(16);
		s->r[7] = VRegBuilder().w3(3);
		s->r[8] = VRegBuilder().w3(mfccmd::PUT);
		s->pc = kProg;
	}

	const SpuRunResult ri = spu_run(a, 16);
	const SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("async-tag-stat-drain", ri, rj, a, b);
	EXPECT_TRUE(ri.halted);
	EXPECT_FALSE(ri.channel_wait);
	EXPECT_EQ(8u, ri.steps);
	EXPECT_EQ(1u << 3, a.r[9].u32(3));
	EXPECT_EQ(1u << 3, b.r[9].u32(3));
	EXPECT_EQ(spu_pending_mfc_count(a), 0u);
	EXPECT_EQ(spu_pending_mfc_count(b), 0u);
	EXPECT_FALSE(a.mfc_tag_stat_valid);
	EXPECT_FALSE(b.mfc_tag_stat_valid);
	EXPECT_EQ(std::memcmp(ma.cptr(0x00100000), pat, sizeof(pat)), 0);
	EXPECT_EQ(std::memcmp(mb.cptr(0x00100000), pat, sizeof(pat)), 0);
	EXPECT_EQ(std::memcmp(ma.cptr(0x00100000), mb.cptr(0x00100000), sizeof(pat)), 0);
}

TEST(SpuJit, DifferentialAsyncRunDrain)
{
	const u8 pat[16] = {0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27,
	                    0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F};
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		s->ls.copy_in(0x1000, pat, sizeof(pat));
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::MFC_WR_TAG_UPDATE, 0),
		                enc3(SpuOpcode::WRCH, 4, spuch::MFC_LSA, 0),
		                enc3(SpuOpcode::WRCH, 5, spuch::MFC_EAL, 0),
		                enc3(SpuOpcode::WRCH, 6, spuch::MFC_SIZE, 0),
		                enc3(SpuOpcode::WRCH, 7, spuch::MFC_TAGID, 0),
		                enc3(SpuOpcode::WRCH, 8, spuch::MFC_CMD, 0),
		                opcode_field(SpuOpcode::NOP) << 21, 6u});
		s->mfc_async_enabled = true;
		s->r[3] = VRegBuilder().w3(mfctag::UPDATE_ANY);
		s->r[4] = VRegBuilder().w3(0x1000);
		s->r[5] = VRegBuilder().w3(0x00100000);
		s->r[6] = VRegBuilder().w3(16);
		s->r[7] = VRegBuilder().w3(3);
		s->r[8] = VRegBuilder().w3(mfccmd::PUT);
		s->pc = kProg;
	}

	const SpuRunResult ri = spu_run(a, 16);
	const SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("async-run-drain", ri, rj, a, b);
	EXPECT_TRUE(ri.halted);
	EXPECT_FALSE(ri.channel_wait);
	EXPECT_EQ(8u, ri.steps);
	EXPECT_EQ(spu_pending_mfc_count(a), 0u);
	EXPECT_EQ(spu_pending_mfc_count(b), 0u);
	EXPECT_TRUE(a.mfc_tag_stat_valid);
	EXPECT_TRUE(b.mfc_tag_stat_valid);
	EXPECT_EQ(1u << 3, a.mfc_tag_stat);
	EXPECT_EQ(1u << 3, b.mfc_tag_stat);
	EXPECT_EQ(std::memcmp(ma.cptr(0x00100000), pat, sizeof(pat)), 0);
	EXPECT_EQ(std::memcmp(mb.cptr(0x00100000), pat, sizeof(pat)), 0);
	EXPECT_EQ(std::memcmp(ma.cptr(0x00100000), mb.cptr(0x00100000), sizeof(pat)), 0);
}

TEST(SpuJit, DifferentialStalledListFenceGate)
{
	const u8 pat[16] = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7,
	                    0xC8, 0xC9, 0xCA, 0xCB, 0xCC, 0xCD, 0xCE, 0xCF};
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		s->ls.copy_in(0x1000, pat, sizeof(pat));
		spu_write_channel(*s, spuch::MFC_LSA, 0x1000);
		spu_write_channel(*s, spuch::MFC_EAL, 0x00100000);
		spu_write_channel(*s, spuch::MFC_SIZE, 16);
		spu_write_channel(*s, spuch::MFC_TAGID, 2);
		spu_write_channel(*s, spuch::MFC_CMD, mfccmd::PUT);
		stage_list_element(mem, 0x5000, 0x80, 16, 0x00100020);
		stage_list_element(mem, 0x5008, 0, 16, 0x00100030);
		s->ls.copy_in(0x3000, pat, sizeof(pat));
		spu_write_channel(*s, spuch::MFC_LSA, 0x3000);
		spu_write_channel(*s, spuch::MFC_EAL, 0x5000);
		spu_write_channel(*s, spuch::MFC_SIZE, 16);
		spu_write_channel(*s, spuch::MFC_TAGID, 2);
		spu_write_channel(*s, spuch::MFC_CMD, mfccmd::PUTL);
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::MFC_WR_TAG_UPDATE, 0), 6u});
		s->r[3] = VRegBuilder().w3(mfctag::UPDATE_ANY);
		s->pc = kProg;
	}
	ASSERT_TRUE(a.mfc_list_stalled);
	ASSERT_TRUE(b.mfc_list_stalled);

	const SpuRunResult ri = spu_run(a, 16);
	const SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("stalled-list-fence-gate", ri, rj, a, b);
	EXPECT_TRUE(ri.halted);
	EXPECT_EQ(2u, ri.steps);
	EXPECT_FALSE(a.mfc_tag_stat_valid);
	EXPECT_FALSE(b.mfc_tag_stat_valid);
	EXPECT_TRUE(a.mfc_list_stalled);
	EXPECT_TRUE(b.mfc_list_stalled);

	spu_write_channel(a, spuch::MFC_WR_LIST_STALL_ACK, 2);
	spu_write_channel(b, spuch::MFC_WR_LIST_STALL_ACK, 2);
	EXPECT_EQ(a.mfc_tag_stat_valid, b.mfc_tag_stat_valid);
	EXPECT_EQ(a.mfc_tag_stat, b.mfc_tag_stat);
	EXPECT_EQ(a.mfc_tag_completed, b.mfc_tag_completed);
	EXPECT_EQ(a.mfc_tag_stat, 1u << 2);
	EXPECT_FALSE(a.mfc_list_stalled);
	EXPECT_FALSE(b.mfc_list_stalled);
	EXPECT_EQ(std::memcmp(ma.cptr(0x00100020), pat, sizeof(pat)), 0);
	EXPECT_EQ(std::memcmp(mb.cptr(0x00100020), pat, sizeof(pat)), 0);
}

TEST(SpuJit, DifferentialBarrierResidencyDrain)
{
	const u8 pat[16] = {0xD0, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7,
	                    0xD8, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF};
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		s->mfc_tag_completed = 1u << 2;
		stage_list_element(mem, 0x5000, 0x80, 16, 0x00100000);
		stage_list_element(mem, 0x5008, 0, 16, 0x00100010);
		s->ls.copy_in(0x3000, pat, sizeof(pat));
		spu_write_channel(*s, spuch::MFC_LSA, 0x3000);
		spu_write_channel(*s, spuch::MFC_EAL, 0x5000);
		spu_write_channel(*s, spuch::MFC_SIZE, 16);
		spu_write_channel(*s, spuch::MFC_TAGID, 2);
		spu_write_channel(*s, spuch::MFC_CMD, mfccmd::PUTL);
		spu_write_channel(*s, spuch::MFC_LSA, 0);
		spu_write_channel(*s, spuch::MFC_EAL, 0);
		spu_write_channel(*s, spuch::MFC_SIZE, 0);
		spu_write_channel(*s, spuch::MFC_TAGID, 3);
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::MFC_CMD, 0),
		                enc3(SpuOpcode::WRCH, 4, spuch::MFC_WR_TAG_UPDATE, 0), 6u});
		s->r[3] = VRegBuilder().w3(mfccmd::BARRIER_CMD);
		s->r[4] = VRegBuilder().w3(mfctag::UPDATE_ANY);
		s->pc = kProg;
	}
	ASSERT_TRUE(a.mfc_list_stalled);
	ASSERT_TRUE(b.mfc_list_stalled);

	const SpuRunResult ri = spu_run(a, 16);
	const SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("barrier-residency-drain", ri, rj, a, b);
	EXPECT_TRUE(ri.halted);
	EXPECT_EQ(3u, ri.steps);
	EXPECT_EQ(a.mfc_size, b.mfc_size);
	EXPECT_EQ(a.mfc_size, 2u);
	EXPECT_FALSE(a.mfc_tag_stat_valid);
	EXPECT_FALSE(b.mfc_tag_stat_valid);

	spu_write_channel(a, spuch::MFC_WR_LIST_STALL_ACK, 2);
	spu_write_channel(b, spuch::MFC_WR_LIST_STALL_ACK, 2);
	EXPECT_EQ(spu_progress_mfc(a, 1), 1u);
	EXPECT_EQ(spu_progress_mfc(b, 1), 1u);
	EXPECT_EQ(a.mfc_size, b.mfc_size);
	EXPECT_EQ(a.mfc_size, 0u);
	EXPECT_EQ(a.mfc_tag_stat_valid, b.mfc_tag_stat_valid);
	EXPECT_EQ(a.mfc_tag_stat, b.mfc_tag_stat);
	EXPECT_EQ(a.mfc_tag_stat, (1u << 2) | (1u << 3));
	EXPECT_EQ(std::memcmp(ma.cptr(0x00100000), pat, sizeof(pat)), 0);
	EXPECT_EQ(std::memcmp(mb.cptr(0x00100000), pat, sizeof(pat)), 0);
}

TEST(SpuJit, DifferentialAsyncMfcStatusReadDrain)
{
	const u8 pat[16] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
	                    0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F};
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		s->ls.copy_in(0x1000, pat, sizeof(pat));
		s->mfc_async_enabled = true;
		s->mfc_stall_stat_valid = true;
		s->mfc_stall_stat = 1u << 2;
		s->mfc_atomic_stat_valid = true;
		s->mfc_atomic_stat = mfcatomic::GETLLAR_SUCCESS;
		spu_write_channel(*s, spuch::MFC_WR_TAG_MASK, 0xA5u);
		spu_write_channel(*s, spuch::MFC_LSA, 0x1000);
		spu_write_channel(*s, spuch::MFC_EAL, 0x00100000);
		spu_write_channel(*s, spuch::MFC_SIZE, 16);
		spu_write_channel(*s, spuch::MFC_TAGID, 3);
		spu_write_channel(*s, spuch::MFC_CMD, mfccmd::PUT);
		write_prog(*s, {enc3(SpuOpcode::RDCH, 3, spuch::MFC_RD_LIST_STALL, 0),
		                enc3(SpuOpcode::RDCH, 4, spuch::MFC_RD_ATOMIC_STAT, 0),
		                enc3(SpuOpcode::RDCH, 5, spuch::MFC_RD_TAG_MASK, 0), 6u});
		s->pc = kProg;
	}
	ASSERT_EQ(spu_pending_mfc_count(a), 1u);
	ASSERT_EQ(spu_pending_mfc_count(b), 1u);

	const SpuRunResult ri = spu_run(a, 16);
	const SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("async-mfc-status-drain", ri, rj, a, b);
	EXPECT_TRUE(ri.halted);
	EXPECT_FALSE(ri.channel_wait);
	EXPECT_EQ(4u, ri.steps);
	EXPECT_EQ(1u << 2, a.r[3].u32(3));
	EXPECT_EQ(1u << 2, b.r[3].u32(3));
	EXPECT_EQ(mfcatomic::GETLLAR_SUCCESS, a.r[4].u32(3));
	EXPECT_EQ(mfcatomic::GETLLAR_SUCCESS, b.r[4].u32(3));
	EXPECT_EQ(0xA5u, a.r[5].u32(3));
	EXPECT_EQ(0xA5u, b.r[5].u32(3));
	EXPECT_EQ(spu_pending_mfc_count(a), 0u);
	EXPECT_EQ(spu_pending_mfc_count(b), 0u);
	EXPECT_EQ(std::memcmp(ma.cptr(0x00100000), pat, sizeof(pat)), 0);
	EXPECT_EQ(std::memcmp(mb.cptr(0x00100000), pat, sizeof(pat)), 0);
}

TEST(SpuJit, EventStatRdchBlockParity)
{
	SpuState a;
	SpuState b;
	for (SpuState* s : {&a, &b})
	{
		write_prog(*s, {enc3(SpuOpcode::RDCH, 3, spuch::EVENT_STAT, 0), 6u});
		s->event_mask = spevent::SIGNAL_1;
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 4);
	SpuRunResult rj = spu_run_jit(b, 4);
	expect_same("event-stat-block", ri, rj, a, b);
	EXPECT_TRUE(ri.channel_wait);
	EXPECT_TRUE(rj.channel_wait);
	EXPECT_TRUE(a.channel_waiting(SpuChannelWaitKind::EventStat));
	EXPECT_TRUE(b.channel_waiting(SpuChannelWaitKind::EventStat));

	a.set_event(spevent::SIGNAL_1);
	b.set_event(spevent::SIGNAL_1);
	ri = spu_run(a, 4);
	rj = spu_run_jit(b, 4);
	expect_same("event-stat-wake", ri, rj, a, b);
	EXPECT_EQ(a.r[3].u32(3), spevent::SIGNAL_1);
	EXPECT_EQ(b.r[3].u32(3), spevent::SIGNAL_1);
	EXPECT_FALSE(a.event_count);
	EXPECT_FALSE(b.event_count);
}

TEST(SpuJit, EventStatCountCollectionParity)
{
	const u8 orig[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
	const u8 changed[16] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		std::memcpy(mem.ptr(0x00008000), orig, sizeof(orig));
		spu_write_channel(*s, spuch::EVENT_MASK_W, 0);
		spu_write_channel(*s, spuch::MFC_LSA, 0x3000);
		spu_write_channel(*s, spuch::MFC_EAL, 0x00008000);
		spu_write_channel(*s, spuch::MFC_CMD, mfccmd::GETLLAR);
		write_prog(*s, {enc3(SpuOpcode::RCHCNT, 3, spuch::EVENT_STAT, 0), 6u});
		s->pc = kProg;
	}
	std::memcpy(ma.ptr(0x00008000), changed, sizeof(changed));
	std::memcpy(mb.ptr(0x00008000), changed, sizeof(changed));

	SpuRunResult ri = spu_run(a, 1);
	SpuRunResult rj = spu_run_jit(b, 1);
	expect_same("event-stat-collection", ri, rj, a, b);
	EXPECT_EQ(a.r[3].u32(3), 0u);
	EXPECT_EQ(b.r[3].u32(3), 0u);
	EXPECT_NE(a.event_status & spevent::LLR_LOST, 0u);
	EXPECT_NE(b.event_status & spevent::LLR_LOST, 0u);
	EXPECT_FALSE(a.event_count);
	EXPECT_FALSE(b.event_count);
	EXPECT_FALSE(ma.reservation_valid());
	EXPECT_FALSE(mb.reservation_valid());
}

TEST(SpuJit, ListStallRdchBlockParity)
{
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		stage_list_element(mem, 0x5000, 0x80, 16, 0x00100000);
		stage_list_element(mem, 0x5008, 0, 16, 0x00100020);
		write_prog(*s, {enc3(SpuOpcode::RDCH, 3, spuch::MFC_RD_LIST_STALL, 0), 6u});
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 4);
	SpuRunResult rj = spu_run_jit(b, 4);
	expect_same("list-stall-block", ri, rj, a, b);
	EXPECT_TRUE(ri.channel_wait);
	EXPECT_TRUE(rj.channel_wait);
	EXPECT_TRUE(a.channel_waiting(SpuChannelWaitKind::ListStall));
	EXPECT_TRUE(b.channel_waiting(SpuChannelWaitKind::ListStall));

	for (SpuState* s : {&a, &b})
	{
		spu_write_channel(*s, spuch::MFC_LSA, 0x3000);
		spu_write_channel(*s, spuch::MFC_EAL, 0x5000);
		spu_write_channel(*s, spuch::MFC_SIZE, 16);
		spu_write_channel(*s, spuch::MFC_TAGID, 2);
		spu_write_channel(*s, spuch::MFC_CMD, mfccmd::PUTL);
	}
	expect_same("list-stall-publish", ri, rj, a, b);
	EXPECT_FALSE(a.channel_waiting());
	EXPECT_FALSE(b.channel_waiting());

	ri = spu_run(a, 4);
	rj = spu_run_jit(b, 4);
	expect_same("list-stall-wake", ri, rj, a, b);
	EXPECT_EQ(a.r[3].u32(3), 1u << 2);
	EXPECT_EQ(b.r[3].u32(3), 1u << 2);
	EXPECT_FALSE(a.mfc_stall_stat_valid);
	EXPECT_FALSE(b.mfc_stall_stat_valid);
}

TEST(SpuJit, AtomicStatRdchBlockParity)
{
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		write_prog(*s, {enc3(SpuOpcode::RDCH, 3, spuch::MFC_RD_ATOMIC_STAT, 0), 6u});
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 4);
	SpuRunResult rj = spu_run_jit(b, 4);
	expect_same("atomic-stat-block", ri, rj, a, b);
	EXPECT_TRUE(ri.channel_wait);
	EXPECT_TRUE(rj.channel_wait);
	EXPECT_TRUE(a.channel_waiting(SpuChannelWaitKind::AtomicStat));
	EXPECT_TRUE(b.channel_waiting(SpuChannelWaitKind::AtomicStat));

	for (SpuState* s : {&a, &b})
	{
		spu_write_channel(*s, spuch::MFC_LSA, 0x200);
		spu_write_channel(*s, spuch::MFC_EAL, 0x5000);
		spu_write_channel(*s, spuch::MFC_CMD, mfccmd::GETLLAR);
	}
	EXPECT_FALSE(a.channel_waiting());
	EXPECT_FALSE(b.channel_waiting());
	EXPECT_TRUE(a.mfc_atomic_stat_valid);
	EXPECT_TRUE(b.mfc_atomic_stat_valid);

	ri = spu_run(a, 4);
	rj = spu_run_jit(b, 4);
	expect_same("atomic-stat-wake", ri, rj, a, b);
	EXPECT_EQ(a.r[3].u32(3), mfcatomic::GETLLAR_SUCCESS);
	EXPECT_EQ(b.r[3].u32(3), mfcatomic::GETLLAR_SUCCESS);
	EXPECT_FALSE(a.mfc_atomic_stat_valid);
	EXPECT_FALSE(b.mfc_atomic_stat_valid);
}

TEST(SpuJit, PutQllucAtomicStatusParity)
{
	const u8 payload[16] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
	                        0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F};
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		std::memcpy(mem.ptr(0x00100000), payload, sizeof(payload));
		s->ls.copy_in(0x1000, payload, sizeof(payload));
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::MFC_LSA, 0),
		                enc3(SpuOpcode::WRCH, 4, spuch::MFC_EAL, 0),
		                enc3(SpuOpcode::WRCH, 5, spuch::MFC_CMD, 0),
		                enc3(SpuOpcode::RCHCNT, 3, spuch::MFC_RD_ATOMIC_STAT, 0), 6u});
		s->r[3] = VRegBuilder().w3(0x1000);
		s->r[4] = VRegBuilder().w3(0x00100000);
		s->r[5] = VRegBuilder().w3(mfccmd::PUTQLLUC);
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 4);
	SpuRunResult rj = spu_run_jit(b, 4);
	expect_same("putqlluc-atomic-status", ri, rj, a, b);
	EXPECT_FALSE(a.illegal);
	EXPECT_FALSE(b.illegal);
	EXPECT_FALSE(a.memory_fault);
	EXPECT_FALSE(b.memory_fault);
	EXPECT_FALSE(a.mfc_atomic_stat_valid);
	EXPECT_FALSE(b.mfc_atomic_stat_valid);
	EXPECT_EQ(a.r[3].u32(3), 0u);
	EXPECT_EQ(b.r[3].u32(3), 0u);
	EXPECT_EQ(std::memcmp(ma.ptr(0x00100000), payload, sizeof(payload)), 0);
	EXPECT_EQ(std::memcmp(mb.ptr(0x00100000), payload, sizeof(payload)), 0);
}

TEST(SpuJit, DecRRdchNoWaitParity)
{
	SpuState a;
	SpuState b;
	for (SpuState* s : {&a, &b})
	{
		spu_write_channel(*s, spuch::DEC_W, 5000);
		write_prog(*s, {enc3(SpuOpcode::RDCH, 3, spuch::DEC_R, 0), 6u});
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 4);
	SpuRunResult rj = spu_run_jit(b, 4);
	expect_same("dec-r-no-wait", ri, rj, a, b);
	EXPECT_FALSE(ri.channel_wait);
	EXPECT_FALSE(rj.channel_wait);
	EXPECT_EQ(a.r[3].u32(3), 5000u);
	EXPECT_EQ(b.r[3].u32(3), 5000u);
}

TEST(SpuJit, RetiredInstructionDecrementerAdvanceMatchesInterpreter)
{
	SpuState a;
	SpuState b;
	for (SpuState* s : {&a, &b})
	{
		s->r[3] = VRegBuilder().w3(8u);
		s->dec_step_ns = 1;
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::DEC_W, 0),
		                enc3(SpuOpcode::A, 2, 2, 2),
		                enc3(SpuOpcode::A, 2, 2, 2),
		                enc3(SpuOpcode::A, 2, 2, 2),
		                enc3(SpuOpcode::RDCH, 4, spuch::DEC_R, 0), 6u});
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 16);
	SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("dec-r-advance", ri, rj, a, b);
	EXPECT_EQ(a.r[4].u32(3), 4u);
	EXPECT_EQ(b.r[4].u32(3), 4u);
	EXPECT_EQ(a.dec_now, 6u);
	EXPECT_EQ(b.dec_now, 6u);
}

TEST(SpuJit, TagMaskReadParity)
{
	SpuState a;
	SpuState b;
	for (SpuState* s : {&a, &b})
	{
		write_prog(*s, {enc3(SpuOpcode::RCHCNT, 3, spuch::MFC_RD_TAG_MASK, 0),
		                enc3(SpuOpcode::RDCH, 4, spuch::MFC_RD_TAG_MASK, 0),
		                enc3(SpuOpcode::RCHCNT, 5, spuch::MFC_RD_TAG_MASK, 0), 6u});
		spu_write_channel(*s, spuch::MFC_WR_TAG_MASK, 0xA5u);
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 3);
	SpuRunResult rj = spu_run_jit(b, 3);
	expect_same("tag-mask-read", ri, rj, a, b);
	EXPECT_EQ(a.r[3].u32(3), 1u);
	EXPECT_EQ(b.r[3].u32(3), 1u);
	EXPECT_EQ(a.r[4].u32(3), 0xA5u);
	EXPECT_EQ(b.r[4].u32(3), 0xA5u);
	EXPECT_EQ(a.r[5].u32(3), 1u);
	EXPECT_EQ(b.r[5].u32(3), 1u);
}

TEST(SpuJit, BenchmarkAndPmChannelCountParity)
{
	SpuState a;
	SpuState b;
	for (SpuState* s : {&a, &b})
	{
		write_prog(*s, {enc3(SpuOpcode::RCHCNT, 3, spuch::SPU_SET_BKMK_TAG, 0),
		                enc3(SpuOpcode::RCHCNT, 4, spuch::SPU_PM_START_EV, 0),
		                enc3(SpuOpcode::RCHCNT, 5, spuch::SPU_PM_STOP_EV, 0), 6u});
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 3);
	SpuRunResult rj = spu_run_jit(b, 3);
	expect_same("benchmark-pm-channel-count", ri, rj, a, b);
	EXPECT_EQ(a.r[3].u32(3), 1u);
	EXPECT_EQ(b.r[3].u32(3), 1u);
	EXPECT_EQ(a.r[4].u32(3), 1u);
	EXPECT_EQ(b.r[4].u32(3), 1u);
	EXPECT_EQ(a.r[5].u32(3), 1u);
	EXPECT_EQ(b.r[5].u32(3), 1u);
}

TEST(SpuJit, MachStatChannelParity)
{
	SpuState a;
	SpuState b;
	for (SpuState* s : {&a, &b})
	{
		write_prog(*s, {enc3(SpuOpcode::RCHCNT, 3, spuch::MACH_STAT, 0),
		                enc3(SpuOpcode::RDCH, 4, spuch::MACH_STAT, 0),
		                enc3(SpuOpcode::RCHCNT, 5, spuch::MACH_STAT, 0), 6u});
		s->status |= kSpuStatusIsIsolated;
		s->interrupt_enabled = true;
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 3);
	SpuRunResult rj = spu_run_jit(b, 3);
	expect_same("mach-stat-channel", ri, rj, a, b);
	EXPECT_EQ(a.r[3].u32(3), 1u);
	EXPECT_EQ(b.r[3].u32(3), 1u);
	EXPECT_EQ(a.r[4].u32(3), 3u);
	EXPECT_EQ(b.r[4].u32(3), 3u);
	EXPECT_EQ(a.r[5].u32(3), 1u);
	EXPECT_EQ(b.r[5].u32(3), 1u);
}

TEST(SpuJit, SndSigChannelParity)
{
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		s->ls.write_word(0x40, 0x12345678u);
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::MFC_LSA, 0),
		                enc3(SpuOpcode::WRCH, 4, spuch::MFC_EAL, 0),
		                enc3(SpuOpcode::WRCH, 5, spuch::MFC_SIZE, 0),
		                enc3(SpuOpcode::WRCH, 6, spuch::MFC_CMD, 0),
		                enc3(SpuOpcode::RDCH, 7, spuch::SIG_NOTIFY_1, 0), 6u});
		s->r[3] = VRegBuilder().w3(0x40);
		s->r[4] = VRegBuilder().w3(0xE005400Cu);
		s->r[5] = VRegBuilder().w3(4);
		s->r[6] = VRegBuilder().w3(mfccmd::SNDSIG);
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 5);
	SpuRunResult rj = spu_run_jit(b, 5);
	expect_same("sndsig-channel", ri, rj, a, b);
	EXPECT_EQ(a.r[7].u32(3), 0x12345678u);
	EXPECT_EQ(b.r[7].u32(3), 0x12345678u);
	EXPECT_FALSE(a.sig_notify_1_ready);
	EXPECT_FALSE(b.sig_notify_1_ready);
	EXPECT_NE(a.event_status & spevent::SIGNAL_1, 0u);
	EXPECT_NE(b.event_status & spevent::SIGNAL_1, 0u);
	EXPECT_FALSE(a.sig_notify_2_ready);
	EXPECT_FALSE(b.sig_notify_2_ready);
}

TEST(SpuJit, SndSigSizeValidationParity)
{
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		s->ls.write_word(0x40, 0x12345678u);
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::MFC_LSA, 0),
		                enc3(SpuOpcode::WRCH, 4, spuch::MFC_EAL, 0),
		                enc3(SpuOpcode::WRCH, 5, spuch::MFC_SIZE, 0),
		                enc3(SpuOpcode::WRCH, 6, spuch::MFC_CMD, 0), 6u});
		s->r[3] = VRegBuilder().w3(0x40);
		s->r[4] = VRegBuilder().w3(0xE005400Cu);
		s->r[5] = VRegBuilder().w3(3);
		s->r[6] = VRegBuilder().w3(mfccmd::SNDSIG);
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 4);
	SpuRunResult rj = spu_run_jit(b, 4);
	expect_same("sndsig-size", ri, rj, a, b);
	EXPECT_TRUE(a.illegal);
	EXPECT_TRUE(b.illegal);
	EXPECT_FALSE(a.memory_fault);
	EXPECT_FALSE(b.memory_fault);
	EXPECT_FALSE(a.sig_notify_1_ready);
	EXPECT_FALSE(b.sig_notify_1_ready);
	EXPECT_FALSE(a.sig_notify_2_ready);
	EXPECT_FALSE(b.sig_notify_2_ready);
	EXPECT_EQ(a.event_status, 0u);
	EXPECT_EQ(b.event_status, 0u);
}

TEST(SpuJit, DmaSizeValidationParity)
{
	const u8 ram_before[16] = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7,
	                           0xC8, 0xC9, 0xCA, 0xCB, 0xCC, 0xCD, 0xCE, 0xCF};
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		std::memcpy(mem.ptr(0x00100000), ram_before, sizeof(ram_before));
		s->ls.copy_in(0x1000, ram_before, sizeof(ram_before));
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::MFC_LSA, 0),
		                enc3(SpuOpcode::WRCH, 4, spuch::MFC_EAL, 0),
		                enc3(SpuOpcode::WRCH, 5, spuch::MFC_SIZE, 0),
		                enc3(SpuOpcode::WRCH, 6, spuch::MFC_CMD, 0), 6u});
		s->r[3] = VRegBuilder().w3(0x1000);
		s->r[4] = VRegBuilder().w3(0x00100000);
		s->r[5] = VRegBuilder().w3(0x4001);
		s->r[6] = VRegBuilder().w3(mfccmd::PUT);
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 4);
	SpuRunResult rj = spu_run_jit(b, 4);
	expect_same("dma-size", ri, rj, a, b);
	EXPECT_TRUE(a.illegal);
	EXPECT_TRUE(b.illegal);
	EXPECT_FALSE(a.memory_fault);
	EXPECT_FALSE(b.memory_fault);
	EXPECT_FALSE(a.mfc_param_valid);
	EXPECT_FALSE(b.mfc_param_valid);
	EXPECT_EQ(a.dma_counters.transfers, 0u);
	EXPECT_EQ(b.dma_counters.transfers, 0u);
	EXPECT_EQ(std::memcmp(ma.ptr(0x00100000), ram_before, sizeof(ram_before)), 0);
	EXPECT_EQ(std::memcmp(mb.ptr(0x00100000), ram_before, sizeof(ram_before)), 0);
}

TEST(SpuJit, SdcrCommandParity)
{
	const u8 ram_before[16] = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7,
	                           0xC8, 0xC9, 0xCA, 0xCB, 0xCC, 0xCD, 0xCE, 0xCF};
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		std::memcpy(mem.ptr(0x00100000), ram_before, sizeof(ram_before));
		s->ls.copy_in(0x1000, ram_before, sizeof(ram_before));
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::MFC_LSA, 0),
		                enc3(SpuOpcode::WRCH, 4, spuch::MFC_EAL, 0),
		                enc3(SpuOpcode::WRCH, 5, spuch::MFC_SIZE, 0),
		                enc3(SpuOpcode::WRCH, 6, spuch::MFC_TAGID, 0),
		                enc3(SpuOpcode::WRCH, 7, spuch::MFC_CMD, 0),
		                enc3(SpuOpcode::WRCH, 8, spuch::MFC_CMD, 0), 6u});
		s->r[3] = VRegBuilder().w3(0x1000);
		s->r[4] = VRegBuilder().w3(0x00100000);
		s->r[5] = VRegBuilder().w3(16);
		s->r[6] = VRegBuilder().w3(3);
		s->r[7] = VRegBuilder().w3(mfccmd::SDCRT);
		s->r[8] = VRegBuilder().w3(mfccmd::SDCRTST);
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 7);
	SpuRunResult rj = spu_run_jit(b, 7);
	expect_same("sdcr-command", ri, rj, a, b);
	EXPECT_FALSE(a.illegal);
	EXPECT_FALSE(b.illegal);
	EXPECT_FALSE(a.mfc_param_valid);
	EXPECT_FALSE(b.mfc_param_valid);
	EXPECT_EQ(a.mfc_tag_completed, 1u << 3);
	EXPECT_EQ(b.mfc_tag_completed, 1u << 3);
	EXPECT_EQ(std::memcmp(ma.ptr(0x00100000), ram_before, sizeof(ram_before)), 0);
	EXPECT_EQ(std::memcmp(mb.ptr(0x00100000), ram_before, sizeof(ram_before)), 0);
}

TEST(SpuJit, SdcrzCommandParity)
{
	const u8 ram_before[16] = {0xD0, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7,
	                           0xD8, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF};
	const u8 ls_before[16] = {0xE0, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7,
	                          0xE8, 0xE9, 0xEA, 0xEB, 0xEC, 0xED, 0xEE, 0xEF};
	const u8 zero[16]{};
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		std::memcpy(mem.ptr(0x00100000), ram_before, sizeof(ram_before));
		s->ls.copy_in(0x1000, ls_before, sizeof(ls_before));
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::MFC_LSA, 0),
		                enc3(SpuOpcode::WRCH, 4, spuch::MFC_EAL, 0),
		                enc3(SpuOpcode::WRCH, 5, spuch::MFC_SIZE, 0),
		                enc3(SpuOpcode::WRCH, 6, spuch::MFC_TAGID, 0),
		                enc3(SpuOpcode::WRCH, 7, spuch::MFC_CMD, 0), 6u});
		s->r[3] = VRegBuilder().w3(0x1000);
		s->r[4] = VRegBuilder().w3(0x00100000);
		s->r[5] = VRegBuilder().w3(16);
		s->r[6] = VRegBuilder().w3(3);
		s->r[7] = VRegBuilder().w3(mfccmd::SDCRZ);
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 6);
	SpuRunResult rj = spu_run_jit(b, 6);
	expect_same("sdcrz-command", ri, rj, a, b);
	EXPECT_FALSE(a.illegal);
	EXPECT_FALSE(b.illegal);
	EXPECT_FALSE(a.memory_fault);
	EXPECT_FALSE(b.memory_fault);
	EXPECT_FALSE(a.mfc_param_valid);
	EXPECT_FALSE(b.mfc_param_valid);
	EXPECT_EQ(a.mfc_tag_completed, 1u << 3);
	EXPECT_EQ(b.mfc_tag_completed, 1u << 3);
	EXPECT_FALSE(a.mfc_atomic_stat_valid);
	EXPECT_FALSE(b.mfc_atomic_stat_valid);
	EXPECT_EQ(a.dma_counters.transfers, 1u);
	EXPECT_EQ(b.dma_counters.transfers, 1u);
	EXPECT_EQ(a.dma_counters.zero_bytes, 16u);
	EXPECT_EQ(b.dma_counters.zero_bytes, 16u);
	EXPECT_EQ(std::memcmp(ma.ptr(0x00100000), zero, sizeof(zero)), 0);
	EXPECT_EQ(std::memcmp(mb.ptr(0x00100000), zero, sizeof(zero)), 0);
	EXPECT_EQ(std::memcmp(a.ls.data.data() + 0x1000, ls_before, sizeof(ls_before)), 0);
	EXPECT_EQ(std::memcmp(b.ls.data.data() + 0x1000, ls_before, sizeof(ls_before)), 0);
}

TEST(SpuJit, MfcCommandCountStalledListParity)
{
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		stage_list_element(mem, 0x5000, 0x80, 16, 0x00100000);
		stage_list_element(mem, 0x5008, 0, 16, 0x00100010);
		write_prog(*s, {enc3(SpuOpcode::RCHCNT, 3, spuch::MFC_CMD, 0), 6u});
		s->pc = kProg;
	}

	SpuRunResult ri = spu_run(a, 1);
	SpuRunResult rj = spu_run_jit(b, 1);
	expect_same("mfc-count-idle", ri, rj, a, b);
	EXPECT_EQ(a.r[3].u32(3), 16u);
	EXPECT_EQ(b.r[3].u32(3), 16u);

	for (SpuState* s : {&a, &b})
	{
		spu_write_channel(*s, spuch::MFC_LSA, 0x100);
		spu_write_channel(*s, spuch::MFC_EAL, 0x5000);
		spu_write_channel(*s, spuch::MFC_SIZE, 16);
		spu_write_channel(*s, spuch::MFC_TAGID, 3);
		spu_write_channel(*s, spuch::MFC_CMD, mfccmd::PUTL);
		ASSERT_TRUE(s->mfc_list_stalled);
		s->pc = kProg;
	}

	ri = spu_run(a, 1);
	rj = spu_run_jit(b, 1);
	expect_same("mfc-count-stalled", ri, rj, a, b);
	EXPECT_EQ(a.r[3].u32(3), 15u);
	EXPECT_EQ(b.r[3].u32(3), 15u);

	for (SpuState* s : {&a, &b})
	{
		spu_write_channel(*s, spuch::MFC_WR_LIST_STALL_ACK, 3);
		ASSERT_FALSE(s->mfc_list_stalled);
		s->pc = kProg;
	}

	ri = spu_run(a, 1);
	rj = spu_run_jit(b, 1);
	expect_same("mfc-count-resumed", ri, rj, a, b);
	EXPECT_EQ(a.r[3].u32(3), 16u);
	EXPECT_EQ(b.r[3].u32(3), 16u);
}

TEST(SpuJit, ListStallAckRedispatchParity)
{
	const u32 vector = kProg + 0x80;
	SpuState a;
	SpuState b;
	MemorySpace ma;
	MemorySpace mb;
	u8 data[16];
	for (u32 i = 0; i < 16; i++)
	{
		data[i] = static_cast<u8>(0x50 + i);
	}

	for (SpuState* s : {&a, &b})
	{
		MemorySpace& mem = s == &a ? ma : mb;
		s->attach_memory(&mem);
		std::memcpy(mem.ptr(0x00300000), data, sizeof(data));
		std::memcpy(mem.ptr(0x00300010), data, sizeof(data));
		stage_list_element(mem, 0x00200000, 0x80, 16, 0x00300000);
		stage_list_element(mem, 0x00200008, 0, 16, 0x00300010);
		s->ls.write_word(0x00, enc_ri16(SpuOpcode::BRA, 0, vector >> 2));
		write_prog(*s, {enc3(SpuOpcode::WRCH, 3, spuch::MFC_WR_TAG_UPDATE, 0),
		                enc3(SpuOpcode::WRCH, 4, spuch::MFC_LSA, 0),
		                enc3(SpuOpcode::WRCH, 5, spuch::MFC_EAL, 0),
		                enc3(SpuOpcode::WRCH, 6, spuch::MFC_SIZE, 0),
		                enc3(SpuOpcode::WRCH, 7, spuch::MFC_TAGID, 0),
		                enc3(SpuOpcode::WRCH, 8, spuch::MFC_CMD, 0),
		                enc3(SpuOpcode::WRCH, 9, spuch::MFC_WR_LIST_STALL_ACK, 0), 6u});
		s->ls.write_word(vector, 8u);
		s->r[3] = VRegBuilder().w3(mfctag::UPDATE_ANY);
		s->r[4] = VRegBuilder().w3(0x1000);
		s->r[5] = VRegBuilder().w3(0x00200000);
		s->r[6] = VRegBuilder().w3(16);
		s->r[7] = VRegBuilder().w3(4);
		s->r[8] = VRegBuilder().w3(mfccmd::GETL);
		s->r[9] = VRegBuilder().w3(4);
		s->event_mask = spevent::DMA_CMD_STALL_NOTIFY;
		s->interrupt_enabled = false;
		s->pc = kProg;
	}

	const SpuRunResult ri_first = spu_run(a, 6);
	const SpuRunResult rj_first = spu_run_jit(b, 6);
	expect_same("stall-ack-first", ri_first, rj_first, a, b);
	a.interrupt_enabled = true;
	b.interrupt_enabled = true;

	const SpuRunResult ri = spu_run(a, 16);
	const SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("stall-ack-redispatch", ri, rj, a, b);
	EXPECT_EQ(8u, ri.signal);
	EXPECT_EQ(8u, ri_first.steps + ri.steps);
	EXPECT_EQ(kProg + 0x1c, a.srr0);
	EXPECT_EQ(vector + 4, a.pc);
	EXPECT_FALSE(a.interrupt_enabled);
	EXPECT_NE(a.event_status & spevent::DMA_CMD_STALL_NOTIFY, 0u);
}

TEST(SpuJit, OutboundInterruptChannelWaitParity)
{
	const std::vector<u32> prog = {enc3(SpuOpcode::WRCH, 3, spuch::OUT_INTR_MAILBOX, 0),
	                               opcode_field(SpuOpcode::NOP) << 21, stop_word()};
	SpuState a;
	SpuState b;
	write_prog(a, prog);
	write_prog(b, prog);
	a.pc = kProg;
	b.pc = kProg;
	ASSERT_TRUE(a.push_out_intr_mailbox(0xCAFEBABEu));
	ASSERT_TRUE(b.push_out_intr_mailbox(0xCAFEBABEu));
	a.r[3].set_u32(3, 0x11111111u);
	b.r[3].set_u32(3, 0x11111111u);

	const SpuRunResult ri = spu_run(a, 16);
	const SpuRunResult rj = spu_run_jit(b, 16);
	expect_same("intr-wait", ri, rj, a, b);
	EXPECT_TRUE(ri.channel_wait);
	EXPECT_EQ(0u, ri.steps);
	EXPECT_EQ(kProg, a.pc);

	u32 ai = 0;
	u32 aj = 0;
	ASSERT_TRUE(a.pop_out_intr_mailbox(ai));
	ASSERT_TRUE(b.pop_out_intr_mailbox(aj));
	EXPECT_EQ(ai, aj);
	const SpuRunResult ri2 = spu_run(a, 16);
	const SpuRunResult rj2 = spu_run_jit(b, 16);
	expect_same("intr-wake", ri2, rj2, a, b);
	EXPECT_FALSE(ri2.channel_wait);
	EXPECT_TRUE(ri2.halted);
	EXPECT_EQ(3u, ri2.steps);
	EXPECT_EQ(a.out_intr_mbox[0], b.out_intr_mbox[0]);
	EXPECT_EQ(0x11111111u, a.out_intr_mbox[0]);
}

TEST(SpuJit, InterruptDeliveryParity)
{
	constexpr u32 kEnableInterrupts = 1u << 18;
	const u32 handler = kProg + 0x20;
	const u32 vector = kProg + 0x80;

	{
		SpuState a;
		SpuState b;
		for (SpuState* s : {&a, &b})
		{
			s->ls.write_word(0x00, enc_ri16(SpuOpcode::BRA, 0, vector >> 2));
			write_prog(*s, {enc3(SpuOpcode::BISLED, 11, 10, 0) | kEnableInterrupts, 6u});
			s->ls.write_word(handler, 7u);
			s->ls.write_word(vector, 8u);
			s->r[10] = VRegBuilder().w3(handler);
			s->event_mask = spevent::DMA_CMD_STALL_NOTIFY;
			s->set_event(spevent::DMA_CMD_STALL_NOTIFY);
			s->pc = kProg;
		}

		const SpuRunResult ri = spu_run(a, 16);
		const SpuRunResult rj = spu_run_jit(b, 16);
		expect_same("interrupt-bisled", ri, rj, a, b);
		EXPECT_EQ(8u, ri.signal);
		EXPECT_EQ(handler, a.srr0);
		EXPECT_EQ(vector + 4, a.pc);
		EXPECT_FALSE(a.interrupt_enabled);
		EXPECT_TRUE(a.event_count);
	}

	{
		SpuState a;
		SpuState b;
		for (SpuState* s : {&a, &b})
		{
			s->ls.write_word(0x00, enc_ri16(SpuOpcode::BRA, 0, vector >> 2));
			write_prog(*s, {enc3(SpuOpcode::IRET, 0, 0, 0) | kEnableInterrupts, 6u});
			s->ls.write_word(handler, 7u);
			s->ls.write_word(vector, 8u);
			s->srr0 = handler;
			s->event_mask = spevent::DMA_CMD_STALL_NOTIFY;
			s->set_event(spevent::DMA_CMD_STALL_NOTIFY);
			s->pc = kProg;
		}

		const SpuRunResult ri = spu_run(a, 16);
		const SpuRunResult rj = spu_run_jit(b, 16);
		expect_same("interrupt-iret", ri, rj, a, b);
		EXPECT_EQ(8u, ri.signal);
		EXPECT_EQ(handler, a.srr0);
		EXPECT_EQ(vector + 4, a.pc);
		EXPECT_FALSE(a.interrupt_enabled);
		EXPECT_TRUE(a.event_count);
	}
}

TEST(SpuJit, BisledDerivedEventCollectionParity)
{
	constexpr u32 kEnableInterrupts = 1u << 18;
	const u32 handler = kProg + 0x20;
	const u32 vector = kProg + 0x80;

	{
		const u8 orig[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
		const u8 changed[16] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
		SpuState a;
		SpuState b;
		MemorySpace ma;
		MemorySpace mb;
		for (SpuState* s : {&a, &b})
		{
			MemorySpace& mem = s == &a ? ma : mb;
			s->attach_memory(&mem);
			std::memcpy(mem.ptr(0x00008000), orig, sizeof(orig));
			spu_write_channel(*s, spuch::EVENT_MASK_W, spevent::DMA_CMD_STALL_NOTIFY);
			spu_write_channel(*s, spuch::MFC_LSA, 0x3000);
			spu_write_channel(*s, spuch::MFC_EAL, 0x00008000);
			spu_write_channel(*s, spuch::MFC_CMD, mfccmd::GETLLAR);
			s->ls.write_word(0, enc_ri16(SpuOpcode::BRA, 0, vector >> 2));
			write_prog(*s, {enc3(SpuOpcode::BISLED, 11, 10, 0) | kEnableInterrupts, 6u});
			s->ls.write_word(handler, 7u);
			s->ls.write_word(vector, 8u);
			s->r[10] = VRegBuilder().w3(handler);
			s->set_event(spevent::DMA_CMD_STALL_NOTIFY);
			s->pc = kProg;
		}
		std::memcpy(ma.ptr(0x00008000), changed, sizeof(changed));
		std::memcpy(mb.ptr(0x00008000), changed, sizeof(changed));

		const SpuRunResult ri = spu_run(a, 16);
		const SpuRunResult rj = spu_run_jit(b, 16);
		expect_same("interrupt-bisled-llr", ri, rj, a, b);
		EXPECT_EQ(8u, ri.signal);
		EXPECT_EQ(handler, a.srr0);
		EXPECT_EQ(vector + 4, a.pc);
		EXPECT_NE(a.event_status & spevent::LLR_LOST, 0u);
		EXPECT_NE(b.event_status & spevent::LLR_LOST, 0u);
		EXPECT_FALSE(ma.reservation_valid());
		EXPECT_FALSE(mb.reservation_valid());
	}

	{
		SpuState a;
		SpuState b;
		for (SpuState* s : {&a, &b})
		{
			spu_write_channel(*s, spuch::EVENT_MASK_W, spevent::DMA_CMD_STALL_NOTIFY);
			spu_write_channel(*s, spuch::DEC_W, 5000);
			s->dec_now = 6000;
			s->set_event(spevent::DMA_CMD_STALL_NOTIFY);
			s->ls.write_word(0, enc_ri16(SpuOpcode::BRA, 0, vector >> 2));
			write_prog(*s, {enc3(SpuOpcode::BISLED, 11, 10, 0) | kEnableInterrupts, 6u});
			s->ls.write_word(handler, 7u);
			s->ls.write_word(vector, 8u);
			s->r[10] = VRegBuilder().w3(handler);
			s->pc = kProg;
		}

		const SpuRunResult ri = spu_run(a, 16);
		const SpuRunResult rj = spu_run_jit(b, 16);
		expect_same("interrupt-bisled-tm", ri, rj, a, b);
		EXPECT_EQ(8u, ri.signal);
		EXPECT_EQ(handler, a.srr0);
		EXPECT_EQ(vector + 4, a.pc);
		EXPECT_NE(a.event_status & spevent::DECREMENTER, 0u);
		EXPECT_NE(b.event_status & spevent::DECREMENTER, 0u);
		EXPECT_EQ(a.read_dec() >> 32, 0u);
		EXPECT_EQ(b.read_dec() >> 32, 0u);
	}
}
