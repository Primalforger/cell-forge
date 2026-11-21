#include "emulator.h"
#include "benchmark_profile.h"
#include "devices.h"

#include "../src/input/bridge.h"
#include "../src/input/input.h"

#include <gtest/gtest.h>

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

TEST(Emulator, VersionNonEmpty) {
    EXPECT_FALSE(cellforge::version().empty());
}

TEST(Emulator, VersionIsSemver) {
    EXPECT_EQ(cellforge::version(), "0.1.0");
}

TEST(Emulator, LoggingInitializes) {
    EXPECT_NO_THROW(cellforge::init_logging());
}

TEST(Emulator, FormatTerminationDistinguishesNormalExit) {
    cellforge::BootResult r;
    r.exited = true;
    r.exit_code = 42;
    EXPECT_EQ(cellforge::format_termination(r), "result       : exited with code 42\n");
}

TEST(Emulator, FormatTerminationDistinguishesUnsupportedImport) {
    cellforge::BootResult r;
    r.illegal = true;
    r.illegal_pc = 0x100;
    r.illegal_word = 0x48000000;
    r.illegal_lr = 0x200;
    r.illegal_ctr = 0x300;
    r.illegal_sp = 0x400;
    r.unresolved_import = "cellTest:0x00001234";
    EXPECT_EQ(cellforge::format_termination(r),
              "result       : unsupported import cellTest:0x00001234\n"
              "instruction  : 0x48000000\n"
              "lr           : 0x00000200\n"
              "ctr          : 0x00000300\n"
              "sp           : 0x00000400\n"
              "import       : unresolved cellTest:0x00001234\n");
}

TEST(Emulator, FormatTerminationDistinguishesMemoryFault) {
    cellforge::BootResult r;
    r.illegal = true;
    r.memory_fault = true;
    r.illegal_pc = 0x200;
    r.illegal_word = 0x80000000;
    r.illegal_lr = 0x300;
    r.illegal_ctr = 0x400;
    r.illegal_sp = 0x500;
    EXPECT_EQ(cellforge::format_termination(r),
              "result       : memory fault at 0x00000200\n"
              "fault        : data\n"
              "instruction  : 0x80000000\n"
              "lr           : 0x00000300\n"
              "ctr          : 0x00000400\n"
              "sp           : 0x00000500\n");
}

TEST(Emulator, FormatTerminationDistinguishesIllegalInstruction) {
    cellforge::BootResult r;
    r.illegal = true;
    r.illegal_pc = 0x300;
    r.illegal_word = 0xffffffff;
    r.illegal_lr = 0x400;
    r.illegal_ctr = 0x500;
    r.illegal_sp = 0x600;
    EXPECT_EQ(cellforge::format_termination(r),
              "result       : illegal instruction at 0x00000300\n"
              "fault        : decode\n"
              "instruction  : 0xffffffff\n"
              "lr           : 0x00000400\n"
              "ctr          : 0x00000500\n"
              "sp           : 0x00000600\n");
}

TEST(Emulator, FormatTerminationDistinguishesDeadlock) {
    cellforge::BootResult r;
    r.halted = true;
    r.deadlock = true;
    EXPECT_EQ(cellforge::format_termination(r), "result       : deadlock\n");
}

TEST(Emulator, FormatTerminationDistinguishesStepLimit) {
    cellforge::BootResult r;
    r.machine = 21;
    r.step_limit = true;
    r.final_pc = 0x500;
    EXPECT_EQ(cellforge::format_termination(r), "result       : step limit reached at 0x00000500\n");
}

namespace {

std::vector<std::uint8_t> read_fixture(const std::string& name)
{
	std::ifstream f(name, std::ios::binary);
	std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	return data;
}

// A deterministic controller so the host-tick integration needs no hardware.
class FakeController final : public cellforge::input::HostController
{
public:
	FakeController() : mapping_(cellforge::input::default_dualshock_mapping()) {}

	const std::string& name() const override { return name_; }
	const cellforge::input::ControllerMapping& mapping() const override { return mapping_; }
	bool has_actuators() const override { return false; }
	bool poll(cellforge::input::HostState& out) override
	{
		out = state;
		return true;
	}
	void set_rumble(std::uint8_t, std::uint8_t) override {}

	cellforge::input::HostState state;

private:
	cellforge::input::ControllerMapping mapping_;
	std::string name_ = "fake controller";
};

} // namespace

TEST(Emulator, BootsHomebrewPpuToSyscall)
{
	const auto elf = read_fixture(std::string(CELLFORGE_PPU_TEST_DATA_DIR) + "/homebrew.elf");
	ASSERT_FALSE(elf.empty());

	const cellforge::BootResult r = cellforge::boot_elf(elf.data(), elf.size());
	ASSERT_TRUE(r.ok) << r.error;
	ASSERT_TRUE(r.loaded);
	EXPECT_EQ(r.machine, 21u); // EM_PPC64
	EXPECT_EQ(r.entry, 0x100u);
	EXPECT_EQ(r.loaded_segments, 1u);
	EXPECT_EQ(r.loaded_bytes, 20u);
	EXPECT_TRUE(r.halted);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.step_limit);
	EXPECT_TRUE(r.exited);
	EXPECT_EQ(r.exit_code, 42); // 6 * 7 via sys_process_exit
	EXPECT_FALSE(r.syscall_unhandled);
	EXPECT_EQ(r.cpu_signal, 3u); // sys_process_exit id from r11
	EXPECT_EQ(r.steps, 5u);
}

