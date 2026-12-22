// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "screenshot.h"
#include "util.h"

#include <SDL3/SDL.h>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cmath>
#include <vector>

namespace fp {

namespace {

// Brings a row of an HDR10 picture (PQ curve, BT.2020 colours) into the range and colours
// of an ordinary image file. White of ordinary brightness stays white, what is brighter is
// eased into the little room that is left above it.
class HdrToSdr
{
	public:
		HdrToSdr() : light_(4096), srgb_(4097)
		{
			for(size_t i = 0; i < light_.size(); i++)
			{
				const double m1 = 2610.0 / 16384, m2 = 2523.0 / 32, c1 = 3424.0 / 4096, c2 = 2413.0 / 128, c3 = 2392.0 / 128;
				double e = std::pow((double)i / (double)(light_.size() - 1), 1.0 / m2);
				double nits = 10000.0 * std::pow(std::max(e - c1, 0.0) / (c2 - c3 * e), 1.0 / m1);
				light_[i] = (float)(nits / kWhiteNits);
			}
			for(size_t i = 0; i < srgb_.size(); i++)
			{
				double v = (double)i / (double)(srgb_.size() - 1);
				v = v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055;
				srgb_[i] = (uint8_t)std::lround(std::clamp(v, 0.0, 1.0) * 255.0);
			}
		}

		void row(const uint16_t *in, uint8_t *out, int width) const
		{
			for(int x = 0; x < width; x++, in += 3, out += 3)
			{
				float r = light_[in[0] >> 4], g = light_[in[1] >> 4], b = light_[in[2] >> 4];
				const float peak = std::max({r, g, b});
				const float knee = 0.75f;
				if(peak > knee)
				{
					float scale = (knee + (1.0f - knee) * (1.0f - std::exp((knee - peak) / (1.0f - knee)))) / peak;
					r *= scale;
					g *= scale;
					b *= scale;
				}
				out[0] = encode(1.6605f * r - 0.5876f * g - 0.0728f * b);
				out[1] = encode(-0.1246f * r + 1.1329f * g - 0.0083f * b);
				out[2] = encode(-0.0182f * r - 0.1006f * g + 1.1187f * b);
			}
		}

	private:
		uint8_t encode(float v) const { return srgb_[(size_t)(std::clamp(v, 0.0f, 1.0f) * (float)(srgb_.size() - 1) + 0.5f)]; }

		static constexpr double kWhiteNits = 203.0;
		std::vector<float> light_;   // PQ value -> light, 1 = ordinary white
		std::vector<uint8_t> srgb_;  // light -> value in the file
};

} // namespace

bool save_frame_png(const AVFrame *frame, const std::string &path, std::string &error)
{
	if(!frame || frame->width <= 0 || frame->height <= 0 || !frame->data[0])
	{
		error = "There is no picture yet";
		return false;
	}
	const bool hdr = frame->color_trc == AVCOL_TRC_SMPTE2084;
	SwsContext *sws = sws_getContext(frame->width, frame->height, (AVPixelFormat)frame->format,
		frame->width, frame->height, hdr ? AV_PIX_FMT_RGB48 : AV_PIX_FMT_RGB24, SWS_BILINEAR, nullptr, nullptr, nullptr);
	if(!sws)
	{
		error = "This picture format can't be converted";
		return false;
	}
	// The consoles send BT.709 (BT.2020 for HDR); without being told, the converter assumes BT.601
	int matrix = frame->colorspace == AVCOL_SPC_BT2020_NCL || frame->colorspace == AVCOL_SPC_BT2020_CL ? SWS_CS_BT2020
		: frame->colorspace == AVCOL_SPC_SMPTE170M || frame->colorspace == AVCOL_SPC_BT470BG ? SWS_CS_ITU601
		: SWS_CS_ITU709;
	int full_range = frame->color_range == AVCOL_RANGE_JPEG ? 1 : 0;
	sws_setColorspaceDetails(sws, sws_getCoefficients(matrix), full_range, sws_getCoefficients(SWS_CS_ITU709), 1, 0, 1 << 16, 1 << 16);

	SDL_Surface *surface = SDL_CreateSurface(frame->width, frame->height, SDL_PIXELFORMAT_RGB24);
	if(!surface)
	{
		sws_freeContext(sws);
		error = SDL_GetError();
		return false;
	}
	uint8_t *dst[4] = {(uint8_t *)surface->pixels, nullptr, nullptr, nullptr};
	int dst_stride[4] = {surface->pitch, 0, 0, 0};
	std::vector<uint16_t> deep;
	if(hdr)
	{
		// The converter works in blocks and may write a little past the end of a row
		const size_t stride = ((size_t)frame->width * 3 + 63) & ~(size_t)31;
		deep.resize(stride * (size_t)frame->height);
		dst[0] = (uint8_t *)deep.data();
		dst_stride[0] = (int)(stride * sizeof(uint16_t));
	}
	sws_scale(sws, frame->data, frame->linesize, 0, frame->height, dst, dst_stride);
	if(hdr)
	{
		const HdrToSdr convert;
		for(int y = 0; y < frame->height; y++)
			convert.row(deep.data() + (size_t)y * (size_t)dst_stride[0] / sizeof(uint16_t),
				(uint8_t *)surface->pixels + (size_t)y * (size_t)surface->pitch, frame->width);
	}
	sws_freeContext(sws);

	bool ok = SDL_SavePNG(surface, path.c_str());
	if(!ok)
		error = SDL_GetError();
	SDL_DestroySurface(surface);
	return ok;
}

namespace {

std::string capture_folder(SDL_Folder folder, const char *fallback, bool create = true)
{
	std::string dir;
	if(const char *base = SDL_GetUserFolder(folder))
		dir = std::string(base) + "Farplay/";
	else
		dir = pref_path() + fallback + "/";
	if(create && !SDL_CreateDirectory(dir.c_str()))
	{
		dir = pref_path() + fallback + "/";
		if(!SDL_CreateDirectory(dir.c_str()))
			return std::string();
	}
	return dir;
}

std::string next_capture_path(SDL_Folder folder, const char *fallback, const char *extension)
{
	std::string dir = capture_folder(folder, fallback);
	if(dir.empty())
		return dir;
	SDL_Time now = 0;
	SDL_DateTime dt = {};
	SDL_GetCurrentTime(&now);
	SDL_TimeToDateTime(now, &dt, true);
	char name[96];
	SDL_snprintf(name, sizeof(name), "Farplay %04d-%02d-%02d %02d.%02d.%02d", dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second);
	std::string path = dir + name + extension;
	// More than one in the same second
	for(int n = 2; n < 100 && SDL_GetPathInfo(path.c_str(), nullptr); n++)
		path = dir + name + " (" + std::to_string(n) + ")" + extension;
	return path;
}

} // namespace

std::string next_screenshot_path()
{
	return next_capture_path(SDL_FOLDER_PICTURES, "screenshots", ".png");
}

std::string next_video_path()
{
	return next_capture_path(SDL_FOLDER_VIDEOS, "videos", ".mkv");
}

std::string video_folder(bool create)
{
	return capture_folder(SDL_FOLDER_VIDEOS, "videos", create);
}

} // namespace fp
