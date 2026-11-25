#include <cstdint>

#include <gtest/gtest.h>

#include "../../src/ppu/decoder.h"
#include "test_helpers.h"

using namespace cellforge::ppu;
using namespace cellforge::ppu::testutil;

namespace {

// sign-extend helpers mirrored from the decoder for expectations
u64 sext(u64 v, int bits)
{
	return (v & (u64{1} << (bits - 1))) ? (v | ~((u64{1} << bits) - 1)) : v;
}

} // namespace

// ---------------------------------------------------------------------------
// D-form arithmetic / logical
// ---------------------------------------------------------------------------

TEST(PpuDecoder, DFormImmediate)
{
	// addi r3, r4, -5
	const auto a = ppu_decode(d_form(0x0e, 3, 4, static_cast<u32>(-5)));
	EXPECT_EQ(a.op, PpuOpcode::ADDI);
	EXPECT_EQ(a.rd, 3);
	EXPECT_EQ(a.ra, 4);
	EXPECT_EQ(a.simm16, -5);

	// addis r1, r0, 16  ->  simm16 = 16, shifted at execute time
	const auto b = ppu_decode(d_form(0x0f, 1, 0, 0x10));
	EXPECT_EQ(b.op, PpuOpcode::ADDIS);
	EXPECT_EQ(b.simm16, 0x10);

	// addic. r6, r7, -1  (Rc implicit in primary 13)
	const auto c = ppu_decode(d_form(0x0d, 6, 7, static_cast<u32>(-1)));
	EXPECT_EQ(c.op, PpuOpcode::ADDIC);
	EXPECT_TRUE(c.rc0);
	EXPECT_EQ(c.simm16, -1);

	const auto d = ppu_decode(d_form(0x0c, 6, 7, static_cast<u32>(-1)));
	EXPECT_EQ(d.op, PpuOpcode::ADDIC);
	EXPECT_FALSE(d.rc0);
	EXPECT_EQ(d.simm16, -1);

	// subfic r5, r5, 10
	const auto e = ppu_decode(d_form(0x08, 5, 5, 10));
	EXPECT_EQ(e.op, PpuOpcode::SUBFIC);
	EXPECT_EQ(e.simm16, 10);
}

TEST(PpuDecoder, DFormLogical)
{
	const u32 v = 0xabcd'1234;
	EXPECT_EQ(ppu_decode(d_form(0x18, 3, 3, v & 0xffff)).op, PpuOpcode::ORI);
	EXPECT_EQ(ppu_decode(d_form(0x19, 3, 3, v & 0xffff)).op, PpuOpcode::ORIS);
	EXPECT_EQ(ppu_decode(d_form(0x1a, 3, 3, v & 0xffff)).op, PpuOpcode::XORI);
	EXPECT_EQ(ppu_decode(d_form(0x1b, 3, 3, v & 0xffff)).op, PpuOpcode::XORIS);
	EXPECT_EQ(ppu_decode(d_form(0x1c, 3, 3, v & 0xffff)).op, PpuOpcode::ANDI);
	EXPECT_EQ(ppu_decode(d_form(0x1d, 3, 3, v & 0xffff)).op, PpuOpcode::ANDIS);

	const auto o = ppu_decode(d_form(0x18, 2, 1, 0x00f0));
	EXPECT_EQ(o.uimm16, 0x00f0);
	EXPECT_EQ(o.ra, 1);
}

TEST(PpuDecoder, LoadStoreMultiple)
{
	const auto load = ppu_decode(d_form(0x2e, 29, 4, static_cast<u32>(-8)));
	EXPECT_EQ(load.op, PpuOpcode::LMW);
	EXPECT_EQ(load.rd, 29);
	EXPECT_EQ(load.ra, 4);
	EXPECT_EQ(load.simm16, -8);

	const auto store = ppu_decode(d_form(0x2f, 30, 0, 16));
	EXPECT_EQ(store.op, PpuOpcode::STMW);
	EXPECT_EQ(store.rs, 30);
	EXPECT_EQ(store.ra, 0);
	EXPECT_EQ(store.simm16, 16);
}