TEST(Emulator, BenchmarkSnapshotUsesLocalHomebrewBoot)
{
	const auto elf = read_fixture(std::string(CELLFORGE_PPU_TEST_DATA_DIR) + "/homebrew.elf");
	ASSERT_FALSE(elf.empty());

	const cellforge::BootResult r = cellforge::boot_elf(elf.data(), elf.size(), 16);
	ASSERT_TRUE(r.ok) << r.error;
	ASSERT_TRUE(r.exited);

	cellforge::BenchmarkIdentity identity;
	identity.label = "homebrew_ppu_16";
	identity.image = "tests/ppu/data/homebrew.elf";
	identity.max_steps = 16;
	const cellforge::BenchmarkSnapshot snapshot =
	    cellforge::make_benchmark_snapshot(identity, r.performance);
	EXPECT_EQ(snapshot.performance.ppu_steps, 5u);
	EXPECT_EQ(snapshot.performance.guest_time_ns, 5u);
	const std::string json = cellforge::to_benchmark_snapshot_json(snapshot);
	EXPECT_NE(json.find("\"label\":\"homebrew_ppu_16\""), std::string::npos);
	EXPECT_NE(json.find("\"ppu_steps\":5"), std::string::npos);
}

TEST(Emulator, BenchmarkThresholdUsesLocalHomebrewBoot)
{
	const auto elf = read_fixture(std::string(CELLFORGE_PPU_TEST_DATA_DIR) + "/homebrew.elf");
	ASSERT_FALSE(elf.empty());

	const cellforge::BootResult r = cellforge::boot_elf(elf.data(), elf.size(), 16);
	ASSERT_TRUE(r.ok) << r.error;
	ASSERT_TRUE(r.exited);

	cellforge::BenchmarkIdentity identity;
	identity.label = "homebrew_ppu_16";
	identity.image = "tests/ppu/data/homebrew.elf";
	identity.max_steps = 16;
	const cellforge::BenchmarkSnapshot snapshot =
	    cellforge::make_benchmark_snapshot(identity, r.performance);
	std::vector<cellforge::BenchmarkBaselineRow> baselines;
	std::string error;
	const std::string baseline_path = std::string(CELLFORGE_BENCHMARK_TEST_DATA_DIR) +
	                                   "/benchmark_baselines.tsv";
	ASSERT_TRUE(cellforge::load_benchmark_baselines(baseline_path, baselines, error)) << error;
	const cellforge::BenchmarkBaselineRow* baseline =
	    cellforge::find_benchmark_baseline(baselines, identity.label);
	ASSERT_NE(baseline, nullptr);
	const cellforge::BenchmarkComparison comparison =
	    cellforge::compare_benchmark_snapshot(snapshot, *baseline);
	std::vector<cellforge::BenchmarkThresholdRow> rows;
	const std::string threshold_path = std::string(CELLFORGE_BENCHMARK_TEST_DATA_DIR) +
	                                    "/benchmark_thresholds.tsv";
	ASSERT_TRUE(cellforge::load_benchmark_thresholds(threshold_path, rows, error)) << error;
	const cellforge::BenchmarkThresholdRow* thresholds =
	    cellforge::find_benchmark_thresholds(rows, identity.label);
	ASSERT_NE(thresholds, nullptr);
	const cellforge::BenchmarkThresholdResult result =
	    cellforge::evaluate_benchmark_thresholds(comparison, *thresholds);
	EXPECT_EQ(result.status, "pass");
	const std::string json =
	    cellforge::to_benchmark_report_json(snapshot, &comparison, &result);
	EXPECT_NE(json.find("\"thresholds\""), std::string::npos);
	EXPECT_NE(json.find("\"status\":\"pass\""), std::string::npos);
}

TEST(Emulator, HostTickDrivesASyntheticControllerIntoThePadModel)
{
	const auto elf = read_fixture(std::string(CELLFORGE_PPU_TEST_DATA_DIR) + "/homebrew.elf");
	ASSERT_FALSE(elf.empty());

	cellforge::EmulatedDevices devices;
	ASSERT_EQ(devices.pad().init(1), cellforge::pad::kErrorNone);
	cellforge::input::PadBridge bridge(devices.pad(), 0);

	FakeController controller;
	controller.state.buttons[static_cast<std::size_t>(cellforge::input::HostButton::A)] = true;

	int ticks = 0;
	devices.set_host_tick([&]
	{
		bridge.poll(controller);
		++ticks;
	});

	const cellforge::BootResult r = cellforge::boot_elf(elf.data(), elf.size(), 1ull << 22, &devices);
	ASSERT_TRUE(r.ok) << r.error;
	ASSERT_TRUE(r.exited);
	EXPECT_GT(ticks, 0);
	EXPECT_TRUE(bridge.connected());

	// The guest-visible read applies pending host input. A is Cross in the
	// default mapping, and the pad was initialized before the run.
	ASSERT_EQ(devices.pad().read_data(0, 0), cellforge::pad::kLenChangeDefault);
	EXPECT_NE(devices.pad().out_data(0)[cellforge::pad::kOffsetDigital2] &
	              static_cast<std::uint16_t>(cellforge::pad::Digital2Button::Cross),
	          0);
}

TEST(Emulator, BootingGarbageFails)
{
	const std::uint8_t junk[] = {0xde, 0xad, 0xbe, 0xef};
	const cellforge::BootResult r = cellforge::boot_elf(junk, sizeof(junk));
	EXPECT_FALSE(r.ok);
	EXPECT_FALSE(r.loaded);
	EXPECT_FALSE(r.error.empty());
}