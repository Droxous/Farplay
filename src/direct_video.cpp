// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "direct_video.h"

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
}

// Only where FFmpeg was built with Direct3D 11 decoding
#if defined(_WIN32) && __has_include(<libavutil/hwcontext_d3d11va.h>)
#define FARPLAY_DIRECT_VIDEO 1
// In this order: the Windows headers refuse d3d10.h ahead of d3d10_1.h, which d3d11.h brings along
#include <d3d10_1.h>
#include <d3d11.h>
extern "C" {
#include <libavutil/hwcontext_d3d11va.h>
}
#endif

namespace fp {

// Linux and Android have files of their own
#if !defined(__linux__)

namespace {

bool refuse(std::string *why, const char *reason)
{
	if(why)
		*why = reason;
	return false;
}

SDL_PixelFormat picture_format(const AVFrame *frame)
{
	const AVHWFramesContext *frames = (const AVHWFramesContext *)frame->hw_frames_ctx->data;
	switch(frames->sw_format)
	{
		case AV_PIX_FMT_NV12: return SDL_PIXELFORMAT_NV12;
		case AV_PIX_FMT_P010LE: return SDL_PIXELFORMAT_P010;
		default: return SDL_PIXELFORMAT_UNKNOWN;
	}
}

bool renderer_draws(SDL_Renderer *renderer, SDL_PixelFormat format)
{
	const SDL_PixelFormat *formats = (const SDL_PixelFormat *)SDL_GetPointerProperty(
		SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_TEXTURE_FORMATS_POINTER, nullptr);
	for(; formats && *formats != SDL_PIXELFORMAT_UNKNOWN; formats++)
		if(*formats == format)
			return true;
	return false;
}

} // namespace

void direct_video_prepare_window(bool)
{
}

void direct_video_decoded(AVFrame *, AVBufferRef *)
{
}

bool direct_video_readable(const AVBufferRef *)
{
	return true;
}

#if defined(FARPLAY_DIRECT_VIDEO)

bool direct_video_frame(const AVFrame *frame)
{
	return frame && frame->format == AV_PIX_FMT_D3D11 && frame->data[0] && frame->hw_frames_ctx;
}

bool direct_video_target(const AVFrame *frame, DirectTarget &target)
{
	if(!direct_video_frame(frame) || frame->width % 2 || frame->height % 2)
		return false;
	target = DirectTarget();
	target.format = picture_format(frame);
	target.width = frame->width;
	target.height = frame->height;
	return target.format != SDL_PIXELFORMAT_UNKNOWN;
}

namespace {

ID3D11Device *renderer_device(SDL_Renderer *renderer)
{
	if(!renderer)
		return nullptr;
	return (ID3D11Device *)SDL_GetPointerProperty(SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_D3D11_DEVICE_POINTER, nullptr);
}

} // namespace

AVBufferRef *direct_video_device(SDL_Renderer *renderer, bool, std::string *why)
{
	auto no = [why](const char *reason) -> AVBufferRef * {
		refuse(why, reason);
		return nullptr;
	};
	// HDR pictures that can't be drawn as they are take the way through memory by themselves
	if(!renderer_draws(renderer, SDL_PIXELFORMAT_NV12))
		return no("the renderer can't draw the kind of picture the graphics card decodes");
	ID3D11Device *device = renderer_device(renderer);
	if(!device)
		return no("the app isn't drawing with Direct3D 11");
	// The decoder works on a thread of its own while the main thread draws. A device
	// made for one thread only can't be turned into one for two.
	if(device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED)
		return no("the graphics device was set up for a single thread");
	// It has to be told that it is used from more than one
	ID3D10Multithread *multithread = nullptr;
	if(FAILED(device->QueryInterface(__uuidof(ID3D10Multithread), (void **)&multithread)) || !multithread)
		return no("the graphics device can't be shared between drawing and decoding");
	multithread->SetMultithreadProtected(TRUE);
	multithread->Release();

	AVBufferRef *ref = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
	if(!ref)
		return no("out of memory");
	AVD3D11VADeviceContext *hw = (AVD3D11VADeviceContext *)((AVHWDeviceContext *)ref->data)->hwctx;
	// After a lost device SDL unloads Direct3D and loads it again, while FFmpeg still has the
	// old device in hand. Pinned, the code of both stays where it is.
	HMODULE pinned = nullptr;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, L"d3d11.dll", &pinned);
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, L"dxgi.dll", &pinned);
	// FFmpeg releases the device when the last reference to this context goes
	device->AddRef();
	hw->device = device;
	if(av_hwdevice_ctx_init(ref) < 0)
	{
		av_buffer_unref(&ref);
		return no("the graphics device the app draws with offers no video decoding");
	}
	return ref;
}

