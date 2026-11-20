#include "audio_device.h"

#include "audio.h"
#include "device_registry.h"
#include "fnid.h"
#include "far_jump.h"
#include "guest_memory.h"
#include "state.h"

#include "kernel.h"

#include <gtest/gtest.h>

#include <bit>
#include <cstdint>
#include <vector>

namespace cellforge::audio {
namespace {

using device::CallArgs;
using device::CallContext;
using device::kCellEfault;
using device::kCellOk;

constexpr u32 kGuestBase = 0x0020'0000u;
constexpr u32 kParamEa = 0x1000;
constexpr u32 kPortOutEa = 0x1100;
constexpr u32 kConfigEa = 0x1200;
constexpr u32 kSourceEa = 0x3000;
constexpr u32 kStampEa = 0x4000;
constexpr u32 kNotifyIdEa = 0x5000;
constexpr u32 kNotifyKeyEa = 0x5008;

constexpr u32 kErrorAlreadyInit = 0x80310701u;
constexpr u32 kErrorNotInit = 0x80310703u;
constexpr u32 kErrorParam = 0x80310704u;
constexpr u32 kErrorTransEvent = 0x80310709u;
constexpr u32 kErrorTagNotFound = 0x8031070fu;
constexpr u32 kErrorSharedMemory = 0x8031070bu;
constexpr u64 kNotifyKey = 0x80004d494f323221ull;

void put_be32(memory::MemorySpace& mem, u32 ea, u32 value) {
    ASSERT_TRUE(device::guest_write_be32(mem, ea, value));
}

u32 get_be32(memory::MemorySpace& mem, u32 ea) {
    u32 value = 0;
    EXPECT_TRUE(device::guest_read_be32(mem, ea, value));
    return value;
}

u64 get_be64(memory::MemorySpace& mem, u32 ea) {
    u64 value = 0;
    EXPECT_TRUE(device::guest_read_be64(mem, ea, value));
    return value;
}

void put_be_f32(memory::MemorySpace& mem, u32 ea, f32 value) {
    put_be32(mem, ea, std::bit_cast<u32>(value));
}

void put_port_param(memory::MemorySpace& mem, u64 channels, u64 blocks, u64 attr, f32 level) {
    ASSERT_TRUE(device::guest_write_be64(mem, kParamEa + 0, channels));
    ASSERT_TRUE(device::guest_write_be64(mem, kParamEa + 8, blocks));
    ASSERT_TRUE(device::guest_write_be64(mem, kParamEa + 16, attr));
    put_be_f32(mem, kParamEa + 24, level);
}

struct Fixture {
    CellAudio audio;
    device::DeviceRegistry registry;
    memory::MemorySpace mem;
    kernel::PpuKernel kernel;
    CallContext ctx{&mem, 0, nullptr, &kernel};

    Fixture() {
        EXPECT_EQ(audio.bind_guest_memory(kGuestBase, kGuestBase + kAudioBufferSize),
                  AudioError::ok);
        register_cell_audio_exports(registry, audio);
    }

    bool call(const char* name, const CallArgs& args, u32& out) {
        return registry.call("cellAudio", name, args, ctx, out);
    }

    bool call(const char* name, u32& out) {
        return call(name, CallArgs{}, out);
    }

    bool init() {
        u32 out = 0xffffffffu;
        return call("cellAudioInit", out) && out == kCellOk;
    }

    u32 open(u64 channels = 2, u64 blocks = 2) {
        put_port_param(mem, channels, blocks, 0, 0.0f);
        CallArgs args;
        args.set(0, kParamEa);
        args.set(1, kPortOutEa);
        u32 out = 0xffffffffu;
        EXPECT_TRUE(call("cellAudioPortOpen", args, out));
        return out;
    }

