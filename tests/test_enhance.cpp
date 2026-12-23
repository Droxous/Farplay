// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// Sharpening and enlarging on the graphics card. Only Windows with Direct3D 11 can do it,
// and its built-in software device (WARP) is enough for that.
#include "test.h"

#include "enhance.h"
#include "sharpen.h"
#include "video_renderer.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <initializer_list>
#include <utility>
#include <vector>

extern "C" {
#include <libavutil/frame.h>
}

using namespace fp;

namespace {

struct CardWindow
{
	SDL_Window *window = nullptr;
	SDL_Renderer *renderer = nullptr;

	CardWindow(int w, int h)
	{
		if(!SDL_InitSubSystem(SDL_INIT_VIDEO))
		{
			SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
			SDL_InitSubSystem(SDL_INIT_VIDEO);
			SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
		}
		SDL_SetHint(SDL_HINT_RENDER_DIRECT3D_THREADSAFE, "1");
		window = SDL_CreateWindow("Farplay test", w, h, SDL_WINDOW_HIDDEN);
		renderer = window ? SDL_CreateRenderer(window, "direct3d11") : nullptr;
		if(window && !renderer)
		{
			SDL_SetHint(SDL_HINT_RENDER_DIRECT3D11_WARP, "1");
			renderer = SDL_CreateRenderer(window, "direct3d11");
			SDL_ResetHint(SDL_HINT_RENDER_DIRECT3D11_WARP);
			if(renderer)
				std::printf("    with Windows' software device\n");
		}
	}
	~CardWindow()
	{
		if(renderer)
			SDL_DestroyRenderer(renderer);
		if(window)
			SDL_DestroyWindow(window);
		SDL_QuitSubSystem(SDL_INIT_VIDEO);
	}
	SDL_Texture *texture(int w, int h, const std::function<uint8_t(int x, int y)> &grey)
	{
		SDL_Surface *surface = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
		for(int y = 0; y < h; y++)
			for(int x = 0; x < w; x++)
			{
				const uint8_t v = grey(x, y);
				((uint32_t *)((uint8_t *)surface->pixels + y * surface->pitch))[x] = 0xff000000u | v * 0x010101u;
			}
		SDL_Texture *out = SDL_CreateTextureFromSurface(renderer, surface);
		SDL_DestroySurface(surface);
		SDL_SetTextureBlendMode(out, SDL_BLENDMODE_NONE);
		SDL_SetTextureScaleMode(out, SDL_SCALEMODE_LINEAR);
		return out;
	}
	void clear()
	{
		SDL_SetRenderDrawColor(renderer, 10, 20, 30, 255);
		SDL_RenderClear(renderer);
	}
	// The green part of what is on the "screen"
	std::vector<uint8_t> pixels(int w, int h)
	{
		std::vector<uint8_t> out((size_t)w * h);
		SDL_Rect all{0, 0, w, h};
		SDL_Surface *surface = SDL_RenderReadPixels(renderer, &all);
		CHECK(surface != nullptr);
		if(!surface)
			return out;
		for(int y = 0; y < h; y++)
			for(int x = 0; x < w; x++)
			{
				Uint8 r = 0, g = 0, b = 0, a = 0;
				SDL_ReadSurfacePixel(surface, x, y, &r, &g, &b, &a);
				out[(size_t)y * w + x] = g;
			}
		SDL_DestroySurface(surface);
		return out;
	}
};

} // namespace

