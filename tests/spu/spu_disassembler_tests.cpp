#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "../../src/spu/disassembler.h"

using namespace cellforge::spu;

namespace {

bool contains(const std::string& text, const char* needle)
{
	return text.find(needle) != std::string::npos;
}

std::size_t count_occurrences(const std::string& text, const char* needle)
{
	const std::string value(needle);
	std::size_t count = 0;
	std::size_t pos = 0;
	while ((pos = text.find(value, pos)) != std::string::npos)
	{
		++count;
		pos += value.size();
	}
	return count;
}

}

TEST(SpuDisassembler, OpcodeNamesAndOperandForms)
{
	EXPECT_EQ(spu_opcode_name(SpuOpcode::UNK), "UNK");
	EXPECT_EQ(spu_opcode_name(SpuOpcode::FMA), "FMA");
	EXPECT_EQ(spu_opcode_name(SpuOpcode::NOP), "NOP");

	EXPECT_EQ(spu_disassemble(0x00000210u), "STOP signal=0x0210 raw=0x00000210");
	EXPECT_EQ(spu_disassemble(0x18014203u), "A r3,r4,r5 raw=0x18014203");
	EXPECT_EQ(spu_disassemble(0x40911104u), "IL r4,0x2222 raw=0x40911104");
	EXPECT_EQ(spu_disassemble(0x04ffc386u), "ORI r6,r7,-0x1 raw=0x04ffc386");
	EXPECT_EQ(spu_disassemble(0x21a00e03u), "WRCH r3,ch=28(OUT_MAILBOX) raw=0x21a00e03");
	EXPECT_EQ(spu_disassemble(0x3fe128d2u), "SHLQBYI r82,r81,0x04 raw=0x3fe128d2");
	EXPECT_EQ(spu_disassemble(0x20000108u, 0), "BRZ target=0x00000008 disp=0x2 raw=0x20000108");
	EXPECT_EQ(spu_disassemble(0xe0818287u), "FMA r4,r5,r6,r7 raw=0xe0818287");
}

TEST(SpuStateDump, SyntheticStateReportsRegistersChannelsAndInstructions)
{
	SpuState s;
	s.pc = 0x40;
	s.npc = 0x44;
	s.status = kSpuStatusRunning;
	s.halted = true;
	s.srr0 = 0x1234;
	s.r[1].set_u32(3, 0x3f00);
	s.r[4].set_u32(0, 0x2222);
	s.event_status = spevent::DMA_TAG_STATUS_UPDATE;
	s.event_mask = 0xffff0000u;
	s.in_mbox_count = 2;
	s.mfc_param_valid = true;
	s.mfc_param = MfcCommand{1, 3, 16, 0x1000, 0x2000, 0x00000001};
	s.ls.write_word(0x40, 0x18014203u);
	s.ls.write_word(0x44, 0x40200000u);

	const std::string dump = spu_state_dump(s, 2);
	EXPECT_TRUE(contains(dump, "spu state: status=0x00000001 npc=0x00000044"));
	EXPECT_TRUE(contains(dump, "halted=1 illegal=0"));
	EXPECT_TRUE(contains(dump, "pc=0x00000040 lr=0x00001234 sp=0x00003f00"));
	EXPECT_TRUE(contains(dump, "gprs:"));
	EXPECT_TRUE(contains(dump, " r4=0x00002222/0x00000000/0x00000000/0x00000000"));
	EXPECT_TRUE(contains(dump, "local store: bytes=262144 base=0x00000000"));
	EXPECT_TRUE(contains(dump, "0x00000040: 0x18014203"));
	EXPECT_TRUE(contains(dump, "channels: event_status=0x00000001 event_mask=0xffff0000"));
	EXPECT_TRUE(contains(dump, "in_mbox=2/4"));
	EXPECT_TRUE(contains(dump, "dma queues: model=synchronous pending=0"));
	EXPECT_TRUE(contains(dump, "cmd=0x01 tag=3 size=0x0010 lsa=0x00001000"));
	EXPECT_TRUE(contains(dump, "ea=0x0000000100002000"));
	EXPECT_TRUE(contains(dump, "instructions:"));
	EXPECT_TRUE(contains(dump, "0x00000040: 0x18014203 A r3,r4,r5 raw=0x18014203"));
	EXPECT_EQ(count_occurrences(dump, " raw=0x"), 2u);
}
