// SYS-07: title-scoped save data over the virtual storage layer, plus the
// callback-free cellGame / cellSysutil configuration surface.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "../../src/device/device_registry.h"
#include "../../src/kernel/imports.h"
#include "../../src/kernel/kernel.h"
#include "../../src/memory/memory_space.h"
#include "../../src/ppu/state.h"

using namespace cellforge::kernel;
using cellforge::device::CallArgs;
using cellforge::device::CallContext;
using cellforge::device::DeviceRegistry;
using cellforge::memory::MemorySpace;
using cellforge::ppu::PpuState;

namespace {

void putstr(MemorySpace& mem, std::uint32_t ea, const std::string& s)
{
	for (std::size_t i = 0; i < s.size(); ++i)
	{
		mem.raw()[ea + i] = static_cast<std::uint8_t>(s[i]);
	}
	mem.raw()[ea + s.size()] = 0;
}

std::uint32_t rd32(const std::uint8_t* p)
{
	return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) |
	       (std::uint32_t{p[2]} << 8) | std::uint32_t{p[3]};
}

std::string rdstr(const std::uint8_t* p, std::size_t max)
{
	std::string out;
	for (std::size_t i = 0; i < max && p[i] != 0; ++i)
	{
		out.push_back(static_cast<char>(p[i]));
	}
	return out;
}

void put32(MemorySpace& mem, std::uint32_t ea, std::uint32_t v)
{
	mem.raw()[ea + 0] = static_cast<std::uint8_t>(v >> 24);
	mem.raw()[ea + 1] = static_cast<std::uint8_t>(v >> 16);
	mem.raw()[ea + 2] = static_cast<std::uint8_t>(v >> 8);
	mem.raw()[ea + 3] = static_cast<std::uint8_t>(v);
}

std::uint32_t addi(std::uint32_t rd, std::uint32_t ra, std::uint16_t imm)
{
	return (14u << 26) | (rd << 21) | (ra << 16) | imm;
}

std::uint32_t li(std::uint32_t rd, std::uint16_t imm)
{
	return addi(rd, 0, imm);
}

std::uint32_t stw(std::uint32_t rs, std::uint32_t ra, std::uint16_t d)
{
	return (36u << 26) | (rs << 21) | (ra << 16) | d;
}

std::uint32_t lwz(std::uint32_t rt, std::uint32_t ra, std::uint16_t d)
{
	return (32u << 26) | (rt << 21) | (ra << 16) | d;
}

std::uint32_t lbz(std::uint32_t rt, std::uint32_t ra, std::uint16_t d)
{
	return (34u << 26) | (rt << 21) | (ra << 16) | d;
}

std::uint32_t stb(std::uint32_t rs, std::uint32_t ra, std::uint16_t d)
{
	return (39u << 26) | (rs << 21) | (ra << 16) | d;
}

constexpr std::uint32_t kBlr = 0x4e800020u;
constexpr std::uint32_t kSc = 0x44000002u;

void copy_word(MemorySpace& mem, std::uint32_t& pc, std::uint32_t src,
               std::uint32_t dst)
{
	put32(mem, pc + 0x00, li(6, src));
	put32(mem, pc + 0x04, lwz(6, 6, 0));
	put32(mem, pc + 0x08, li(7, dst));
	put32(mem, pc + 0x0c, stw(6, 7, 0));
	pc += 0x10;
}

void copy_string(MemorySpace& mem, std::uint32_t& pc, std::uint32_t src,
                 std::uint32_t dst, std::size_t count)
{
	for (std::size_t i = 0; i < count; ++i)
	{
		put32(mem, pc + 0x00, li(6, static_cast<std::uint16_t>(src + i)));
		put32(mem, pc + 0x04, lbz(6, 6, 0));
		put32(mem, pc + 0x08, li(7, static_cast<std::uint16_t>(dst + i)));
		put32(mem, pc + 0x0c, stb(6, 7, 0));
		pc += 0x10;
	}
}

struct Fixture
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};
	DeviceRegistry reg;
	CallContext ctx{&mem, 0, &s, &k};

	Fixture()
	{
		register_cell_game_exports(reg);
		register_cell_save_data_exports(reg);
		register_cell_sysutil_exports(reg);
	}

	std::uint64_t call(const char* module, const char* name, CallArgs args)
	{
		std::uint64_t result = 0;
		EXPECT_TRUE(reg.call(module, name, args, ctx, result)) << name;
		return result;
	}
};

} // namespace

TEST(KernelSaveData, RoundTripsAndSurvivesSnapshot)
{
	PpuKernel first;
	ASSERT_TRUE(first.configure_title_storage("BLUS12345"));
	EXPECT_EQ(first.save_data_root(),
	          "/dev_hdd0/home/00000001/savedata/BLUS12345");

	const std::vector<std::uint8_t> payload{0x10, 0x20, 0x30};
	ASSERT_TRUE(first.save_data_write_file("SAVE01", "DATA.BIN", payload));
	EXPECT_TRUE(first.save_data_directory_exists("SAVE01"));
	EXPECT_EQ(first.save_data_size_kb("SAVE01"), 1u);
	ASSERT_EQ(first.save_data_directories().size(), 1u);
	EXPECT_EQ(first.save_data_directories()[0], "SAVE01");

	std::vector<std::uint8_t> out;
	ASSERT_TRUE(first.save_data_read_file("SAVE01", "DATA.BIN", out));
	EXPECT_EQ(out, payload);

	const StorageSeed seed = first.storage_snapshot();
	PpuKernel second;
	second.set_storage_seed(seed);
	ASSERT_TRUE(second.configure_title_storage("BLUS12345"));
	out.clear();
	ASSERT_TRUE(second.save_data_read_file("SAVE01", "DATA.BIN", out));
	EXPECT_EQ(out, payload);
}

TEST(KernelSaveData, TitlesAreIsolated)
{
	PpuKernel first;
	ASSERT_TRUE(first.configure_title_storage("BLUS11111"));
	ASSERT_TRUE(first.save_data_write_file("SAVE01", "DATA.BIN", {0xaa}));
	const StorageSeed seed = first.storage_snapshot();

	PpuKernel unrelated;
	unrelated.set_storage_seed(seed);
	ASSERT_TRUE(unrelated.configure_title_storage("BLUS22222"));
	std::vector<std::uint8_t> out;
	EXPECT_FALSE(unrelated.save_data_read_file("SAVE01", "DATA.BIN", out));
	EXPECT_FALSE(unrelated.save_data_directory_exists("SAVE01"));
	EXPECT_TRUE(unrelated.save_data_directories().empty());

	ASSERT_TRUE(unrelated.save_data_write_file("SAVE02", "DATA.BIN", {0xbb}));
	EXPECT_TRUE(first.save_data_read_file("SAVE01", "DATA.BIN", out));
	EXPECT_EQ(out, std::vector<std::uint8_t>{0xaa});
	EXPECT_FALSE(first.save_data_read_file("SAVE02", "DATA.BIN", out));
}