bool direct_video_copy(SDL_Renderer *renderer, SDL_Texture *texture, const AVFrame *frame)
{
	if(!renderer || !texture || !direct_video_frame(frame) || frame->width <= 0 || frame->height <= 0)
		return false;
	AVHWFramesContext *frames = (AVHWFramesContext *)frame->hw_frames_ctx->data;
	if(!frames->device_ctx || frames->device_ctx->type != AV_HWDEVICE_TYPE_D3D11VA)
		return false;
	AVD3D11VADeviceContext *hw = (AVD3D11VADeviceContext *)frames->device_ctx->hwctx;
	// A copy on the graphics card only works within one device
	if(!hw || !hw->device_context || !hw->lock || !hw->unlock || hw->device != renderer_device(renderer))
		return false;
	ID3D11Texture2D *target = (ID3D11Texture2D *)SDL_GetPointerProperty(SDL_GetTextureProperties(texture),
		SDL_PROP_TEXTURE_D3D11_TEXTURE_POINTER, nullptr);
	ID3D11Texture2D *source = (ID3D11Texture2D *)frame->data[0];
	const UINT slice = (UINT)(uintptr_t)frame->data[1];
	if(!target)
		return false;

	// The copy itself reports nothing when it can't be done, so what could go wrong is
	// looked at before: the same kind of picture, and room for it on both sides
	D3D11_TEXTURE2D_DESC from = {};
	D3D11_TEXTURE2D_DESC to = {};
	source->GetDesc(&from);
	target->GetDesc(&to);
	const UINT width = (UINT)frame->width;
	const UINT height = (UINT)frame->height;
	if(from.Format != to.Format || slice >= from.ArraySize || from.Width < width || from.Height < height
		|| to.Width != width || to.Height != height || width % 2 || height % 2)
		return false;

	// The decoder's picture has a few rows more than are shown; only the visible part is taken
	D3D11_BOX box;
	box.left = 0;
	box.top = 0;
	box.front = 0;
	box.right = width;
	box.bottom = height;
	box.back = 1;
	// Whatever the renderer still has queued for this texture comes first
	SDL_FlushRenderer(renderer);
	hw->lock(hw->lock_ctx);
	hw->device_context->CopySubresourceRegion(target, 0, 0, 0, 0, source, slice, &box);
	hw->unlock(hw->lock_ctx);
	return true;
}

#elif defined(__APPLE__)

bool direct_video_frame(const AVFrame *frame)
{
	return frame && frame->format == AV_PIX_FMT_VIDEOTOOLBOX && frame->data[3] && frame->hw_frames_ctx;
}

AVBufferRef *direct_video_device(SDL_Renderer *renderer, bool hdr, std::string *why)
{
	const char *name = renderer ? SDL_GetRendererName(renderer) : nullptr;
	if(!name || SDL_strcmp(name, "metal") != 0)
	{
		refuse(why, "the app isn't drawing with Metal");
		return nullptr;
	}
	if(!renderer_draws(renderer, hdr ? SDL_PIXELFORMAT_P010 : SDL_PIXELFORMAT_NV12))
	{
		refuse(why, "the renderer can't draw the kind of picture the graphics chip decodes");
		return nullptr;
	}
	AVBufferRef *device = nullptr;
	if(av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_VIDEOTOOLBOX, nullptr, nullptr, 0) < 0)
	{
		refuse(why, "the system offers no video decoding");
		return nullptr;
	}
	return device;
}

bool direct_video_target(const AVFrame *frame, DirectTarget &target)
{
	if(!direct_video_frame(frame) || frame->width % 2 || frame->height % 2)
		return false;
	target = DirectTarget();
	target.format = picture_format(frame);
	target.width = frame->width;
	target.height = frame->height;
	target.pixelbuffer = frame->data[3]; // a CVPixelBufferRef
	return target.format != SDL_PIXELFORMAT_UNKNOWN;
}

bool direct_video_copy(SDL_Renderer *renderer, SDL_Texture *texture, const AVFrame *frame)
{
	// Nothing to put anywhere: the texture was made around the picture
	return renderer && texture && direct_video_frame(frame);
}

#else

bool direct_video_frame(const AVFrame *)
{
	return false;
}

AVBufferRef *direct_video_device(SDL_Renderer *, bool, std::string *why)
{
	refuse(why, "it isn't supported on this system");
	return nullptr;
}

bool direct_video_target(const AVFrame *, DirectTarget &)
{
	return false;
}

bool direct_video_copy(SDL_Renderer *, SDL_Texture *, const AVFrame *)
{
	return false;
}

#endif

#endif // not Linux

} // namespace fp
