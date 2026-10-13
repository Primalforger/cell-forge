#include <cstdint>
#include <random>
#include <vector>

#include <gtest/gtest.h>

#include "../../src/memory/memory_space.h"
#include "../../src/ppu/jit/jit.h"
#include "test_helpers.h"

using namespace cellforge::ppu;
using namespace cellforge::ppu::testutil;

namespace {

constexpr u32 kProg = 0x1000;

// A device that owns one 4-byte register and records what it was handed; the
// same shape the memory tests use, so a store that reaches it can be checked
// without a real SPU behind the slot.
class RecordingMmio final : public cellforge::memory::MmioDevice
{
public:
	explicit RecordingMmio(u32 reg_ea) : reg_ea_(reg_ea)
	{
	}

	bool read_reg(u32 ea, u32& out) override
	{
		if (ea != reg_ea_)
		{
			return false;
		}
		out = reg_value;
		return true;
	}

	bool write_reg(u32 ea, u32 value) override
	{
		if (ea != reg_ea_)
		{
			return false;
		}
		reg_value = value;
		writes++;
		return true;
	}

	u32 reg_ea_ = 0;
	u32 reg_value = 0;
	u32 writes = 0;
};

// An address in slot 0's register window (the half above the local store).
u32 reg_ea()
{
	return cellforge::memory::kRawSpuBase + cellforge::memory::kSpuLsSize;
}

// ---------------------------------------------------------------------------
// Differential harness: run identical programs through ppu_run and ppu_run_jit
// and require byte-identical results.
// ---------------------------------------------------------------------------

void write_prog(MemorySpace& m, const std::vector<u32>& words)
{
	u8* p = m.ptr(kProg);
	for (u32 w : words)
	{
		p[0] = static_cast<u8>(w >> 24);
		p[1] = static_cast<u8>(w >> 16);
		p[2] = static_cast<u8>(w >> 8);
		p[3] = static_cast<u8>(w);
		p += 4;
	}
}

void expect_same(const char* tag, const PpuRunResult& i, const PpuRunResult& j, const PpuState& si,
                 const PpuState& sj)
{
	EXPECT_EQ(i.halted, j.halted) << tag;
	EXPECT_EQ(i.illegal, j.illegal) << tag;
	EXPECT_EQ(i.step_limit, j.step_limit) << tag;
	EXPECT_EQ(i.illegal_pc, j.illegal_pc) << tag;
	EXPECT_EQ(i.steps, j.steps) << tag;
	EXPECT_EQ(si.halted, sj.halted) << tag;
	EXPECT_EQ(si.illegal, sj.illegal) << tag;
	EXPECT_EQ(si.illegal_pc, sj.illegal_pc) << tag;
	EXPECT_EQ(si.nia, sj.nia) << tag;
	EXPECT_EQ(si.lr, sj.lr) << tag;
	EXPECT_EQ(si.ctr, sj.ctr) << tag;
	EXPECT_EQ(si.cr, sj.cr) << tag;
	EXPECT_EQ(si.xer, sj.xer) << tag;
	EXPECT_EQ(si.syscall, sj.syscall) << tag;
	for (u32 r = 0; r < 32; r++)
	{
		EXPECT_EQ(si.gpr[r], sj.gpr[r]) << tag << " gpr@" << r;
	}
}

// Seeds two independent states with identical non-deterministic contents.
void seed_states(PpuState& a, PpuState& b, const std::vector<u32>& words, u64 seed, u64 ctr_seed)
{
	std::mt19937_64 rng(seed);
	write_prog(a.mem, words);
	write_prog(b.mem, words);

	u64 gprs[32];
	for (u32 r = 0; r < 32; r++)
	{
		gprs[r] = rng();
	}
	const u64 lr = rng();
	const u64 cr = rng();
	const u64 xer = rng();

	a.nia = b.nia = kProg;
	a.lr = b.lr = lr;
	a.ctr = b.ctr = ctr_seed;
	a.cr = b.cr = static_cast<u32>(cr);
	a.xer = b.xer = static_cast<u32>(xer);
	a.syscall = b.syscall = 0;
	a.halted = b.halted = false;
	a.illegal = b.illegal = false;
	a.trap = b.trap = false;
	a.illegal_pc = b.illegal_pc = 0;

	for (u32 r = 0; r < 32; r++)
	{
		a.gpr[r] = gprs[r];
		b.gpr[r] = gprs[r];
	}
}

// ---------------------------------------------------------------------------
// Instruction generators for the still-inlined subset only. Every emitted
// word decodes to a PpuOpcode the JIT can translate, so a random straight
// sequence exercises pure block execution; branches additionally stress the
// take / fall-through / stub machinery.
// ---------------------------------------------------------------------------

u32 gen_arith(std::mt19937_64& r)
{
	const u32 rs = r() % 32, ra = r() % 32, rb = r() % 32, rd = r() % 32;
	const u32 imm = r() & 0xffff;
	switch (r() % 22)
	{
	case 0: return d_form(14, rd, ra, imm);                    // ADDI (ra often != 0)
	case 1: return d_form(15, rd, ra, imm);                    // ADDIS
	case 2: return d_form(7, rd, ra, imm);                     // MULLI
	case 3: return d_form(13, rd, ra, imm);                    // ADDIC. (record)
	case 4: return d_form(8, rd, ra, imm);                     // SUBFIC
	case 5: return x_form(0x10A, rd, ra, rb, r() & 1, r() & 1);   // ADD
	case 6: return x_form(0x028, rd, ra, rb, r() & 1, r() & 1);   // SUBF
	case 7: return x_form(0x068, rd, ra, 0, r() & 1, r() & 1);    // NEG
	case 8: return x_form(0x01C, rs, ra, rb, false, r() & 1);     // AND
	case 9: return x_form(0x03C, rs, ra, rb, false, r() & 1);     // ANDC
	case 10: return x_form(0x1DC, rs, ra, rb, false, r() & 1);    // NAND
	case 11: return x_form(0x1BC, rs, ra, rb, false, r() & 1);    // OR
	case 12: return x_form(0x19C, rs, ra, rb, false, r() & 1);    // ORC
	case 13: return x_form(0x07C, rs, ra, rb, false, r() & 1);    // NOR
	case 14: return x_form(0x13C, rs, ra, rb, false, r() & 1);    // XOR
	case 15: return x_form(0x11C, rs, ra, rb, false, r() & 1);    // EQV
	case 16: return d_form(24, rs, ra, imm);                     // ANDI. (record)
	case 17: return d_form(25, rs, ra, imm);                     // ANDIS. (record)
	case 18:
		return d_form((r() % 3) ? 26 : 27, rs, ra, imm);         // ORI / ORIS
	case 19:
		return d_form((r() % 3) ? 28 : 29, rs, ra, imm);         // XORI / XORIS
	case 20:
		return x_form_cmp((r() & 1) ? 0x000 : 0x020, r() % 8, r() & 1, ra, rb); // CMP / CMPL
	default:
		return d_form_cmp((r() & 1) ? 10 : 11, r() % 8, r() & 1, ra, imm);      // CMPLI / CMPI
	}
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
	out.push_back(sc_form());
	return out;
}

std::vector<u32> gen_branchy(u64 seed, u32 n)
{
	static const u32 kBo[] = {0x14, 0x0c, 0x04, 0x10, 0x12, 0x08, 0x00, 0x02};
	std::mt19937_64 r(seed);
	std::vector<u32> out;
	out.reserve(n + 1);
	for (u32 i = 0; i < n; i++)
	{
		const u32 pick = r() % 100;
		if (pick < 12)
		{
			const u32 eai = r() % (n + 1); // target may be the trailing SC
			out.push_back(bc_form(kBo[r() % 8], r() % 32,
			                      (static_cast<s64>(kProg) + 4 * static_cast<s64>(eai)) -
			                          (static_cast<s64>(kProg) + 4 * i)));
		}
		else if (pick < 16)
		{
			const u32 eai = r() % (n + 1);
			out.push_back(b_form((static_cast<s64>(kProg) + 4 * static_cast<s64>(eai)) -
			                    (static_cast<s64>(kProg) + 4 * i)));
		}
		else
		{
			out.push_back(gen_arith(r));
		}
	}
	out.push_back(sc_form());
	return out;
}

} // namespace