TEST(KernelSaveData, InvalidNamesAndMissingDataLeaveStoreUnchanged)
{
	PpuKernel k;
	ASSERT_TRUE(k.configure_title_storage("BLUS12345"));

	const std::string too_long_dir(32, 'A');
	const std::string too_long_file(13, 'B');
	EXPECT_FALSE(k.save_data_write_file("", "DATA.BIN", {1}));
	EXPECT_FALSE(k.save_data_write_file("../EVIL", "DATA.BIN", {1}));
	EXPECT_FALSE(k.save_data_write_file("BAD/NAME", "DATA.BIN", {1}));
	EXPECT_FALSE(k.save_data_write_file("_HIDDEN", "DATA.BIN", {1}));
	EXPECT_FALSE(k.save_data_write_file(too_long_dir, "DATA.BIN", {1}));
	EXPECT_FALSE(k.save_data_write_file("SAVE01", "BAD/NAME", {1}));
	EXPECT_FALSE(k.save_data_write_file("SAVE01", too_long_file, {1}));
	EXPECT_TRUE(k.save_data_directories().empty());

	std::vector<std::uint8_t> out;
	EXPECT_FALSE(k.save_data_read_file("MISSING", "DATA.BIN", out));
	EXPECT_FALSE(k.save_data_delete("MISSING"));

	ASSERT_TRUE(k.save_data_write_file("SAVE01", "DATA.BIN", {1}));
	ASSERT_TRUE(k.save_data_write_file("SAVE02", "DATA.BIN", {2}));
	ASSERT_TRUE(k.save_data_delete("SAVE01"));
	EXPECT_FALSE(k.save_data_directory_exists("SAVE01"));
	EXPECT_FALSE(k.save_data_read_file("SAVE01", "DATA.BIN", out));
	EXPECT_TRUE(k.save_data_directory_exists("SAVE02"));

	std::vector<std::string> dirs = k.save_data_directories();
	ASSERT_EQ(dirs.size(), 1u);
	EXPECT_EQ(dirs[0], "SAVE02");

	const StorageSeed seed = k.storage_snapshot();
	PpuKernel restored;
	restored.set_storage_seed(seed);
	ASSERT_TRUE(restored.configure_title_storage("BLUS12345"));
	EXPECT_FALSE(restored.save_data_read_file("SAVE01", "DATA.BIN", out));
	EXPECT_TRUE(restored.save_data_read_file("SAVE02", "DATA.BIN", out));
	EXPECT_EQ(out, std::vector<std::uint8_t>{2});
}

TEST(CellGameExports, BootCheckParamsAndContentPermit)
{
	Fixture f;
	ASSERT_TRUE(f.k.configure_title_storage("BLUS12345"));

	constexpr std::uint32_t kType = 0x1000;
	constexpr std::uint32_t kAttributes = 0x1010;
	constexpr std::uint32_t kSize = 0x1020;
	constexpr std::uint32_t kDirName = 0x1040;
	CallArgs args;
	args.set(0, kType);
	args.set(1, kAttributes);
	args.set(2, kSize);
	args.set(3, kDirName);
	ASSERT_EQ(f.call("cellGame", "cellGameBootCheck", args), kCellOk);
	EXPECT_EQ(rd32(f.mem.raw() + kType), kCellGameTypeHdd);
	EXPECT_EQ(rd32(f.mem.raw() + kAttributes), 0u);
	EXPECT_EQ(rd32(f.mem.raw() + kSize + 0), 40u * 1024u * 1024u - 256u);
	EXPECT_EQ(rd32(f.mem.raw() + kSize + 4), kCellGameSizeKbNotCalc);
	EXPECT_EQ(rd32(f.mem.raw() + kSize + 8), 4u);
	EXPECT_EQ(rdstr(f.mem.raw() + kDirName, kCellGameDirNameSize), "BLUS12345");

	CallArgs int_args;
	int_args.set(0, kCellGameParamResolution);
	int_args.set(1, 0x1100);
	ASSERT_EQ(f.call("cellGame", "cellGameGetParamInt", int_args), kCellOk);
	EXPECT_EQ(rd32(f.mem.raw() + 0x1100), 0u);

	CallArgs bad_int_args;
	bad_int_args.set(0, 999);
	bad_int_args.set(1, 0x1100);
	EXPECT_EQ(f.call("cellGame", "cellGameGetParamInt", bad_int_args),
	          kCellGameErrorInvalidId);

	CallArgs string_args;
	string_args.set(0, kCellGameParamTitleId);
	string_args.set(1, 0x1200);
	string_args.set(2, 16);
	ASSERT_EQ(f.call("cellGame", "cellGameGetParamString", string_args), kCellOk);
	EXPECT_EQ(rdstr(f.mem.raw() + 0x1200, 16), "BLUS12345");

	CallArgs permit_args;
	permit_args.set(0, 0x1300);
	permit_args.set(1, 0x1400);
	ASSERT_EQ(f.call("cellGame", "cellGameContentPermit", permit_args), kCellOk);
	EXPECT_EQ(rdstr(f.mem.raw() + 0x1300, kCellGamePathMax),
	          "/dev_hdd0/game/BLUS12345");
	EXPECT_EQ(rdstr(f.mem.raw() + 0x1400, kCellGamePathMax),
	          "/dev_hdd0/game/BLUS12345/USRDIR");

	ASSERT_TRUE(f.k.seed_storage_file("/dev_bdvd/PS3_GAME/PARAM.SFO", {'x'}));
	ASSERT_EQ(f.call("cellGame", "cellGameBootCheck", args), kCellOk);
	EXPECT_EQ(rd32(f.mem.raw() + kType), kCellGameTypeDisc);
	ASSERT_EQ(f.call("cellGame", "cellGameContentPermit", permit_args), kCellOk);
	EXPECT_EQ(rdstr(f.mem.raw() + 0x1300, kCellGamePathMax),
	          "/dev_bdvd/PS3_GAME");
	EXPECT_EQ(rdstr(f.mem.raw() + 0x1400, kCellGamePathMax),
	          "/dev_bdvd/PS3_GAME/USRDIR");
}

