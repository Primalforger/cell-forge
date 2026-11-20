#pragma once

#include "system_loop.h"

#include <cstdint>
#include <memory>
#include <string>

namespace cellforge {

// Minimal SDL3 window that presents the CPU-reference frame attached to a GCM
// flip. Kept behind a pimpl so main.cpp does not depend on SDL headers.
class SdlFramePresenter
{
public:
	SdlFramePresenter();
	~SdlFramePresenter();

	SdlFramePresenter(const SdlFramePresenter&) = delete;
	SdlFramePresenter& operator=(const SdlFramePresenter&) = delete;

	bool open(const std::string& title, std::uint32_t width, std::uint32_t height);
	bool is_open() const;
	bool present(const FrameView& frame);
	bool quit_requested() const;
	void close();

	const std::string& error() const { return error_; }

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
	std::string error_;
};

} // namespace cellforge