// ---------------------------------------------------------------------------
// Offset validation: the JIT hardcodes byte offsets into the PpuState spill
// image, so they must be pinned to the real member layout.
// ---------------------------------------------------------------------------

TEST(PpuJit, StateOffsetsAreExact)
{
	MemorySpace mem;
	PpuState s{mem};
	const u8* base = reinterpret_cast<const u8*>(&s);
	EXPECT_EQ(jit_off::gpr, static_cast<u32>(reinterpret_cast<const u8*>(&s.gpr) - base));
	EXPECT_EQ(jit_off::lr, static_cast<u32>(reinterpret_cast<const u8*>(&s.lr) - base));
	EXPECT_EQ(jit_off::ctr, static_cast<u32>(reinterpret_cast<const u8*>(&s.ctr) - base));
	EXPECT_EQ(jit_off::cr, static_cast<u32>(reinterpret_cast<const u8*>(&s.cr) - base));
	EXPECT_EQ(jit_off::xer, static_cast<u32>(reinterpret_cast<const u8*>(&s.xer) - base));
	EXPECT_EQ(jit_off::nia, static_cast<u32>(reinterpret_cast<const u8*>(&s.nia) - base));
}

// ---------------------------------------------------------------------------
// Fault handling: the JIT must reproduce the interpreter's fetch-side faults
// (misaligned / out-of-range) and its step budgeting exactly.
// ---------------------------------------------------------------------------

