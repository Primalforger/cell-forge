#include "sdl_frame_presenter.h"

#include <SDL3/SDL.h>

#include <cstddef>

namespace cellforge {

struct SdlFramePresenter::Impl
{
	SDL_Window* window = nullptr;
	SDL_Renderer* renderer = nullptr;
	SDL_Texture* texture = nullptr;
	std::uint32_t texture_width = 0;
	std::uint32_t texture_height = 0;
	bool owns_video = false;
	bool quit = false;
};

SdlFramePresenter::SdlFramePresenter() : impl_(std::make_unique<Impl>()) {}

SdlFramePresenter::~SdlFramePresenter()
{
	close();
}

bool SdlFramePresenter::open(const std::string& title, std::uint32_t width, std::uint32_t height)
{
	if (is_open())
		return true;
	error_.clear();
	impl_->quit = false;

	if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
		error_ = SDL_GetError();
		return false;
	}
	impl_->owns_video = true;

	impl_->window = SDL_CreateWindow(title.c_str(), width == 0 ? 1280 : static_cast<int>(width),
	                                 height == 0 ? 720 : static_cast<int>(height),
	                                 SDL_WINDOW_RESIZABLE);
	if (!impl_->window) {
		error_ = SDL_GetError();
		close();
		return false;
	}

	impl_->renderer = SDL_CreateRenderer(impl_->window, nullptr);
	if (!impl_->renderer) {
		error_ = SDL_GetError();
		close();
		return false;
	}

	return true;
}

bool SdlFramePresenter::is_open() const
{
	return impl_ && impl_->window != nullptr && impl_->renderer != nullptr;
}

bool SdlFramePresenter::present(const FrameView& frame)
{
	if (!is_open())
		return false;

	SDL_Event event;
	while (SDL_PollEvent(&event)) {
		if (event.type == SDL_EVENT_QUIT) {
			impl_->quit = true;
		} else if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE) {
			impl_->quit = true;
		}
	}
	if (impl_->quit)
		return false;

	if (frame.width != 0 && frame.height != 0 &&
	    frame.rgba8.size() >= static_cast<std::size_t>(frame.width) * frame.height * 4) {
		if (!impl_->texture || impl_->texture_width != frame.width ||
		    impl_->texture_height != frame.height) {
			if (impl_->texture)
				SDL_DestroyTexture(impl_->texture);
			impl_->texture = SDL_CreateTexture(impl_->renderer, SDL_PIXELFORMAT_RGBA32,
			                                   SDL_TEXTUREACCESS_STREAMING,
			                                   static_cast<int>(frame.width),
			                                   static_cast<int>(frame.height));
			impl_->texture_width = impl_->texture ? frame.width : 0;
			impl_->texture_height = impl_->texture ? frame.height : 0;
			if (impl_->texture)
				SDL_SetTextureScaleMode(impl_->texture, SDL_SCALEMODE_LINEAR);
			else
				error_ = SDL_GetError();
		}
		if (impl_->texture &&
		    !SDL_UpdateTexture(impl_->texture, nullptr, frame.rgba8.data(),
		                       static_cast<int>(frame.width * 4))) {
			error_ = SDL_GetError();
		}
	}

	SDL_RenderClear(impl_->renderer);
	if (impl_->texture)
		SDL_RenderTexture(impl_->renderer, impl_->texture, nullptr, nullptr);
	SDL_RenderPresent(impl_->renderer);
	return true;
}

bool SdlFramePresenter::quit_requested() const
{
	return impl_ && impl_->quit;
}

void SdlFramePresenter::close()
{
	if (!impl_)
		return;
	if (impl_->texture) {
		SDL_DestroyTexture(impl_->texture);
		impl_->texture = nullptr;
	}
	if (impl_->renderer) {
		SDL_DestroyRenderer(impl_->renderer);
		impl_->renderer = nullptr;
	}
	if (impl_->window) {
		SDL_DestroyWindow(impl_->window);
		impl_->window = nullptr;
	}
	impl_->texture_width = 0;
	impl_->texture_height = 0;
	if (impl_->owns_video) {
		SDL_QuitSubSystem(SDL_INIT_VIDEO);
		impl_->owns_video = false;
	}
}

} // namespace cellforge
