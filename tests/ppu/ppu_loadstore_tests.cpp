#include <cstdint>
#include <cstring>

#include <gtest/gtest.h>

#include "test_helpers.h"

using namespace cellforge::ppu;
using namespace cellforge::ppu::testutil;

namespace {

constexpr u64 U64 = 0xFFFFFFFFFFFFFFFFull;

inline u32 be32(const PpuState& s, u32 ea)
{
	const u8* p = s.mem.cptr(ea);
	return (u32{p[0]} << 24) | (u32{p[1]} << 16) | (u32{p[2]} << 8) | u32{p[3]};
}

inline u16 be16(const PpuState& s, u32 ea)
{
	const u8* p = s.mem.cptr(ea);
	return static_cast<u16>((u16{p[0]} << 8) | u16{p[1]});
}

} // namespace

// ---------------------------------------------------------------------------
// D-form loads/stores
// ---------------------------------------------------------------------------

TEST(PpuLoadStore, DFormInteger)
{
	MemorySpace mem;
	PpuState s{mem};

	// EA 4..7 = [55 66 AA 00], EA 8 = [AA]
	u8* m = s.mem.ptr(4);
	m[0] = 0x55; m[1] = 0x66; m[2] = 0xAA; m[3] = 0x00;
	m[4] = 0xAA;

	// lbz r3, 8(0) -> zero extend byte
	auto r = run_inst(s, d_form(0x22, 3, 0, 8));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0xAA);

	// lhz r3, 4(0) -> zero extend halfword
	r = run_inst(s, d_form(0x28, 3, 0, 4));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x5566);

	// lwz r3, 4(0) -> zero extend word
	r = run_inst(s, d_form(0x20, 3, 0, 4));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x5566AA00u | 0); // [4]=55 [5]=66 [6]=AA [7]=00

	// lha r3, 4(0) -> sign-extend halfword (0x5566 positive)
	r = run_inst(s, d_form(0x2a, 3, 0, 4));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x5566);

	// lha with negative value
	m = s.mem.ptr(12);
	m[0] = 0xFF; m[1] = 0x80;
	r = run_inst(s, d_form(0x2a, 3, 0, 12));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0xFFFFFFFFFFFFFF80ull);

	// stw r3, 20(0) : r3 = 0xDEADBEEF
	s.gpr[3] = 0xDEADBEEF;
	r = run_inst(s, d_form(0x24, 3, 0, 20));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(be32(s, 20), 0xDEADBEEFu);

	// sth r3, 24(0) : stores low half
	r = run_inst(s, d_form(0x2c, 3, 0, 24));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(be16(s, 24), 0xBEEF);

	// stb r3, 26(0) : stores low byte
	r = run_inst(s, d_form(0x26, 3, 0, 26));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(*s.mem.cptr(26), 0xEF);
}

TEST(PpuLoadStore, LoadStoreMultipleWords)
{
	MemorySpace mem;
	PpuState s{mem};

	u8* source = s.mem.ptr(0xf0);
	for (u32 i = 0; i < 12; i++)
	{
		source[i] = static_cast<u8>(0xa0 + i);
	}

	s.gpr[3] = 0x100;
	s.gpr[28] = U64;
	const auto load = run_inst(s, d_form(0x2e, 29, 3, static_cast<u32>(-16)));
	EXPECT_TRUE(executed_ok(load));
	for (u32 i = 0; i < 3; i++)
	{
		EXPECT_EQ(s.gpr[29 + i], be32(s, 0xf0 + 4 * i));
	}
	EXPECT_EQ(s.gpr[28], U64);

	s.gpr[30] = 0x11223344u;
	s.gpr[31] = 0x55667788u;
	const auto store = run_inst(s, d_form(0x2f, 30, 0, 0x200));
	EXPECT_TRUE(executed_ok(store));
	EXPECT_EQ(be32(s, 0x200), 0x11223344u);
	EXPECT_EQ(be32(s, 0x204), 0x55667788u);

	s.gpr[31] = 0x99aabbccu;
	const auto store_last = run_inst(s, d_form(0x2f, 31, 0, 0x210));
	EXPECT_TRUE(executed_ok(store_last));
	EXPECT_EQ(be32(s, 0x210), 0x99aabbccu);
}

