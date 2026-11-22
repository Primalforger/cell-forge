#include "benchmark_profile.h"
#include "devices.h"
#include "emulator.h"
#include "normal_boot_policy.h"
#include "runtime_mode.h"

#include "../audio/guest_audio.h"
#include "sdl_audio.h"
#include "sdl_frame_presenter.h"
#include "system_loop.h"

#include "../input/bridge.h"
#include "../input/sdl_controller.h"

#include <fmt/format.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <sstream>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

bool parse_trace_u32(const std::string& text, std::uint32_t& value)
{
    if (text.empty()) {
        return false;
    }
    try {
        std::size_t used = 0;
        const auto parsed = std::stoull(text, &used, 0);
        if (used != text.size() || parsed > 0xffffffffull) {
            return false;
        }
        value = static_cast<std::uint32_t>(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

bool parse_trace_filter(const std::string& text, cellforge::debug::TraceFilter& filter,
                        std::string& error)
{
    const auto equals = text.find('=');
    if (equals == std::string::npos || equals == 0 || equals + 1 == text.size()) {
        error = "--trace-filter requires <field>=<value> (a, b, c, d, or detail)";
        return false;
    }
    const std::string field = text.substr(0, equals);
    const std::string value = text.substr(equals + 1);
    if (field == "a") {
        filter.field = cellforge::debug::TraceField::A;
    } else if (field == "b") {
        filter.field = cellforge::debug::TraceField::B;
    } else if (field == "c") {
        filter.field = cellforge::debug::TraceField::C;
    } else if (field == "d") {
        filter.field = cellforge::debug::TraceField::D;
    } else if (field == "detail") {
        filter.field = cellforge::debug::TraceField::Detail;
        filter.text = value;
        return true;
    } else {
        error = "--trace-filter field must be a, b, c, d, or detail";
        return false;
    }

    std::uint32_t first = 0;
    std::uint32_t second = 0;
    const auto colon = value.find(':');
    if (colon == std::string::npos) {
        if (!parse_trace_u32(value, first)) {
            error = "--trace-filter numeric value must be <u32> or <u32>:<u32>";
            return false;
        }
        second = first;
    } else {
        if (!parse_trace_u32(value.substr(0, colon), first) ||
            !parse_trace_u32(value.substr(colon + 1), second) || first > second) {
            error = "--trace-filter numeric value must be <u32> or <u32>:<u32>";
            return false;
        }
    }
    filter.has_min = true;
    filter.has_max = true;
    filter.min = first;
    filter.max = second;
    return true;
}

cellforge::debug::ReplayInput make_replay_input(
    std::uint32_t source, std::uint64_t tick, bool available,
    const cellforge::input::sdl::DeviceSource& device_source,
    const cellforge::input::sdl::Device& device)
{
    cellforge::debug::ReplayInput input;
    input.source = source;
    input.tick = tick;
    input.available = available;
    input.name = device_source.name();
    input.vendor_id = device_source.vendor_id();
    input.product_id = device_source.product_id();
    input.has_accel = device_source.has_accel();
    input.has_gyro = device_source.has_gyro();
    input.has_rumble = device_source.has_rumble();
    if (!available)
    {
        return input;
    }
    for (std::size_t i = 0;
         i < cellforge::input::sdl::kSdlButtonCount && i < sizeof(input.buttons) * 8; ++i)
    {
        input.buttons |= device.buttons[i] ? (1u << i) : 0u;
    }
    for (std::size_t i = 0; i < input.axes.size(); ++i)
    {
        input.axes[i] = device.axes[i];
    }
    for (std::size_t i = 0; i < input.accel_bits.size(); ++i)
    {
        input.accel_bits[i] = std::bit_cast<std::uint32_t>(device.accel[i]);
        input.gyro_bits[i] = std::bit_cast<std::uint32_t>(device.gyro[i]);
    }
    return input;
}

class RecordingDeviceSource final : public cellforge::input::sdl::DeviceSource
{
public:
    RecordingDeviceSource(std::unique_ptr<cellforge::input::sdl::DeviceSource> real,
                          std::vector<cellforge::debug::ReplayInput>* inputs,
                          std::uint32_t source)
        : real_(std::move(real)), inputs_(inputs), source_(source)
    {
    }

    bool available() const override { return real_ && real_->available(); }
    std::string name() const override { return real_ ? real_->name() : std::string{}; }
    std::uint16_t vendor_id() const override { return real_ ? real_->vendor_id() : 0; }
    std::uint16_t product_id() const override { return real_ ? real_->product_id() : 0; }
    bool has_accel() const override { return real_ && real_->has_accel(); }
    bool has_gyro() const override { return real_ && real_->has_gyro(); }
    bool has_rumble() const override { return real_ && real_->has_rumble(); }

    bool read(cellforge::input::sdl::Device& out) override
    {
        if (!real_)
        {
            inputs_->push_back(make_replay_input(source_, tick_++, false, *this, out));
            return false;
        }
        const bool ok = real_->read(out);
        inputs_->push_back(make_replay_input(source_, tick_++, ok, *this, out));
        return ok;
    }

    bool rumble(std::uint8_t lowfreq, std::uint8_t highfreq) override
    {
        return real_ && real_->rumble(lowfreq, highfreq);
    }

private:
    std::unique_ptr<cellforge::input::sdl::DeviceSource> real_;
    std::vector<cellforge::debug::ReplayInput>* inputs_;
    std::uint32_t source_ = 0;
    std::uint64_t tick_ = 0;
};

class ReplayDeviceSource final : public cellforge::input::sdl::DeviceSource
{
public:
    explicit ReplayDeviceSource(std::vector<cellforge::debug::ReplayInput> samples)
        : samples_(std::move(samples))
    {
        if (!samples_.empty())
        {
            name_ = samples_.front().name;
            vendor_id_ = samples_.front().vendor_id;
            product_id_ = samples_.front().product_id;
            has_accel_ = samples_.front().has_accel;
            has_gyro_ = samples_.front().has_gyro;
            has_rumble_ = samples_.front().has_rumble;
        }
    }

    bool available() const override
    {
        return index_ < samples_.size() && samples_[index_].available;
    }
    std::string name() const override { return name_; }
    std::uint16_t vendor_id() const override { return vendor_id_; }
    std::uint16_t product_id() const override { return product_id_; }
    bool has_accel() const override { return has_accel_; }
    bool has_gyro() const override { return has_gyro_; }
    bool has_rumble() const override { return has_rumble_; }

    bool read(cellforge::input::sdl::Device& out) override
    {
        if (!available())
        {
            if (index_ < samples_.size())
            {
                ++index_;
            }
            return false;
        }
        const cellforge::debug::ReplayInput& sample = samples_[index_++];
        out = cellforge::input::sdl::Device{};
        for (std::size_t i = 0; i < out.buttons.size(); ++i)
        {
            out.buttons[i] = (sample.buttons & (1u << i)) != 0;
        }
        for (std::size_t i = 0; i < out.axes.size(); ++i)
        {
            out.axes[i] = sample.axes[i];
        }
        for (std::size_t i = 0; i < sample.accel_bits.size(); ++i)
        {
            out.accel[i] = std::bit_cast<float>(sample.accel_bits[i]);
            out.gyro[i] = std::bit_cast<float>(sample.gyro_bits[i]);
        }
        out.has_accel = sample.has_accel;
        out.has_gyro = sample.has_gyro;
        return true;
    }

    bool rumble(std::uint8_t, std::uint8_t) override { return false; }

private:
    std::vector<cellforge::debug::ReplayInput> samples_;
    std::size_t index_ = 0;
    std::string name_;
    std::uint16_t vendor_id_ = 0;
    std::uint16_t product_id_ = 0;
    bool has_accel_ = false;
    bool has_gyro_ = false;
    bool has_rumble_ = false;
};

struct Options
{
    bool version = false;
    bool help = false;
    std::string image;
    std::string capture_rsx;
    std::string dump_frame;
    std::string rsx_stats;
    std::string rsx_trace;
    std::string perf_stats;
    std::string benchmark;
    std::string benchmark_baseline;
    std::string benchmark_label;
    std::string benchmark_thresholds;
    std::string mode_text = "normal";
    std::string backend_text = "cpu";
    std::string runtime_report;
    cellforge::RuntimeModeConfig runtime_mode;
    std::string audio_probe;
    std::uint64_t run_frames = 0;
    std::uint64_t max_steps = 0;
    std::size_t ppu_dump_instructions = 0;
    std::size_t spu_dump_instructions = 0;
    std::uint32_t memory_dump_ea = 0;
    std::size_t memory_dump_bytes = 0;
    std::vector<std::uint32_t> ppu_breakpoints;
    std::vector<std::uint32_t> spu_breakpoints;
    std::uint32_t watch_ea = 0;
    std::uint32_t watch_bytes = 0;
    bool dump_threads = false;
    bool trace_ppu = false;
    bool trace_spu = false;
    bool trace_dma = false;
    bool trace_mailbox = false;
    bool trace_syscalls = false;
    bool trace_rsx = false;
    std::size_t trace_limit = cellforge::debug::kDefaultTraceEntries;
    std::vector<cellforge::debug::TraceFilter> trace_filters;
    std::string trace_out;
    std::string replay_record;
    std::string replay_playback;
    std::string replay_id = "manual";
    std::uint64_t replay_clock_sec = 0;
    std::uint64_t replay_clock_nsec = 0;
    std::string replay_mismatch;
    bool window = false;
    bool audio = false;
};

void print_banner() {
    fmt::print("CellForge {} - PS3 emulator (research build)\n", cellforge::version());
    fmt::print("Usage: cellforge [options] <image.iso|EBOOT.BIN|file.elf>\n");
    fmt::print("  --version                 print the version and exit\n");
    fmt::print("  --mode <name>             normal|debug|trace|validation|deterministic|benchmark|gpu-validation\n");
    fmt::print("  --debug                   alias for --mode debug\n");
    fmt::print("  --trace                   alias for --mode trace\n");
    fmt::print("  --validate                alias for --mode validation\n");
    fmt::print("  --validate-gpu            alias for --mode gpu-validation\n");
    fmt::print("  --backend <name>          execute configuration: cpu|cuda|adaptive (default cpu)\n");
    fmt::print("  --runtime-report <out.json> write the effective mode/build report\n");
    fmt::print("  --capture-rsx <out.json>  write the first RSX draw capture\n");
    fmt::print("  --dump-frame <out.ppm>    write the first CPU reference frame\n");
    fmt::print("  --rsx-stats <out.json>    write RSX draw and frame statistics\n");
    fmt::print("  --rsx-trace <out.json>    write the bounded RSX command trace\n");
    fmt::print("  --perf-stats <out.json>   write deterministic performance counters\n");
    fmt::print("  --benchmark <out.json>    write a profiled benchmark report\n");
    fmt::print("  --benchmark-baseline <f>  compare the benchmark to a TSV baseline row\n");
    fmt::print("  --benchmark-label <name>  override the benchmark baseline label\n");
    fmt::print("  --benchmark-thresholds <f> fail on deterministic counter deltas above TSV limits\n");
    fmt::print("  --audio-probe <out.json>  open the host audio device and write probe stats\n");
    fmt::print("  --max-steps <n>           cap the PPU step budget for a diagnostic run\n");
    fmt::print("  --dump-ppu <n>            dump PPU registers and n next instructions\n");
    fmt::print("  --dump-spu <n>            dump SPU registers and n next instructions\n");
    fmt::print("  --dump-mem <ea>:<bytes>   dump guest memory with address-space annotations\n");
    fmt::print("  --debug-break-ppu <ea>    stop before the PPU instruction at ea (repeatable)\n");
    fmt::print("  --debug-break-spu <ea>    stop before the SPU instruction at ea (repeatable)\n");
    fmt::print("  --debug-watch <ea>:<bytes> stop after a 1-4 byte main-RAM write at ea\n");
    fmt::print("  --debug-threads           dump PPU and SPU scheduler state after the run\n");
    fmt::print("  --trace-ppu               record PPU instructions\n");
    fmt::print("  --trace-spu               record SPU instructions\n");
    fmt::print("  --trace-dma               record SPU DMA commands and transfers\n");
    fmt::print("  --trace-mailbox           record SPU mailbox pushes and pops\n");
    fmt::print("  --trace-syscalls          record syscall dispatch\n");
    fmt::print("  --trace-rsx               include bounded RSX commands in --trace-out\n");
    fmt::print("  --trace-limit <n>         cap each trace stream (default 256)\n");
    fmt::print("  --trace-filter <f>=<v>    filter records; repeatable (a,b,c,d,detail)\n");
    fmt::print("      numeric <v> accepts <u32> or <u32>:<u32>; detail accepts a substring\n");
    fmt::print("  --trace-out <out.json>    write the combined debug trace\n");
    fmt::print("  --replay-record <out.rp>  write a deterministic replay package\n");
    fmt::print("  --replay-play <in.rp>     replay a recorded package and verify it\n");
    fmt::print("  --replay-id <name>        replay session id (default manual)\n");
    fmt::print("  --replay-clock <s>:<ns>   fixed guest clock for a replay session\n");
    fmt::print("  --replay-mismatch <out.rp> write a mismatch package on replay failure\n");
    fmt::print("  --run-frames <n>          run a paced host loop for n completed frames\n");
    fmt::print("  --window                  present completed frames in an SDL window\n");
    fmt::print("  --audio                   pump host audio from the system loop\n");
}

bool parse_options(int argc, char* argv[], Options& options, std::string& error) {
    std::string frames_text;
    std::string max_steps_text;
    std::string ppu_dump_text;
    std::string spu_dump_text;
    std::string dump_mem_text;
    std::string ppu_break_text;
    std::string spu_break_text;
    std::string watch_text;
    std::string trace_limit_text;
    std::string trace_filter_text;
    std::string replay_clock_text;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--version") {
            options.version = true;
            continue;
        }
        if (arg == "--help" || arg == "-h") {
            options.help = true;
            continue;
        }
        if (arg == "--window") {
            options.window = true;
            continue;
        }
        if (arg == "--audio") {
            options.audio = true;
            continue;
        }
        if (arg == "--debug") {
            options.mode_text = "debug";
            continue;
        }
        if (arg == "--trace") {
            options.mode_text = "trace";
            continue;
        }
        if (arg == "--validate" || arg == "--validation") {
            options.mode_text = "validation";
            continue;
        }
        if (arg == "--deterministic") {
            options.mode_text = "deterministic";
            continue;
        }
        if (arg == "--validate-gpu" || arg == "--gpu-validate") {
            options.mode_text = "gpu-validation";
            continue;
        }
        if (arg == "--debug-threads") {
            options.dump_threads = true;
            continue;
        }
        if (arg == "--trace-ppu") {
            options.trace_ppu = true;
            continue;
        }
        if (arg == "--trace-spu") {
            options.trace_spu = true;
            continue;
        }
        if (arg == "--trace-dma") {
            options.trace_dma = true;
            continue;
        }
        if (arg == "--trace-mailbox") {
            options.trace_mailbox = true;
            continue;
        }
        if (arg == "--trace-syscalls") {
            options.trace_syscalls = true;
            continue;
        }
        if (arg == "--trace-rsx") {
            options.trace_rsx = true;
            continue;
        }

        if (arg == "--mode") {
            if (i + 1 >= argc) {
                error = "--mode requires a value";
                return false;
            }
            options.mode_text = argv[++i];
            continue;
        }
        if (arg == "--backend") {
            if (i + 1 >= argc) {
                error = "--backend requires a value";
                return false;
            }
            options.backend_text = argv[++i];
            continue;
        }

        const auto take = [&](std::string_view name, std::string& value) -> int {
            if (arg != name) {
                return 0;
            }
            if (i + 1 >= argc) {
                error = fmt::format("{} requires a path", name);
                return -1;
            }
            value = argv[++i];
            return 1;
        };

        int matched = take("--capture-rsx", options.capture_rsx);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--dump-frame", options.dump_frame);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--rsx-stats", options.rsx_stats);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--rsx-trace", options.rsx_trace);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--perf-stats", options.perf_stats);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--benchmark", options.benchmark);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--benchmark-baseline", options.benchmark_baseline);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--benchmark-label", options.benchmark_label);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--benchmark-thresholds", options.benchmark_thresholds);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--audio-probe", options.audio_probe);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--runtime-report", options.runtime_report);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--max-steps", max_steps_text);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            try {
                std::size_t used = 0;
                options.max_steps = std::stoull(max_steps_text, &used);
                if (used != max_steps_text.size() || options.max_steps == 0) {
                    error = "--max-steps requires a positive step count";
                    return false;
                }
            } catch (...) {
                error = "--max-steps requires a positive step count";
                return false;
            }
            continue;
        }
        matched = take("--dump-ppu", ppu_dump_text);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            try {
                std::size_t used = 0;
                const auto count = std::stoull(ppu_dump_text, &used);
                if (used != ppu_dump_text.size() || count == 0) {
                    error = "--dump-ppu requires a positive instruction count";
                    return false;
                }
                options.ppu_dump_instructions = static_cast<std::size_t>(count);
            } catch (...) {
                error = "--dump-ppu requires a positive instruction count";
                return false;
            }
            continue;
        }
        matched = take("--dump-spu", spu_dump_text);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            try {
                std::size_t used = 0;
                const auto count = std::stoull(spu_dump_text, &used);
                if (used != spu_dump_text.size() || count == 0) {
                    error = "--dump-spu requires a positive instruction count";
                    return false;
                }
                options.spu_dump_instructions = static_cast<std::size_t>(count);
            } catch (...) {
                error = "--dump-spu requires a positive instruction count";
                return false;
            }
            continue;
        }
        matched = take("--dump-mem", dump_mem_text);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            const std::size_t colon = dump_mem_text.find(':');
            if (colon == std::string::npos || colon == 0 || colon + 1 == dump_mem_text.size()) {
                error = "--dump-mem requires <start-ea>:<byte-count>";
                return false;
            }
            const std::string start_text = dump_mem_text.substr(0, colon);
            const std::string bytes_text = dump_mem_text.substr(colon + 1);
            try {
                std::size_t used = 0;
                const auto start = std::stoull(start_text, &used, 0);
                if (used != start_text.size() || start > 0xffffffffull) {
                    error = "--dump-mem requires a 32-bit start address";
                    return false;
                }
                used = 0;
                const auto bytes = std::stoull(bytes_text, &used, 0);
                if (used != bytes_text.size() || bytes == 0 || bytes > 0xffffffffull) {
                    error = "--dump-mem requires a positive byte count";
                    return false;
                }
                options.memory_dump_ea = static_cast<std::uint32_t>(start);
                options.memory_dump_bytes = static_cast<std::size_t>(bytes);
            } catch (...) {
                error = "--dump-mem requires <start-ea>:<byte-count>";
                return false;
            }
            continue;
        }
        matched = take("--debug-break-ppu", ppu_break_text);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            try {
                std::size_t used = 0;
                const auto ea = std::stoull(ppu_break_text, &used, 0);
                if (used != ppu_break_text.size() || ea > 0xffffffffull) {
                    error = "--debug-break-ppu requires a 32-bit address";
                    return false;
                }
                options.ppu_breakpoints.push_back(static_cast<std::uint32_t>(ea));
            } catch (...) {
                error = "--debug-break-ppu requires a 32-bit address";
                return false;
            }
            continue;
        }
        matched = take("--debug-break-spu", spu_break_text);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            try {
                std::size_t used = 0;
                const auto ea = std::stoull(spu_break_text, &used, 0);
                if (used != spu_break_text.size() || ea > 0xffffffffull) {
                    error = "--debug-break-spu requires a 32-bit address";
                    return false;
                }
                options.spu_breakpoints.push_back(static_cast<std::uint32_t>(ea));
            } catch (...) {
                error = "--debug-break-spu requires a 32-bit address";
                return false;
            }
            continue;
        }
        matched = take("--debug-watch", watch_text);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            const std::size_t colon = watch_text.find(':');
            if (colon == std::string::npos || colon == 0 || colon + 1 == watch_text.size()) {
                error = "--debug-watch requires <ea>:<bytes>";
                return false;
            }
            const std::string ea_text = watch_text.substr(0, colon);
            const std::string bytes_text = watch_text.substr(colon + 1);
            try {
                std::size_t used = 0;
                const auto ea = std::stoull(ea_text, &used, 0);
                if (used != ea_text.size() || ea > 0xffffffffull) {
                    error = "--debug-watch requires a 32-bit address";
                    return false;
                }
                used = 0;
                const auto bytes = std::stoull(bytes_text, &used, 0);
                if (used != bytes_text.size() || bytes == 0 || bytes > 4) {
                    error = "--debug-watch requires a byte count from 1 to 4";
                    return false;
                }
                options.watch_ea = static_cast<std::uint32_t>(ea);
                options.watch_bytes = static_cast<std::uint32_t>(bytes);
            } catch (...) {
                error = "--debug-watch requires <ea>:<bytes>";
                return false;
            }
            continue;
        }
        matched = take("--trace-limit", trace_limit_text);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            try {
                std::size_t used = 0;
                const auto limit = std::stoull(trace_limit_text, &used);
                if (used != trace_limit_text.size() || limit == 0 ||
                    limit > cellforge::debug::kMaxTraceEntries) {
                    error = "--trace-limit requires a count from 1 to 65536";
                    return false;
                }
                options.trace_limit = static_cast<std::size_t>(limit);
            } catch (...) {
                error = "--trace-limit requires a count from 1 to 65536";
                return false;
            }
            continue;
        }
        matched = take("--trace-out", options.trace_out);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--trace-filter", trace_filter_text);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            cellforge::debug::TraceFilter filter;
            if (!parse_trace_filter(trace_filter_text, filter, error)) {
                return false;
            }
            options.trace_filters.push_back(filter);
            continue;
        }
        matched = take("--replay-record", options.replay_record);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--replay-play", options.replay_playback);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--replay-id", options.replay_id);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--replay-clock", replay_clock_text);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            const auto colon = replay_clock_text.find(':');
            if (colon == std::string::npos ||
                !cellforge::debug::parse_dec_u64(replay_clock_text.substr(0, colon),
                                                  options.replay_clock_sec) ||
                !cellforge::debug::parse_dec_u64(replay_clock_text.substr(colon + 1),
                                                  options.replay_clock_nsec)) {
                error = "--replay-clock requires <seconds>:<nanoseconds>";
                return false;
            }
            continue;
        }
        matched = take("--replay-mismatch", options.replay_mismatch);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            continue;
        }
        matched = take("--run-frames", frames_text);
        if (matched < 0) {
            return false;
        }
        if (matched > 0) {
            try {
                std::size_t used = 0;
                options.run_frames = std::stoull(frames_text, &used);
                if (used != frames_text.size() || options.run_frames == 0) {
                    error = "--run-frames requires a positive frame count";
                    return false;
                }
            } catch (...) {
                error = "--run-frames requires a positive frame count";
                return false;
            }
            continue;
        }

        if (!arg.empty() && arg.front() == '-') {
            error = fmt::format("unknown option {}", arg);
            return false;
        }
        if (!options.image.empty()) {
            error = "multiple image paths";
            return false;
        }
        options.image = std::string(arg);
    }