TEST(PpuDecoder, Traps)
{
	// TWI r4, -1_D: primary 3, TO in bo position.
	const auto t = ppu_decode(d_form_trap(0x03, 0x10, 4, static_cast<u32>(-1)));
	EXPECT_EQ(t.op, PpuOpcode::TWI);
	EXPECT_EQ(t.bo, 0x10);
	EXPECT_EQ(t.simm16, -1);

	// TDI r5, 123
	const auto u = ppu_decode(d_form_trap(0x02, 0x08, 5, 123));
	EXPECT_EQ(u.op, PpuOpcode::TDI);
	EXPECT_EQ(u.bo, 0x08);
	EXPECT_EQ(u.simm16, 123);

	// TW r4, r5 (XO 0x04), TD r4, r5 (XO 0x44)
	const auto x = ppu_decode(x_form_trap(0x004, 0x04, 4, 5));
	EXPECT_EQ(x.op, PpuOpcode::TW);
	EXPECT_EQ(x.bo, 0x04);
	EXPECT_EQ(x.ra, 4);
	EXPECT_EQ(x.rb, 5);

	const auto y = ppu_decode(x_form_trap(0x044, 0x02, 2, 3));
	EXPECT_EQ(y.op, PpuOpcode::TD);
	EXPECT_EQ(y.bo, 0x02);
}

TEST(PpuDecoder, AliasOpcodeIdentity)
{
	const auto isync = ppu_decode(xl_form(0x096, 0, 0));
	EXPECT_EQ(isync.op, PpuOpcode::ISYNC);

	const auto mtcrf = ppu_decode(x_mtcrf(5, 0x08, false));
	EXPECT_EQ(mtcrf.op, PpuOpcode::MTCRF);

	const auto mtocrf = ppu_decode(x_mtcrf(5, 0x08, true));
	EXPECT_EQ(mtocrf.op, PpuOpcode::MTOCRF);

	const auto frsqrte = ppu_decode(fp_a_form(63, 0x1a, 3, 0, 1, 0));
	EXPECT_EQ(frsqrte.op, PpuOpcode::FRSQRTE);
}

// ---------------------------------------------------------------------------
// Branch-adjacent forms
// ---------------------------------------------------------------------------

TEST(PpuDecoder, Branches)
{
	// b -4 (li field = -1 after >>2)
	const auto b = ppu_decode(b_form(-4));
	EXPECT_EQ(b.op, PpuOpcode::B);
	EXPECT_EQ(b.li, -4);

	// bc 10, 4, +0x100 (bo=10, bi=4)
	const auto c = ppu_decode(bc_form(10, 4, 0x100));
	EXPECT_EQ(c.op, PpuOpcode::BC);
	EXPECT_EQ(c.bo, 10);
	EXPECT_EQ(c.bi, 4);
	EXPECT_EQ(c.bd, 0x100);

	// bl 0x20 (link)
	const auto l = ppu_decode(b_form(0x20, false, true));
	EXPECT_EQ(l.op, PpuOpcode::B);
	EXPECT_TRUE(l.lk);

	// bclr 20, 2 (XO 0x10)
	const auto clr = ppu_decode(xl_form(0x010, 20, 2));
	EXPECT_EQ(clr.op, PpuOpcode::BCLR);
	EXPECT_EQ(clr.bo, 20);
	EXPECT_EQ(clr.bi, 2);

	// bcctr 4, 3 (XO 0x210)
	const auto ctr = ppu_decode(xl_form(0x210, 4, 3));
	EXPECT_EQ(ctr.op, PpuOpcode::BCCTR);
	EXPECT_EQ(ctr.bo, 4);
	EXPECT_EQ(ctr.bi, 3);
}