TEST(CellGameExports, DataCheckProbesHddGameDirectory)
{
	Fixture f;
	ASSERT_TRUE(f.k.configure_title_storage("BLUS12345"));

	constexpr std::uint32_t kDirName = 0x1000;
	constexpr std::uint32_t kSize = 0x1100;
	putstr(f.mem, kDirName, "BLUS12345");

	CallArgs args;
	args.set(0, kCellGameTypeGameData);
	args.set(1, kDirName);
	args.set(2, kSize);
	EXPECT_EQ(f.call("cellGame", "cellGameDataCheck", args), kCellGameRetNone);
	EXPECT_EQ(rd32(f.mem.raw() + kSize + 4), 0u);

	ASSERT_TRUE(f.k.seed_storage_file("/dev_hdd0/game/BLUS12345/PARAM.SFO", {'x'}));
	EXPECT_EQ(f.call("cellGame", "cellGameDataCheck", args), kCellOk);
	EXPECT_EQ(rd32(f.mem.raw() + kSize + 0), 40u * 1024u * 1024u - 256u);
	EXPECT_EQ(rd32(f.mem.raw() + kSize + 4), kCellGameSizeKbNotCalc);

	CallArgs permit_args;
	permit_args.set(0, 0x1200);
	permit_args.set(1, 0x1300);
	ASSERT_EQ(f.call("cellGame", "cellGameContentPermit", permit_args), kCellOk);
	EXPECT_EQ(rdstr(f.mem.raw() + 0x1200, kCellGamePathMax),
	          "/dev_hdd0/game/BLUS12345");
	EXPECT_EQ(rdstr(f.mem.raw() + 0x1300, kCellGamePathMax),
	          "/dev_hdd0/game/BLUS12345/USRDIR");

	CallArgs bad_args;
	bad_args.set(0, kCellGameTypeDisc);
	bad_args.set(1, kDirName);
	bad_args.set(2, kSize);
	EXPECT_EQ(f.call("cellGame", "cellGameDataCheck", bad_args),
	          kCellGameErrorParam);
}

TEST(CellSysutilExports, SystemParameters)
{
	Fixture f;
	ASSERT_TRUE(f.k.configure_title_storage("BLUS12345"));

	CallArgs lang_args;
	lang_args.set(0, 0x0111);
	lang_args.set(1, 0x1000);
	ASSERT_EQ(f.call("cellSysutil", "cellSysutilGetSystemParamInt", lang_args),
	          kCellOk);
	EXPECT_EQ(rd32(f.mem.raw() + 0x1000), 1u);

	CallArgs rumble_args;
	rumble_args.set(0, 0x0152);
	rumble_args.set(1, 0x1004);
	ASSERT_EQ(f.call("cellSysutil", "cellSysutilGetSystemParamInt", rumble_args),
	          kCellOk);
	EXPECT_EQ(rd32(f.mem.raw() + 0x1004), 1u);

	CallArgs bad_args;
	bad_args.set(0, 0x7777);
	bad_args.set(1, 0x1008);
	EXPECT_EQ(f.call("cellSysutil", "cellSysutilGetSystemParamInt", bad_args),
	          kCellSysutilErrorValue);

	CallArgs nick_args;
	nick_args.set(0, 0x0113);
	nick_args.set(1, 0x1100);
	nick_args.set(2, 0x80);
	ASSERT_EQ(f.call("cellSysutil", "cellSysutilGetSystemParamString", nick_args),
	          kCellOk);
	EXPECT_EQ(rdstr(f.mem.raw() + 0x1100, 0x80), "CellForge");
	EXPECT_EQ(f.mem.raw()[0x1100 + 0x7f], 0u);

	CallArgs wrong_size;
	wrong_size.set(0, 0x0113);
	wrong_size.set(1, 0x1200);
	wrong_size.set(2, 0x40);
	EXPECT_EQ(f.call("cellSysutil", "cellSysutilGetSystemParamString", wrong_size),
	          0x8002b103u);

	ASSERT_TRUE(f.k.seed_storage_file("/dev_hdd0/home/00000001/localusername",
	                                  {'A', 'l', 'i', 'c', 'e'}));
	CallArgs user_args;
	user_args.set(0, 0x0131);
	user_args.set(1, 0x1300);
	user_args.set(2, 0x40);
	ASSERT_EQ(f.call("cellSysutil", "cellSysutilGetSystemParamString", user_args),
	          kCellOk);
	EXPECT_EQ(rdstr(f.mem.raw() + 0x1300, 0x40), "Alice");
}

TEST(CellSaveDataExports, ListItemAndUnsupportedImports)
{
	Fixture f;
	ASSERT_TRUE(f.k.configure_title_storage("BLUS12345"));
	ASSERT_TRUE(f.k.save_data_write_file("SAVE01", "DATA.BIN",
	                                     std::vector<std::uint8_t>(1500, 0x5a)));

	constexpr std::uint32_t kDirName = 0x1000;
	constexpr std::uint32_t kDirStat = 0x1100;
	constexpr std::uint32_t kSysFileParam = 0x1200;
	constexpr std::uint32_t kBind = 0x2000;
	constexpr std::uint32_t kSizeKb = 0x2004;
	putstr(f.mem, kDirName, "SAVE01");

	CallArgs args;
	args.set(0, kDirName);
	args.set(1, kDirStat);
	args.set(2, kSysFileParam);
	args.set(3, kBind);
	args.set(4, kSizeKb);
	ASSERT_EQ(f.call("cellSaveData", "cellSaveDataGetListItem", args), kCellOk);
	EXPECT_EQ(rdstr(f.mem.raw() + kDirStat + 24, kCellSaveDataDirNameMax), "SAVE01");
	EXPECT_EQ(rd32(f.mem.raw() + kBind), 0u);
	EXPECT_EQ(rd32(f.mem.raw() + kSizeKb), 2u);
	for (std::size_t i = 0; i < 24; ++i)
	{
		EXPECT_EQ(f.mem.raw()[kDirStat + i], 0u);
	}

	putstr(f.mem, kDirName, "MISSING");
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataGetListItem", args),
	          kCellSaveDataErrorNoData);
	putstr(f.mem, kDirName, "SAVE01");

	CallArgs user_args;
	user_args.set(0, 1);
	for (std::uint32_t i = 0; i < 5; ++i)
	{
		user_args.set(i + 1, args.raw(i));
	}
	ASSERT_EQ(f.call("cellSaveData", "cellSaveDataUserGetListItem", user_args),
	          kCellOk);
	user_args.set(0, 2);
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataUserGetListItem", user_args),
	          kCellSaveDataErrorNoUser);

	CallArgs overlay_args;
	overlay_args.set(0, 0x2100);
	ASSERT_EQ(f.call("cellSysutil", "cellSaveDataGetEnableOverlay", overlay_args),
	          kCellOk);
	EXPECT_EQ(rd32(f.mem.raw() + 0x2100), 0u);

	CallArgs list_save_args;
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataListSave2", list_save_args),
	          kCellSaveDataErrorParam);
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataListImport", list_save_args),
	          kCellSaveDataErrorNotSupported);
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataUserFixedExport",
	                 list_save_args),
	          kCellSaveDataErrorNotSupported);

	std::vector<std::uint8_t> out;
	ASSERT_TRUE(f.k.save_data_read_file("SAVE01", "DATA.BIN", out));
	EXPECT_EQ(out, std::vector<std::uint8_t>(1500, 0x5a));
}

