#include "device_registry.h"

#include "fnid.h"
#include "guest_memory.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <utility>

namespace cellforge::device {
namespace {

const ExportHandler echo_first_arg = [](const CallContext&, const CallArgs& a) { return a.u32_at(0); };

// Builds a module, fills it in, and hands ownership to the registry.
std::unique_ptr<Module> make_module(const char* name)
{
    auto mod = std::make_unique<Module>(name);
    return mod;
}

TEST(Registry, DispatchesByFnid) {
    DeviceRegistry reg;
    auto mod = make_module("cellPad");
    ASSERT_TRUE(mod->add("cellPadInit", echo_first_arg));
    ASSERT_TRUE(reg.register_module(std::move(mod)));

    CallArgs args;
    CallContext ctx;
    u32 result = 0xdeadbeefu;
    ASSERT_TRUE(reg.call("cellPad", generate_fnid("cellPadInit"), args, ctx, result));
    EXPECT_EQ(result, 0u);
}

TEST(Registry, OwnsItsModulesRatherThanBorrowing) {
    // The regression that shaped this API. `register_pad_exports` used to build
    // its `Module` as a function local and register a pointer to it, so the
    // registry kept a reference to a destroyed stack frame and every later
    // lookup read freed memory -- an access violation, not a wrong answer.
    // Ownership makes that unrepresentable, so this pins the shape: a module
    // built in a scope that has already exited must still resolve.
    DeviceRegistry reg;
    {
        auto mod = make_module("cellPad");
        ASSERT_TRUE(mod->add("cellPadInit", echo_first_arg));
        ASSERT_TRUE(reg.register_module(std::move(mod)));
    } // the module object is gone; only the registry's copy is left

    CallArgs args;
    CallContext ctx;
    u32 result = 0xdeadbeefu;
    ASSERT_TRUE(reg.call("cellPad", "cellPadInit", args, ctx, result));
    EXPECT_EQ(result, 0u);
    ASSERT_NE(reg.find_module("cellPad"), nullptr);
    EXPECT_EQ(reg.find_module("cellPad")->export_count(), 1u);
}

TEST(Registry, ResolvesTheSameExportByNameAndByFnid) {
    // Both lookup paths have to reach one export, since the reference dispatches
    // by id while the only handle a developer has on a symbol is its name.
    DeviceRegistry reg;
    auto mod = make_module("cellPad");
    ASSERT_TRUE(mod->add("cellPadGetData", echo_first_arg));
    ASSERT_TRUE(reg.register_module(std::move(mod)));

    const Export* by_id = reg.find_export("cellPad", generate_fnid("cellPadGetData"));
    const Export* by_name = reg.find_export("cellPad", "cellPadGetData");
    ASSERT_NE(by_id, nullptr);
    ASSERT_NE(by_name, nullptr);
    EXPECT_EQ(by_id, by_name);
    EXPECT_EQ(by_id->name, "cellPadGetData");
    EXPECT_EQ(by_id->fnid, generate_fnid("cellPadGetData"));
}

TEST(Registry, TheFirstModuleToClaimANameKeepsIt) {
    // `ppu_module_manager::register_module` registers with `map::emplace`
    // (PPUModule.cpp:113), so a second registration of the same name is silently
    // discarded rather than replacing or merging. A module that failed to take
    // the name must therefore be invisible, exports and all.
    DeviceRegistry reg;
    auto first = make_module("cellPad");
    auto second = make_module("cellPad");
    ASSERT_TRUE(first->add("cellPadInit", echo_first_arg));
    ASSERT_TRUE(second->add("cellPadGetData", echo_first_arg));

    EXPECT_TRUE(reg.register_module(std::move(first)));
    EXPECT_FALSE(reg.register_module(std::move(second)));
    EXPECT_EQ(reg.module_count(), 1u);
    EXPECT_NE(reg.find_export("cellPad", "cellPadInit"), nullptr);
    EXPECT_EQ(reg.find_export("cellPad", "cellPadGetData"), nullptr);
}

TEST(Registry, RejectsAFnidAlreadyTakenInsideAModule) {
    // `access_static_function` throws on a duplicate (PPUModule.cpp:118): two C++
    // symbols that hash onto one id are a registration bug, not a run-time
    // condition. The colliding name is dropped, and the original survives.
    DeviceRegistry reg;
    auto mod = make_module("cellPad");
    ASSERT_TRUE(mod->add("cellPadInit", echo_first_arg));

    // Registered under an id another export already holds. Two different
    // spellings of the collision, because both routes reach the same check.
    EXPECT_FALSE(mod->add("cellPadInit", echo_first_arg));
    EXPECT_FALSE(mod->add_as("alsoInit", generate_fnid("cellPadInit"), echo_first_arg));
    EXPECT_EQ(mod->export_count(), 1u);
    ASSERT_TRUE(reg.register_module(std::move(mod)));

    CallArgs args;
    CallContext ctx;
    u32 result = 0u;
    ASSERT_TRUE(reg.call("cellPad", generate_fnid("cellPadInit"), args, ctx, result));
    EXPECT_EQ(reg.find_export("cellPad", "alsoInit"), nullptr);
    // The surviving export is still the original, not the rejected one.
    EXPECT_EQ(reg.find_export("cellPad", "cellPadInit")->name, "cellPadInit");
}

TEST(Registry, AllowsAnExportRegisteredUnderAForeignFnid) {
    // `REG_FNID` exists so a symbol can be exported under a name that is not its
    // C++ name (PPUModule.h:96, via `ppu_select_name`). The guest-visible name
    // and the id are then independent, and both lookup paths must follow them.
    DeviceRegistry reg;
    auto mod = make_module("cellPad");
    const u32 id = generate_fnid("somethingElseEntirely");
    ASSERT_TRUE(mod->add_as("cellPadInit", id, echo_first_arg));
    ASSERT_TRUE(reg.register_module(std::move(mod)));

    ASSERT_NE(reg.find_export("cellPad", id), nullptr);
    EXPECT_EQ(reg.find_export("cellPad", id)->name, "cellPadInit");
    // The name does not resolve, because it hashes somewhere else entirely.
    EXPECT_EQ(reg.find_export("cellPad", "cellPadInit"), nullptr);

    CallArgs args;
    CallContext ctx;
    u32 result = 0u;
    EXPECT_TRUE(reg.call("cellPad", id, args, ctx, result));
    EXPECT_FALSE(reg.call("cellPad", "cellPadInit", args, ctx, result));
}

TEST(Registry, AnUnknownModuleResolvesToNothing) {
    DeviceRegistry reg;
    auto mod = make_module("cellPad");
    ASSERT_TRUE(mod->add("cellPadInit", echo_first_arg));
    ASSERT_TRUE(reg.register_module(std::move(mod)));

    EXPECT_EQ(reg.find_module("cellSysutil"), nullptr);
    EXPECT_EQ(reg.find_export("cellSysutil", generate_fnid("cellPadInit")), nullptr);

    CallArgs args;
    CallContext ctx;
    u32 result = 0x1234u;
    EXPECT_FALSE(reg.call("cellSysutil", generate_fnid("cellPadInit"), args, ctx, result));
    EXPECT_EQ(result, 0x1234u) << "an unresolved call must not touch the result";
}

TEST(Registry, AnUnknownFnidInAKnownModuleResolvesToNothing) {
    DeviceRegistry reg;
    auto mod = make_module("cellPad");
    ASSERT_TRUE(mod->add("cellPadInit", echo_first_arg));
    ASSERT_TRUE(reg.register_module(std::move(mod)));

    CallArgs args;
    CallContext ctx;
    u32 result = 0x1234u;
    EXPECT_FALSE(reg.call("cellPad", generate_fnid("cellPadNotAThing"), args, ctx, result));
    EXPECT_EQ(result, 0x1234u);
    EXPECT_EQ(reg.find_export("cellPad", "cellPadNotAThing"), nullptr);
}

TEST(Registry, KeepsExportsSortedByFnid) {
    // `Module` stores exports ordered so iteration is deterministic; the
    // reference uses an unordered_map, but it also walks every module during
    // initialisation and a stable order keeps that reproducible.
    DeviceRegistry reg;
    auto mod = make_module("cellPad");
    ASSERT_TRUE(mod->add("cellPadInit", echo_first_arg));
    ASSERT_TRUE(mod->add("cellPadGetData", echo_first_arg));
    ASSERT_TRUE(mod->add("cellPadEnd", echo_first_arg));
    ASSERT_TRUE(reg.register_module(std::move(mod)));

    EXPECT_EQ(reg.find_export("cellPad", generate_fnid("cellPadEnd"))->name, "cellPadEnd");
    EXPECT_EQ(reg.find_export("cellPad", generate_fnid("cellPadGetData"))->name, "cellPadGetData");
    EXPECT_EQ(reg.find_export("cellPad", generate_fnid("cellPadInit"))->name, "cellPadInit");
}

TEST(Registry, RejectsANullModule) {
    DeviceRegistry reg;
    EXPECT_FALSE(reg.register_module(nullptr));
    EXPECT_EQ(reg.module_count(), 0u);
}

TEST(Registry, PreservesExportFlags) {
    DeviceRegistry reg;
    auto mod = make_module("cellPad");
    ASSERT_TRUE(mod->add("cellPadInit", echo_first_arg, ExportFlags::forced_hle | ExportFlags::perfect));
    ASSERT_TRUE(reg.register_module(std::move(mod)));
    const Export* e = reg.find_export("cellPad", "cellPadInit");
    ASSERT_NE(e, nullptr);
    EXPECT_EQ(static_cast<u32>(e->flags),
              static_cast<u32>(ExportFlags::forced_hle) | static_cast<u32>(ExportFlags::perfect));
    // Bit values are the reference's MFF_* positions (PPUModule.h:22).
    EXPECT_EQ(static_cast<u32>(ExportFlags::forced_hle), 1u);
    EXPECT_EQ(static_cast<u32>(ExportFlags::perfect), 2u);
    EXPECT_EQ(static_cast<u32>(ExportFlags::hidden), 4u);
}

TEST(CallArgs, TracksTheHighestArgumentWrittenAndIgnoresOutOfRangeSlots) {
    CallArgs args;
    EXPECT_EQ(args.count(), 0u);
    EXPECT_TRUE(args.set(2, 0xaaau));
    EXPECT_EQ(args.count(), 3u) << "count is the highest index written, not a tally";
    EXPECT_EQ(args.u32_at(2), 0xaaau);
    EXPECT_EQ(args.u32_at(0), 0u) << "gaps read as zero";

    // A position past r10 is refused rather than wrapping onto a real argument.
    EXPECT_FALSE(args.set(kMaxCallArgs, 0xbbbu));
    EXPECT_FALSE(args.set(kMaxCallArgs + 100u, 0xbbbu));
    EXPECT_EQ(args.u32_at(kMaxCallArgs), 0u);
    EXPECT_EQ(args.count(), 3u);
}

TEST(CallArgs, NarrowsTheSixtyFourBitSlotToThirtyTwoBits) {
    // Guest integers are 32-bit even though the register is 64, so the high half
    // is dropped rather than leaking into the value.
    CallArgs args;
    ASSERT_TRUE(args.set(0, 0xffffffff80000001ull));
    EXPECT_EQ(args.u32_at(0), 0x80000001u);
    EXPECT_EQ(args.s32_at(0), static_cast<s32>(static_cast<u32>(0x80000001u)));
    EXPECT_EQ(args.address_at(0), 0xffffffff80000001ull) << "a pointer keeps the whole register";
}

TEST(CallContext, DefaultsToNoMemoryAndAZeroClock) {
    // A handler that only returns scalars has to work with nothing configured.
    CallContext ctx;
    EXPECT_EQ(ctx.memory, nullptr);
    EXPECT_EQ(ctx.now_ms, 0u);
}

} // namespace
} // namespace cellforge::device