TEST(PpuLoadStore, UpdateForms)
{
	MemorySpace mem;
	PpuState s{mem};

	u8* m = s.mem.ptr(0x40);
	m[0]=0x01; m[1]=0x02; m[2]=0x03; m[3]=0x04;

	// lwzu r3, 0x40(4) : load and update r4 (r4 may be r3 guard only)
	s.gpr[4] = 0;
	auto r = run_inst(s, d_form(0x21, 3, 4, 0x40));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x01020304u);
	EXPECT_EQ(s.gpr[4], 0x40);

	// stwu r4, 0x80(5) : store and update r5
	s.gpr[4] = 0x11112222u;
	m = s.mem.ptr(0x80);
	r = run_inst(s, d_form(0x25, 4, 5, 0x80));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(be32(s, 0x80), 0x11112222u);
	EXPECT_EQ(s.gpr[5], 0x80);
}

// ---------------------------------------------------------------------------
// X-form loads/stores
// ---------------------------------------------------------------------------

TEST(PpuLoadStore, XFormInteger)
{
	MemorySpace mem;
	PpuState s{mem};

	u8* m = s.mem.ptr(0x100);
	m[0]=0x10; m[1]=0x20; m[2]=0x30; m[3]=0x40;
	m[4]=0x50; m[5]=0x60; m[6]=0x70; m[7]=0x80;
	m[8]=0x50; m[9]=0x60; m[10]=0x70; m[11]=0x80;
	// 0x104 word = 0x50607080 (positive when viewed as s32)

	// lwz r3, 0(4) [r4=0x100]
	s.gpr[4] = 0x100;
	auto r = run_inst(s, x_form(0x017, 3, 0, 4));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x10203040u);

	// lwax r3, 0(4) instead reacts to low EA in rb
	s.gpr[4] = 0x104;
	r = run_inst(s, x_form(0x155, 3, 0, 4));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x50607080u); // sign-extended 0x50607080 (positive)

	// ldx r3, 0(4) with base+rb
	s.gpr[4] = 0x104;
	r = run_inst(s, x_form(0x015, 3, 0, 4));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x5060708050607080ull); // mem 0x104..0x10B

	// ldzx / load with two operands rA + rB
	s.gpr[4] = 0x100;
	s.gpr[5] = 4;
	r = run_inst(s, x_form(0x017, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x50607080u);

	// stwx r4, r5, r6
	s.gpr[4] = 0x11223344u;
	s.gpr[5] = 0x200;
	s.gpr[6] = 0x10;
	r = run_inst(s, x_form(0x097, 4, 5, 6));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(be32(s, 0x210), 0x11223344u);

	// stdx r4, r5, r6
	s.gpr[4] = 0xCAFEBABEdeadbeefull;
	s.gpr[5] = 0x300;
	s.gpr[6] = 0x8;
	r = run_inst(s, x_form(0x095, 4, 5, 6));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(be32(s, 0x308), 0xCAFEBABEu);
	EXPECT_EQ(be32(s, 0x30C), 0xDEADBEEFu);
}

// ---------------------------------------------------------------------------
// DS-form loads/stores
// ---------------------------------------------------------------------------

