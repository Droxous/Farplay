// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <SDL3/SDL.h>

namespace fp {

// Soft light next to the picture where it doesn't fill the window, instead of black bars:
// what is at the picture's edge goes on beyond it, blurred, dim and fading out. Made on the
// graphics card from a tiny copy of the picture, so it costs next to nothing, and it follows
// the picture with a slight lag, so it doesn't flicker.
class PictureGlow
{
	public:
		explicit PictureGlow(SDL_Renderer *renderer) : renderer_(renderer) {}
		~PictureGlow() { reset(); }
		PictureGlow(const PictureGlow &) = delete;
		PictureGlow &operator=(const PictureGlow &) = delete;

		// Takes a new picture in. picture: the texture, src: the part of it that is shown.
		// Best before anything is drawn to the window: graphics chips of phones have to put a
		// half finished frame aside and fetch it again otherwise.
		void prepare(SDL_Texture *picture, const SDL_FRect &src);
		// Draws the light. at: where in area the picture is shown. strength: 0 to 100.
		void draw(const SDL_FRect &at, const SDL_FRect &area, int strength);
		void reset();
		bool empty() const { return !updated_ns_; }
		// Also with the renderer that works on the processor, for which it is a lot of work
		void allow_software() { software_ = true; }

		// The bars next to the picture (at most two), exposed for tests
		static int bars(const SDL_FRect &at, const SDL_FRect &area, SDL_FRect out[2]);

	private:
		bool usable();
		bool ensure();
		bool update(SDL_Texture *picture, const SDL_FRect &src);
		void bar(const SDL_FRect &rect, const SDL_FRect &at, float inner, float outer);

		SDL_Renderer *renderer_;
		SDL_Texture *steps_[3] = {}; // the picture, smaller and smaller
		SDL_Texture *held_ = nullptr; // the smallest, over the last moments
		SDL_Texture *soft_ = nullptr; // that, enlarged softly
		Uint64 updated_ns_ = 0; // 0 = nothing in it yet
		bool failed_ = false;
		bool software_ = false;
};

} // namespace fp