TEST(PpuJit, MisalignedFetchFaults)
{
	MemorySpace memA;
	MemorySpace memB;
	PpuState a{memA};
	PpuState b{memB};
	const auto words = gen_straight(7u, 3u);
	write_prog(a.mem, words);
	a.nia = kProg + 2; // misaligned fetch
	write_prog(b.mem, words);
	b.nia = kProg + 2;

	const auto ri = ppu_run(a, 64);
	const auto rj = ppu_run_jit(b, 64);
	expect_same("misaligned", ri, rj, a, b);
	EXPECT_TRUE(ri.illegal);
	EXPECT_EQ(kProg + 2, ri.illegal_pc);
	EXPECT_EQ(0u, ri.steps);
}

TEST(PpuJit, OutOfRangeFetchFaults)
{
	MemorySpace memA;
	MemorySpace memB;
	PpuState a{memA};
	PpuState b{memB};
	const auto words = gen_straight(7u, 3u);
	write_prog(a.mem, words);
	a.nia = 0x14000000; // beyond main RAM
	write_prog(b.mem, words);
	b.nia = 0x14000000;

	const auto ri = ppu_run(a, 64);
	const auto rj = ppu_run_jit(b, 64);
	expect_same("oor", ri, rj, a, b);
	EXPECT_TRUE(ri.illegal);
	EXPECT_EQ(0x14000000u, ri.illegal_pc);
	EXPECT_EQ(0u, ri.steps);
}

// ---------------------------------------------------------------------------
// Step-limit sweep across the block/interpreter boundary. The straight-line
// program is exactly 5 inlined instructions long (ADDI, ADDI, ADDIC.,
// SUBFIC, MCRF) followed by SC.
// ---------------------------------------------------------------------------

TEST(PpuJit, StepLimitSweep)
{
	const std::vector<u32> prog = {d_form(14, 3, 3, 1), d_form(14, 4, 4, 2), d_form(13, 5, 5, 3),
	                               d_form(8, 6, 6, 4), mcrf_form(1, 3), sc_form()};
	for (u32 lim = 0; lim <= 9; lim++)
	{
		MemorySpace memA;
		MemorySpace memB;
		PpuState a{memA};
		PpuState b{memB};
		write_prog(a.mem, prog);
		write_prog(b.mem, prog);
		a.nia = b.nia = kProg;
		a.gpr[3] = b.gpr[3] = 0x1234567890abcdefull;
		a.halted = b.halted = false;
		a.illegal = b.illegal = false;

		const auto ri = ppu_run(a, lim);
		const auto rj = ppu_run_jit(b, lim);
		expect_same("sweep", ri, rj, a, b);
		EXPECT_EQ(std::min(lim, 6u), ri.steps) << "lim=" << lim;
		EXPECT_EQ(lim < 6u, ri.step_limit) << "lim=" << lim;
		EXPECT_EQ(lim >= 6u, ri.halted) << "lim=" << lim;
	}
}