TEST(KernelSaveData, CallbackDrivenAutoAndFixedRoundTrip)
{
	Fixture f;
	ASSERT_TRUE(f.k.configure_title_storage("BLUS12345"));

	constexpr std::uint32_t kDirName = 0x1000;
	constexpr std::uint32_t kSetBuf = 0x2000;
	constexpr std::uint32_t kSetList = 0x2100;
	constexpr std::uint32_t kStatCb = 0x0400;
	constexpr std::uint32_t kSaveFileCb = 0x0500;
	constexpr std::uint32_t kLoadFileCb = 0x0600;
	constexpr std::uint32_t kFixedCb = 0x0700;
	constexpr std::uint32_t kFileName = 0x3000;
	constexpr std::uint32_t kFixedDir = 0x3020;
	constexpr std::uint32_t kSaveBuf = 0x3100;
	constexpr std::uint32_t kLoadBuf = 0x3200;

	putstr(f.mem, kDirName, "SAVE01");
	putstr(f.mem, kFileName, "DATA.BIN");
	putstr(f.mem, kFixedDir, "SAVE02");
	put32(f.mem, kSetBuf + 4, 2);
	put32(f.mem, kSetBuf + 32, 128);
	put32(f.mem, kSetBuf + 36, 0x5000);
	put32(f.mem, kSetList + 0, 0);
	put32(f.mem, kSetList + 4, 0);
	put32(f.mem, kSetList + 8, kDirName);

	put32(f.mem, kStatCb + 0x00, li(3, 0));
	put32(f.mem, kStatCb + 0x04, li(11, kSysTimerUsleep));
	put32(f.mem, kStatCb + 0x08, kSc);
	put32(f.mem, kStatCb + 0x0c, li(0, 0));
	put32(f.mem, kStatCb + 0x10, stw(0, 3, 0));
	put32(f.mem, kStatCb + 0x14, kBlr);

	put32(f.mem, kSaveFileCb + 0x00, li(6, 1));
	put32(f.mem, kSaveFileCb + 0x04, stw(6, 5, 0));
	put32(f.mem, kSaveFileCb + 0x08, stw(6, 5, 8));
	put32(f.mem, kSaveFileCb + 0x0c, li(6, kFileName));
	put32(f.mem, kSaveFileCb + 0x10, stw(6, 5, 28));
	put32(f.mem, kSaveFileCb + 0x14, li(6, 4));
	put32(f.mem, kSaveFileCb + 0x18, stw(6, 5, 36));
	put32(f.mem, kSaveFileCb + 0x1c, stw(6, 5, 40));
	put32(f.mem, kSaveFileCb + 0x20, li(6, kSaveBuf));
	put32(f.mem, kSaveFileCb + 0x24, stw(6, 5, 44));
	put32(f.mem, kSaveFileCb + 0x28, li(6, 2));
	put32(f.mem, kSaveFileCb + 0x2c, stw(6, 3, 0));
	put32(f.mem, kSaveFileCb + 0x30, kBlr);

	put32(f.mem, kLoadFileCb + 0x00, li(6, 0));
	put32(f.mem, kLoadFileCb + 0x04, stw(6, 5, 0));
	put32(f.mem, kLoadFileCb + 0x08, li(6, 1));
	put32(f.mem, kLoadFileCb + 0x0c, stw(6, 5, 8));
	put32(f.mem, kLoadFileCb + 0x10, li(6, kFileName));
	put32(f.mem, kLoadFileCb + 0x14, stw(6, 5, 28));
	put32(f.mem, kLoadFileCb + 0x18, li(6, 4));
	put32(f.mem, kLoadFileCb + 0x1c, stw(6, 5, 36));
	put32(f.mem, kLoadFileCb + 0x20, stw(6, 5, 40));
	put32(f.mem, kLoadFileCb + 0x24, li(6, kLoadBuf));
	put32(f.mem, kLoadFileCb + 0x28, stw(6, 5, 44));
	put32(f.mem, kLoadFileCb + 0x2c, li(6, 2));
	put32(f.mem, kLoadFileCb + 0x30, stw(6, 3, 0));
	put32(f.mem, kLoadFileCb + 0x34, kBlr);

	put32(f.mem, kFixedCb + 0x0, li(6, kFixedDir));
	put32(f.mem, kFixedCb + 0x4, stw(6, 5, 0));
	put32(f.mem, kFixedCb + 0x8, li(6, 1));
	put32(f.mem, kFixedCb + 0xc, stw(6, 5, 8));
	put32(f.mem, kFixedCb + 0x10, li(6, 0));
	put32(f.mem, kFixedCb + 0x14, stw(6, 3, 0));
	put32(f.mem, kFixedCb + 0x18, kBlr);

	put32(f.mem, kSaveBuf, 0x11223344u);

	CallArgs save_args;
	save_args.set(0, 0);
	save_args.set(1, kDirName);
	save_args.set(2, 0);
	save_args.set(3, kSetBuf);
	save_args.set(4, kStatCb);
	save_args.set(5, kSaveFileCb);
	save_args.set(6, 0);
	save_args.set(7, 0);
	ASSERT_EQ(f.call("cellSaveData", "cellSaveDataAutoSave2", save_args),
	          kCellOk);

	std::vector<std::uint8_t> stored;
	ASSERT_TRUE(f.k.save_data_read_file("SAVE01", "DATA.BIN", stored));
	ASSERT_EQ(stored.size(), 4u);
	EXPECT_EQ(rd32(stored.data()), 0x11223344u);

	for (std::size_t i = 0; i < 4; ++i)
	{
		f.mem.raw()[kLoadBuf + i] = 0;
	}
	CallArgs load_args;
	load_args.set(0, 0);
	load_args.set(1, kDirName);
	load_args.set(2, 0);
	load_args.set(3, kSetBuf);
	load_args.set(4, kStatCb);
	load_args.set(5, kLoadFileCb);
	load_args.set(6, 0);
	load_args.set(7, 0);
	ASSERT_EQ(f.call("cellSaveData", "cellSaveDataAutoLoad2", load_args),
	          kCellOk);
	EXPECT_EQ(rd32(f.mem.raw() + kLoadBuf), 0x11223344u);

	CallArgs fixed_args;
	fixed_args.set(0, 0);
	fixed_args.set(1, kSetList);
	fixed_args.set(2, kSetBuf);
	fixed_args.set(3, kFixedCb);
	fixed_args.set(4, kStatCb);
	fixed_args.set(5, kSaveFileCb);
	fixed_args.set(6, 0);
	fixed_args.set(7, 0);
	ASSERT_EQ(f.call("cellSaveData", "cellSaveDataFixedSave2", fixed_args),
	          kCellOk);
	ASSERT_TRUE(f.k.save_data_read_file("SAVE02", "DATA.BIN", stored));
	EXPECT_EQ(rd32(stored.data()), 0x11223344u);
}

