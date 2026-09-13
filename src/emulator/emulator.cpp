#include "emulator.h"

#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/msvc_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include <memory>
#include <string_view>

namespace cellforge {

std::string_view version() {
    return CELLFORGE_VERSION;
}

void init_logging() {
    auto console = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    auto file = std::make_shared<spdlog::sinks::basic_file_sink_mt>("cellforge.log", true);
#ifdef _WIN32
    auto debug = std::make_shared<spdlog::sinks::msvc_sink_mt>();
#endif

    std::vector<spdlog::sink_ptr> sinks{console, file};
#ifdef _WIN32
    sinks.push_back(debug);
#endif

    auto logger = std::make_shared<spdlog::logger>("cellforge", sinks.begin(), sinks.end());
    spdlog::set_default_logger(logger);
    spdlog::set_level(spdlog::level::info);
    spdlog::flush_on(spdlog::level::warn);
}

} // namespace cellforge