#if CELLFORGE_BUILD_SDL == 0
    if (options.window || options.audio) {
        error = "--window and --audio require an SDL-enabled build";
        return false;
    }
#endif
    if ((options.window || options.audio) && options.run_frames == 0) {
        error = "--window and --audio require --run-frames";
        return false;
    }
    if (!options.replay_record.empty() && !options.replay_playback.empty()) {
        error = "--replay-record and --replay-play are mutually exclusive";
        return false;
    }
    if (!options.replay_mismatch.empty() && options.replay_playback.empty()) {
        error = "--replay-mismatch requires --replay-play";
        return false;
    }
#if CELLFORGE_BUILD_SDL == 0
    if (!options.replay_record.empty()) {
        error = "--replay-record requires an SDL-enabled build";
        return false;
    }
#endif
    if (!options.benchmark_baseline.empty() && options.benchmark.empty()) {
        error = "--benchmark-baseline requires --benchmark";
        return false;
    }
    if (!options.benchmark_label.empty() && options.benchmark.empty()) {
        error = "--benchmark-label requires --benchmark";
        return false;
    }
    if (!options.benchmark_thresholds.empty() && options.benchmark.empty()) {
        error = "--benchmark-thresholds requires --benchmark";
        return false;
    }
    if (!options.benchmark_thresholds.empty() && options.benchmark_baseline.empty()) {
        error = "--benchmark-thresholds requires --benchmark-baseline";
        return false;
    }
    cellforge::RuntimeMode selected_mode;
    if (!cellforge::parse_runtime_mode(options.mode_text, selected_mode, error)) {
        return false;
    }
    std::string backend;
    if (!cellforge::parse_runtime_backend(options.backend_text, backend, error)) {
        return false;
    }
    options.runtime_mode = cellforge::make_runtime_mode_config(selected_mode, backend);
    if (!cellforge::validate_runtime_mode(options.runtime_mode, !options.benchmark.empty(), error)) {
        return false;
    }
    return true;
}

