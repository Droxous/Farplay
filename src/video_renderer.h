// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "enhance.h"
#include "glow.h"
#include "settings.h"

#include <SDL3/SDL.h>

extern "C" {
#include <libavutil/buffer.h>
#include <libavutil/frame.h>
}

#include <vector>

struct SwsContext;

namespace fp {

// Uploads decoded pictures into a texture and draws it scaled to the window.
class VideoRenderer
{
	public:
		explicit VideoRenderer(SDL_Renderer *renderer);
		~VideoRenderer();
		VideoRenderer(const VideoRenderer &) = delete;
		VideoRenderer &operator=(const VideoRenderer &) = delete;

		// Whether 10 bit HDR pictures can be shown without flattening them to 8 bit
		bool supports_hdr() const { return supports_p010_; }
		// A device for the decoder with which pictures can stay on the graphics card
		// (see direct_video.h), or nullptr, with why not. The caller owns the reference.
		AVBufferRef *direct_device(bool hdr, std::string *why = nullptr) const;

		// Copies the picture into the texture. The frame stays owned by the caller.
		bool upload(const AVFrame *frame);
		// The picture given to upload() isn't there yet, though it should be on its way. Either
		// the one before it was taken once more, or upload() said no and what is on screen can
		// stay there.
		bool picture_late() const { return late_; }
		// Compares the picture that was uploaded last with a copy of it that came through
		// memory, and shows that copy from then on. Same: whether they look alike; Unclear if
		// there is too little in the picture to tell (a dark screen).
		enum class Match { Same, Different, Unclear };
		Match compare_with(const AVFrame *copy);
		// The last uploaded picture in memory, read back from the renderer. For pictures that
		// can't be had any other way. nullptr if that fails; the caller frees it.
		AVFrame *read_back();
		// To be called before the window is cleared for the next frame, with what draw() will get
		void prepare(const SDL_FRect &area, AspectMode mode);
		// Draws the last uploaded picture into the given area of the window
		void draw(const SDL_FRect &area, AspectMode mode);
		void reset();
		// The graphics card has lost everything that was on it
		void graphics_reset();
		// Crisper picture, 0 (off) to 100. Done on the graphics card where that is possible;
		// elsewhere it costs processor time for every picture.
		void set_sharpen(int strength) { enhance_.sharpen = strength; }
		// Edges stay thin and smooth when the picture is enlarged. Only on the graphics card.
		void set_upscale(bool on) { enhance_.upscale = on; }
		// Soft light where the picture leaves bars, 0 (off) to 100
		void set_glow(int strength) { glow_strength_ = strength; }
		PictureGlow &glow() { return glow_; }
		// Whether sharpening leaves the picture where it is, on the graphics card. If not, it
		// needs the picture in memory, and why_not_on_card() says what stands in the way.
		bool sharpens_on_card() { return enhancer_.available(); }
		const std::string &why_not_on_card() const { return enhancer_.why_not(); }

		bool has_frame() const { return texture_ != nullptr && has_picture_; }
		int width() const { return width_; }
		int height() const { return height_; }
		// Where the picture landed on screen in the last draw
		const SDL_FRect &dest() const { return dest_; }

		// Source and destination rectangles for a picture of the given size (exposed for tests)
		static void layout(int video_w, int video_h, const SDL_FRect &area, AspectMode mode,
			SDL_FRect &src, SDL_FRect &dst);

	private:
		bool ensure_texture(SDL_PixelFormat format, int width, int height, SDL_Colorspace colorspace,
			SDL_TextureAccess access = SDL_TEXTUREACCESS_STREAMING, void *pixelbuffer = nullptr);
		void drop_texture();
		// The picture in small, as it is drawn
		bool thumbnail(std::vector<uint8_t> &rgb);
		bool upload_converted(const AVFrame *frame);
		bool upload_direct(const AVFrame *frame);

		SDL_Renderer *renderer_;
		SDL_Texture *texture_ = nullptr;
		SDL_PixelFormat format_ = SDL_PIXELFORMAT_UNKNOWN;
		SDL_Colorspace colorspace_ = SDL_COLORSPACE_UNKNOWN;
		SDL_TextureAccess access_ = SDL_TEXTUREACCESS_STREAMING;
		int width_ = 0; // of the picture
		int height_ = 0;
		int texture_width_ = 0; // at least the picture's, which is in the upper left corner
		int texture_height_ = 0;
		// Pictures the texture shows or showed a moment ago, for as long as they are the
		// decoder's own (direct video outside of Windows)
		AVFrame *kept_[2] = {nullptr, nullptr};
		bool late_ = false;
		bool has_picture_ = false;
		bool supports_p010_ = false;
		bool supports_nv12_ = false;
		SDL_FRect dest_{};
		std::vector<uint8_t> scratch_;
		PictureEnhancer enhancer_;
		PictureEnhancer::Options enhance_;
		PictureGlow glow_;
		int glow_strength_ = 0;
		bool fresh_ = false; // something was uploaded since the last draw
		std::vector<uint8_t> sharp_;
		SwsContext *sws_ = nullptr;
		int sws_format_ = -1;
		int sws_width_ = 0;
		int sws_height_ = 0;
};

} // namespace fp