TEST(KernelSaveData, CallbackDrivenSaveErrorPaths)
{
	Fixture f;
	ASSERT_TRUE(f.k.configure_title_storage("BLUS12345"));

	constexpr std::uint32_t kDirName = 0x1000;
	constexpr std::uint32_t kSetBuf = 0x2000;
	constexpr std::uint32_t kStatCb = 0x0400;
	constexpr std::uint32_t kFailFileCb = 0x0800;
	constexpr std::uint32_t kInvalidCb = 0x0900;
	constexpr std::uint32_t kLastStatCb = 0x0a00;

	putstr(f.mem, kDirName, "SAVE03");
	put32(f.mem, kSetBuf + 4, 1);
	put32(f.mem, kSetBuf + 32, 56);
	put32(f.mem, kSetBuf + 36, 0x3000);

	put32(f.mem, kStatCb + 0x00, li(0, 0));
	put32(f.mem, kStatCb + 0x04, stw(0, 3, 0));
	put32(f.mem, kStatCb + 0x08, kBlr);

	put32(f.mem, kFailFileCb + 0x00, li(6, 0xfffe));
	put32(f.mem, kFailFileCb + 0x04, stw(6, 3, 0));
	put32(f.mem, kFailFileCb + 0x08, kBlr);

	put32(f.mem, kLastStatCb + 0x00, li(6, 1));
	put32(f.mem, kLastStatCb + 0x04, stw(6, 3, 0));
	put32(f.mem, kLastStatCb + 0x08, kBlr);

	CallArgs args;
	args.set(0, 0);
	args.set(1, kDirName);
	args.set(2, 0);
	args.set(3, 0);
	args.set(4, kStatCb);
	args.set(5, kFailFileCb);
	args.set(6, 0);
	args.set(7, 0);
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataAutoSave2", args),
	          kCellSaveDataErrorParam);

	args.set(3, kSetBuf);
	args.set(5, kInvalidCb);
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataAutoSave2", args),
	          kCellSaveDataErrorInternal);

	args.set(5, kFailFileCb);
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataAutoSave2", args),
	          kCellSaveDataErrorFailure);
	EXPECT_FALSE(f.k.save_data_directory_exists("SAVE03"));

	args.set(4, kLastStatCb);
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataAutoSave2", args), kCellOk);
	EXPECT_FALSE(f.k.save_data_directory_exists("SAVE03"));
}

