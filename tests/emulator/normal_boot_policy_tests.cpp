#include "../../src/emulator/normal_boot_policy.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

using namespace cellforge;

namespace {

void set_self_metadata(BootResult& result)
{
	result.was_self = true;
	result.self_revision = 0x1234;
	result.self_program_type = 2;
	result.self_program_version = 0x00000000abcdef01ull;
}

}

TEST(NormalBootPolicy, ClassifiesElfSelfAndIsoResults)
{
	BootResult result;
	EXPECT_EQ(normal_boot_source(result), NormalBootSource::elf);

	result.was_self = true;
	EXPECT_EQ(normal_boot_source(result), NormalBootSource::self);

	result.was_iso = true;
	EXPECT_EQ(normal_boot_source(result), NormalBootSource::iso);
}

TEST(NormalBootPolicy, FormatsTheExistingSourceLinesExactly)
{
	BootResult elf;
	EXPECT_EQ(format_normal_boot_source(elf), "source       : ELF\n");

	set_self_metadata(elf);
	EXPECT_EQ(format_normal_boot_source(elf),
	          "source       : SELF\nself         : revision 0x1234, program type 2, version "
	          "0x00000000abcdef01\n");

	BootResult iso = elf;
	iso.was_iso = true;
	EXPECT_EQ(format_normal_boot_source(iso),
	          "source       : ISO9660\nself         : revision 0x1234, program type 2, version "
	          "0x00000000abcdef01\n");
}

TEST(NormalBootPolicy, FormatsBootFailuresWithoutResultOrTerminationText)
{
	BootResult result;
	result.error = "cannot open X";

	const std::string text = format_normal_boot_failure(result);
	EXPECT_EQ(text, "boot failed: cannot open X\n");
	EXPECT_EQ(text.find("source"), std::string::npos);
	EXPECT_EQ(text.find("result"), std::string::npos);
}

TEST(NormalBootPolicy, PreservesTerminationAndLoadedExitLines)
{
	BootResult exited;
	exited.loaded = true;
	exited.exited = true;
	exited.exit_code = 7;

	const std::string exit_text = format_normal_boot_termination_and_exit(exited);
	EXPECT_EQ(exit_text, format_termination(exited) + "exit: 0\n");
	EXPECT_NE(exit_text.find("exit: 0\n"), std::string::npos);

	BootResult limited;
	limited.loaded = false;
	limited.step_limit = true;
	limited.steps = 123;

	const std::string limit_text = format_normal_boot_termination_and_exit(limited);
	EXPECT_EQ(limit_text, format_termination(limited) + "exit: 1\n");
	EXPECT_NE(limit_text.find("exit: 1\n"), std::string::npos);
}

TEST(NormalBootPolicy, SelectsStepBudgetByConfigurationPrecedence)
{
	EXPECT_EQ(normal_boot_step_limit(0, false, 0), 1ull << 22);
	EXPECT_EQ(normal_boot_step_limit(0, true, 0), 1ull << 26);
	EXPECT_EQ(normal_boot_step_limit(0, false, 2), 1ull << 28);
	EXPECT_EQ(normal_boot_step_limit(17, true, 2), 17u);
}
