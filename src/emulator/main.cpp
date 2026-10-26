#include "emulator.h"

#include <fmt/format.h>

#include <fstream>
#include <iterator>
#include <string_view>
#include <vector>

namespace {

void print_banner() {
    fmt::print("CellForge {} - PS3 emulator (research build)\n", cellforge::version());
    fmt::print("Usage: cellforge [--version] <file.elf>\n");
}

std::vector<std::uint8_t> read_file(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        return {};
    }
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

void print_result(const cellforge::BootResult& r) {
    if (!r.ok) {
        fmt::print("boot failed: {}\n", r.error);
        return;
    }
    fmt::print("machine      : {}\n", r.machine == 21 ? "PPU (PPC64)" : r.machine == 23 ? "SPU" : "unknown");
    fmt::print("entry        : 0x{:016x}\n", r.entry);
    fmt::print("segments     : {}\n", r.loaded_segments);
    fmt::print("loaded bytes : {}\n", r.loaded_bytes);
    if (r.imports != 0) {
        fmt::print("imports      : {}\n", r.imports);
    }
    fmt::print("steps        : {}\n", r.steps);
    if (r.exited) {
        fmt::print("result       : exited with code {}\n", r.exit_code);
    } else if (r.illegal) {
        fmt::print("result       : illegal instruction at 0x{:08x}\n", r.illegal_pc);
        if (!r.unresolved_import.empty()) {
            fmt::print("import       : unresolved {}\n", r.unresolved_import);
        }
    } else if (r.halted) {
        fmt::print("result       : halted (syscall/signal {})\n", r.cpu_signal);
    } else if (r.step_limit) {
        fmt::print("result       : step limit reached\n");
    }
    fmt::print("{}", r.loaded ? "exit: 0\n" : "exit: 1\n");
}

} // namespace

int main(int argc, char* argv[]) {
    cellforge::init_logging();

    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        fmt::print("CellForge {}\n", cellforge::version());
        return 0;
    }

    if (argc != 2) {
        print_banner();
        return 1;
    }

    const auto data = read_file(argv[1]);
    if (data.empty()) {
        fmt::print("cannot read {}\n", argv[1]);
        return 1;
    }

    const cellforge::BootResult r = cellforge::boot_elf(data.data(), data.size());
    print_result(r);
    return r.ok ? 0 : 1;
}