    void start(u32 port, u32& result) {
        CallArgs args;
        args.set(0, port);
        ASSERT_TRUE(call("cellAudioPortStart", args, result));
    }
};

// ---------------------------------------------------------------------------
// Registration and lifecycle
// ---------------------------------------------------------------------------

TEST(CellAudioDevice, AGuestFarJumpOpensStartsAndFillsAPort) {
    Fixture f;
    cellforge::ppu::FarJumpTable table(f.registry);
    constexpr u32 kInitStub = 0x5000;
    constexpr u32 kOpenStub = 0x5100;
    constexpr u32 kStartStub = 0x5200;
    constexpr u32 kAddStub = 0x5300;
    table.add_export(kInitStub, "cellAudio", device::generate_fnid("cellAudioInit"));
    table.add_export(kOpenStub, "cellAudio", device::generate_fnid("cellAudioPortOpen"));
    table.add_export(kStartStub, "cellAudio", device::generate_fnid("cellAudioPortStart"));
    table.add_export(kAddStub, "cellAudio", device::generate_fnid("cellAudioAddData"));

    cellforge::ppu::PpuState state{f.mem};
    auto guest = [&](u32 stub) {
        state.nia = stub;
        EXPECT_EQ(table.call(state, 0), cellforge::ppu::ExportCallResult::dispatched);
        return static_cast<u32>(state.gpr[3]);
    };

    EXPECT_EQ(guest(kInitStub), kCellOk);

    put_port_param(f.mem, 2, 2, 0, 0.0f);
    state.gpr[3] = kParamEa;
    state.gpr[4] = kPortOutEa;
    EXPECT_EQ(guest(kOpenStub), kCellOk);
    const u32 port = get_be32(f.mem, kPortOutEa);

    state.gpr[3] = port;
    EXPECT_EQ(guest(kStartStub), kCellOk);

    put_be_f32(f.mem, kSourceEa, 0.5f);
    state.gpr[3] = port;
    state.gpr[4] = kSourceEa;
    state.gpr[5] = kBlockSamples;
    state.fpr[1] = std::bit_cast<u64>(1.0);
    EXPECT_EQ(guest(kAddStub), kCellOk);

    std::vector<f32> mixed;
    ASSERT_EQ(f.audio.mix_stereo_and_advance(mixed, 10'000), AudioError::ok);
    ASSERT_FALSE(mixed.empty());
    EXPECT_FLOAT_EQ(mixed[0], 0.5f);
}

TEST(CellAudioDevice, RegistersTheModelledExports) {
    Fixture f;
    const device::Module* module = f.registry.find_module("cellAudio");
    ASSERT_NE(module, nullptr);
    EXPECT_EQ(module->export_count(), 23u);

    for (const char* name : {"cellAudioInit",
                             "cellAudioQuit",
                             "cellAudioPortOpen",
                             "cellAudioGetPortConfig",
                             "cellAudioPortStart",
                             "cellAudioPortStop",
                             "cellAudioPortClose",
                             "cellAudioSetPortLevel",
                             "cellAudioGetPortTimestamp",
                             "cellAudioGetPortBlockTag",
                             "cellAudioAddData",
                             "cellAudioAdd2chData",
                             "cellAudioAdd6chData",
                             "cellAudioCreateNotifyEventQueue",
                             "cellAudioCreateNotifyEventQueueEx",
                             "cellAudioSetNotifyEventQueue",
                             "cellAudioSetNotifyEventQueueEx",
                             "cellAudioRemoveNotifyEventQueue",
                             "cellAudioRemoveNotifyEventQueueEx",
                             "cellAudioMiscSetAccessoryVolume",
                             "cellAudioSendAck",
                             "cellAudioSetPersonalDevice",
                             "cellAudioUnsetPersonalDevice"}) {
        EXPECT_NE(f.registry.find_export("cellAudio", name), nullptr) << name;
    }
}

TEST(CellAudioDevice, InitQuitFollowTheGuestStateMachine) {
    Fixture f;
    u32 out = 0;

    ASSERT_TRUE(f.call("cellAudioQuit", out));
    EXPECT_EQ(out, kErrorNotInit);

    ASSERT_TRUE(f.init());
    ASSERT_TRUE(f.call("cellAudioInit", out));
    EXPECT_EQ(out, kErrorAlreadyInit);

    ASSERT_TRUE(f.call("cellAudioQuit", out));
    EXPECT_EQ(out, kCellOk);
    ASSERT_TRUE(f.call("cellAudioQuit", out));
    EXPECT_EQ(out, kErrorNotInit);
}

TEST(CellAudioDevice, InitAllocatesAndBindsTheSharedBufferThroughTheKernel) {
    memory::MemorySpace mem;
    kernel::PpuKernel kernel;
    CellAudio audio;
    device::DeviceRegistry registry;
    register_cell_audio_exports(registry, audio);
    CallContext ctx{&mem, 0, nullptr, &kernel};

    u32 out = 0xffffffffu;
    ASSERT_TRUE(registry.call("cellAudio", "cellAudioInit", CallArgs{}, ctx, out));
    EXPECT_EQ(out, kCellOk);
    ASSERT_NE(audio.buffer_base(), 0u);
    EXPECT_EQ(audio.index_base(), audio.buffer_base() + kAudioBufferSize);
    EXPECT_TRUE(mem.valid(static_cast<u32>(audio.buffer_base()),
                          kAudioBufferSize + kAudioIndexSize));
}

TEST(CellAudioDevice, InitWithoutKernelOrPreboundMemoryReportsSharedMemory) {
    memory::MemorySpace mem;
    CellAudio audio;
    device::DeviceRegistry registry;
    register_cell_audio_exports(registry, audio);
    CallContext ctx{&mem, 0};

    u32 out = 0;
    ASSERT_TRUE(registry.call("cellAudio", "cellAudioInit", CallArgs{}, ctx, out));
    EXPECT_EQ(out, kErrorSharedMemory);
    EXPECT_FALSE(audio.initialized());
}

// ---------------------------------------------------------------------------
// Port config and control
// ---------------------------------------------------------------------------

TEST(CellAudioDevice, PortOpenWritesTheGuestConfigInBigEndian) {
    Fixture f;
    ASSERT_TRUE(f.init());

    const u32 port = f.open(2, 2);
    EXPECT_EQ(port, 0u);

    CallArgs args;
    args.set(0, port);
    args.set(1, kConfigEa);
    u32 out = 0xffffffffu;
    ASSERT_TRUE(f.call("cellAudioGetPortConfig", args, out));
    EXPECT_EQ(out, kCellOk);

    EXPECT_EQ(get_be64(f.mem, kConfigEa + 0), kGuestBase + kAudioBufferSize);
    EXPECT_EQ(get_be32(f.mem, kConfigEa + 8), 1u); // CELL_AUDIO_STATUS_READY
    EXPECT_EQ(get_be64(f.mem, kConfigEa + 16), 2u);
    EXPECT_EQ(get_be64(f.mem, kConfigEa + 24), 2u);
    EXPECT_EQ(get_be32(f.mem, kConfigEa + 32), 2u * 2u * kBlockSamples * 4u);
    EXPECT_EQ(get_be32(f.mem, kConfigEa + 36), kGuestBase);

    u32 started = 0xffffffffu;
    f.start(port, started);
    EXPECT_EQ(started, kCellOk);
    ASSERT_TRUE(f.call("cellAudioGetPortConfig", args, out));
    EXPECT_EQ(get_be32(f.mem, kConfigEa + 8), 2u); // CELL_AUDIO_STATUS_RUN

    CallArgs stop;
    stop.set(0, port);
    ASSERT_TRUE(f.call("cellAudioPortStop", stop, out));
    EXPECT_EQ(out, kCellOk);
    ASSERT_TRUE(f.call("cellAudioGetPortConfig", args, out));
    EXPECT_EQ(get_be32(f.mem, kConfigEa + 8), 1u); // stopped, READY again

    ASSERT_TRUE(f.call("cellAudioPortClose", stop, out));
    EXPECT_EQ(out, kCellOk);
    ASSERT_TRUE(f.call("cellAudioGetPortConfig", args, out));
    EXPECT_EQ(get_be32(f.mem, kConfigEa + 8), 0x1010u); // CELL_AUDIO_STATUS_CLOSE
}

TEST(CellAudioDevice, PortCallsReportNullAndOutOfRangeArguments) {
    Fixture f;
    u32 out = 0;

    ASSERT_TRUE(f.call("cellAudioPortOpen", out));
    EXPECT_EQ(out, kErrorNotInit);

    ASSERT_TRUE(f.init());

    CallArgs args;
    args.set(0, kParamEa);
    ASSERT_TRUE(f.call("cellAudioPortOpen", args, out));
    EXPECT_EQ(out, kErrorParam);

    args.set(0, 0);
    args.set(1, kPortOutEa);
    ASSERT_TRUE(f.call("cellAudioPortOpen", args, out));
    EXPECT_EQ(out, kErrorParam);

    args.set(0, 0);
    args.set(1, 0);
    ASSERT_TRUE(f.call("cellAudioGetPortConfig", args, out));
    EXPECT_EQ(out, kErrorParam);

    args.set(0, 0);
    args.set(1, static_cast<u32>(memory::MemorySpace::kRamSize));
    ASSERT_TRUE(f.call("cellAudioGetPortConfig", args, out));
    EXPECT_EQ(out, kCellEfault);
}

// ---------------------------------------------------------------------------
// Floating arguments and sample data
// ---------------------------------------------------------------------------

TEST(CellAudioDevice, SetPortLevelReadsTheVolumeFromFpr1) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const u32 port = f.open();

    CallArgs args;
    args.set(0, port);
    args.set_float(0, 0.25);
    u32 out = 0xffffffffu;
    ASSERT_TRUE(f.call("cellAudioSetPortLevel", args, out));
    EXPECT_EQ(out, kCellOk);
    EXPECT_FLOAT_EQ(f.audio.port(port).level, 0.25f);

    args.set(0, kPortCount);
    ASSERT_TRUE(f.call("cellAudioSetPortLevel", args, out));
    EXPECT_EQ(out, kErrorParam);
}

TEST(CellAudioDevice, AddDataReadsBigEndianFloatsAndAppliesTheFprVolume) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const u32 port = f.open(2, 2);
    u32 out = 0;
    f.start(port, out);
    ASSERT_EQ(out, kCellOk);

    std::vector<f32> source(kBlockSamples * 2);
    for (u32 i = 0; i < source.size(); i++) {
        source[i] = static_cast<f32>(static_cast<int>(i % 11) - 5) / 8.0f;
        put_be_f32(f.mem, kSourceEa + i * 4, source[i]);
    }

    CallArgs args;
    args.set(0, port);
    args.set(1, kSourceEa);
    args.set(2, kBlockSamples);
    args.set_float(0, 0.5);
    ASSERT_TRUE(f.call("cellAudioAddData", args, out));
    EXPECT_EQ(out, kCellOk);

    const AudioPort& p = f.audio.port(port);
    ASSERT_EQ(p.samples.size(), 2u * 2u * kBlockSamples);
    EXPECT_FLOAT_EQ(p.samples[0], source[0] * 0.5f);
    EXPECT_FLOAT_EQ(p.samples[1], source[1] * 0.5f);
    EXPECT_FLOAT_EQ(p.samples[511], source[511] * 0.5f);

    args.set(2, kBlockSamples - 1);
    ASSERT_TRUE(f.call("cellAudioAddData", args, out));
    EXPECT_EQ(out, kErrorParam);
}

TEST(CellAudioDevice, Add2chDataUsesThePortChannelCountAndFprVolume) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const u32 port = f.open(2, 2);
    u32 out = 0;
    f.start(port, out);
    ASSERT_EQ(out, kCellOk);