// ---------------------------------------------------------------------------
// Interpreter fallback for unsupported instructions (single-stepped).
// ---------------------------------------------------------------------------

TEST(PpuJit, UnsupportedFirstInstruction)
{
	// stw r5, 16(r6) (not in the inline subset) then a supported instruction
	// and finally SC. The JIT must not build any block over the store.
	const std::vector<u32> prog = {d_form(36, 5, 6, 16), d_form(14, 7, 7, 9), sc_form()};
	for (u64 seed : {1u, 2u, 3u})
	{
		MemorySpace memA;
		MemorySpace memB;
		PpuState a{memA};
		PpuState b{memB};
		seed_states(a, b, prog, seed, 0);
		a.gpr[6] = b.gpr[6] = 0;
		a.gpr[5] = b.gpr[5] = 0xC0FFEE;

		const auto ri = ppu_run(a, 64);
		const auto rj = ppu_run_jit(b, 64);
		expect_same("unsupported-first", ri, rj, a, b);
		EXPECT_TRUE(ri.halted);
		EXPECT_EQ(3u, ri.steps);
	}
}

TEST(PpuJit, UnsupportedInMiddle)
{
	const std::vector<u32> prog = {d_form(14, 2, 2, 5),    // addi r2,r2,5   (block 1)
	                               d_form(36, 5, 6, 16),   // stw r5,16(r6)  (interpreter)
	                               d_form(14, 7, 7, 9),    // addi r7,r7,9   (block 2)
	                               sc_form()};
	for (u64 seed : {11u, 12u, 13u})
	{
		MemorySpace memA;
		MemorySpace memB;
		PpuState a{memA};
		PpuState b{memB};
		seed_states(a, b, prog, seed, 0);
		a.gpr[6] = b.gpr[6] = 0;
		a.gpr[5] = b.gpr[5] = 0xABCDEF;

		const auto ri = ppu_run(a, 64);
		const auto rj = ppu_run_jit(b, 64);
		expect_same("unsupported-middle", ri, rj, a, b);
		EXPECT_TRUE(ri.halted);
	}
}

// The JIT never emits a guest load or store -- `supported_op` has no memory
// opcode, so `stw` single-steps through `ppu_step`, which is where the MMIO
// window lives. A store to a RawSPU control register therefore has to reach the
// attached device under both engines; this is the pin that keeps a future
// load/store fast path from bypassing the window.
TEST(PpuJit, StoreToARawSpuControlRegisterReachesTheDevice)
{
	// stw r5, 0(r6) (interpreted) then SC.
	const std::vector<u32> prog = {d_form(36, 5, 6, 0), sc_form()};
	RecordingMmio devA(reg_ea());
	RecordingMmio devB(reg_ea());
	for (u64 seed : {1u, 2u, 3u})
	{
		MemorySpace memA;
		MemorySpace memB;
		memA.attach_mmio(0, &devA);
		memB.attach_mmio(0, &devB);
		PpuState a{memA};
		PpuState b{memB};
		seed_states(a, b, prog, seed, 0);
		a.gpr[6] = b.gpr[6] = reg_ea();
		a.gpr[5] = b.gpr[5] = 0x1234ABCDu;
		devA.reg_value = devB.reg_value = 0;
		devA.writes = devB.writes = 0;

		const auto ri = ppu_run(a, 64);
		const auto rj = ppu_run_jit(b, 64);
		expect_same("mmio-store", ri, rj, a, b);
		EXPECT_TRUE(ri.halted);
		EXPECT_FALSE(ri.illegal);
		EXPECT_EQ(1u, devA.writes) << "interpreter must deliver the store";
		EXPECT_EQ(1u, devB.writes) << "JIT fallback must deliver the store";
		EXPECT_EQ(reg_ea(), devA.reg_ea_);
		EXPECT_EQ(0x1234ABCDu, devA.reg_value);
		EXPECT_EQ(devA.reg_value, devB.reg_value);
	}
}

