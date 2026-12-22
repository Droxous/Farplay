// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <SDL3/SDL.h>

#include <memory>
#include <string>

namespace fp {

// Makes a picture that is on the graphics card crisper, and enlarges it better than the
// usual smooth scaling, all without it leaving the card: on Windows with Direct3D 11.
// It draws with the renderer's own device, in between what the renderer draws.
class PictureEnhancer
{
	public:
		explicit PictureEnhancer(SDL_Renderer *renderer);
		~PictureEnhancer();
		PictureEnhancer(const PictureEnhancer &) = delete;
		PictureEnhancer &operator=(const PictureEnhancer &) = delete;

		struct Options
		{
			int sharpen = 0;      // 0..100
			bool upscale = false; // edges stay smooth and thin when the picture is enlarged
			bool operator==(const Options &o) const { return sharpen == o.sharpen && upscale == o.upscale; }
		};

		// Whether it can be used here. Prepares what is needed the first time.
		bool available();
		// Why not, in a few words
		const std::string &why_not() const { return why_; }

		// Draws the part src of the picture into dst of the window (dst is moved onto whole
		// pixels). fresh: the texture has something new in it since the last time; without
		// that the result of last time is used again. False if it couldn't be done: nothing
		// was drawn then, and available() is false from here on.
		bool draw(SDL_Texture *picture, const SDL_FRect &src, const SDL_FRect &dst, const Options &options, bool fresh);
		// Lets go of everything on the graphics card, such as after the device was lost
		void reset();

	private:
		struct Card;
		std::unique_ptr<Card> card_;
		[[maybe_unused]] SDL_Renderer *renderer_;
		std::string why_;
		bool failed_ = false;
};

} // namespace fp
