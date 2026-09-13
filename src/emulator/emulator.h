#pragma once

#include <string_view>

namespace cellforge {

// Version string of the CellForge emulator core.
std::string_view version();

// Initialize logging sinks (console and rotating file under the working dir).
void init_logging();

} // namespace cellforge