TEST(PpuDecoder, MFormRevCheck)
{
	// rlwinm r3, r4, 5, 0, 31
	const auto r = ppu_decode(m_form(0x15, 4, 3, 5, 0, 31));
	EXPECT_EQ(r.op, PpuOpcode::RLWINM);
	EXPECT_EQ(r.rs, 4);
	EXPECT_EQ(r.ra, 3);
	EXPECT_EQ(r.sh32, 5);
	EXPECT_EQ(r.mb32, 0);
	EXPECT_EQ(r.me32, 31);
}

// ---------------------------------------------------------------------------
// X-form: OE / Rc, ADDC, DIV family, MFCR/MFOCRF, SPR field
// ---------------------------------------------------------------------------

TEST(PpuDecoder, SubfcAddc)
{
	// subfc r0, r3, r4
	const auto s = ppu_decode(x_form(0x008, 0, 3, 4));
	EXPECT_EQ(s.op, PpuOpcode::SUBFC);
	EXPECT_FALSE(s.oe);
	EXPECT_FALSE(s.rc0);

	// addc r3, r4, r5  (XO 0x00a)
	const auto a = ppu_decode(x_form(0x00a, 3, 4, 5));
	EXPECT_EQ(a.op, PpuOpcode::ADDC);
	EXPECT_EQ(a.rd, 3);

	// subfc. r10, r11, r12 (Rc set, OE clear)
	const auto s2 = ppu_decode(x_form(0x008, 10, 11, 12, false, true));
	EXPECT_EQ(s2.op, PpuOpcode::SUBFC);
	EXPECT_TRUE(s2.rc0);

	// addc. r6, r7, r8 (XO 0x20a)
	const auto a2 = ppu_decode(x_form(0x20a, 6, 7, 8, false, true));
	EXPECT_EQ(a2.op, PpuOpcode::ADDC);
	EXPECT_TRUE(a2.rc0);
}

TEST(PpuDecoder, DivFamilyOeForms)
{
	// divw r3, r4, r5 (XO 0x1eb)
	const auto r = ppu_decode(x_form(0x1eb, 3, 4, 5));
	EXPECT_EQ(r.op, PpuOpcode::DIVW);
	EXPECT_FALSE(r.oe);

	// divwo. r6, r7, r8 (XO 0x3eb, OE + Rc)
	const auto o = ppu_decode(x_form(0x3eb, 6, 7, 8, true, true));
	EXPECT_EQ(o.op, PpuOpcode::DIVW);
	EXPECT_TRUE(o.oe);
	EXPECT_TRUE(o.rc0);

	// divdu r4, r5, r6 (XO 0x3e9)
	const auto d = ppu_decode(x_form(0x3e9, 4, 5, 6));
	EXPECT_EQ(d.op, PpuOpcode::DIVD);

	// divwu. r7, r8, r9 (XO 0x3cb)
	const auto w = ppu_decode(x_form(0x3cb, 7, 8, 9, false, true));
	EXPECT_EQ(w.op, PpuOpcode::DIVWU);
	EXPECT_TRUE(w.rc0);
}

TEST(PpuDecoder, MfcrVsMfocrf)
{
	// mfcr r3: 0x7C600026 -> l11 (bit 20) == 0
	const auto mfcr = ppu_decode(x_mfcr(3, false));
	EXPECT_EQ(mfcr.op, PpuOpcode::MFCR);

	// mfocrf r3, cr1 (l11 = 1, single-field crm = 0x40)
	const auto mfocrf = ppu_decode(x_mfcr(3, true, 0x40));
	EXPECT_EQ(mfocrf.op, PpuOpcode::MFOCRF);
	EXPECT_EQ(mfocrf.crm & 0xff, 0x40);
}