// ...and the failure side: with no device behind the slot the store is not
// silently swallowed into RAM, under either engine.
TEST(PpuJit, StoreToAnUnbackedControlRegisterFaults)
{
	const std::vector<u32> prog = {d_form(36, 5, 6, 0), sc_form()};
	for (u64 seed : {4u, 5u})
	{
		MemorySpace memA;
		MemorySpace memB;
		PpuState a{memA};
		PpuState b{memB};
		seed_states(a, b, prog, seed, 0);
		a.gpr[6] = b.gpr[6] = reg_ea();
		a.gpr[5] = b.gpr[5] = 0xDEADBEEFu;

		const auto ri = ppu_run(a, 64);
		const auto rj = ppu_run_jit(b, 64);
		expect_same("mmio-fault", ri, rj, a, b);
		EXPECT_TRUE(ri.halted);
		EXPECT_TRUE(ri.illegal);
		EXPECT_EQ(1u, ri.steps);
	}
}

// ---------------------------------------------------------------------------
// Differential tests: identical seeded programs through both engines.
// ---------------------------------------------------------------------------

TEST(PpuJit, DifferentialStraightLine)
{
	for (u64 seed = 0; seed < 96; seed++)
	{
		const auto words = gen_straight(seed, 32 + (seed % 40));
		MemorySpace memA;
		MemorySpace memB;
		PpuState a{memA};
		PpuState b{memB};
		seed_states(a, b, words, seed, 0);
		const auto ri = ppu_run(a, 1ull << 22);
		const auto rj = ppu_run_jit(b, 1ull << 22);
		expect_same("straight", ri, rj, a, b);
		EXPECT_TRUE(ri.halted) << "seed=" << seed;
		EXPECT_EQ(words.size(), ri.steps) << "seed=" << seed;
	}
}

TEST(PpuJit, DifferentialBranches)
{
	for (u64 seed = 0; seed < 64; seed++)
	{
		const auto words = gen_branchy(seed, 24 + (seed % 32));
		MemorySpace memA;
		MemorySpace memB;
		PpuState a{memA};
		PpuState b{memB};
		seed_states(a, b, words, seed, seed % 12); // small CTR so BDNZ rows terminate
		const auto ri = ppu_run(a, 1ull << 18);
		const auto rj = ppu_run_jit(b, 1ull << 18);
		expect_same("branchy", ri, rj, a, b);
	}
}

TEST(PpuJit, DifferentialBranchesStepLimited)
{
	for (u64 seed = 0; seed < 64; seed++)
	{
		const auto words = gen_branchy(seed, 24 + (seed % 32));
		MemorySpace memA;
		MemorySpace memB;
		PpuState a{memA};
		PpuState b{memB};
		seed_states(a, b, words, seed, 0x7ffffffffffffull); // huge CTR -> loops
		const u64 lim = 1 + (seed * 977) % 5000;
		const auto ri = ppu_run(a, lim);
		const auto rj = ppu_run_jit(b, lim);
		expect_same("branchy-limited", ri, rj, a, b);
		EXPECT_LE(ri.steps, lim) << "seed=" << seed;
	}
}

