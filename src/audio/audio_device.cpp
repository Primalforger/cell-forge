#include "audio_device.h"

#include "audio.h"
#include "guest_memory.h"

#include "../kernel/kernel.h"

#include <array>
#include <bit>
#include <cstring>
#include <memory>
#include <utility>

namespace cellforge::audio {
namespace {

using device::CallArgs;
using device::CallContext;
using device::kCellEfault;
using device::kCellOk;

// Guest struct layouts from RPCS3 `Emu/Cell/Modules/cellAudio.h`. The fields are
// big-endian XDR and the be_t<u64> fields are 8-byte aligned.
//
//   CellAudioPortParam  { be_t<u64> nChannel, nBlock, attr; be_t<float> level; }
//   CellAudioPortConfig { bptr<u64> readIndexAddr; be_t<u32> status;
//                         be_t<u64> nChannel, nBlock;
//                         be_t<u32> portSize, portAddr; }
constexpr u32 kParamChannel = 0;
constexpr u32 kParamBlock = 8;
constexpr u32 kParamAttr = 16;
constexpr u32 kParamLevel = 24;
constexpr u32 kParamSize = 32;

constexpr u32 kConfigReadIndex = 0;
constexpr u32 kConfigStatus = 8;
constexpr u32 kConfigChannel = 16;
constexpr u32 kConfigBlock = 24;
constexpr u32 kConfigPortSize = 32;
constexpr u32 kConfigPortAddr = 36;
constexpr u32 kConfigSize = 40;

constexpr s32 kPersonalDevicePrimary = 0x8000;

// cellAudioCreateNotifyEventQueue bruteforces these keys, one per queue, and
// returns the key the guest must pass to cellAudioSetNotifyEventQueue.
constexpr u64 kNotifyKeyBase = 0x80004d494f323221ull;
constexpr u32 kMaxNotifyQueues = 64;
constexpr u32 kNotifyFlagMask = 0xf8000000u; // BEFOREMIX | DECIMATE_* | NOMIX

bool read_be_f32(const memory::MemorySpace& mem, u32 ea, f32& out) {
    u32 bits = 0;
    if (!device::guest_read_be32(mem, ea, bits)) {
        return false;
    }
    out = std::bit_cast<f32>(bits);
    return true;
}

u32 ok_or_error(AudioError e) {
    return error_code(e);
}

// Floating arguments start at f1 and are independent of the integer argument
// slots. A single-precision parameter arrives as the low value of the double
// the guest placed in the FPR.
f32 volume_arg(const CallArgs& args) {
    return args.f32_at(0);
}

u32 create_notify_event_queue(const CallContext& ctx, const CallArgs& args, const CellAudio& audio,
                              u32 queue_type) {
    const u32 id_ea = static_cast<u32>(args.address_at(0));
    const u32 key_ea = static_cast<u32>(args.address_at(1));
    if (ctx.memory == nullptr) {
        return kCellEfault;
    }
    if (id_ea == 0 || key_ea == 0 || !ctx.memory->valid(id_ea, 4) ||
        !ctx.memory->valid(key_ea, 8)) {
        return kCellEfault;
    }
    if (ctx.kernel == nullptr) {
        return ok_or_error(AudioError::event_queue);
    }

    // The reference uses a depth of 2 only on an initialised old-SDK title;
    // otherwise the public queue default is 8.
    const u32 depth =
        (audio.initialized() && ctx.kernel->process_sdk_version() <= 0x35FFFFu) ? 2u : 8u;
    for (u32 i = 0; i < kMaxNotifyQueues; i++) {
        const u64 key = kNotifyKeyBase + i;
        u32 queue_id = 0;
        const s32 result = ctx.kernel->create_event_queue(key, queue_type, depth, queue_id);
        if (result == kernel::kCellEexist) {
            continue;
        }
        if (result != kCellOk) {
            return static_cast<u32>(result);
        }
        if (!device::guest_write_be32(*ctx.memory, id_ea, queue_id) ||
            !device::guest_write_be64(*ctx.memory, key_ea, key)) {
            return kCellEfault;
        }
        return kCellOk;
    }
    return ok_or_error(AudioError::event_queue);
}

u32 set_notify_event_queue(const CallContext& ctx, CellAudio& audio, const CallArgs& args,
                           u32 flags) {
    if (!audio.initialized()) {
        return ok_or_error(AudioError::not_init);
    }

    const u64 key = args.raw(0);
    const s32 queue_id =
        ctx.kernel != nullptr ? ctx.kernel->find_event_queue_by_key(key) : 0;
    if (queue_id == 0) {
        return ok_or_error(AudioError::trans_event);
    }
    return ok_or_error(
        audio.set_notify_event_queue(key, flags, static_cast<u32>(queue_id)));
}

u32 read_port_param(const CallContext& ctx, u32 ea, AudioPortParam& param) {
    if (ctx.memory == nullptr) {
        return kCellEfault;
    }
    memory::MemorySpace& mem = *ctx.memory;
    if (!device::guest_read_be64(mem, ea + kParamChannel, param.n_channel) ||
        !device::guest_read_be64(mem, ea + kParamBlock, param.n_block) ||
        !device::guest_read_be64(mem, ea + kParamAttr, param.attr) ||
        !read_be_f32(mem, ea + kParamLevel, param.level)) {
        return kCellEfault;
    }
    return kCellOk;
}

u32 write_port_config(const CallContext& ctx, u32 ea, u32 port_num, const CellAudio& audio) {
    AudioPortConfig config;
    const AudioError result = audio.get_port_config(port_num, config);
    if (result != AudioError::ok) {
        return ok_or_error(result);
    }
    if (ctx.memory == nullptr) {
        return kCellEfault;
    }

    memory::MemorySpace& mem = *ctx.memory;
    if (!device::guest_write_be64(mem, ea + kConfigReadIndex, config.read_index_addr) ||
        !device::guest_write_be32(mem, ea + kConfigStatus, config.status) ||
        !device::guest_write_be64(mem, ea + kConfigChannel, config.n_channel) ||
        !device::guest_write_be64(mem, ea + kConfigBlock, config.n_block) ||
        !device::guest_write_be32(mem, ea + kConfigPortSize, config.port_size) ||
        !device::guest_write_be32(mem, ea + kConfigPortAddr, config.port_addr)) {
        return kCellEfault;
    }
    return kCellOk;
}

enum class AddDataKind { all, two_channel, six_channel };

u32 add_data(const CallContext& ctx, CellAudio& audio, const CallArgs& args, AddDataKind kind) {
    if (!audio.initialized()) {
        return ok_or_error(AudioError::not_init);
    }

    const u32 port_num = args.u32_at(0);
    const u32 src = static_cast<u32>(args.address_at(1));
    const bool all = kind == AddDataKind::all;
    const u32 samples = all ? args.u32_at(2) : kBlockSamples;

    if (port_num >= kPortCount || src == 0 || (src & 3u) != 0 ||
        (kind != AddDataKind::six_channel && samples != kBlockSamples)) {
        return ok_or_error(AudioError::param);
    }

    const AudioPort& port = audio.port(port_num);
    // The reference's AddData does not reject a closed port: it still points at
    // the module's global buffer and returns OK. There is no ring to write here,
    // so accept the call without storing anything rather than inventing a
    // PORT_NOT_OPEN error the guest does not expect.
    if (port.state == PortState::closed) {
        return kCellOk;
    }

    u32 sample_count = 0;
    if (kind == AddDataKind::all) {
        sample_count = samples * port.num_channels;
    } else if (kind == AddDataKind::two_channel) {
        if (port.num_channels == kPort2Ch || port.num_channels == kPort8Ch) {
            sample_count = samples * kPort2Ch;
        }
    } else if (port.num_channels == kPort8Ch) {
        sample_count = kBlockSamples * 6;
    }

    if (sample_count == 0) {
        // Zero-channel ports and channel/kind mismatches are accepted by the
        // reference; it logs the latter but still returns CELL_OK.
        return kCellOk;
    }
    if (ctx.memory == nullptr) {
        return kCellEfault;
    }
    if (!ctx.memory->valid(src, sample_count * static_cast<u32>(sizeof(f32)))) {
        return kCellEfault;
    }

    std::array<f32, kBlockSamples * kMaxChannels> samples_buf{};
    for (u32 i = 0; i < sample_count; i++) {
        if (!read_be_f32(*ctx.memory, src + i * 4, samples_buf[i])) {
            return kCellEfault;
        }
    }

    AudioError result = AudioError::ok;
    if (kind == AddDataKind::all) {
        result = audio.add_data(port_num, samples_buf.data(), samples, volume_arg(args));
    } else if (kind == AddDataKind::two_channel) {
        result = audio.add_2ch_data(port_num, samples_buf.data(), samples, volume_arg(args));
    } else {
        result = audio.add_6ch_data(port_num, samples_buf.data(), volume_arg(args));
    }
    return ok_or_error(result);
}

void add_cell_audio_exports(device::Module& module, CellAudio& audio) {
    module.add("cellAudioInit", [&audio](const CallContext& ctx, const CallArgs&) -> u32 {
        if (audio.initialized()) {
            return ok_or_error(AudioError::already_init);
        }

        u64 base = audio.buffer_base();
        const u64 total = static_cast<u64>(kAudioBufferSize) + kAudioIndexSize;
        if (base == 0) {
            if (ctx.kernel == nullptr || ctx.memory == nullptr) {
                return ok_or_error(AudioError::shared_memory);
            }
            const u32 allocated = ctx.kernel->alloc_user_memory(total, 16);
            if (allocated == 0) {
                return ok_or_error(AudioError::shared_memory);
            }
            base = allocated;
            if (audio.bind_guest_memory(base, base + kAudioBufferSize) != AudioError::ok) {
                ctx.kernel->free_user_memory(allocated);
                return ok_or_error(AudioError::shared_memory);
            }
        }

        if (ctx.memory == nullptr || !ctx.memory->valid(static_cast<u32>(base),
                                                        static_cast<u32>(total))) {
            return ok_or_error(AudioError::shared_memory);
        }
        std::memset(ctx.memory->ptr(static_cast<u32>(base)), 0, total);

        // The guest polls readIndexAddr to learn which ring slot to fill. The
        // model has no memory access of its own, so install a writer pointing at
        // this boot's MemorySpace. It stays valid for the duration of the guest
        // run; a later cellAudioInit replaces it and quit drops it.
        audio.clear_guest_index_writer();
        memory::MemorySpace* mem = ctx.memory;
        const u64 index_base = audio.index_base();
        audio.set_guest_index_writer([mem, index_base](u32 port_num, u32 index) {
            if (port_num < kPortCount) {
                device::guest_write_be32(*mem,
                                         static_cast<u32>(index_base + port_num * kIndexStride),
                                         index);
            }
        });

        const AudioError result = audio.init();
        if (result != AudioError::ok) {
            return ok_or_error(result);
        }

        // A notification mixes a period's worth of audio and then posts
        // CELL_AUDIO_EVENT_MIX to every subscribed queue. Keep the kernel
        // borrowed from this call; it outlives every queue the module creates.
        if (ctx.kernel != nullptr) {
            kernel::PpuKernel* kernel = ctx.kernel;
            audio.set_notify_sink([kernel](u32 queue_id, u64 source, u64 data1, u64 data2,
                                           u64 data3) {
                kernel->post_event(queue_id, kernel::KernelEvent{source, data1, data2, data3});
            });
        } else {
            audio.clear_notify_sink();
        }
        return kCellOk;
    });

    module.add("cellAudioQuit",
               [&audio](const CallContext&, const CallArgs&) { return ok_or_error(audio.quit()); });

    module.add("cellAudioPortOpen", [&audio](const CallContext& ctx, const CallArgs& args) -> u32 {
        if (!audio.initialized()) {
            return ok_or_error(AudioError::not_init);
        }
        const u32 param_ea = static_cast<u32>(args.address_at(0));
        const u32 num_ea = static_cast<u32>(args.address_at(1));
        if (param_ea == 0 || num_ea == 0) {
            return ok_or_error(AudioError::param);
        }

        AudioPortParam param;
        const u32 read = read_port_param(ctx, param_ea, param);
        if (read != kCellOk) {
            return read;
        }

        u32 port_num = 0;
        const AudioError result = audio.port_open(param, port_num);
        if (result != AudioError::ok) {
            return ok_or_error(result);
        }
        if (ctx.memory == nullptr || !device::guest_write_be32(*ctx.memory, num_ea, port_num)) {
            return kCellEfault;
        }
        return kCellOk;
    });

    module.add("cellAudioGetPortConfig",
               [&audio](const CallContext& ctx, const CallArgs& args) -> u32 {
        if (!audio.initialized()) {
            return ok_or_error(AudioError::not_init);
        }
        const u32 port_num = args.u32_at(0);
        const u32 config_ea = static_cast<u32>(args.address_at(1));
        if (config_ea == 0 || port_num >= kPortCount) {
            return ok_or_error(AudioError::param);
        }
        if (ctx.memory == nullptr || !ctx.memory->valid(config_ea, kConfigSize)) {
            return kCellEfault;
        }
        return write_port_config(ctx, config_ea, port_num, audio);
    });

    module.add("cellAudioPortStart", [&audio](const CallContext&, const CallArgs& args) {
        return ok_or_error(audio.port_start(args.u32_at(0)));
    });
    module.add("cellAudioPortStop", [&audio](const CallContext&, const CallArgs& args) {
        return ok_or_error(audio.port_stop(args.u32_at(0)));
    });
    module.add("cellAudioPortClose", [&audio](const CallContext&, const CallArgs& args) {
        return ok_or_error(audio.port_close(args.u32_at(0)));
    });

    module.add("cellAudioSetPortLevel",
               [&audio](const CallContext&, const CallArgs& args) -> u32 {
        return ok_or_error(audio.set_port_level(args.u32_at(0), args.f32_at(0)));
    });

    module.add("cellAudioGetPortTimestamp",
               [&audio](const CallContext& ctx, const CallArgs& args) -> u32 {
        if (!audio.initialized()) {
            return ok_or_error(AudioError::not_init);
        }
        const u32 port_num = args.u32_at(0);
        const u32 stamp_ea = static_cast<u32>(args.address_at(2));
        if (stamp_ea == 0) {
            return kCellEfault;
        }
        u64 stamp = 0;
        const AudioError result = audio.port_timestamp(port_num, args.raw(1), stamp);
        if (result != AudioError::ok) {
            return ok_or_error(result);
        }
        if (ctx.memory == nullptr || !device::guest_write_be64(*ctx.memory, stamp_ea, stamp)) {
            return kCellEfault;
        }
        return kCellOk;
    });

    module.add("cellAudioGetPortBlockTag",
               [&audio](const CallContext& ctx, const CallArgs& args) -> u32 {
        if (!audio.initialized()) {
            return ok_or_error(AudioError::not_init);
        }
        const u32 port_num = args.u32_at(0);
        const u32 tag_ea = static_cast<u32>(args.address_at(2));
        if (tag_ea == 0) {
            return kCellEfault;
        }
        u64 tag = 0;
        const AudioError result = audio.port_block_tag(port_num, args.raw(1), tag);
        if (result != AudioError::ok) {
            return ok_or_error(result);
        }
        if (ctx.memory == nullptr || !device::guest_write_be64(*ctx.memory, tag_ea, tag)) {
            return kCellEfault;
        }
        return kCellOk;
    });

    module.add("cellAudioAddData", [&audio](const CallContext& ctx, const CallArgs& args) {
        return add_data(ctx, audio, args, AddDataKind::all);
    });
    module.add("cellAudioAdd2chData", [&audio](const CallContext& ctx, const CallArgs& args) {
        return add_data(ctx, audio, args, AddDataKind::two_channel);
    });
    module.add("cellAudioAdd6chData", [&audio](const CallContext& ctx, const CallArgs& args) {
        return add_data(ctx, audio, args, AddDataKind::six_channel);
    });

    module.add("cellAudioCreateNotifyEventQueue",
               [&audio](const CallContext& ctx, const CallArgs& args) -> u32 {
        return create_notify_event_queue(ctx, args, audio, kernel::kEventQueuePpu);
    });
    module.add("cellAudioCreateNotifyEventQueueEx",
               [&audio](const CallContext& ctx, const CallArgs& args) -> u32 {
        const u32 flags = args.u32_at(2);
        if ((flags & ~kCreateEventFlagSpu) != 0) {
            return ok_or_error(AudioError::param);
        }
        const u32 type =
            (flags & kCreateEventFlagSpu) != 0 ? kernel::kEventQueueSpu : kernel::kEventQueuePpu;
        return create_notify_event_queue(ctx, args, audio, type);
    });
    module.add("cellAudioSetNotifyEventQueue",
               [&audio](const CallContext& ctx, const CallArgs& args) -> u32 {
        return set_notify_event_queue(ctx, audio, args, 0);
    });
    module.add("cellAudioSetNotifyEventQueueEx",
               [&audio](const CallContext& ctx, const CallArgs& args) -> u32 {
        const u32 flags = args.u32_at(1);
        if ((flags & ~kNotifyFlagMask) != 0) {
            return ok_or_error(AudioError::param);
        }
        return set_notify_event_queue(ctx, audio, args, flags);
    });
    module.add("cellAudioRemoveNotifyEventQueue",
               [&audio](const CallContext&, const CallArgs& args) -> u32 {
        if (!audio.initialized()) {
            return ok_or_error(AudioError::not_init);
        }
        return ok_or_error(audio.remove_notify_event_queue(args.raw(0), 0));
    });
    module.add("cellAudioRemoveNotifyEventQueueEx",
               [&audio](const CallContext&, const CallArgs& args) -> u32 {
        if (!audio.initialized()) {
            return ok_or_error(AudioError::not_init);
        }
        const u32 flags = args.u32_at(1);
        if ((flags & ~kNotifyFlagMask) != 0) {
            return ok_or_error(AudioError::param);
        }
        return ok_or_error(audio.remove_notify_event_queue(args.raw(0), flags));
    });

    module.add("cellAudioMiscSetAccessoryVolume",
               [&audio](const CallContext&, const CallArgs&) -> u32 {
        return audio.initialized() ? kCellOk : ok_or_error(AudioError::not_init);
    });
    module.add("cellAudioSendAck", [&audio](const CallContext&, const CallArgs& args) -> u32 {
        if (!audio.initialized()) {
            return ok_or_error(AudioError::not_init);
        }
        audio.send_ack(args.raw(0));
        return kCellOk;
    });

    module.add("cellAudioSetPersonalDevice",
               [&audio](const CallContext&, const CallArgs& args) -> u32 {
        if (!audio.initialized()) {
            return ok_or_error(AudioError::not_init);
        }
        const s32 stream = args.s32_at(0);
        const s32 target = args.s32_at(1);
        if (stream < 0 || stream >= 4 ||
            (target != kPersonalDevicePrimary && (target < 0 || target >= 5))) {
            return ok_or_error(AudioError::param);
        }
        return kCellOk;
    });
    module.add("cellAudioUnsetPersonalDevice",
               [&audio](const CallContext&, const CallArgs& args) -> u32 {
        if (!audio.initialized()) {
            return ok_or_error(AudioError::not_init);
        }
        const s32 stream = args.s32_at(0);
        if (stream < 0 || stream >= 4) {
            return ok_or_error(AudioError::param);
        }
        return kCellOk;
    });
}

} // namespace

void register_cell_audio_exports(device::DeviceRegistry& registry, CellAudio& audio) {
    auto module = std::make_unique<device::Module>("cellAudio");
    add_cell_audio_exports(*module, audio);
    registry.register_module(std::move(module));
}

} // namespace cellforge::audio
