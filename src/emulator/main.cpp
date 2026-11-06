#include "emulator.h"

#include <fmt/format.h>

#include <fstream>
#include <string_view>

namespace {

void print_banner() {
    fmt::print("CellForge {} - PS3 emulator (research build)\n", cellforge::version());
    fmt::print("Usage: cellforge [--version] [--capture-rsx <output.json>] <image.iso|EBOOT.BIN|file.elf>\n");
}

void print_result(const cellforge::BootResult& r) {
    if (!r.ok) {
        fmt::print("boot failed: {}\n", r.error);
        return;
    }
    fmt::print("source       : {}\n", r.was_iso ? "ISO9660" : r.was_self ? "SELF" : "ELF");
    if (r.was_self) {
        fmt::print("self         : revision 0x{:04x}, program type {}, version 0x{:016x}\n",
                   r.self_revision, r.self_program_type, r.self_program_version);
    }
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
		if (r.machine == 21) {
			fmt::print("result       : step limit reached at 0x{:08x}\n", r.final_pc);
		} else {
			fmt::print("result       : step limit reached\n");
		}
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

    const bool capture_rsx = argc == 4 && std::string_view(argv[1]) == "--capture-rsx";
    if (argc != 2 && !capture_rsx) {
        print_banner();
        return 1;
    }

    const char* image = capture_rsx ? argv[3] : argv[1];
    const cellforge::BootResult r =
        cellforge::boot_image(image, capture_rsx ? 1ull << 26 : 1ull << 22);
    print_result(r);
    if (capture_rsx) {
        if (r.rsx_first_shader_capture_json.empty()) {
            fmt::print("RSX capture : no draw was captured\n");
            return r.ok ? 2 : 1;
        }
        std::ofstream out(argv[2], std::ios::binary);
        if (!out || !(out << r.rsx_first_shader_capture_json << '\n')) {
            fmt::print("RSX capture : could not write {}\n", argv[2]);
            return 1;
        }
        fmt::print("RSX capture : {}\n", argv[2]);
        if (!r.rsx_first_cpu_frame_ppm.empty()) {
            const std::string frame_path = std::string(argv[2]) + ".ppm";
            std::ofstream frame(frame_path, std::ios::binary);
            if (!frame || !(frame << r.rsx_first_cpu_frame_ppm)) {
                fmt::print("RSX frame   : could not write {}\n", frame_path);
                return 1;
            }
            fmt::print("RSX frame   : {}\n", frame_path);
        }
    }
    return r.ok ? 0 : 1;
}