// ---------------------------------------------------------------------------
// Simple bdnz loop that spans two cached blocks.
// ---------------------------------------------------------------------------
TEST(PpuJit, BdnzLoopAcrossBlocks)
{
	std::vector<u32> prog;
	prog.push_back(d_form(14, 3, 3, 1));   // 0x1000 addi r3,r3,1
	prog.push_back(d_form(14, 4, 4, 2));   // 0x1004 addi r4,r4,2
	prog.push_back(bc_form(0x10, 0, 0x1000 - (kProg + 8))); // 0x1008 bdnz 0x1000
	prog.push_back(sc_form());             // 0x100C sc (fall-through when CTR hits 0)

	// ctr == 0 wraps to 2^64-1 on the first decrement and loops forever
	// (correct PPC semantics), so it is not exercised here.
	for (u64 ctr : {1ull, 2ull, 7ull, 1024ull})
	{
		MemorySpace memA;
		MemorySpace memB;
		PpuState a{memA};
		PpuState b{memB};
		seed_states(a, b, prog, 42, ctr);
		const auto ri = ppu_run(a, 1ull << 22);
		const auto rj = ppu_run_jit(b, 1ull << 22);
		expect_same("bdnz", ri, rj, a, b);
		EXPECT_TRUE(ri.halted) << "ctr=" << ctr;
		EXPECT_EQ(static_cast<u64>(1 + 3 * ctr), ri.steps) << "ctr=" << ctr;
	}
}

// ---------------------------------------------------------------------------
// Self-modifying code across blocks: a store rewrites a later instruction
// every loop iteration, so the cached block at that address must be rebuilt
// on the next visit (hash mismatch). r5 starts as the encoded addi r3,r3,0
// and grows by 8 per pass, so each STW stores a valid addi r3,r3,<8k>.
// Program layout:
//   0x1000 addi r5,r5,8          block A (single instruction; STW below)
//   0x1004 stw r5, 0x1014(r6)    interpreter step: patch word at 0x1014 = r5
//   0x1008 b 0x1014              block B
//   0x100C bdnz 0x1000           block C: loop back
//   0x1010 b 0x1020              block C fall-through when CTR==0
//   0x1014 addi r3,r3,1          block D: patched to addi r3,r3,<r5> each pass
//   0x1018 b 0x100C
//   0x101C addi r7,r7,0
//   0x1020 sc
// ---------------------------------------------------------------------------

TEST(PpuJit, SelfModifyingCodeRebuildsBlock)
{
	// r5 starts as the ENCODED addi r3,r3,0 and gains +8 per pass, so the value
	// the STW stores at 0x1014 is always a valid d_form addi r3,r3,<8k>.
	const u64 kEncodedAddi3Zero = d_form(14, 3, 3, 0);
	std::vector<u32> prog;
	prog.push_back(d_form(14, 5, 5, 8));           // 0x1000
	prog.push_back(d_form(36, 5, 6, 0x1014));      // 0x1004 stw r5, 0x1014(r6)
	prog.push_back(b_form(0x1014 - (kProg + 8)));  // 0x1008 b 0x1014
	prog.push_back(bc_form(0x10, 0, kProg - (kProg + 12)));  // 0x100C bdnz 0x1000
	prog.push_back(b_form(0x1020 - (kProg + 16))); // 0x1010 b 0x1020
	prog.push_back(d_form(14, 3, 3, 1));           // 0x1014 (patched each pass)
	prog.push_back(b_form(0x100C - (kProg + 24))); // 0x1018 b 0x100C
	prog.push_back(d_form(14, 7, 7, 0));           // 0x101C addi r7,r7,0
	prog.push_back(sc_form());                     // 0x1020

	for (u64 ctr : {1ull, 4ull})
	{
		MemorySpace memA;
		MemorySpace memB;
		PpuState a{memA};
		PpuState b{memB};
		seed_states(a, b, prog, 99, ctr);
		a.gpr[3] = b.gpr[3] = 0;
		a.gpr[5] = b.gpr[5] = kEncodedAddi3Zero;
		a.gpr[6] = b.gpr[6] = 0;

		const auto ri = ppu_run(a, 1ull << 22);
		const auto rj = ppu_run_jit(b, 1ull << 22);
		expect_same("selfmod", ri, rj, a, b);
		EXPECT_TRUE(ri.halted) << "ctr=" << ctr;
		// r5 encodes addi r3,r3,8k; r3 accumulates 8+16+... == 4*ctr*(ctr+1).
		EXPECT_EQ(kEncodedAddi3Zero + 8 * ctr, a.gpr[5]) << "ctr=" << ctr;
		EXPECT_EQ(4 * ctr * (ctr + 1), a.gpr[3]) << "ctr=" << ctr;
	}
}