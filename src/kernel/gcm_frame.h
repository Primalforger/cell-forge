#pragma once

#include <cstdint>

namespace cellforge::kernel {

// Snapshot of one completed GCM flip. The display fields describe the guest's
// requested buffer; `rgba8` is an optional tightly packed CPU-reference image
// of the RSX frame that was visible when the flip completed. The image pointer
// is only valid for the duration of the callback.
struct GcmFrame
{
	std::uint64_t number = 0;
	std::uint32_t display_id = 0;
	std::uint32_t offset = 0;
	std::uint32_t pitch = 0;
	std::uint32_t width = 0;
	std::uint32_t height = 0;
	const std::uint8_t* rgba8 = nullptr;
	std::uint32_t image_width = 0;
	std::uint32_t image_height = 0;
	std::uint64_t guest_ns = 0;
};

} // namespace cellforge::kernel
