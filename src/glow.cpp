// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "glow.h"
#include "log.h"

#include <algorithm>
#include <cmath>

namespace fp {

namespace {

// Each is a quarter of the one before, about as far as smooth shrinking goes in one step
struct Size { int w, h; };
constexpr Size kSteps[3] = {{384, 216}, {96, 54}, {24, 14}};
constexpr Size kSoft = {96, 56};
constexpr double kLagMs = 120;
// Brightness next to the picture and at the window's edge, at full strength
constexpr float kInner = 0.9f, kOuter = 0.16f;

} // namespace

int PictureGlow::bars(const SDL_FRect &at, const SDL_FRect &area, SDL_FRect out[2])
{
	int count = 0;
	const float left = at.x - area.x, right = area.x + area.w - (at.x + at.w);
	const float top = at.y - area.y, bottom = area.y + area.h - (at.y + at.h);
	// Half a pixel is rounding, not a bar
	if(left > 1 || right > 1)
	{
		if(left > 1)
			out[count++] = SDL_FRect{area.x, area.y, left, area.h};
		if(right > 1)
			out[count++] = SDL_FRect{at.x + at.w, area.y, right, area.h};
	}
	else if(top > 1 || bottom > 1)
	{
		if(top > 1)
			out[count++] = SDL_FRect{area.x, area.y, area.w, top};
		if(bottom > 1)
			out[count++] = SDL_FRect{area.x, at.y + at.h, area.w, bottom};
	}
	return count;
}

void PictureGlow::reset()
{
	for(SDL_Texture *&step : steps_)
	{
		SDL_DestroyTexture(step);
		step = nullptr;
	}
	SDL_DestroyTexture(held_);
	SDL_DestroyTexture(soft_);
	held_ = soft_ = nullptr;
	updated_ns_ = 0;
	failed_ = false;
}

bool PictureGlow::usable()
{
	if(failed_)
		return false;
	const char *name = SDL_GetRendererName(renderer_);
	if(!software_ && name && SDL_strcmp(name, SDL_SOFTWARE_RENDERER) == 0)
		return false;
	// With HDR output brightness is counted differently, and these would come out wrong
	return SDL_GetNumberProperty(SDL_GetRendererProperties(renderer_), SDL_PROP_RENDERER_OUTPUT_COLORSPACE_NUMBER, SDL_COLORSPACE_SRGB) == SDL_COLORSPACE_SRGB;
}

bool PictureGlow::ensure()
{
	auto make = [this](SDL_Texture *&texture, const Size &size, SDL_BlendMode blend) {
		if(texture)
			return true;
		texture = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, size.w, size.h);
		return texture && SDL_SetTextureBlendMode(texture, blend) && SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);
	};
	return make(steps_[0], kSteps[0], SDL_BLENDMODE_NONE) && make(steps_[1], kSteps[1], SDL_BLENDMODE_NONE)
		&& make(steps_[2], kSteps[2], SDL_BLENDMODE_BLEND) && make(held_, kSteps[2], SDL_BLENDMODE_BLEND) && make(soft_, kSoft, SDL_BLENDMODE_NONE);
}

bool PictureGlow::update(SDL_Texture *picture, const SDL_FRect &src)
{
	if(!SDL_SetRenderTarget(renderer_, steps_[0]) || !SDL_RenderTexture(renderer_, picture, &src, nullptr))
		return false;
	for(int i = 1; i < 3; i++)
		if((i == 2 && !SDL_SetTextureAlphaModFloat(steps_[2], 1.0f))
			|| !SDL_SetRenderTarget(renderer_, steps_[i]) || !SDL_RenderTexture(renderer_, steps_[i - 1], nullptr, nullptr))
			return false;
	// The newest picture only counts for a part, as big as the time since the last one is long
	const Uint64 now = SDL_GetTicksNS();
	const double passed = updated_ns_ ? (double)(now - updated_ns_) / 1e6 : 1e9;
	const float part = (float)std::clamp(1.0 - std::exp(-passed / kLagMs), 0.1, 1.0);
	if(!SDL_SetTextureAlphaModFloat(steps_[2], part) || !SDL_SetRenderTarget(renderer_, held_)
		|| !SDL_RenderTexture(renderer_, steps_[2], nullptr, nullptr))
		return false;
	updated_ns_ = now;
	// Enlarged so much, single points would show as squares and rhombs. The average of four
	// copies a little apart has none. Each is a bit too large, so that none leaves an edge free.
	if(!SDL_SetRenderTarget(renderer_, soft_))
		return false;
	const float by = (float)kSoft.w / kSteps[2].w * 0.5f;
	for(int i = 0; i < 4; i++)
	{
		const SDL_FRect to{(i & 1 ? 0 : -2 * by), (i & 2 ? 0 : -2 * by), kSoft.w + 2 * by, kSoft.h + 2 * by};
		if(!SDL_SetTextureAlphaModFloat(held_, 1.0f / (float)(i + 1)) || !SDL_RenderTexture(renderer_, held_, nullptr, &to))
			return false;
	}
	return true;
}

void PictureGlow::bar(const SDL_FRect &rect, const SDL_FRect &at, float inner, float outer)
{
	// Mirrored at the picture's edge, so that the light goes on where the picture ends
	auto corner = [&](float x, float y) {
		SDL_Vertex v = {};
		v.position = SDL_FPoint{x, y};
		float u = (x - at.x) / at.w, w = (y - at.y) / at.h;
		const float beyond = std::max({-u, u - 1, -w, w - 1, 0.0f});
		u = u < 0 ? -u : u > 1 ? 2 - u : u;
		w = w < 0 ? -w : w > 1 ? 2 - w : w;
		v.tex_coord = SDL_FPoint{std::clamp(u, 0.0f, 1.0f), std::clamp(w, 0.0f, 1.0f)};
		const float light = beyond > 0 ? outer : inner;
		v.color = SDL_FColor{light, light, light, 1};
		return v;
	};
	const float r = rect.x + rect.w, b = rect.y + rect.h;
	const SDL_Vertex vertices[4] = {corner(rect.x, rect.y), corner(r, rect.y), corner(r, b), corner(rect.x, b)};
	const int order[6] = {0, 1, 2, 0, 2, 3};
	SDL_RenderGeometry(renderer_, soft_, vertices, 4, order, 6);
}

void PictureGlow::prepare(SDL_Texture *picture, const SDL_FRect &src)
{
	if(!picture || !usable())
		return;
	SDL_Texture *before = SDL_GetRenderTarget(renderer_);
	const bool ok = ensure() && update(picture, src);
	if(!SDL_SetRenderTarget(renderer_, before) || !ok)
	{
		LOGW("No glow around the picture: %s", SDL_GetError());
		reset();
		failed_ = true;
	}
}

void PictureGlow::draw(const SDL_FRect &at, const SDL_FRect &area, int strength)
{
	SDL_FRect found[2];
	const int count = strength > 0 && updated_ns_ && at.w >= 1 && at.h >= 1 ? bars(at, area, found) : 0;
	const float light = (float)std::min(strength, 100) / 100.0f;
	for(int i = 0; i < count; i++)
		bar(found[i], at, kInner * light, kOuter * light);
}

} // namespace fp