TEST(PpuDecoder, SprFieldOffByOne)
{
	// mflr r3 = 0x7C6802A6 has the SPR field (bits 11..20) = 0x100 -> SPR 0x008.
	// (A (w>>12)&0x3ff extraction would wrongly give 0x80.)
	const auto mflr = ppu_decode(x_form_spr(0x153, 3, 0x008));
	EXPECT_EQ(mflr.op, PpuOpcode::MFSPR);
	EXPECT_EQ(mflr.rd, 3);

	// mtspr LR, r4
	const auto mtlr = ppu_decode(x_form_spr(0x1d3, 4, 0x008));
	EXPECT_EQ(mtlr.op, PpuOpcode::MTSPR);
	EXPECT_EQ(mtlr.rs, 4);

	// mftb r5 (TB), both halves via spr 0x10c / 0x10d
	const auto tb = ppu_decode(x_form_spr(0x173, 5, 0x10c));
	EXPECT_EQ(tb.op, PpuOpcode::MFTB);
	EXPECT_EQ(tb.rd, 5);
	const auto tb2 = ppu_decode(x_form_spr(0x173, 6, 0x10d));
	EXPECT_EQ(tb2.op, PpuOpcode::MFTB);
}

TEST(PpuDecoder, VXByteArithmetic)
{
	const u32 add = vx_form(0x000, 3, 4, 5);
	const u32 sub = vx_form(0x600, 3, 4, 5);
	EXPECT_EQ(add, 0x10642800u);
	EXPECT_EQ(sub, 0x10642e00u);

	const auto a = ppu_decode(add);
	EXPECT_EQ(a.op, PpuOpcode::VADDUBM);
	EXPECT_EQ(a.xo, 0x000u);
	EXPECT_EQ(a.rd, 3u);
	EXPECT_EQ(a.ra, 4u);
	EXPECT_EQ(a.rb, 5u);

	const auto b = ppu_decode(sub);
	EXPECT_EQ(b.op, PpuOpcode::VSUBUBS);
	EXPECT_EQ(b.xo, 0x600u);
	EXPECT_EQ(b.rd, 3u);
	EXPECT_EQ(b.ra, 4u);
	EXPECT_EQ(b.rb, 5u);
}

TEST(PpuDecoder, VectorStatusControl)
{
	const u32 mf = vx_form(0x604, 3, 0, 0);
	const u32 mt = vx_form(0x644, 0, 0, 2);
	EXPECT_EQ(mf, 0x10600604u);
	EXPECT_EQ(mt, 0x10001644u);

	const auto a = ppu_decode(mf);
	EXPECT_EQ(a.op, PpuOpcode::MFVSCR);
	EXPECT_EQ(a.xo, 0x604u);
	EXPECT_EQ(a.rd, 3u);

	const auto b = ppu_decode(mt);
	EXPECT_EQ(b.op, PpuOpcode::MTVSCR);
	EXPECT_EQ(b.xo, 0x644u);
	EXPECT_EQ(b.rb, 2u);
}

TEST(PpuDecoder, VXSignedHalfwordSaturatingPack)
{
	const u32 word = vx_form(0x18e, 3, 4, 5);
	EXPECT_EQ(word, 0x1064298eu);

	const auto decoded = ppu_decode(word);
	EXPECT_EQ(decoded.op, PpuOpcode::VPKSHSS);
	EXPECT_EQ(decoded.xo, 0x18eu);
	EXPECT_EQ(decoded.rd, 3u);
	EXPECT_EQ(decoded.ra, 4u);
	EXPECT_EQ(decoded.rb, 5u);
}

TEST(PpuDecoder, VXHighByteMerge)
{
	const u32 word = vx_form(0x00c, 3, 4, 5);
	EXPECT_EQ(word, 0x1064280cu);

	const auto decoded = ppu_decode(word);
	EXPECT_EQ(decoded.op, PpuOpcode::VMRGHB);
	EXPECT_EQ(decoded.xo, 0x00cu);
	EXPECT_EQ(decoded.rd, 3u);
	EXPECT_EQ(decoded.ra, 4u);
	EXPECT_EQ(decoded.rb, 5u);
}

