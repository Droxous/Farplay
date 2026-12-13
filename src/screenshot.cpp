// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "screenshot.h"
#include "util.h"

#include <SDL3/SDL.h>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace fp {

bool save_frame_png(const AVFrame *frame, const std::string &path, std::string &error)
{
	if(!frame || frame->width <= 0 || frame->height <= 0 || !frame->data[0])
	{
		error = "There is no picture yet";
		return false;
	}
	SwsContext *sws = sws_getContext(frame->width, frame->height, (AVPixelFormat)frame->format,
		frame->width, frame->height, AV_PIX_FMT_RGB24, SWS_BILINEAR, nullptr, nullptr, nullptr);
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
	sws_scale(sws, frame->data, frame->linesize, 0, frame->height, dst, dst_stride);
	sws_freeContext(sws);

	bool ok = SDL_SavePNG(surface, path.c_str());
	if(!ok)
		error = SDL_GetError();
	SDL_DestroySurface(surface);
	return ok;
}

namespace {

std::string capture_folder(SDL_Folder folder, const char *fallback)
{
	std::string dir;
	if(const char *base = SDL_GetUserFolder(folder))
		dir = std::string(base) + "Farplay/";
	else
		dir = pref_path() + fallback + "/";
	if(!SDL_CreateDirectory(dir.c_str()))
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

std::string video_folder()
{
	return capture_folder(SDL_FOLDER_VIDEOS, "videos");
}

} // namespace fp