TEST(enhancer_on_the_graphics_card)
{
	const int w = 640, h = 360;
	CardWindow card(w, h);
	if(!card.renderer)
	{
		std::printf("    skipped: no Direct3D 11 renderer here\n");
		if(card.window)
		{
			// Everywhere else it says so and draws nothing
			SDL_Renderer *other = SDL_CreateRenderer(card.window, "software");
			PictureEnhancer enhancer(other);
			CHECK(!enhancer.available());
			CHECK(!enhancer.why_not().empty());
			CHECK(!enhancer.draw(nullptr, SDL_FRect{}, SDL_FRect{}, {}, true));
			SDL_DestroyRenderer(other);
		}
		return;
	}
	PictureEnhancer enhancer(card.renderer);
	CHECK(enhancer.available());
	if(!enhancer.available())
	{
		std::printf("    %s\n", enhancer.why_not().c_str());
		return;
	}
	const SDL_FRect whole{0, 0, (float)w, (float)h};

	// In its own size: the same as sharpening in memory
	auto pattern = [](int x, int y) {
		return (uint8_t)(110 + 60 * std::sin(x * 0.31) * std::cos(y * 0.23) + (x / 40 % 2 ? 25 : 0) + ((x * 7 + y * 13) % 11));
	};
	std::vector<uint8_t> original((size_t)w * h), expected((size_t)w * h);
	for(int y = 0; y < h; y++)
		for(int x = 0; x < w; x++)
			original[(size_t)y * w + x] = pattern(x, y);
	sharpen_plane8(original.data(), w, expected.data(), w, w, h, 60);
	SDL_Texture *picture = card.texture(w, h, pattern);
	card.clear();
	CHECK(enhancer.draw(picture, whole, whole, {60, false}, true));
	std::vector<uint8_t> got = card.pixels(w, h);
	int worst = 0, changed = 0;
	for(int y = 1; y < h - 1; y++)
		for(int x = 1; x < w - 1; x++)
		{
			const size_t i = (size_t)y * w + x;
			if(std::abs(expected[i] - original[i]) < 32) // the limit differs a little, see enhance.cpp
				worst = std::max(worst, std::abs(got[i] - expected[i]));
			changed += got[i] != original[i];
		}
	std::printf("    at most %d of 255 away from sharpening in memory\n", worst);
	CHECK(worst <= 2);
	CHECK(changed > w * h / 4);
	SDL_DestroyTexture(picture);

	// Drawing by the renderer around it comes out as ever, and a result is used again
	picture = card.texture(w, h, [](int, int) { return (uint8_t)200; });
	for(bool fresh : {true, false, false})
	{
		card.clear();
		const SDL_FRect before{10, 10, 40, 40}, after{100, 10, 40, 40}, middle{200, 100, 160, 90};
		SDL_SetRenderDrawColor(card.renderer, 0, 90, 0, 255);
		SDL_RenderFillRect(card.renderer, &before);
		CHECK(enhancer.draw(picture, whole, middle, {40, true}, fresh));
		SDL_SetRenderDrawColor(card.renderer, 0, 250, 0, 255);
		SDL_RenderFillRect(card.renderer, &after);
		got = card.pixels(w, h);
		CHECK_NEAR(got[(size_t)30 * w + 30], 90, 1);
		CHECK_NEAR(got[(size_t)30 * w + 120], 250, 1);
		CHECK_NEAR(got[(size_t)140 * w + 280], 200, 1);
		CHECK_NEAR(got[(size_t)101 * w + 201], 200, 1);
		CHECK_NEAR(got[(size_t)140 * w + 199], 20, 1);
		CHECK_NEAR(got[(size_t)5 * w + 5], 20, 1);
	}
	SDL_DestroyTexture(picture);

	// Enlarged four times: a slanted edge is thinner than with smooth scaling, in the same
	// place, without steps and without anything brighter or darker beside it
	const int sw = w / 4, sh = h / 4;
	auto edge = [&](int x, int y) {
		const double d = (x + 0.5) - (sw * 0.35 + (y + 0.5) * 0.35);
		return (uint8_t)std::lrint(60 + 140 * std::clamp(d + 0.5, 0.0, 1.0));
	};
	picture = card.texture(sw, sh, edge);
	const SDL_FRect small{0, 0, (float)sw, (float)sh};
	struct Edge
	{
		double width = 0, offset = 0, wobble = 0;
		int least = 255, most = 0;
	};
	auto measure = [&](const std::vector<uint8_t> &out) {
		Edge e;
		int rows = 0;
		double squares = 0;
		for(int y = 20; y < h - 20; y++)
		{
			// Where the row crosses a quarter, half and three quarters of the way up
			double at[3] = {-1, -1, -1};
			for(int x = 1; x < w; x++)
			{
				const double a = out[(size_t)y * w + x - 1], b = out[(size_t)y * w + x];
				e.least = std::min(e.least, (int)b);
				e.most = std::max(e.most, (int)b);
				for(int i = 0; i < 3; i++)
				{
					const double level = 60 + 35.0 * (i + 1);
					if(at[i] < 0 && a < level && b >= level)
						at[i] = x - 0.5 + (level - a) / (b - a);
				}
			}
			const double off = at[1] - (w * 0.35 + (y + 0.5) * 0.35);
			e.width += at[2] - at[0];
			e.offset += off;
			squares += off * off;
			rows++;
		}
		e.width /= rows;
		e.offset /= rows;
		e.wobble = std::sqrt(std::max(0.0, squares / rows - e.offset * e.offset));
		return e;
	};
	card.clear();
	SDL_RenderTexture(card.renderer, picture, &small, &whole);
	const Edge smooth = measure(card.pixels(w, h));
	card.clear();
	CHECK(enhancer.draw(picture, small, whole, {0, true}, true));
	const Edge better = measure(card.pixels(w, h));
	std::printf("    edge %.2f px wide instead of %.2f, steps %.2f px instead of %.2f, moved by %.2f px, %d to %d\n",
		better.width, smooth.width, better.wobble, smooth.wobble, better.offset - smooth.offset, better.least, better.most);
	CHECK(better.width < smooth.width * 0.95);
	CHECK(better.wobble < smooth.wobble * 1.05);
	CHECK(std::fabs(better.offset - smooth.offset) < 0.3);
	CHECK(better.least >= 59 && better.most <= 201);

	// A cut-out of the picture (zoom) shows the same as the renderer's own drawing would
	const SDL_FRect part{20, 11.25f, 120, 67.5f};
	card.clear();
	SDL_RenderTexture(card.renderer, picture, &part, &whole);
	std::vector<uint8_t> plain = card.pixels(w, h);
	card.clear();
	CHECK(enhancer.draw(picture, part, whole, {0, true}, true));
	got = card.pixels(w, h);
	double difference = 0;
	for(size_t i = 0; i < got.size(); i++)
		difference += std::abs(got[i] - plain[i]);
	CHECK(difference / (double)got.size() < 1.5);
	SDL_DestroyTexture(picture);

	// The kind of picture a decoder makes: its colours are the ones the renderer gives it
	std::vector<uint8_t> video(320 * 180 * 3 / 2);
	std::fill(video.begin(), video.begin() + 320 * 180, (uint8_t)168);
	for(size_t i = 320 * 180; i < video.size(); i++)
		video[i] = i % 2 ? 170 : 110;
	SDL_PropertiesID props = SDL_CreateProperties();
	SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_NV12);
	SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, 320);
	SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, 180);
	SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STATIC);
	SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER, SDL_COLORSPACE_BT709_LIMITED);
	picture = SDL_CreateTextureWithProperties(card.renderer, props);
	SDL_DestroyProperties(props);
	if(!picture)
		std::printf("    no textures of the kind decoders make here: %s\n", SDL_GetError());
	else
	{
		SDL_SetTextureBlendMode(picture, SDL_BLENDMODE_NONE);
		CHECK(SDL_UpdateNVTexture(picture, nullptr, video.data(), 320, video.data() + 320 * 180, 320));
		const SDL_FRect all{0, 0, 320, 180};
		card.clear();
		SDL_RenderTexture(card.renderer, picture, &all, &whole);
		plain = card.pixels(w, h);
		card.clear();
		CHECK(enhancer.draw(picture, all, whole, {50, true}, true));
		got = card.pixels(w, h);
		CHECK(plain[(size_t)100 * w + 300] > 100);
		CHECK_NEAR(plain[(size_t)100 * w + 300], got[(size_t)100 * w + 300], 1);
		SDL_DestroyTexture(picture);
	}
	enhancer.reset();
	CHECK(enhancer.available());
}