TEST(PpuDecoder, VXEvenUnsignedByteMultiplyLow)
{
	const u32 word = vx_form(0x208, 3, 4, 5);
	EXPECT_EQ(word, 0x10642a08u);

	const auto decoded = ppu_decode(word);
	EXPECT_EQ(decoded.op, PpuOpcode::VMULEUB);
	EXPECT_EQ(decoded.xo, 0x208u);
	EXPECT_EQ(decoded.rd, 3u);
	EXPECT_EQ(decoded.ra, 4u);
	EXPECT_EQ(decoded.rb, 5u);
}

TEST(PpuDecoder, VXSignedByteSaturatingSubtraction)
{
	const u32 word = vx_form(0x700, 3, 4, 5);
	EXPECT_EQ(word, 0x10642f00u);

	const auto decoded = ppu_decode(word);
	EXPECT_EQ(decoded.op, PpuOpcode::VSUBSBS);
	EXPECT_EQ(decoded.xo, 0x700u);
	EXPECT_EQ(decoded.rd, 3u);
	EXPECT_EQ(decoded.ra, 4u);
	EXPECT_EQ(decoded.rb, 5u);
}

TEST(PpuDecoder, VXByteModuloSubtraction)
{
	const u32 word = vx_form(0x400, 3, 4, 5);
	EXPECT_EQ(word, 0x10642c00u);

	const auto decoded = ppu_decode(word);
	EXPECT_EQ(decoded.op, PpuOpcode::VSUBUBM);
	EXPECT_EQ(decoded.xo, 0x400u);
	EXPECT_EQ(decoded.rd, 3u);
	EXPECT_EQ(decoded.ra, 4u);
	EXPECT_EQ(decoded.rb, 5u);
}

TEST(PpuDecoder, VXHalfwordSumSaturation)
{
	const u32 word = vx_form(0x648, 3, 4, 5);
	EXPECT_EQ(word, 0x10642e48u);

	const auto decoded = ppu_decode(word);
	EXPECT_EQ(decoded.op, PpuOpcode::VSUM4SHS);
	EXPECT_EQ(decoded.xo, 0x648u);
	EXPECT_EQ(decoded.rd, 3u);
	EXPECT_EQ(decoded.ra, 4u);
	EXPECT_EQ(decoded.rb, 5u);
}

TEST(PpuDecoder, VXByteBitAndOctetShifts)
{
	const u32 bit = vx_form(0x104, 3, 4, 5);
	EXPECT_EQ(bit, 0x10642904u);
	const auto decoded_bit = ppu_decode(bit);
	EXPECT_EQ(decoded_bit.op, PpuOpcode::VSLB);
	EXPECT_EQ(decoded_bit.xo, 0x104u);
	EXPECT_EQ(decoded_bit.rd, 3u);
	EXPECT_EQ(decoded_bit.ra, 4u);
	EXPECT_EQ(decoded_bit.rb, 5u);

	const u32 octet = vx_form(0x40c, 3, 4, 5);
	EXPECT_EQ(octet, 0x10642c0cu);
	const auto decoded_octet = ppu_decode(octet);
	EXPECT_EQ(decoded_octet.op, PpuOpcode::VSLO);
	EXPECT_EQ(decoded_octet.xo, 0x40cu);
	EXPECT_EQ(decoded_octet.rd, 3u);
	EXPECT_EQ(decoded_octet.ra, 4u);
	EXPECT_EQ(decoded_octet.rb, 5u);
}

TEST(PpuDecoder, MutatedOpcodeFieldsFallBackToUnk)
{
	const u32 unused_primaries[] = {0x00u, 0x01u, 0x05u, 0x06u, 0x09u, 0x13u, 0x16u};
	for (u32 primary : unused_primaries)
	{
		SCOPED_TRACE(primary);
		const u32 word = (primary << 26) | 0x03ffffffu;
		EXPECT_EQ(ppu_decode(word).op, PpuOpcode::UNK);
	}

	const u32 unused_xos[] = {0x001u, 0x002u, 0x3ffu};
	for (u32 xo : unused_xos)
	{
		EXPECT_EQ(ppu_decode(x_form(xo, 3, 4, 5)).op, PpuOpcode::UNK);
	}
}