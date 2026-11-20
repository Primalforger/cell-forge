#include "emulator.h"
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