TEST(PpuLoadStore, DSForm)
{
	MemorySpace mem;
	PpuState s{mem};

	u8* m = s.mem.ptr(0x20);
	m[0]=0x00; m[1]=0x00; m[2]=0x00; m[3]=0x0A;
	m[4]=0x0B; m[5]=0x0C; m[6]=0x0D; m[7]=0x0E;

	// ld r3, 0x20(0)
	auto r = run_inst(s, ds_form(0x3a, 3, 0, 0x20, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x0000000A0B0C0D0Eull);

	// ldu r3, 0x20(4) : update r4
	s.gpr[4] = 0;
	r = run_inst(s, ds_form(0x3a, 3, 4, 0x20, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x0000000A0B0C0D0Eull);
	EXPECT_EQ(s.gpr[4], 0x20);

	// lwa r3, 0x24(0) : sign-extend s32 0x0B0C0D0E
	r = run_inst(s, ds_form(0x3a, 3, 0, 0x24, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x0B0C0D0Eull);

	// std r4, 0x40(0)
	s.gpr[4] = 0x1122334455667788ull;
	r = run_inst(s, ds_form(0x3e, 4, 0, 0x40, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(be32(s, 0x40), 0x11223344u);
	EXPECT_EQ(be32(s, 0x44), 0x55667788u);

	// stdu r4, 0x40(5) : update r5
	s.gpr[5] = 0;
	r = run_inst(s, ds_form(0x3e, 4, 5, 0x40, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(be32(s, 0x40), 0x11223344u);
	EXPECT_EQ(s.gpr[5], 0x40);
}

// ---------------------------------------------------------------------------
// FP fixed-point forms already covered; byte-reverse here
// ---------------------------------------------------------------------------

TEST(PpuLoadStore, ByteReverse)
{
	MemorySpace mem;
	PpuState s{mem};

	u8* m = s.mem.ptr(0x60);
	m[0]=0x01; m[1]=0x02; m[2]=0x03; m[3]=0x04;
	m[4]=0xAA; m[5]=0xBB;
	m[8]=0x11; m[9]=0x22; m[10]=0x33; m[11]=0x44; m[12]=0x55; m[13]=0x66; m[14]=0x77; m[15]=0x88;

	// lwbrx r3, 0, r4 (little-endian word 0x04030201)
	s.gpr[4] = 0x60;
	auto r = run_inst(s, x_form(0x216, 3, 0, 4));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x04030201u);

	// lhbrx r3, 0, r4 (LE halfword 0xBBAA)
	s.gpr[4] = 0x64;
	r = run_inst(s, x_form(0x316, 3, 0, 4));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0xBBAAu);

	// lwbrx guarded by rA==0 semantics: also test with rA base
	s.gpr[4] = 0x60;
	s.gpr[5] = 0;
	r = run_inst(s, x_form(0x216, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x04030201u);

	// sthbrx r4, 0, r5 (stores LE halfword)
	s.gpr[4] = 0x12345678u;
	s.gpr[5] = 0x68;
	r = run_inst(s, x_form(0x396, 4, 0, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(*s.mem.cptr(0x68), 0x78);
	EXPECT_EQ(*s.mem.cptr(0x69), 0x56);

	// stdbrx r4, 0, r5 (stores LE doubleword)
	s.gpr[4] = 0x1122334455667788ull;
	s.gpr[5] = 0x70;
	r = run_inst(s, x_form(0x294, 4, 0, 5));
	EXPECT_TRUE(executed_ok(r));
	for (u32 i = 0; i < 8; i++)
	{
		EXPECT_EQ(s.mem.cptr(0x70)[i], static_cast<u8>(0x1122334455667788ull >> (8 * i)));
	}
}

// ---------------------------------------------------------------------------
// String-move instructions
// ---------------------------------------------------------------------------

TEST(PpuLoadStore, StringMove)
{
	MemorySpace mem;
	PpuState s{mem};

	u8* m = s.mem.ptr(0x80);
	for (u32 i = 0; i < 10; i++)
	{
		m[i] = static_cast<u8>(0x10 + i);
	}

	// lswx r0, r4, r5 with XER count 10, base 0x80
	s.gpr[4] = 0x80;
	s.gpr[5] = 0;
	s.xer_set_cnt(10);
	auto r = run_inst(s, x_form(0x215, 0, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[0], 0x10111213u);
	EXPECT_EQ(s.gpr[1], 0x14151617u);
	EXPECT_EQ(s.gpr[2], 0x18190000u); // 2 bytes, left-justified

	// stswx r6, r7, r8 (count 6 from XER, base 0x90)
	s.gpr[6] = 0xA1B2C3D4u;
	s.gpr[7] = 0x90;
	s.gpr[8] = 0;
	s.xer_set_cnt(6);
	r = run_inst(s, x_form(0x295, 6, 7, 8));
	EXPECT_TRUE(executed_ok(r));
	for (u32 i = 0; i < 6; i++)
	{
		EXPECT_EQ(s.mem.cptr(0x90)[i], static_cast<u8>((0xA1B2C3D4ull) >> (24 - 8 * i)));
	}

	// lswi r0, r4, 20 (immediate length in rb field)
	s.gpr[4] = 0xA0;
	s.gpr[0] = s.gpr[1] = s.gpr[2] = s.gpr[3] = 0;
	u8* ms = s.mem.ptr(0xA0);
	for (u32 i = 0; i < 20; i++)
	{
		ms[i] = static_cast<u8>(i);
	}
	r = run_inst(s, x_form(0x255, 0, 4, 20));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[0], 0x00010203u);
	EXPECT_EQ(s.gpr[1], 0x04050607u);
	EXPECT_EQ(s.gpr[2], 0x08090A0Bu);
	EXPECT_EQ(s.gpr[3], 0x0C0D0E0Fu);
	EXPECT_EQ(s.gpr[4], 0x10111213u); // count 20 -> 5 full words, wraps to r4

	// stswi r6, r7, 8 : stores gpr[6], then gpr[7]
	s.gpr[6] = 0xF1E2D3C4u;
	s.gpr[7] = 0xC0;
	r = run_inst(s, x_form(0x2d5, 6, 7, 8));
	EXPECT_TRUE(executed_ok(r));
	for (u32 i = 0; i < 8; i++)
	{
		const u64 src = i < 4 ? static_cast<u64>(0xF1E2D3C4u) : static_cast<u64>(0x000000C0u);
		EXPECT_EQ(s.mem.cptr(0xC0)[i], static_cast<u8>(src >> (24 - 8 * (i % 4))));
	}
}

// ---------------------------------------------------------------------------
// Reservation (LLR) instructions
// ---------------------------------------------------------------------------

TEST(PpuLoadStore, Reservation)
{
	MemorySpace mem;
	PpuState s{mem};

	u8* m = s.mem.ptr(0x200);
	m[0]=0xDE; m[1]=0xAD; m[2]=0xBE; m[3]=0xEF;

	// lwarx r3, r4, r5 (r4=0x200)
	s.gpr[4] = 0x200;
	s.gpr[5] = 0;
	auto r = run_inst(s, x_form(0x014, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0xDEADBEEFu);
	EXPECT_TRUE(s.mem.reservation_valid());
	EXPECT_EQ(s.mem.reservation_ea(), 0x200);

	// stwcx. r6, r4, r5 : reservation intact -> CR0.EQ
	s.gpr[6] = 0x01020304u;
	s.gpr[4] = 0x200;
	s.gpr[5] = 0;
	r = run_inst(s, x_form(0x096, 6, 4, 5, false, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(be32(s, 0x200), 0x01020304u);
	EXPECT_EQ(s.cr_field(0), 0b0010); // EQ set

	// stwcx. after modifying memory -> reservation lost, no store, EQ clear
	s.gpr[4] = 0x200;
	s.gpr[5] = 0;
	auto r2 = run_inst(s, x_form(0x014, 3, 4, 5)); // lwarx re-reserves
	EXPECT_TRUE(executed_ok(r2));
	*s.mem.ptr(0x200) = 0x00; // clobber a byte
	s.gpr[6] = 0xAAAAAAAAu;
	s.gpr[4] = 0x200;
	s.gpr[5] = 0;
	r = run_inst(s, x_form(0x096, 6, 4, 5, false, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.cr_field(0), 0); // EQ clear -> store did not commit
	EXPECT_EQ(*s.mem.cptr(0x200), 0x00);

	// stwcx. with no reservation -> also refused
	s.gpr[6] = 0xBBBBBBBBu;
	s.gpr[4] = 0x200;
	s.gpr[5] = 0;
	r = run_inst(s, x_form(0x096, 6, 4, 5, false, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.cr_field(0), 0);
	// memory is 00 02 03 04 (clobbered byte + earlier store tail)
	EXPECT_EQ(be32(s, 0x200), 0x00020304u);
}

// The four reservation opcodes are the only unaligned-intolerant memory
// instructions in the reference (`PPUThread.cpp:3397,3543`). An unaligned
// lwarx/ldarx/stwcx./stdcx. faults and -- for the loads -- leaves no
// reservation behind, because the alignment check sits above the reserve.
TEST(PpuLoadStore, AtomicsFaultOnUnalignedAddresses)
{
	MemorySpace mem;
	PpuState s{mem};

	auto run_at = [&](u32 word, u32 addr) {
		s.mem.reservation_clear();
		s.gpr[4] = addr;
		s.gpr[5] = 0;
		s.gpr[6] = 0x11223344u;
		return run_inst(s, word);
	};

	// lwarx needs 4-byte alignment.
	for (u32 addr : {0x201u, 0x202u, 0x203u, 0x206u})
	{
		const PpuRunResult r = run_at(x_form(0x014, 3, 4, 5), addr);
		EXPECT_TRUE(r.illegal) << "lwarx addr=" << addr;
		EXPECT_TRUE(r.memory_fault) << "lwarx addr=" << addr;
		EXPECT_TRUE(r.halted) << "lwarx addr=" << addr;
		EXPECT_FALSE(s.mem.reservation_valid()) << "lwarx addr=" << addr;
	}
	// ldarx needs 8-byte alignment.
	for (u32 addr : {0x201u, 0x204u, 0x207u})
	{
		const PpuRunResult r = run_at(x_form(0x054, 3, 4, 5), addr);
		EXPECT_TRUE(r.illegal) << "ldarx addr=" << addr;
		EXPECT_TRUE(r.memory_fault) << "ldarx addr=" << addr;
		EXPECT_FALSE(s.mem.reservation_valid()) << "ldarx addr=" << addr;
	}
	// stwcx. needs 4-byte alignment.
	for (u32 addr : {0x201u, 0x202u, 0x206u})
	{
		const PpuRunResult r = run_at(x_form(0x096, 6, 4, 5, false, true), addr);
		EXPECT_TRUE(r.illegal) << "stwcx addr=" << addr;
		EXPECT_TRUE(r.memory_fault) << "stwcx addr=" << addr;
	}
	// stdcx. needs 8-byte alignment.
	for (u32 addr : {0x201u, 0x204u, 0x207u})
	{
		const PpuRunResult r = run_at(x_form(0x0d6, 6, 4, 5, false, true), addr);
		EXPECT_TRUE(r.illegal) << "stdcx addr=" << addr;
		EXPECT_TRUE(r.memory_fault) << "stdcx addr=" << addr;
	}

	// Alignment is the only new gate: an aligned reservation still commits.
	s.mem.reservation_clear();
	s.gpr[4] = 0x200;
	s.gpr[5] = 0;
	s.gpr[3] = 0;
	EXPECT_TRUE(executed_ok(run_inst(s, x_form(0x014, 3, 4, 5))));
	EXPECT_TRUE(s.mem.reservation_valid());
	s.gpr[6] = 0x55667788u;
	EXPECT_TRUE(executed_ok(run_inst(s, x_form(0x096, 6, 4, 5, false, true))));
	EXPECT_EQ(s.cr_field(0), 0b0010); // EQ set
	EXPECT_EQ(be32(s, 0x200), 0x55667788u);
}

// ---------------------------------------------------------------------------
// Signed halfword/byte paths and out-of-range faults
// ---------------------------------------------------------------------------
TEST(PpuLoadStore, Dcbz)
{
	MemorySpace mem;
	PpuState s{mem};

	u8* m = s.mem.ptr(0x800);
	for (u32 i = 0; i < 256; i++)
	{
		m[i] = 0xFF;
	}

	// dcbz r4, r5 with EA 0x810 -> zeroes the [0x800, 0x880) line only
	s.gpr[4] = 0x800;
	s.gpr[5] = 0x10;
	auto r = run_inst(s, x_form(0x3f6, 0, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	for (u32 i = 0; i < 128; i++)
	{
		EXPECT_EQ(s.mem.cptr(0x800)[i], 0);
	}
	for (u32 i = 128; i < 256; i++)
	{
		EXPECT_EQ(s.mem.cptr(0x800)[i], 0xFF);
	}

	// a line that starts past the end of RAM faults instead of writing past the image
	s.gpr[4] = 0x10000000; // line start at end of RAM
	s.gpr[5] = 0;
	r = run_inst(s, x_form(0x3f6, 0, 4, 5));
	EXPECT_TRUE(r.illegal);
}

TEST(PpuLoadStore, FaultOnOutOfRange)
{
	MemorySpace mem;
	PpuState s{mem};

	s.gpr[4] = 0x0FFFFFFC; // 4 bytes short of the end
	auto r = run_inst(s, d_form(0x20, 3, 4, 8)); // lwz r3, 8(4)
	EXPECT_TRUE(r.illegal);
	EXPECT_TRUE(r.memory_fault);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.illegal_pc, 0);

	s.gpr[4] = 0x0FFFFFF0;
	r = run_inst(s, d_form(0x20, 3, 4, 16)); // still within (0x0FFFFFF0+16 = 0x10000000) -> fault
	EXPECT_TRUE(r.illegal);
	EXPECT_TRUE(r.memory_fault);
}

TEST(PpuLoadStore, VectorLoadStore)
{
	MemorySpace mem;
	PpuState s{mem};

	u8* m = s.mem.ptr(0x200);
	for (u32 i = 0; i < 16; i++)
	{
		m[i] = static_cast<u8>(i + 1);
	}

	s.gpr[4] = 0x203;
	auto r = run_inst(s, 0x7c0020ce);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[0][0], 0x0102030405060708ull);
	EXPECT_EQ(s.vr[0][1], 0x090a0b0c0d0e0f10ull);

	s.vr[0] = {0x1122334455667788ull, 0x99aabbccddeeff00ull};
	s.gpr[5] = 0x241;
	r = run_inst(s, 0x7c0029ce);
	EXPECT_TRUE(executed_ok(r));
	const u8 expected[16] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
	                         0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x00};
	for (u32 i = 0; i < 16; i++)
	{
		EXPECT_EQ(s.mem.cptr(0x240)[i], expected[i]);
	}

	s.vr[2] = {0x0123456789abcdefull, 0xfedcba9876543210ull};
	s.vr[3] = {0x1111111111111111ull, 0x2222222222222222ull};
	r = run_inst(s, 0x10221cc4);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[1][0], 0x1032547698badcfeull);
	EXPECT_EQ(s.vr[1][1], 0xdcfe98ba54761032ull);
}

TEST(PpuLoadStore, VectorStatusControl)
{
	MemorySpace mem;
	PpuState s{mem};

	s.vr[2] = {0x0123456789abcdefull, 0xffffffff00010001ull};
	auto r = run_inst(s, vx_form(0x644, 0, 0, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vscr, 0x10001u);

	s.vr[5] = {0x1122334455667788ull, 0x99aabbccddeeff00ull};
	r = run_inst(s, vx_form(0x604, 5, 0, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[5][0], 0x1122334455667788ull);
	EXPECT_EQ(s.vr[5][1], 0x99aabbcc00010001ull);

	s.vr[2] = {0ull, 0xffffffff00000000ull};
	r = run_inst(s, vx_form(0x644, 0, 0, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vscr, 0u);
}

TEST(PpuLoadStore, VectorLeftRightIndexed)
{
	MemorySpace mem;
	PpuState s{mem};

	u8* m = s.mem.ptr(0x200);
	for (u32 i = 0; i < 32; i++)
	{
		m[i] = static_cast<u8>(i + 1);
	}

	// lvlx v1,r0,r4 and lvrx v2,r0,r4 at offset 3 reassemble the 16 bytes
	// starting at EA 0x203.
	s.gpr[4] = 0x203;
	auto r = run_inst(s, x_form(0x207, 1, 0, 4));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[1][0], 0x0405060708090a0bull);
	EXPECT_EQ(s.vr[1][1], 0x0c0d0e0f10000000ull);

	r = run_inst(s, x_form(0x227, 2, 0, 4));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[2][0], 0ull);
	EXPECT_EQ(s.vr[2][1], 0x0000000000010203ull);

	s.vr[1] = {0x0001020304050607ull, 0x08090a0b0c0d0e0full};

	// stvlx v1,r0,r5 writes the leading 15 bytes at EA 0x241.
	s.gpr[5] = 0x241;
	r = run_inst(s, x_form(0x287, 1, 0, 5));
	EXPECT_TRUE(executed_ok(r));
	for (u32 i = 0; i < 15; i++)
	{
		EXPECT_EQ(s.mem.cptr(0x241)[i], static_cast<u8>(i));
	}

	// stvrx v1,r0,r6 writes the trailing 2 bytes at EA 0x260..0x261.
	s.gpr[6] = 0x262;
	r = run_inst(s, x_form(0x2a7, 1, 0, 6));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.mem.cptr(0x260)[0], 0x0e);
	EXPECT_EQ(s.mem.cptr(0x260)[1], 0x0f);
}

TEST(PpuLoadStore, VectorMergePermuteAndArithmetic)
{
	MemorySpace mem;
	PpuState s{mem};

	// vmrghw v19,v16,v19
	s.vr[16] = {0x1111111122222222ull, 0x0000000000000000ull};
	s.vr[19] = {0x3333333344444444ull, 0ull};
	auto r = run_inst(s, 0x1270988c);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[19][0], 0x1111111133333333ull);
	EXPECT_EQ(s.vr[19][1], 0x2222222244444444ull);

	// vmrglw v12,v12,v9
	s.vr[12] = {0x1111111122222222ull, 0x3333333344444444ull};
	s.vr[9] = {0x1111111111111111ull, 0xbbbbbbbbccccccccull};
	r = run_inst(s, 0x118c498c);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[12][0], 0x33333333bbbbbbbbull);
	EXPECT_EQ(s.vr[12][1], 0x44444444ccccccccull);

	// vperm v14,v5,v5,v10 with identity indices copies v5.
	s.vr[5] = {0x0001020304050607ull, 0x08090a0b0c0d0e0full};
	s.vr[10] = {0x0001020304050607ull, 0x08090a0b0c0d0e0full};
	r = run_inst(s, 0x11c52aab);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[14][0], s.vr[5][0]);
	EXPECT_EQ(s.vr[14][1], s.vr[5][1]);

	// vsel v1,v1,v8,v13 picks v1 when the mask is clear, v8 when set.
	s.vr[1] = {0x0102030405060708ull, 0x090a0b0c0d0e0full};
	s.vr[8] = {0x1011121314151617ull, 0x18191a1b1c1d1e1full};
	s.vr[13] = {0ull, 0ull};
	r = run_inst(s, 0x1021436a);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[1][0], 0x0102030405060708ull);
	EXPECT_EQ(s.vr[1][1], 0x090a0b0c0d0e0full);
	s.vr[13] = {~0ull, ~0ull};
	r = run_inst(s, 0x1021436a);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[1][0], 0x1011121314151617ull);
	EXPECT_EQ(s.vr[1][1], 0x18191a1b1c1d1e1full);

	// vandc v1,v12,v9 = v12 & ~v9
	s.vr[12] = {0xff00ff00ff00ff00ull, 0x0f0f0f0f0f0f0f0full};
	s.vr[9] = {0xffff0000ffff0000ull, 0xffffffff00000000ull};
	r = run_inst(s, 0x102c4c44);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[1][0], 0x0000ff000000ff00ull);
	EXPECT_EQ(s.vr[1][1], 0x000000000f0f0f0full);

	// vsubfp v13,v13,v11 and vrefp v13,v12
	s.vr[13] = {0x4080000040800000ull, 0x4080000040800000ull}; // 4.0
	s.vr[11] = {0x3fc000003fc00000ull, 0x3fc000003fc00000ull}; // 1.5
	r = run_inst(s, 0x11ad584a);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[13][0], 0x4020000040200000ull); // 2.5
	EXPECT_EQ(s.vr[13][1], 0x4020000040200000ull);

	s.vr[12] = {0x4000000040000000ull, 0x4000000040000000ull}; // 2.0
	r = run_inst(s, 0x11a0610a);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[13][0], 0x3f0000003f000000ull); // 0.5
	EXPECT_EQ(s.vr[13][1], 0x3f0000003f000000ull);

	// vcmpeqfp v11,v12,v11 and vcmpgtfp v15,v15,v1
	s.vr[12] = {0x3f8000003f800000ull, 0x3f8000003f800000ull};
	s.vr[11] = {0x3f8000003f800000ull, 0x3f8000003f800000ull};
	r = run_inst(s, 0x116c58c6);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[11][0], ~0ull);
	EXPECT_EQ(s.vr[11][1], ~0ull);

	s.vr[15] = {0x4000000040000000ull, 0x4000000040000000ull};
	s.vr[1] = {0x3f8000003f800000ull, 0x3f8000003f800000ull};
	r = run_inst(s, 0x11ef0ac6);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[15][0], ~0ull);
	EXPECT_EQ(s.vr[15][1], ~0ull);
}

TEST(PpuLoadStore, VectorByteArithmetic)
{
	MemorySpace mem;
	PpuState s{mem};

	s.vr[4] = {0x0001020304050607ull, 0x08090a0b0c0d0e0full};
	s.vr[5] = {0xffffffffffffffffull, 0xffffffffffffffffull};
	auto r = run_inst(s, vx_form(0x000, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[3][0], 0xff00010203040506ull);
	EXPECT_EQ(s.vr[3][1], 0x0708090a0b0c0d0eull);

	s.vr[4] = {0x0001800304050607ull, 0x08090a0b800dfe0full};
	s.vr[5] = {0x0202020202020202ull, 0x0202020202020202ull};
	r = run_inst(s, vx_form(0x600, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[3][0], 0x00007e0102030405ull);
	EXPECT_EQ(s.vr[3][1], 0x060708097e0bfc0dull);
}

TEST(PpuLoadStore, VectorSignedHalfwordSaturatingPack)
{
	MemorySpace mem;
	PpuState s{mem};

	s.vr[4] = {0x007f0080ff80ff7full, 0x00001234ff0000ffull};
	s.vr[5] = {0x0001fffe0002fffdull, 0x0003fffc0004fffbull};
	auto r = run_inst(s, vx_form(0x18e, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[3][0], 0x01fe02fd03fc04fbull);
	EXPECT_EQ(s.vr[3][1], 0x7f7f8080007f807full);
}

TEST(PpuLoadStore, VectorHighByteMerge)
{
	MemorySpace mem;
	PpuState s{mem};

	s.vr[4] = {0x0001020304050607ull, 0x08090a0b0c0d0e0full};
	s.vr[5] = {0x1011121314151617ull, 0x18191a1b1c1d1e1full};
	auto r = run_inst(s, vx_form(0x00c, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[3][0], 0x180819091a0a1b0bull);
	EXPECT_EQ(s.vr[3][1], 0x1c0c1d0d1e0e1f0full);
}

TEST(PpuLoadStore, VectorEvenUnsignedByteMultiplyLow)
{
	MemorySpace mem;
	PpuState s{mem};

	s.vr[4] = {0x0001020304050607ull, 0x08090a0b0c0d0e0full};
	s.vr[5] = {0x1011121314151617ull, 0x18191a1b1c1d1e1full};
	auto r = run_inst(s, vx_form(0x208, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[3][0], 0x0000002400500084ull);
	EXPECT_EQ(s.vr[3][1], 0x00c00104015001a4ull);
}

TEST(PpuLoadStore, VectorSignedByteSaturatingSubtraction)
{
	MemorySpace mem;
	PpuState s{mem};

	s.vr[4] = {0x7f8000017f800001ull, 0x7f8000017f800001ull};
	s.vr[5] = {0x01018080ffffffffull, 0x01018080ffffffffull};
	auto r = run_inst(s, vx_form(0x700, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[3][0], 0x7e807f7f7f810102ull);
	EXPECT_EQ(s.vr[3][1], 0x7e807f7f7f810102ull);
}

TEST(PpuLoadStore, VectorByteBitAndOctetShifts)
{
	MemorySpace mem;
	PpuState s{mem};

	s.vr[4] = {0x0001020304050607ull, 0x08090a0b0c0d0e0full};
	s.vr[5] = {0x0102030405060708ull, 0x0000000000000007ull};
	auto r = run_inst(s, vx_form(0x104, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[3][0], 0x0004103080400007ull);
	EXPECT_EQ(s.vr[3][1], 0x08090a0b0c0d0e80ull);

	s.vr[5] = {0x0000000000000000ull, 0x0000000000000002ull};
	r = run_inst(s, vx_form(0x40c, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[3][0], 0x0203040506070809ull);
	EXPECT_EQ(s.vr[3][1], 0x0a0b0c0d0e0f0000ull);

	s.vr[5] = {0x0000000000000000ull, 0x00000000000000ffull};
	r = run_inst(s, vx_form(0x40c, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[3][0], 0x0f00000000000000ull);
	EXPECT_EQ(s.vr[3][1], 0x0000000000000000ull);
}

TEST(PpuLoadStore, VectorByteModuloSubtraction)
{
	MemorySpace mem;
	PpuState s{mem};

	s.vr[4] = {0x0001020304050607ull, 0x08090a0b0c0d0e0full};
	s.vr[5] = {0xffffffffffffffffull, 0xffffffffffffffffull};
	auto r = run_inst(s, vx_form(0x400, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[3][0], 0x0102030405060708ull);
	EXPECT_EQ(s.vr[3][1], 0x090a0b0c0d0e0f10ull);
}

TEST(PpuLoadStore, VectorHalfwordSumSaturation)
{
	MemorySpace mem;
	PpuState s{mem};

	s.vr[4] = {0x0001000200030004ull, 0x7fff8000ffffffffull};
	s.vr[5] = {0x0000000a0000000bull, 0xfffffffeffffffffull};
	auto r = run_inst(s, vx_form(0x648, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[3][0], 0x0000000d00000012ull);
	EXPECT_EQ(s.vr[3][1], 0xfffffffdfffffffdull);

	s.vr[4] = {0x7fff7fff7fff7fffull, 0x8000800080008000ull};
	s.vr[5] = {0x7fffffff7fffffffull, 0x8000000080000000ull};
	r = run_inst(s, vx_form(0x648, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[3][0], 0x7fffffff7fffffffull);
	EXPECT_EQ(s.vr[3][1], 0x8000000080000000ull);
}

TEST(PpuLoadStore, VectorSplatConvertAndShift)
{
	MemorySpace mem;
	PpuState s{mem};

	// vspltisw v1,1 ; vspltisw v0,0 ; vcfsx v1,v1,0
	auto r = run_inst(s, 0x1021038c);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[1][0], 0x0000000100000001ull);
	EXPECT_EQ(s.vr[1][1], 0x0000000100000001ull);

	r = run_inst(s, 0x1000038c);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[0][0], 0ull);
	EXPECT_EQ(s.vr[0][1], 0ull);

	r = run_inst(s, 0x10200b4a);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[1][0], 0x3f8000003f800000ull);
	EXPECT_EQ(s.vr[1][1], 0x3f8000003f800000ull);

	// vsldoi v1,v1,v0,12 ; vmr v28,v1
	r = run_inst(s, 0x1021032c);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[1][0], 0x3f80000000000000ull);
	EXPECT_EQ(s.vr[1][1], 0ull);

	r = run_inst(s, 0x13810c84);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[28][0], s.vr[1][0]);
	EXPECT_EQ(s.vr[28][1], s.vr[1][1]);

	// vsldoi v13,v0,v1,12 shifts the other operand into the low bytes.
	s.vr[1] = {0x3f8000003f800000ull, 0x3f8000003f800000ull};
	r = run_inst(s, 0x11a00b2c);
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vr[13][0], 0x000000003f800000ull);
	EXPECT_EQ(s.vr[13][1], 0x3f8000003f800000ull);
}