TEST(KernelSaveData, ListLoadSelectsFixedListEntry)
{
	Fixture f;
	ASSERT_TRUE(f.k.configure_title_storage("BLUS12345"));
	ASSERT_TRUE(f.k.save_data_write_file(
	    "SAVE01", "DATA.BIN", std::vector<std::uint8_t>{0xaa, 0xbb, 0xcc, 0xdd}));
	ASSERT_TRUE(f.k.save_data_write_file(
	    "SAVE02", "DATA.BIN", std::vector<std::uint8_t>{0x11, 0x22, 0x33, 0x44}));

	constexpr std::uint32_t kSetList = 0x1000;
	constexpr std::uint32_t kSetBuf = 0x1100;
	constexpr std::uint32_t kPrefix = 0x1200;
	constexpr std::uint32_t kFixedList = 0x1300;
	constexpr std::uint32_t kFileName = 0x1400;
	constexpr std::uint32_t kListCb = 0x2000;
	constexpr std::uint32_t kStatCb = 0x2400;
	constexpr std::uint32_t kFileCb = 0x2500;
	constexpr std::uint32_t kListBuf = 0x5000;
	constexpr std::uint32_t kObserved = 0x6000;
	constexpr std::uint32_t kLoadBuf = 0x7000;

	put32(f.mem, kSetList + 0, 1);
	put32(f.mem, kSetList + 4, 1);
	put32(f.mem, kSetList + 8, kPrefix);
	f.mem.raw()[kPrefix] = 0;
	put32(f.mem, kSetBuf + 0, 2);
	put32(f.mem, kSetBuf + 4, 1);
	put32(f.mem, kSetBuf + 32, 512);
	put32(f.mem, kSetBuf + 36, kListBuf);
	putstr(f.mem, kFixedList, "SAVE02");
	putstr(f.mem, kFileName, "DATA.BIN");

	std::uint32_t pc = kListCb;
	put32(f.mem, pc + 0x00, lwz(6, 4, 0));
	put32(f.mem, pc + 0x04, li(7, kObserved));
	put32(f.mem, pc + 0x08, stw(6, 7, 0));
	put32(f.mem, pc + 0x0c, lwz(6, 4, 4));
	put32(f.mem, pc + 0x10, li(7, kObserved + 4));
	put32(f.mem, pc + 0x14, stw(6, 7, 0));
	pc += 0x18;
	copy_word(f.mem, pc, kListBuf + 0, kObserved + 8);
	copy_word(f.mem, pc, kListBuf + 4, kObserved + 12);
	put32(f.mem, pc + 0x00, lwz(6, 3, 16));
	put32(f.mem, pc + 0x04, li(7, kObserved + 16));
	put32(f.mem, pc + 0x08, stw(6, 7, 0));
	put32(f.mem, pc + 0x0c, li(6, 0));
	put32(f.mem, pc + 0x10, stw(6, 3, 0));
	put32(f.mem, pc + 0x14, li(6, 1));
	put32(f.mem, pc + 0x18, stw(6, 5, 8));
	put32(f.mem, pc + 0x1c, li(6, kFixedList));
	put32(f.mem, pc + 0x20, stw(6, 5, 12));
	put32(f.mem, pc + 0x24, kBlr);

	put32(f.mem, kStatCb + 0x00, li(6, 0));
	put32(f.mem, kStatCb + 0x04, stw(6, 3, 0));
	put32(f.mem, kStatCb + 0x08, kBlr);

	put32(f.mem, kFileCb + 0x00, li(6, 0));
	put32(f.mem, kFileCb + 0x04, stw(6, 5, 0));
	put32(f.mem, kFileCb + 0x08, li(6, kFileName));
	put32(f.mem, kFileCb + 0x0c, stw(6, 5, 28));
	put32(f.mem, kFileCb + 0x10, li(6, 4));
	put32(f.mem, kFileCb + 0x14, stw(6, 5, 36));
	put32(f.mem, kFileCb + 0x18, stw(6, 5, 40));
	put32(f.mem, kFileCb + 0x1c, li(6, kLoadBuf));
	put32(f.mem, kFileCb + 0x20, stw(6, 5, 44));
	put32(f.mem, kFileCb + 0x24, li(6, 2));
	put32(f.mem, kFileCb + 0x28, stw(6, 3, 0));
	put32(f.mem, kFileCb + 0x2c, kBlr);

	CallArgs args;
	args.set(0, 0);
	args.set(1, kSetList);
	args.set(2, kSetBuf);
	args.set(3, kListCb);
	args.set(4, kStatCb);
	args.set(5, kFileCb);
	args.set(6, 0);
	args.set(7, 0x77);
	ASSERT_EQ(f.call("cellSaveData", "cellSaveDataListLoad2", args), kCellOk);

	EXPECT_EQ(rd32(f.mem.raw() + kObserved), 2u);
	EXPECT_EQ(rd32(f.mem.raw() + kObserved + 4), 2u);
	EXPECT_EQ(rdstr(f.mem.raw() + kObserved + 8, 8), "SAVE01");
	EXPECT_EQ(rd32(f.mem.raw() + kObserved + 16), 0x77u);
	EXPECT_EQ(rd32(f.mem.raw() + kLoadBuf), 0x11223344u);
}

TEST(KernelSaveData, UserAndListAutoSaveVariants)
{
	Fixture f;
	ASSERT_TRUE(f.k.configure_title_storage("BLUS12345"));

	constexpr std::uint32_t kSetBuf = 0x1000;
	constexpr std::uint32_t kSetList = 0x1100;
	constexpr std::uint32_t kDirAuto = 0x1200;
	constexpr std::uint32_t kDirListAuto = 0x1220;
	constexpr std::uint32_t kDirFixed = 0x1240;
	constexpr std::uint32_t kFileName = 0x1300;
	constexpr std::uint32_t kPayload = 0x1400;
	constexpr std::uint32_t kStatCb = 0x2000;
	constexpr std::uint32_t kFileCb = 0x2100;
	constexpr std::uint32_t kListBuf = 0x5000;

	put32(f.mem, kSetBuf + 0, 2);
	put32(f.mem, kSetBuf + 4, 1);
	put32(f.mem, kSetBuf + 32, 128);
	put32(f.mem, kSetBuf + 36, kListBuf);
	putstr(f.mem, kDirAuto, "SAVE10");
	putstr(f.mem, kDirListAuto, "SAVE11");
	putstr(f.mem, kDirFixed, "SAVE12");
	putstr(f.mem, kFileName, "DATA.BIN");
	put32(f.mem, kPayload, 0xa1b2c3d4u);

	put32(f.mem, kStatCb + 0x00, li(6, 0));
	put32(f.mem, kStatCb + 0x04, stw(6, 3, 0));
	put32(f.mem, kStatCb + 0x08, kBlr);

	put32(f.mem, kFileCb + 0x00, li(6, 1));
	put32(f.mem, kFileCb + 0x04, stw(6, 5, 0));
	put32(f.mem, kFileCb + 0x08, li(6, kFileName));
	put32(f.mem, kFileCb + 0x0c, stw(6, 5, 28));
	put32(f.mem, kFileCb + 0x10, li(6, 4));
	put32(f.mem, kFileCb + 0x14, stw(6, 5, 36));
	put32(f.mem, kFileCb + 0x18, stw(6, 5, 40));
	put32(f.mem, kFileCb + 0x1c, li(6, kPayload));
	put32(f.mem, kFileCb + 0x20, stw(6, 5, 44));
	put32(f.mem, kFileCb + 0x24, li(6, 2));
	put32(f.mem, kFileCb + 0x28, stw(6, 3, 0));
	put32(f.mem, kFileCb + 0x2c, kBlr);

	auto emit_fixed_choice = [&](std::uint32_t ea, std::uint32_t dir_ea) {
		put32(f.mem, ea + 0x00, li(6, dir_ea));
		put32(f.mem, ea + 0x04, stw(6, 5, 0));
		put32(f.mem, ea + 0x08, li(6, 0));
		put32(f.mem, ea + 0x0c, stw(6, 5, 8));
		put32(f.mem, ea + 0x10, li(6, 0));
		put32(f.mem, ea + 0x14, stw(6, 3, 0));
		put32(f.mem, ea + 0x18, kBlr);
	};
	constexpr std::uint32_t kFixedCbListAuto = 0x2300;
	constexpr std::uint32_t kFixedCbUserFixed = 0x2400;
	emit_fixed_choice(kFixedCbListAuto, kDirListAuto);
	emit_fixed_choice(kFixedCbUserFixed, kDirFixed);

	CallArgs auto_args;
	auto_args.set(0, 0);
	auto_args.set(1, 1);
	auto_args.set(2, kDirAuto);
	auto_args.set(3, 0);
	auto_args.set(4, kSetBuf);
	auto_args.set(5, kStatCb);
	auto_args.set(6, kFileCb);
	auto_args.set(7, 0);
	ASSERT_EQ(f.call("cellSaveData", "cellSaveDataUserAutoSave", auto_args),
	          kCellOk);
	std::vector<std::uint8_t> stored;
	ASSERT_TRUE(f.k.save_data_read_file("SAVE10", "DATA.BIN", stored));
	EXPECT_EQ(rd32(stored.data()), 0xa1b2c3d4u);

	auto_args.set(1, 2);
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataUserAutoSave", auto_args),
	          kCellSaveDataErrorNoUser);

	put32(f.mem, kSetList + 0, 0);
	put32(f.mem, kSetList + 4, 0);
	CallArgs list_auto_args;
	list_auto_args.set(0, 0);
	list_auto_args.set(1, 0);
	list_auto_args.set(2, kSetList);
	list_auto_args.set(3, kSetBuf);
	list_auto_args.set(4, kFixedCbListAuto);
	list_auto_args.set(5, kStatCb);
	list_auto_args.set(6, kFileCb);
	list_auto_args.set(7, 0);
	ASSERT_EQ(f.call("cellSaveData", "cellSaveDataListAutoSave", list_auto_args),
	          kCellOk);
	ASSERT_TRUE(f.k.save_data_read_file("SAVE11", "DATA.BIN", stored));
	EXPECT_EQ(rd32(stored.data()), 0xa1b2c3d4u);

	list_auto_args.set(0, 0);
	list_auto_args.set(1, 2);
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataUserListAutoLoad",
	                 list_auto_args),
	          kCellSaveDataErrorNoUser);

	CallArgs user_fixed_args;
	user_fixed_args.set(0, 0);
	user_fixed_args.set(1, 1);
	user_fixed_args.set(2, kSetList);
	user_fixed_args.set(3, kSetBuf);
	user_fixed_args.set(4, kFixedCbUserFixed);
	user_fixed_args.set(5, kStatCb);
	user_fixed_args.set(6, kFileCb);
	user_fixed_args.set(7, 0);
	ASSERT_EQ(f.call("cellSaveData", "cellSaveDataUserFixedSave",
	                 user_fixed_args),
	          kCellOk);
	ASSERT_TRUE(f.k.save_data_read_file("SAVE12", "DATA.BIN", stored));
	EXPECT_EQ(rd32(stored.data()), 0xa1b2c3d4u);
}

