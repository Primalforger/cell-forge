#include "emulator.h"

#include <fmt/format.h>

#include <string_view>

namespace {

void print_banner() {
    fmt::print("CellForge {} - PS3 emulator (research build)\n", cellforge::version());
    fmt::print("Usage: cellforge [--version]\n");
}

} // namespace

int main(int argc, char* argv[]) {
    cellforge::init_logging();

    const bool version_only =
        argc == 2 && std::string_view(argv[1]) == "--version";

    if (version_only) {
        fmt::print("CellForge {}\n", cellforge::version());
        return 0;
    }

    print_banner();
    return 0;
}