// The same light as in test_extras.cpp, by way of a real graphics driver and a video picture
TEST(glow_on_the_graphics_card)
{
	constexpr int w = 1000, h = 450;
	SDL_Window *window = nullptr;
	SDL_Renderer *renderer = nullptr;
	{
		CardWindow card(w, h);
		std::swap(window, card.window);
		std::swap(renderer, card.renderer);
		SDL_InitSubSystem(SDL_INIT_VIDEO); // the one it is about to give back
	}
	if(!renderer)
	{
		SDL_DestroyWindow(window);
		window = SDL_CreateWindow("Farplay test", w, h, SDL_WINDOW_HIDDEN | SDL_WINDOW_OPENGL);
		renderer = window ? SDL_CreateRenderer(window, "opengl") : nullptr;
	}
	if(renderer)
	{
		std::printf("    with %s\n", SDL_GetRendererName(renderer));
		AVFrame *frame = av_frame_alloc();
		frame->format = AV_PIX_FMT_NV12;
		frame->width = 1280;
		frame->height = 720;
		CHECK(av_frame_get_buffer(frame, 0) == 0);
		for(int y = 0; y < 720; y++)
			std::fill_n(frame->data[0] + y * frame->linesize[0], 1280, (uint8_t)180);
		for(int y = 0; y < 360; y++)
			std::fill_n(frame->data[1] + y * frame->linesize[1], 1280, (uint8_t)128);
		VideoRenderer video(renderer);
		const SDL_FRect area{0, 0, w, h};
		auto grey_at = [&](std::initializer_list<int> columns) {
			video.upload(frame);
			video.prepare(area, AspectMode::Fit);
			CHECK(SDL_GetRenderTarget(renderer) == nullptr);
			SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
			SDL_RenderClear(renderer);
			video.draw(area, AspectMode::Fit);
			std::vector<int> out;
			SDL_Surface *shown = SDL_RenderReadPixels(renderer, nullptr);
			for(int x : columns)
			{
				Uint8 r = 0, g = 0, b = 0, a = 0;
				SDL_ReadSurfacePixel(shown, x, 200, &r, &g, &b, &a);
				CHECK(std::abs(r - g) < 4 && std::abs(g - b) < 4);
				out.push_back(g);
			}
			SDL_DestroySurface(shown);
			SDL_RenderPresent(renderer);
			return out;
		};
		const std::vector<int> without = grey_at({5, 95, 500, 905, 995});
		CHECK(without[0] == 0 && without[1] == 0 && without[3] == 0 && without[4] == 0);
		video.set_glow(100);
		grey_at({0});
		const std::vector<int> with = grey_at({5, 95, 500, 905, 995});
		// The picture is what it was; the light is dimmer than it and fades out evenly on both sides
		CHECK_EQ(with[2], without[2]);
		CHECK(with[1] < with[2] && with[1] > with[2] / 2);
		CHECK(with[0] > 5 && with[0] < with[1] / 2);
		CHECK(std::abs(with[1] - with[3]) < 4 && std::abs(with[0] - with[4]) < 4);
		// A device that lost everything starts anew
		video.graphics_reset();
		const std::vector<int> again = grey_at({95, 500});
		CHECK(std::abs(again[0] - with[1]) < 4);
		av_frame_free(&frame);
	}
	else
		std::printf("    skipped: no graphics driver here (%s)\n", SDL_GetError());
	SDL_DestroyRenderer(renderer);
	SDL_DestroyWindow(window);
	SDL_QuitSubSystem(SDL_INIT_VIDEO);
}