TEST(KernelSaveData, DeleteVariantsUseDoneCallbacksAndPersist)
{
	Fixture f;
	ASSERT_TRUE(f.k.configure_title_storage("BLUS12345"));
	EXPECT_TRUE(f.k.save_data_write_file("SAVE01", "DATA.BIN", {0x11}));
	EXPECT_TRUE(f.k.save_data_write_file("SAVE02", "DATA.BIN", {0x22}));
	EXPECT_TRUE(f.k.save_data_write_file("SAVE03", "DATA.BIN", {0x33}));

	constexpr std::uint32_t kSetList = 0x1000;
	constexpr std::uint32_t kSetBuf = 0x1100;
	constexpr std::uint32_t kDirFixed = 0x1200;
	constexpr std::uint32_t kFixedList = 0x1300;
	constexpr std::uint32_t kFixedCb = 0x2000;
	constexpr std::uint32_t kListCb = 0x2100;
	constexpr std::uint32_t kDoneCb = 0x2200;
	constexpr std::uint32_t kListBuf = 0x5000;
	constexpr std::uint32_t kObserved = 0x6000;

	put32(f.mem, kSetList + 0, 0);
	put32(f.mem, kSetList + 4, 0);
	put32(f.mem, kSetBuf + 0, 2);
	put32(f.mem, kSetBuf + 4, 1);
	put32(f.mem, kSetBuf + 32, 128);
	put32(f.mem, kSetBuf + 36, kListBuf);
	putstr(f.mem, kDirFixed, "SAVE01");
	putstr(f.mem, kFixedList, "SAVE02");

	put32(f.mem, kFixedCb + 0x00, li(6, kDirFixed));
	put32(f.mem, kFixedCb + 0x04, stw(6, 5, 0));
	put32(f.mem, kFixedCb + 0x08, li(6, 0));
	put32(f.mem, kFixedCb + 0x0c, stw(6, 5, 8));
	put32(f.mem, kFixedCb + 0x10, li(6, 0));
	put32(f.mem, kFixedCb + 0x14, stw(6, 3, 0));
	put32(f.mem, kFixedCb + 0x18, kBlr);

	put32(f.mem, kListCb + 0x00, li(6, 1));
	put32(f.mem, kListCb + 0x04, stw(6, 5, 8));
	put32(f.mem, kListCb + 0x08, li(6, kFixedList));
	put32(f.mem, kListCb + 0x0c, stw(6, 5, 12));
	put32(f.mem, kListCb + 0x10, li(6, 0));
	put32(f.mem, kListCb + 0x14, stw(6, 3, 0));
	put32(f.mem, kListCb + 0x18, kBlr);

	std::uint32_t pc = kDoneCb;
	put32(f.mem, pc + 0x00, lwz(6, 4, 0));
	put32(f.mem, pc + 0x04, li(7, kObserved));
	put32(f.mem, pc + 0x08, stw(6, 7, 0));
	pc += 0x0c;
	for (std::size_t i = 0; i < 6; ++i)
	{
		put32(f.mem, pc + 0x00, lbz(6, 4, static_cast<std::uint16_t>(4 + i)));
		put32(f.mem, pc + 0x04, li(7, static_cast<std::uint16_t>(kObserved + 4 + i)));
		put32(f.mem, pc + 0x08, stb(6, 7, 0));
		pc += 0x0c;
	}
	put32(f.mem, pc + 0x00, lwz(6, 4, 36));
	put32(f.mem, pc + 0x04, li(7, kObserved + 16));
	put32(f.mem, pc + 0x08, stw(6, 7, 0));
	put32(f.mem, pc + 0x0c, lwz(6, 4, 40));
	put32(f.mem, pc + 0x10, li(7, kObserved + 20));
	put32(f.mem, pc + 0x14, stw(6, 7, 0));
	put32(f.mem, pc + 0x18, lwz(6, 3, 16));
	put32(f.mem, pc + 0x1c, li(7, kObserved + 24));
	put32(f.mem, pc + 0x20, stw(6, 7, 0));
	put32(f.mem, pc + 0x24, li(6, 0));
	put32(f.mem, pc + 0x28, stw(6, 3, 0));
	put32(f.mem, pc + 0x2c, kBlr);

	CallArgs fixed_delete;
	fixed_delete.set(0, kSetList);
	fixed_delete.set(1, kSetBuf);
	fixed_delete.set(2, kFixedCb);
	fixed_delete.set(3, kDoneCb);
	fixed_delete.set(4, 0);
	fixed_delete.set(5, 0x55);
	ASSERT_EQ(f.call("cellSaveData", "cellSaveDataFixedDelete", fixed_delete),
	          kCellOk);
	EXPECT_FALSE(f.k.save_data_directory_exists("SAVE01"));
	EXPECT_TRUE(f.k.save_data_directory_exists("SAVE02"));
	EXPECT_EQ(rd32(f.mem.raw() + kObserved), 0u);
	EXPECT_EQ(rdstr(f.mem.raw() + kObserved + 4, 6), "SAVE01");
	EXPECT_EQ(rd32(f.mem.raw() + kObserved + 16), 1u);
	EXPECT_EQ(rd32(f.mem.raw() + kObserved + 20), 40u * 1024u * 1024u - 256u);
	EXPECT_EQ(rd32(f.mem.raw() + kObserved + 24), 0x55u);

	const StorageSeed seed = f.k.storage_snapshot();
	PpuKernel restored;
	restored.set_storage_seed(seed);
	ASSERT_TRUE(restored.configure_title_storage("BLUS12345"));
	EXPECT_FALSE(restored.save_data_directory_exists("SAVE01"));
	EXPECT_TRUE(restored.save_data_directory_exists("SAVE02"));

	CallArgs user_list_delete;
	user_list_delete.set(0, 2);
	user_list_delete.set(1, kSetList);
	user_list_delete.set(2, kSetBuf);
	user_list_delete.set(3, kListCb);
	user_list_delete.set(4, kDoneCb);
	user_list_delete.set(5, 0);
	user_list_delete.set(6, 0x66);
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataUserListDelete",
	                 user_list_delete),
	          kCellSaveDataErrorNoUser);
	EXPECT_TRUE(f.k.save_data_directory_exists("SAVE02"));

	user_list_delete.set(0, 1);
	ASSERT_EQ(f.call("cellSaveData", "cellSaveDataUserListDelete",
	                 user_list_delete),
	          kCellOk);
	EXPECT_FALSE(f.k.save_data_directory_exists("SAVE02"));
	EXPECT_EQ(rdstr(f.mem.raw() + kObserved + 4, 6), "SAVE02");
	EXPECT_EQ(rd32(f.mem.raw() + kObserved + 24), 0x66u);

	CallArgs delete_all;
	delete_all.set(0, 0);
	ASSERT_EQ(f.call("cellSaveData", "cellSaveDataDelete2", delete_all), kCellOk);
	EXPECT_TRUE(f.k.save_data_directories().empty());
}