    for (u32 i = 0; i < kBlockSamples * 2; i++) {
        put_be_f32(f.mem, kSourceEa + i * 4, 1.0f);
    }

    CallArgs args;
    args.set(0, port);
    args.set(1, kSourceEa);
    args.set_float(0, -2.0f);
    ASSERT_TRUE(f.call("cellAudioAdd2chData", args, out));
    EXPECT_EQ(out, kCellOk);
    EXPECT_FLOAT_EQ(f.audio.port(port).samples[0], -2.0f);
}

TEST(CellAudioDevice, Add6chDataReadsSixChannelsWithTheFprVolume) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const u32 port = f.open(8, 2);
    u32 out = 0;
    f.start(port, out);
    ASSERT_EQ(out, kCellOk);

    for (u32 i = 0; i < kBlockSamples * 6; i++) {
        put_be_f32(f.mem, kSourceEa + i * 4, 0.25f);
    }

    CallArgs args;
    args.set(0, port);
    args.set(1, kSourceEa);
    args.set_float(0, 4.0f);
    ASSERT_TRUE(f.call("cellAudioAdd6chData", args, out));
    EXPECT_EQ(out, kCellOk);
    EXPECT_FLOAT_EQ(f.audio.port(port).samples[0], 1.0f);
}

// ---------------------------------------------------------------------------
// Block tags and timestamps
// ---------------------------------------------------------------------------

