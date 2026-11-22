#include <cstdint>
#include <string>

#include <gtest/gtest.h>

#include "../../src/ppu/disassembler.h"
#include "test_helpers.h"

using namespace cellforge::ppu;
using namespace cellforge::ppu::testutil;

namespace {

bool contains(const std::string& text, const char* needle)
{
    return text.find(needle) != std::string::npos;
}

}

TEST(PpuDisassembler, FormatsImmediateInstructions)
{
    const std::string addi = ppu_disassemble(d_form(14, 3, 4, 42), 0x1000);
    EXPECT_TRUE(contains(addi, "ADDI r3,r4,0x2a"));
    EXPECT_TRUE(contains(addi, "raw=0x3864002a"));

    const std::string ori = ppu_disassemble(d_form(24, 5, 6, 0xff), 0x1000);
    EXPECT_TRUE(contains(ori, "ORI r6,r5,0xff"));

    const std::string addi_negative = ppu_disassemble(d_form(14, 3, 4, static_cast<u32>(-5)));
    EXPECT_TRUE(contains(addi_negative, "ADDI r3,r4,-0x5"));
}

TEST(PpuDisassembler, FormatsBranchAndSpecialInstructions)
{
    const std::string branch = ppu_disassemble(b_form(0x100, false, true), 0x1000);
    EXPECT_TRUE(contains(branch, "B 0x1100"));
    EXPECT_TRUE(contains(branch, "disp=0x100"));
    EXPECT_TRUE(contains(branch, "lk=1"));

    const std::string add = ppu_disassemble(x_form(0x10a, 3, 4, 5));
    EXPECT_TRUE(contains(add, "ADD r3,r4,r5"));

    const std::string syscall = ppu_disassemble(sc_form());
    EXPECT_TRUE(contains(syscall, "SC lev=0"));
}

TEST(PpuDisassembler, FormatsLoadStoreAndSpecialRegisters)
{
    const std::string lwz = ppu_disassemble(d_form(32, 3, 1, 8));
    EXPECT_TRUE(contains(lwz, "LWZ r3,0x8(r1)"));

    const std::string std_word = ppu_disassemble(ds_form(62, 4, 1, 16, 0));
    EXPECT_TRUE(contains(std_word, "STD r4,0x10(r1)"));

    const std::string mfspr = ppu_disassemble(x_form_spr(0x153, 3, 0x008));
    EXPECT_TRUE(contains(mfspr, "MFSPR r3,spr=0x008"));

    const std::string lmw = ppu_disassemble(d_form(46, 29, 3, static_cast<u32>(-16)));
    EXPECT_TRUE(contains(lmw, "LMW r29,-0x10(r3)"));

    const std::string stmw = ppu_disassemble(d_form(47, 30, 0, 0x200));
    EXPECT_TRUE(contains(stmw, "STMW r30,0x200(r0)"));
}

TEST(PpuDisassembler, FormatsVectorByteArithmetic)
{
    const std::string add = ppu_disassemble(vx_form(0x000, 3, 4, 5));
    EXPECT_TRUE(contains(add, "VADDUBM v3,v4,v5"));

    const std::string sub = ppu_disassemble(vx_form(0x600, 3, 4, 5));
    EXPECT_TRUE(contains(sub, "VSUBUBS v3,v4,v5"));
}

TEST(PpuDisassembler, FormatsVectorSignedHalfwordSaturatingPack)
{
    const std::string pack = ppu_disassemble(vx_form(0x18e, 3, 4, 5));
    EXPECT_TRUE(contains(pack, "VPKSHSS v3,v4,v5"));
}

TEST(PpuDisassembler, FormatsVectorHighByteMerge)
{
    const std::string merge = ppu_disassemble(vx_form(0x00c, 3, 4, 5));
    EXPECT_TRUE(contains(merge, "VMRGHB v3,v4,v5"));
}

TEST(PpuDisassembler, FormatsVectorEvenUnsignedByteMultiplyLow)
{
    const std::string mul = ppu_disassemble(vx_form(0x208, 3, 4, 5));
    EXPECT_TRUE(contains(mul, "VMULEUB v3,v4,v5"));
}

TEST(PpuDisassembler, FormatsVectorSignedByteSaturatingSubtraction)
{
    const std::string sub = ppu_disassemble(vx_form(0x700, 3, 4, 5));
    EXPECT_TRUE(contains(sub, "VSUBSBS v3,v4,v5"));
}

TEST(PpuDisassembler, FormatsVectorByteBitAndOctetShifts)
{
    const std::string bit = ppu_disassemble(vx_form(0x104, 3, 4, 5));
    EXPECT_TRUE(contains(bit, "VSLB v3,v4,v5"));

    const std::string octet = ppu_disassemble(vx_form(0x40c, 3, 4, 5));
    EXPECT_TRUE(contains(octet, "VSLO v3,v4,v5"));
}

TEST(PpuDisassembler, FormatsVectorByteModuloSubtraction)
{
    const std::string sub = ppu_disassemble(vx_form(0x400, 3, 4, 5));
    EXPECT_TRUE(contains(sub, "VSUBUBM v3,v4,v5"));
}

TEST(PpuDisassembler, FormatsVectorHalfwordSumSaturation)
{
    const std::string sum = ppu_disassemble(vx_form(0x648, 3, 4, 5));
    EXPECT_TRUE(contains(sum, "VSUM4SHS v3,v4,v5"));
}