TEST(KernelSaveData, SelectionCallbackValidationErrors)
{
	Fixture f;
	ASSERT_TRUE(f.k.configure_title_storage("BLUS12345"));
	EXPECT_TRUE(f.k.save_data_write_file("SAVE01", "DATA.BIN", {0x11}));

	constexpr std::uint32_t kSetList = 0x1000;
	constexpr std::uint32_t kSetBuf = 0x1100;
	constexpr std::uint32_t kBadResultCb = 0x2000;
	constexpr std::uint32_t kBadFixedCb = 0x2100;
	constexpr std::uint32_t kBadFocusCb = 0x2200;
	constexpr std::uint32_t kBadDir = 0x1200;
	constexpr std::uint32_t kStatCb = 0x2300;
	constexpr std::uint32_t kFileCb = 0x2400;
	constexpr std::uint32_t kListBuf = 0x5000;

	put32(f.mem, kSetList + 0, 0);
	put32(f.mem, kSetList + 4, 1);
	put32(f.mem, kSetBuf + 0, 1);
	put32(f.mem, kSetBuf + 4, 1);
	put32(f.mem, kSetBuf + 32, 64);
	put32(f.mem, kSetBuf + 36, kListBuf);
	putstr(f.mem, kBadDir, "_BAD");

	put32(f.mem, kBadResultCb + 0x00, li(6, 0xffffffffu));
	put32(f.mem, kBadResultCb + 0x04, stw(6, 3, 0));
	put32(f.mem, kBadResultCb + 0x08, kBlr);

	put32(f.mem, kBadFixedCb + 0x00, li(6, kBadDir));
	put32(f.mem, kBadFixedCb + 0x04, stw(6, 5, 0));
	put32(f.mem, kBadFixedCb + 0x08, li(6, 0));
	put32(f.mem, kBadFixedCb + 0x0c, stw(6, 3, 0));
	put32(f.mem, kBadFixedCb + 0x10, kBlr);

	put32(f.mem, kBadFocusCb + 0x00, li(6, 9));
	put32(f.mem, kBadFocusCb + 0x04, stw(6, 5, 0));
	put32(f.mem, kBadFocusCb + 0x08, li(6, 0));
	put32(f.mem, kBadFocusCb + 0x0c, stw(6, 3, 0));
	put32(f.mem, kBadFocusCb + 0x10, kBlr);

	put32(f.mem, kStatCb + 0x00, kBlr);
	put32(f.mem, kFileCb + 0x00, kBlr);

	CallArgs args;
	args.set(0, 0);
	args.set(1, kSetList);
	args.set(2, kSetBuf);
	args.set(3, kBadResultCb);
	args.set(4, kStatCb);
	args.set(5, kFileCb);
	args.set(6, 0);
	args.set(7, 0);
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataListLoad2", args),
	          kCellSaveDataErrorNoSpace);

	args.set(3, kBadFocusCb);
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataListLoad2", args),
	          kCellSaveDataErrorParam);

	args.set(3, kBadFixedCb);
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataListAutoSave", args),
	          kCellSaveDataErrorParam);

	CallArgs fixed_delete;
	fixed_delete.set(0, kSetList);
	fixed_delete.set(1, kSetBuf);
	fixed_delete.set(2, kBadFixedCb);
	fixed_delete.set(3, kFileCb);
	fixed_delete.set(4, 0);
	fixed_delete.set(5, 0);
	EXPECT_EQ(f.call("cellSaveData", "cellSaveDataFixedDelete", fixed_delete),
	          kCellSaveDataErrorParam);
	EXPECT_TRUE(f.k.save_data_directory_exists("SAVE01"));
}