TEST(CellAudioDevice, MixPublishesTheNextReadIndexToGuestMemory) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const u32 port = f.open(2, 2);
    u32 out = 0;
    f.start(port, out);
    ASSERT_EQ(out, kCellOk);

    const u32 index_ea = kGuestBase + kAudioBufferSize;
    EXPECT_EQ(get_be32(f.mem, index_ea), 0u);

    std::vector<f32> mixed;
    ASSERT_EQ(f.audio.mix_stereo_and_advance(mixed, 10'000), AudioError::ok);
    EXPECT_EQ(get_be32(f.mem, index_ea), 1u);

    ASSERT_EQ(f.audio.mix_stereo_and_advance(mixed, 15'333), AudioError::ok);
    EXPECT_EQ(get_be32(f.mem, index_ea), 0u);
}

TEST(CellAudioDevice, BlockTagAndTimestampFollowTheMixedPeriodClock) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const u32 port = f.open(2, 2);
    u32 out = 0;
    f.start(port, out);
    ASSERT_EQ(out, kCellOk);

    std::vector<f32> mixed;
    ASSERT_EQ(f.audio.mix_stereo_and_advance(mixed, 10'000), AudioError::ok);
    ASSERT_EQ(f.audio.mix_count(), 1u);

    // After the first period the cursor is 1, and block 1 is the block the guest
    // has just been handed back: tag = global(0) + block(1) - cursor(1) = 0.
    CallArgs args;
    args.set(0, port);
    args.set(1, 1);
    args.set(2, kStampEa);
    ASSERT_TRUE(f.call("cellAudioGetPortBlockTag", args, out));
    EXPECT_EQ(out, kCellOk);
    EXPECT_EQ(get_be64(f.mem, kStampEa), 0u);

    args.set(1, 0);
    ASSERT_TRUE(f.call("cellAudioGetPortTimestamp", args, out));
    EXPECT_EQ(out, kCellOk);
    EXPECT_EQ(get_be64(f.mem, kStampEa), 10'000u);

    args.set(1, 2);
    ASSERT_TRUE(f.call("cellAudioGetPortBlockTag", args, out));
    EXPECT_EQ(out, kErrorParam);

    args.set(1, 5);
    ASSERT_TRUE(f.call("cellAudioGetPortTimestamp", args, out));
    EXPECT_EQ(out, kErrorTagNotFound);
}

TEST(CellAudioDevice, TimestampAndTagOnAClosedPortReportNotOpen) {
    Fixture f;
    ASSERT_TRUE(f.init());

    CallArgs args;
    args.set(0, 0);
    args.set(1, 0);
    args.set(2, kStampEa);
    u32 out = 0;

    ASSERT_TRUE(f.call("cellAudioGetPortBlockTag", args, out));
    EXPECT_EQ(out, 0x80310707u); // CELL_AUDIO_ERROR_PORT_NOT_OPEN
    ASSERT_TRUE(f.call("cellAudioGetPortTimestamp", args, out));
    EXPECT_EQ(out, 0x80310707u);
}

// ---------------------------------------------------------------------------
// Notify event queues
// ---------------------------------------------------------------------------

TEST(CellAudioDevice, NotifyCreateSetAndRemoveRouteMixEvents) {
    Fixture f;
    ASSERT_TRUE(f.init());

    CallArgs args;
    args.set(0, kNotifyIdEa);
    args.set(1, kNotifyKeyEa);
    u32 out = 0xffffffffu;
    ASSERT_TRUE(f.call("cellAudioCreateNotifyEventQueue", args, out));
    EXPECT_EQ(out, kCellOk);

    const u32 queue_id = get_be32(f.mem, kNotifyIdEa);
    EXPECT_EQ(queue_id, 1u);
    EXPECT_EQ(get_be64(f.mem, kNotifyKeyEa), kNotifyKey);
    ASSERT_EQ(f.kernel.event_queue_count(), 1u);
    const kernel::KernelEventQueue& queue = f.kernel.event_queue_at(0);
    EXPECT_TRUE(queue.alive);
    EXPECT_EQ(queue.id, queue_id);
    EXPECT_EQ(queue.size, 2u); // initialised old-SDK title
    EXPECT_EQ(queue.ipc_key, kNotifyKey);

    args = CallArgs{};
    args.set(0, kNotifyKey);
    ASSERT_TRUE(f.call("cellAudioSetNotifyEventQueue", args, out));
    EXPECT_EQ(out, kCellOk);

    std::vector<f32> mixed;
    ASSERT_EQ(f.audio.mix_stereo_and_advance(mixed, 10'000), AudioError::ok);
    ASSERT_EQ(queue.events.size(), 1u);
    const kernel::KernelEvent& event = queue.events.front();
    EXPECT_NE(event.source, 0u);
    EXPECT_EQ(event.source >> 63, 1u);
    EXPECT_EQ(event.data1, kEventMix);
    EXPECT_EQ(event.data2, 0u);
    EXPECT_EQ(event.data3, 0u);

    ASSERT_EQ(f.audio.mix_stereo_and_advance(mixed, 15'333), AudioError::ok);
    EXPECT_EQ(queue.events.size(), 2u);

    ASSERT_TRUE(f.call("cellAudioRemoveNotifyEventQueue", args, out));
    EXPECT_EQ(out, kCellOk);
    ASSERT_EQ(f.audio.mix_stereo_and_advance(mixed, 20'666), AudioError::ok);
    EXPECT_EQ(queue.events.size(), 2u);
}

TEST(CellAudioDevice, NotifyFlagsFilterPeriodsAndCarryTheSource) {
    Fixture f;
    ASSERT_TRUE(f.init());

    CallArgs args;
    args.set(0, kNotifyIdEa);
    args.set(1, kNotifyKeyEa);
    u32 out = 0;
    ASSERT_TRUE(f.call("cellAudioCreateNotifyEventQueue", args, out));
    ASSERT_EQ(out, kCellOk);

    constexpr u32 kFlags = kEventFlagBeforeMix | kEventFlagDecimate2;
    args = CallArgs{};
    args.set(0, kNotifyKey);
    args.set(1, kFlags);
    ASSERT_TRUE(f.call("cellAudioSetNotifyEventQueueEx", args, out));
    EXPECT_EQ(out, kCellOk);

    const kernel::KernelEventQueue& queue = f.kernel.event_queue_at(0);
    std::vector<f32> mixed;
    ASSERT_EQ(f.audio.mix_stereo_and_advance(mixed, 10'000), AudioError::ok);
    EXPECT_TRUE(queue.events.empty()); // first period fails the DECIMATE_2 filter

    ASSERT_EQ(f.audio.mix_stereo_and_advance(mixed, 15'333), AudioError::ok);
    ASSERT_EQ(queue.events.size(), 1u);
    EXPECT_EQ(queue.events.front().data3, queue.events.front().source);

    args = CallArgs{};
    args.set(0, kNotifyKey);
    ASSERT_TRUE(f.call("cellAudioSetNotifyEventQueue", args, out));
    EXPECT_EQ(out, kErrorTransEvent); // duplicate key

    args.set(1, 0u);
    ASSERT_TRUE(f.call("cellAudioRemoveNotifyEventQueueEx", args, out));
    EXPECT_EQ(out, kErrorTransEvent); // flags must match

    args.set(1, kFlags);
    ASSERT_TRUE(f.call("cellAudioRemoveNotifyEventQueueEx", args, out));
    EXPECT_EQ(out, kCellOk);

    ASSERT_EQ(f.audio.mix_stereo_and_advance(mixed, 20'666), AudioError::ok);
    EXPECT_EQ(queue.events.size(), 1u);
}

TEST(CellAudioDevice, NotifyCallsValidateLifecycleAndKeys) {
    Fixture f;
    u32 out = 0;
    CallArgs args;
    args.set(0, kNotifyKey);

    ASSERT_TRUE(f.call("cellAudioSetNotifyEventQueue", args, out));
    EXPECT_EQ(out, kErrorNotInit);
    ASSERT_TRUE(f.call("cellAudioRemoveNotifyEventQueue", args, out));
    EXPECT_EQ(out, kErrorNotInit);

    ASSERT_TRUE(f.init());
    ASSERT_TRUE(f.call("cellAudioSetNotifyEventQueue", args, out));
    EXPECT_EQ(out, kErrorTransEvent); // no queue owns the key
    ASSERT_TRUE(f.call("cellAudioRemoveNotifyEventQueue", args, out));
    EXPECT_EQ(out, kErrorTransEvent);

    args = CallArgs{};
    args.set(0, kNotifyIdEa);
    args.set(1, kNotifyKeyEa);
    args.set(2, 2u); // only CREATE_EVENTFLAG_SPU is defined
    ASSERT_TRUE(f.call("cellAudioCreateNotifyEventQueueEx", args, out));
    EXPECT_EQ(out, kErrorParam);
    EXPECT_EQ(f.kernel.event_queue_count(), 0u);
}

// ---------------------------------------------------------------------------
// Optional headset/accessory calls
// ---------------------------------------------------------------------------

TEST(CellAudioDevice, PersonalDeviceCallsValidateTheirArguments) {
    Fixture f;
    u32 out = 0;

    CallArgs args;
    ASSERT_TRUE(f.call("cellAudioSetPersonalDevice", args, out));
    EXPECT_EQ(out, kErrorNotInit);

    ASSERT_TRUE(f.init());
    args.set(0, 0);
    args.set(1, 0);
    ASSERT_TRUE(f.call("cellAudioSetPersonalDevice", args, out));
    EXPECT_EQ(out, kCellOk);

    args.set(0, 4);
    ASSERT_TRUE(f.call("cellAudioSetPersonalDevice", args, out));
    EXPECT_EQ(out, kErrorParam);

    args.set(0, 0);
    ASSERT_TRUE(f.call("cellAudioUnsetPersonalDevice", args, out));
    EXPECT_EQ(out, kCellOk);

    args.set(0, -1);
    ASSERT_TRUE(f.call("cellAudioUnsetPersonalDevice", args, out));
    EXPECT_EQ(out, kErrorParam);
}

} // namespace
} // namespace cellforge::audio