bool write_text(const std::string& path, const std::string& text, bool newline = true) {
    std::ofstream out(path, std::ios::binary);
    if (!out || !(out << text)) {
        return false;
    }
    if (newline) {
        out << '\n';
    }
    return static_cast<bool>(out);
}

#if CELLFORGE_BUILD_SDL == 0
int run_audio_probe(const std::string& path) {
    fmt::print("audio probe : SDL host interface is not enabled\n");
    write_text(path, "{\"opened\":false}");
    return 1;
}
#endif

// Exercises the host output path without a guest: open the default device, feed
// it a short quiet tone at the model's 48 kHz rate, drain through the bounded
// queue, and shutdown. The JSON is the same diagnostics a test or a future
// runtime integration would assert on.
#if CELLFORGE_BUILD_SDL
int run_audio_probe(const std::string& path) {
    namespace audio = cellforge::audio;
    constexpr audio::u32 kRate = 48000;
    constexpr int kBlocks = 128;

    audio::SdlAudioSink sink;
    audio::HostAudioOutput output(sink, kRate, audio::kDefaultBufferFrames,
                                  audio::kDefaultMaxQueuedFrames);

    if (!output.open()) {
        fmt::print("audio probe : no output device: {}\n", sink.error());
        write_text(path, "{\"opened\":false}");
        return 1;
    }

    std::uint64_t sample = 0;
    audio::AudioMixSource source = [&sample](std::vector<audio::f32>& block) {
        block.resize(audio::kBlockSamples * audio::kOutputChannels);
        constexpr double kTwoPi = 6.28318530717958647692;
        for (audio::u32 i = 0; i < audio::kBlockSamples; i++) {
            const auto value = static_cast<audio::f32>(
                0.05 * std::sin(kTwoPi * 440.0 * static_cast<double>(sample) /
                                static_cast<double>(kRate)));
            block[static_cast<std::size_t>(i) * 2 + 0] = value;
            block[static_cast<std::size_t>(i) * 2 + 1] = value;
            ++sample;
        }
        return true;
    };

    if (!output.start()) {
        fmt::print("audio probe : could not start the device: {}\n", sink.error());
        output.shutdown();
        write_text(path, "{\"opened\":true,\"started\":false}");
        return 1;
    }

    for (int i = 0; i < kBlocks; i++) {
        if (!output.pump(source, kRate)) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    // Let the device consume what is queued, then close. Bounded so a device
    // that never advances cannot hang the probe.
    for (int i = 0; i < 200 && output.sink_queued_frames() > 0; i++) {
        output.drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    const char* driver = sink.driver_name();
    output.shutdown();

    const std::string json = fmt::format(
        "{{\"opened\":true,\"started\":true,\"driver\":\"{}\",\"blocks\":{},"
        "\"stats\":{}}}",
        driver, kBlocks, output.stats_json());
    if (!write_text(path, json)) {
        fmt::print("audio probe : could not write {}\n", path);
        return 1;
    }

    fmt::print("audio driver: {}\n", driver);
    fmt::print("audio rate  : {} Hz\n", kRate);
    fmt::print("audio blocks: {}\n", kBlocks);
    fmt::print("audio probe : {}\n", path);
    return 0;
}
#endif

void print_result(const cellforge::BootResult& r) {
    if (!r.ok) {
        fmt::print("{}", cellforge::format_normal_boot_failure(r));
        return;
    }
    fmt::print("{}", cellforge::format_normal_boot_source(r));
    fmt::print("machine      : {}\n", r.machine == 21 ? "PPU (PPC64)" : r.machine == 23 ? "SPU" : "unknown");
    fmt::print("entry        : 0x{:016x}\n", r.entry);
    fmt::print("segments     : {}\n", r.loaded_segments);
    fmt::print("loaded bytes : {}\n", r.loaded_bytes);
    if (r.imports != 0) {
        fmt::print("imports      : {}\n", r.imports);
    }
    if (r.rsx_draw_calls != 0) {
        fmt::print("RSX draws    : {}\n", r.rsx_draw_calls);
        fmt::print("RSX vertex B : {}\n", r.rsx_vertex_bytes);
        fmt::print("RSX indices  : {}\n", r.rsx_index_values);
    }
    if (r.rsx_flip_count != 0) {
        fmt::print("RSX frames   : {}\n", r.rsx_flip_count);
    }
    if (r.rsx_run_ns != 0 && (r.rsx_flip_count != 0 || r.rsx_command_trace_entries != 0)) {
        fmt::print("RSX run ms   : {:.3f}\n", static_cast<double>(r.rsx_run_ns) / 1'000'000.0);
    }
    if (r.rsx_command_trace_entries != 0) {
        fmt::print("RSX trace    : {} entries ({} dropped)\n",
                   r.rsx_command_trace_entries, r.rsx_command_trace_dropped);
    }
    if (r.performance.ppu_steps != 0 || r.performance.spu_steps != 0) {
        fmt::print("perf steps   : {} PPU, {} SPU, {} callback\n",
                   r.performance.ppu_steps, r.performance.spu_steps,
                   r.performance.callback_steps);
    }
    if (r.sysutil_registered_callbacks != 0) {
        fmt::print("sysutil cb   : {} registered, {} dispatched, {} pending\n",
                   r.sysutil_registered_callbacks, r.sysutil_callback_read_count,
                   r.sysutil_pending_callbacks);
    }
    if (!r.ppu_state_dump.empty()) {
        fmt::print("ppu state:\n{}", r.ppu_state_dump);
    }
    if (!r.spu_state_dump.empty()) {
        fmt::print("spu state:\n{}", r.spu_state_dump);
    }
    if (!r.memory_dump.empty()) {
        fmt::print("{}", r.memory_dump);
    }
    fmt::print("steps        : {}\n", r.steps);
    if (r.watch_present) {
        fmt::print("watch        : 0x{:08x} 0x{:08x} -> 0x{:08x}\n", r.watch_ea,
                   r.watch_initial_word, r.watch_final_word);
    }
    if (!r.watched_import.empty()) {
        fmt::print("import       : {}\n", r.watched_import);
    }
    if (r.debug_breakpoint_hit) {
        fmt::print("debug stop   : {} breakpoint pc=0x{:08x} word=0x{:08x} thread={}\n",
                   r.debug_breakpoint_is_spu ? "spu" : "ppu", r.debug_breakpoint_pc,
                   r.debug_breakpoint_word, r.debug_breakpoint_thread);
    }
    if (r.debug_watchpoint_hit) {
        fmt::print("debug stop   : watchpoint ea=0x{:08x} 0x{:08x} -> 0x{:08x} pc=0x{:08x} thread={}\n",
                   r.debug_watchpoint_ea, r.debug_watchpoint_before, r.debug_watchpoint_after,
                   r.debug_watchpoint_pc, r.debug_watchpoint_thread);
    }
    if (!r.thread_dump.empty()) {
        fmt::print("threads:\n{}", r.thread_dump);
    }
    fmt::print("{}", cellforge::format_normal_boot_termination_and_exit(r));
}

} // namespace

int main(int argc, char* argv[]) {
    cellforge::init_logging();

    Options options;
    std::string error;
    if (!parse_options(argc, argv, options, error)) {
        fmt::print("error: {}\n", error);
        print_banner();
        return 1;
    }
    if (options.version) {
        fmt::print("CellForge {}\n", cellforge::version());
        return 0;
    }
    if (options.help) {
        print_banner();
        return 0;
    }
    if (!options.audio_probe.empty()) {
        return run_audio_probe(options.audio_probe);
    }
    cellforge::debug::ReplaySession replay_session;
    bool replay_playing = false;
    if (!options.replay_playback.empty()) {
        std::ifstream in(options.replay_playback, std::ios::binary);
        if (!in) {
            fmt::print("error: could not open replay package {}\n", options.replay_playback);
            return 1;
        }
        std::ostringstream buffer;
        buffer << in.rdbuf();
        if (!cellforge::debug::parse_replay_text(buffer.str(), replay_session, error)) {
            fmt::print("error: {}\n", error);
            return 1;
        }
        replay_playing = true;
        if (options.image.empty()) {
            options.image = replay_session.image;
        } else if (options.image != replay_session.image) {
            fmt::print("error: replay package image does not match {}\n", options.image);
            return 1;
        }
        if (options.max_steps == 0 && replay_session.max_steps != 0) {
            options.max_steps = replay_session.max_steps;
        }
    }
    if (options.image.empty()) {
        print_banner();
        return 1;
    }
    if (!options.replay_record.empty()) {
        replay_session.id = options.replay_id;
        replay_session.image = options.image;
        replay_session.image_kind = "elf";
        replay_session.clock_sec = options.replay_clock_sec;
        replay_session.clock_nsec = options.replay_clock_nsec;
        replay_session.step_time_ns = 1;
        replay_session.trace_entries = cellforge::debug::kDefaultTraceEntries;
    }

    const bool debug_run = !options.capture_rsx.empty() || !options.dump_frame.empty() ||
                           !options.rsx_stats.empty() || !options.rsx_trace.empty() ||
                           !options.ppu_breakpoints.empty() || !options.spu_breakpoints.empty() ||
                           options.watch_bytes != 0 || options.dump_threads ||
                           options.trace_ppu || options.trace_spu || options.trace_dma ||
                           options.trace_mailbox || options.trace_syscalls ||
                            options.trace_rsx || !options.trace_filters.empty() ||
                            !options.trace_out.empty() || !options.replay_record.empty() ||
                            replay_playing ||
                            options.runtime_mode.selected != cellforge::RuntimeMode::normal;
    const std::uint64_t max_steps =
        cellforge::normal_boot_step_limit(options.max_steps, debug_run, options.run_frames);

    cellforge::EmulatedDevices devices;
    std::vector<cellforge::debug::ReplayInput> recorded_inputs;
#if CELLFORGE_BUILD_SDL
    std::unique_ptr<cellforge::input::sdl::InputSystem> input;
#endif
    std::vector<std::unique_ptr<cellforge::input::sdl::Controller>> replay_controllers;
    std::vector<std::unique_ptr<cellforge::input::PadBridge>> replay_bridges;
    if (replay_playing) {
        std::uint32_t max_source = 0;
        for (const auto& sample : replay_session.inputs) {
            max_source = std::max(max_source, sample.source + 1);
        }
        for (std::uint32_t source = 0; source < max_source; ++source) {
            std::vector<cellforge::debug::ReplayInput> samples;
            for (const auto& sample : replay_session.inputs) {
                if (sample.source == source) {
                    samples.push_back(sample);
                }
            }
            if (samples.empty() || replay_bridges.size() >= cellforge::pad::kCellMaxPads) {
                continue;
            }
            auto replay_source = std::make_unique<ReplayDeviceSource>(std::move(samples));
            replay_controllers.push_back(
                std::make_unique<cellforge::input::sdl::Controller>(std::move(replay_source)));
            replay_bridges.push_back(std::make_unique<cellforge::input::PadBridge>(
                devices.pad(), static_cast<std::uint32_t>(replay_bridges.size())));
        }
    } else {
#if CELLFORGE_BUILD_SDL
        cellforge::input::sdl::InputSystem::DeviceSourceFactory factory;
        if (!options.replay_record.empty()) {
            std::uint32_t next_source = 0;
            factory = [&recorded_inputs, next_source](std::int64_t id) mutable {
                return std::make_unique<RecordingDeviceSource>(
                    cellforge::input::sdl::make_sdl_device_source(id), &recorded_inputs,
                    next_source++);
            };
        }
        input = std::make_unique<cellforge::input::sdl::InputSystem>(devices.pad(),
                                                                     std::move(factory));
#endif
    }
    const auto poll_input = [&] {
        if (replay_playing) {
            for (std::size_t i = 0; i < replay_bridges.size(); ++i) {
                if (replay_bridges[i]->poll(*replay_controllers[i])) {
                    replay_bridges[i]->sync_actuators(*replay_controllers[i]);
                }
            }
        }
#if CELLFORGE_BUILD_SDL
        else if (input) {
            input->poll();
        }
#endif
    };

#if CELLFORGE_BUILD_SDL
    std::unique_ptr<cellforge::audio::SdlAudioSink> audio_sink;
    std::unique_ptr<cellforge::audio::HostAudioOutput> audio_output;
    std::unique_ptr<cellforge::audio::GuestAudioBridge> audio_bridge;
    std::unique_ptr<cellforge::SdlFramePresenter> presenter;
    bool audio_ready = false;
#endif

    cellforge::SystemLoop loop;
    if (options.run_frames != 0) {
#if CELLFORGE_BUILD_SDL
        if (options.audio) {
            audio_sink = std::make_unique<cellforge::audio::SdlAudioSink>();
            audio_output = std::make_unique<cellforge::audio::HostAudioOutput>(*audio_sink);
            if (!audio_output->open()) {
                fmt::print("audio loop  : no output device: {}\n", audio_sink->error());
            } else if (!audio_output->start()) {
                fmt::print("audio loop  : could not start the device: {}\n", audio_sink->error());
            } else {
                audio_ready = true;
                audio_bridge = std::make_unique<cellforge::audio::GuestAudioBridge>(
                    devices.audio(), *audio_output);
            }
        }
        if (options.window) {
            presenter = std::make_unique<cellforge::SdlFramePresenter>();
            if (!presenter->open("CellForge", 1280, 720)) {
                fmt::print("window      : could not open: {}\n", presenter->error());
            }
        }
#endif

        cellforge::SystemLoop::Config config;
        config.max_frames = options.run_frames;
        cellforge::SystemLoop::Hooks hooks;
        hooks.pump_input = poll_input;
#if CELLFORGE_BUILD_SDL
        if (audio_ready) {
            hooks.pump_audio = [&] {
                if (audio_bridge)
                    audio_bridge->pump();
            };
        }
        hooks.present = [&](const cellforge::FrameView& frame) {
            if (presenter && !presenter->present(frame))
                loop.request_stop();
        };
        hooks.shutdown = [&] {
            audio_bridge.reset();
            if (audio_output)
                audio_output->shutdown();
            audio_output.reset();
            audio_sink.reset();
            if (presenter)
                presenter->close();
        };
#endif
        loop.set_config(config);
        loop.set_hooks(hooks);

        devices.set_frame_callback([&loop](const cellforge::kernel::GcmFrame& frame) {
            cellforge::FrameView view;
            view.number = frame.number;
            view.width = frame.image_width != 0 ? frame.image_width : frame.width;
            view.height = frame.image_height != 0 ? frame.image_height : frame.height;
            view.guest_ns = frame.guest_ns;
            if (frame.rgba8 && frame.image_width != 0 && frame.image_height != 0) {
                const std::size_t bytes = static_cast<std::size_t>(frame.image_width) *
                                          frame.image_height * 4;
                view.rgba8 = std::span<const std::uint8_t>(frame.rgba8, bytes);
            }
            return loop.on_frame(view);
        });
    } else {
        devices.set_host_tick(poll_input);
    }

    if (options.runtime_mode.debug) {
        options.dump_threads = true;
    }
    if (options.runtime_mode.trace) {
        options.trace_ppu = true;
        options.trace_spu = true;
        options.trace_dma = true;
        options.trace_mailbox = true;
        options.trace_syscalls = true;
        options.trace_rsx = true;
    }

    cellforge::DebugOptions debug;
    debug.ppu_breakpoints = options.ppu_breakpoints;
    debug.spu_breakpoints = options.spu_breakpoints;
    debug.watch_ea = options.watch_ea;
    debug.watch_bytes = options.watch_bytes;
    debug.dump_threads = options.dump_threads;
    debug.trace.ppu = options.trace_ppu;
    debug.trace.spu = options.trace_spu;
    debug.trace.dma = options.trace_dma;
    debug.trace.mailbox = options.trace_mailbox;
    debug.trace.syscall = options.trace_syscalls;
    debug.trace.rsx = options.trace_rsx;
    debug.trace.entries = options.trace_limit;
    debug.trace.filters = options.trace_filters;
    if (!options.replay_record.empty()) {
        debug.replay.mode = cellforge::debug::ReplayMode::Record;
        debug.replay.session = replay_session;
        debug.replay.recording = &recorded_inputs;
    } else if (replay_playing) {
        debug.replay.mode = cellforge::debug::ReplayMode::Playback;
        debug.replay.session = replay_session;
    }
    cellforge::BootResult r =
        cellforge::boot_image(options.image, max_steps, &devices,
                              options.ppu_dump_instructions,
                              options.spu_dump_instructions,
                              options.memory_dump_ea,
                              options.memory_dump_bytes,
                              debug);
    if (options.run_frames != 0) {
        loop.shutdown();
        r.performance.loop_frames = loop.stats().frames;
        r.performance.loop_presents = loop.stats().presents;
        r.performance.loop_late_frames = loop.stats().late_frames;
        r.performance.loop_paced_ns = loop.stats().paced_ns;
    }
    print_result(r);
    if (options.runtime_mode.selected != cellforge::RuntimeMode::normal ||
        !options.runtime_report.empty()) {
        fmt::print("mode         : {}\n", cellforge::to_runtime_mode_text(options.runtime_mode));
    }
    if (options.run_frames != 0)
        fmt::print("system loop  : {}\n", loop.stats_json());

    bool missing_artifact = false;
    bool threshold_regression = false;
    if (!options.replay_record.empty()) {
        if (!r.replay_session_valid) {
            fmt::print("replay record: no session was captured\n");
            missing_artifact = true;
        } else if (!write_text(options.replay_record,
                               cellforge::debug::to_replay_text(r.replay_session))) {
            fmt::print("replay record: could not write {}\n", options.replay_record);
            return 1;
        } else {
            fmt::print("replay record: {}\n", options.replay_record);
        }
    }
    if (replay_playing) {
        if (!r.replay_session_valid) {
            fmt::print("replay       : no session was produced\n");
            missing_artifact = true;
        } else if (!r.replay_mismatch.empty()) {
            fmt::print("replay       : mismatch ({})\n", r.replay_mismatch);
            missing_artifact = true;
            if (!options.replay_mismatch.empty()) {
                if (!write_text(options.replay_mismatch,
                                cellforge::debug::to_replay_text(r.replay_session))) {
                    fmt::print("replay package: could not write {}\n", options.replay_mismatch);
                    return 1;
                }
                fmt::print("replay package: {}\n", options.replay_mismatch);
            }
        } else {
            fmt::print("replay       : matched {}\n", replay_session.id);
        }
    }
    if (!options.capture_rsx.empty()) {
        if (r.rsx_first_shader_capture_json.empty()) {
            fmt::print("RSX capture : no draw was captured\n");
            missing_artifact = true;
        } else if (!write_text(options.capture_rsx, r.rsx_first_shader_capture_json)) {
            fmt::print("RSX capture : could not write {}\n", options.capture_rsx);
            return 1;
        } else {
            fmt::print("RSX capture : {}\n", options.capture_rsx);
        }
        if (!r.rsx_first_cpu_frame_ppm.empty()) {
            const std::string frame_path = options.capture_rsx + ".ppm";
            if (!write_text(frame_path, r.rsx_first_cpu_frame_ppm, false)) {
                fmt::print("RSX frame   : could not write {}\n", frame_path);
                return 1;
            }
            fmt::print("RSX frame   : {}\n", frame_path);
        }
    }

    if (!options.dump_frame.empty()) {
        if (r.rsx_first_cpu_frame_ppm.empty()) {
            fmt::print("RSX frame   : no CPU frame was captured\n");
            missing_artifact = true;
        } else if (!write_text(options.dump_frame, r.rsx_first_cpu_frame_ppm, false)) {
            fmt::print("RSX frame   : could not write {}\n", options.dump_frame);
            return 1;
        } else {
            fmt::print("RSX frame   : {}\n", options.dump_frame);
        }
    }

    if (!options.rsx_stats.empty()) {
        if (r.rsx_stats_json.empty()) {
            fmt::print("RSX stats   : no statistics were captured\n");
            missing_artifact = true;
        } else if (!write_text(options.rsx_stats, r.rsx_stats_json)) {
            fmt::print("RSX stats   : could not write {}\n", options.rsx_stats);
            return 1;
        } else {
            fmt::print("RSX stats   : {}\n", options.rsx_stats);
        }
    }

    if (!options.perf_stats.empty()) {
        if (!write_text(options.perf_stats, cellforge::to_performance_stats_json(r.performance))) {
            fmt::print("perf stats  : could not write {}\n", options.perf_stats);
            return 1;
        }
        fmt::print("perf stats  : {}\n", options.perf_stats);
    }

    if (!options.benchmark.empty()) {
        cellforge::BenchmarkIdentity identity;
        identity.label = options.benchmark_label.empty()
                             ? cellforge::benchmark_label_from_image(options.image)
                             : options.benchmark_label;
        identity.image = options.image;
        identity.max_steps = max_steps;
        identity.run_frames = options.run_frames;
        const cellforge::BenchmarkSnapshot snapshot =
            cellforge::make_benchmark_snapshot(identity, r.performance);
        cellforge::BenchmarkComparison comparison;
        const cellforge::BenchmarkComparison* comparison_ptr = nullptr;
        if (!options.benchmark_baseline.empty()) {
            std::vector<cellforge::BenchmarkBaselineRow> rows;
            std::string load_error;
            if (!cellforge::load_benchmark_baselines(options.benchmark_baseline, rows,
                                                     load_error)) {
                fmt::print("benchmark   : {}\n", load_error);
                return 1;
            }
            const cellforge::BenchmarkBaselineRow* baseline =
                cellforge::find_benchmark_baseline(rows, identity.label);
            if (baseline == nullptr) {
                fmt::print("benchmark   : baseline '{}' was not found in {}\n", identity.label,
                           options.benchmark_baseline);
                return 1;
            }
            comparison = cellforge::compare_benchmark_snapshot(snapshot, *baseline);
            comparison_ptr = &comparison;
        }
        cellforge::BenchmarkThresholdResult threshold_result;
        const cellforge::BenchmarkThresholdResult* threshold_ptr = nullptr;
        if (!options.benchmark_thresholds.empty()) {
            if (!r.ok) {
                fmt::print("benchmark   : thresholds not evaluated; boot failed\n");
            } else {
                std::vector<cellforge::BenchmarkThresholdRow> rows;
                std::string load_error;
                if (!cellforge::load_benchmark_thresholds(options.benchmark_thresholds, rows,
                                                          load_error)) {
                    fmt::print("benchmark   : {}\n", load_error);
                    return 1;
                }
                const cellforge::BenchmarkThresholdRow* thresholds =
                    cellforge::find_benchmark_thresholds(rows, identity.label);
                if (thresholds == nullptr) {
                    fmt::print("benchmark   : thresholds '{}' were not found in {}\n",
                               identity.label, options.benchmark_thresholds);
                    return 1;
                }
                threshold_result = cellforge::evaluate_benchmark_thresholds(comparison,
                                                                            *thresholds);
                threshold_ptr = &threshold_result;
            }
        }
        if (!write_text(options.benchmark, cellforge::to_benchmark_report_json(
                                               snapshot, comparison_ptr, threshold_ptr))) {
            fmt::print("benchmark   : could not write {}\n", options.benchmark);
            return 1;
        }
        fmt::print("benchmark   : {}\n", options.benchmark);
        if (threshold_ptr != nullptr) {
            if (threshold_result.status == "regression") {
                threshold_regression = true;
                fmt::print("benchmark   : thresholds regression\n");
                fmt::print("benchmark   : {} threshold violation(s); see {}\n",
                           threshold_result.violations.size(), options.benchmark);
            } else {
                fmt::print("benchmark   : thresholds pass\n");
            }
        }
    }

    if (!options.rsx_trace.empty()) {
        if (r.rsx_command_trace_json.empty()) {
            fmt::print("RSX trace   : no command trace was captured\n");
            missing_artifact = true;
        } else if (!write_text(options.rsx_trace, r.rsx_command_trace_json)) {
            fmt::print("RSX trace   : could not write {}\n", options.rsx_trace);
            return 1;
        } else {
            fmt::print("RSX trace   : {}\n", options.rsx_trace);
        }
    }

    if (!options.trace_out.empty()) {
        if (r.debug_trace_json.empty()) {
            fmt::print("debug trace : no trace was captured\n");
            missing_artifact = true;
        } else if (!write_text(options.trace_out, r.debug_trace_json)) {
            fmt::print("debug trace : could not write {}\n", options.trace_out);
            return 1;
        } else {
            fmt::print("debug trace : {}\n", options.trace_out);
        }
    }

    if (!options.runtime_report.empty()) {
        if (!write_text(options.runtime_report,
                        cellforge::to_runtime_mode_report_json(options.runtime_mode))) {
            fmt::print("runtime report: could not write {}\n", options.runtime_report);
            return 1;
        }
        fmt::print("runtime report: {}\n", options.runtime_report);
    }

    if (!r.ok) {
        return 1;
    }
    if (threshold_regression) {
        return 3;
    }
    return missing_artifact ? 2 : 0;
}
