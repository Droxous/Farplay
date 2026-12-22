// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "video_renderer.h"
#include "direct_video.h"
#include "log.h"
#include "sharpen.h"

extern "C" {
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <cstring>

namespace fp {

namespace {

SDL_Colorspace frame_colorspace(const AVFrame *frame)
{
	bool full = frame->color_range == AVCOL_RANGE_JPEG;
	if(frame->color_trc == AVCOL_TRC_SMPTE2084)
	{
		return (SDL_Colorspace)SDL_DEFINE_COLORSPACE(SDL_COLOR_TYPE_YCBCR,
			full ? SDL_COLOR_RANGE_FULL : SDL_COLOR_RANGE_LIMITED,
			SDL_COLOR_PRIMARIES_BT2020, SDL_TRANSFER_CHARACTERISTICS_PQ,
			SDL_MATRIX_COEFFICIENTS_BT2020_NCL, SDL_CHROMA_LOCATION_LEFT);
	}
	bool bt601 = frame->colorspace == AVCOL_SPC_BT470BG || frame->colorspace == AVCOL_SPC_SMPTE170M;
	if(bt601)
		return full ? SDL_COLORSPACE_BT601_FULL : SDL_COLORSPACE_BT601_LIMITED;
	return full ? SDL_COLORSPACE_BT709_FULL : SDL_COLORSPACE_BT709_LIMITED;
}

} // namespace

VideoRenderer::VideoRenderer(SDL_Renderer *renderer) : renderer_(renderer), enhancer_(renderer)
{
	const SDL_PixelFormat *formats = (const SDL_PixelFormat *)SDL_GetPointerProperty(
		SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_TEXTURE_FORMATS_POINTER, nullptr);
	for(; formats && *formats != SDL_PIXELFORMAT_UNKNOWN; formats++)
	{
		if(*formats == SDL_PIXELFORMAT_P010)
			supports_p010_ = true;
		if(*formats == SDL_PIXELFORMAT_NV12)
			supports_nv12_ = true;
	}
}

VideoRenderer::~VideoRenderer()
{
	reset();
	if(sws_)
		sws_freeContext(sws_);
}

void VideoRenderer::reset()
{
	if(texture_)
		SDL_DestroyTexture(texture_);
	texture_ = nullptr;
	format_ = SDL_PIXELFORMAT_UNKNOWN;
	colorspace_ = SDL_COLORSPACE_UNKNOWN;
	width_ = height_ = 0;
	has_picture_ = false;
	fresh_ = true;
}

void VideoRenderer::graphics_reset()
{
	reset();
	enhancer_.reset();
}

AVBufferRef *VideoRenderer::direct_device(std::string *why) const
{
	if(!supports_nv12_)
	{
		if(why)
			*why = "the renderer can't draw the kind of picture the graphics card decodes";
		return nullptr;
	}
	return direct_video_device(renderer_, why);
}

bool VideoRenderer::ensure_texture(SDL_PixelFormat format, int width, int height, SDL_Colorspace colorspace, SDL_TextureAccess access)
{
	if(texture_ && format_ == format && width_ == width && height_ == height && colorspace_ == colorspace && access_ == access)
		return true;
	reset();
	SDL_PropertiesID props = SDL_CreateProperties();
	SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, format);
	SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, access);
	SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, width);
	SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, height);
	SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER, colorspace);
	texture_ = SDL_CreateTextureWithProperties(renderer_, props);
	SDL_DestroyProperties(props);
	if(!texture_)
	{
		LOGE("Could not create a %dx%d %s video texture: %s", width, height, SDL_GetPixelFormatName(format), SDL_GetError());
		return false;
	}
	SDL_SetTextureScaleMode(texture_, SDL_SCALEMODE_LINEAR);
	SDL_SetTextureBlendMode(texture_, SDL_BLENDMODE_NONE);
	format_ = format;
	access_ = access;
	colorspace_ = colorspace;
	width_ = width;
	height_ = height;
	LOGI("Video texture: %dx%d %s", width, height, SDL_GetPixelFormatName(format));
	return true;
}

bool VideoRenderer::upload_converted(const AVFrame *frame)
{
	// Anything without a direct path is converted to planar 8 bit 4:2:0
	if(!sws_ || sws_format_ != frame->format || sws_width_ != frame->width || sws_height_ != frame->height)
	{
		if(sws_)
			sws_freeContext(sws_);
		sws_ = sws_getContext(frame->width, frame->height, (enum AVPixelFormat)frame->format,
			frame->width, frame->height, AV_PIX_FMT_YUV420P, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
		sws_format_ = frame->format;
		sws_width_ = frame->width;
		sws_height_ = frame->height;
		if(!sws_)
		{
			LOGE("Can't display video in pixel format %s", av_get_pix_fmt_name((enum AVPixelFormat)frame->format));
			return false;
		}
	}
	int w = frame->width, h = frame->height;
	int cw = (w + 1) / 2, ch = (h + 1) / 2;
	scratch_.resize((size_t)w * h + 2 * (size_t)cw * ch);
	uint8_t *planes[4] = {scratch_.data(), scratch_.data() + (size_t)w * h, scratch_.data() + (size_t)w * h + (size_t)cw * ch, nullptr};
	int strides[4] = {w, cw, cw, 0};
	sws_scale(sws_, frame->data, frame->linesize, 0, h, planes, strides);
	SDL_Colorspace cs = frame_colorspace(frame);
	if(SDL_COLORSPACETRANSFER(cs) == SDL_TRANSFER_CHARACTERISTICS_PQ)
		cs = SDL_COLORSPACE_BT709_LIMITED; // flattened to 8 bit: no HDR signalling any more
	if(!ensure_texture(SDL_PIXELFORMAT_IYUV, w, h, cs))
		return false;
	return SDL_UpdateYUVTexture(texture_, nullptr, planes[0], strides[0], planes[1], strides[1], planes[2], strides[2]);
}

bool VideoRenderer::upload_direct(const AVFrame *frame)
{
	// The picture is on the graphics card already: it is copied there, into a texture of
	// the same kind. Nothing passes through memory, so there is nothing to sharpen either.
	SDL_PixelFormat format = direct_video_format(frame);
	if(format == SDL_PIXELFORMAT_UNKNOWN || (format == SDL_PIXELFORMAT_NV12 && !supports_nv12_)
		|| (format == SDL_PIXELFORMAT_P010 && !supports_p010_) || frame->width % 2 || frame->height % 2)
		return false;
	if(!ensure_texture(format, frame->width, frame->height, frame_colorspace(frame), SDL_TEXTUREACCESS_STATIC))
		return false;
	if(!direct_video_copy(renderer_, texture_, frame))
	{
		// A texture that was never filled must not be drawn
		reset();
		return false;
	}
	has_picture_ = fresh_ = true;
	return true;
}

bool VideoRenderer::upload(const AVFrame *frame)
{
	if(!frame || frame->width <= 0 || frame->height <= 0 || !frame->data[0])
		return false;
	if(direct_video_frame(frame))
		return upload_direct(frame);
	int w = frame->width, h = frame->height;
	SDL_Colorspace cs = frame_colorspace(frame);
	bool ok = false;

	// The brightness plane as it is uploaded: the decoder's own, or a sharpened copy of it
	// (the decoder still predicts later pictures from its own, so that one is left alone)
	const uint8_t *luma = frame->data[0];
	int luma_stride = frame->linesize[0];
	const enum AVPixelFormat format = (enum AVPixelFormat)frame->format;
	const bool luma8 = format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P || (format == AV_PIX_FMT_NV12 && supports_nv12_);
	const bool luma16 = (format == AV_PIX_FMT_P010LE || format == AV_PIX_FMT_YUV420P10LE) && supports_p010_;
	const int sharpen = enhance_.sharpen > 0 && !sharpens_on_card() ? enhance_.sharpen : 0;
	if(sharpen > 0 && (luma8 || luma16))
	{
		int stride = luma8 ? w : w * 2;
		sharp_.resize((size_t)stride * h);
		if(luma8)
			sharpen_plane8(luma, luma_stride, sharp_.data(), stride, w, h, sharpen);
		else
			sharpen_plane16((const uint16_t *)luma, luma_stride, (uint16_t *)sharp_.data(), stride, w, h, sharpen,
				format == AV_PIX_FMT_P010LE ? 65535 : 1023);
		luma = sharp_.data();
		luma_stride = stride;
	}

	switch(format)
	{
		case AV_PIX_FMT_YUV420P:
		case AV_PIX_FMT_YUVJ420P:
			if(ensure_texture(SDL_PIXELFORMAT_IYUV, w, h, cs))
				ok = SDL_UpdateYUVTexture(texture_, nullptr, luma, luma_stride,
					frame->data[1], frame->linesize[1], frame->data[2], frame->linesize[2]);
			break;
		case AV_PIX_FMT_NV12:
			if(supports_nv12_)
			{
				if(ensure_texture(SDL_PIXELFORMAT_NV12, w, h, cs))
					ok = SDL_UpdateNVTexture(texture_, nullptr, luma, luma_stride,
						frame->data[1], frame->linesize[1]);
			}
			else
				ok = upload_converted(frame);
			break;
		case AV_PIX_FMT_P010LE:
			if(supports_p010_)
			{
				if(ensure_texture(SDL_PIXELFORMAT_P010, w, h, cs))
					ok = SDL_UpdateNVTexture(texture_, nullptr, luma, luma_stride,
						frame->data[1], frame->linesize[1]);
			}
			else
				ok = upload_converted(frame);
			break;
		case AV_PIX_FMT_YUV420P10LE:
			if(supports_p010_)
			{
				// Planar 10 bit -> P010: samples move to the top of 16 bits and chroma is interleaved
				int cw = (w + 1) / 2, ch = (h + 1) / 2;
				size_t y_pitch = (size_t)w * 2;
				size_t uv_pitch = (size_t)cw * 4;
				scratch_.resize(y_pitch * h + uv_pitch * ch);
				uint8_t *dst_y = scratch_.data();
				uint8_t *dst_uv = scratch_.data() + y_pitch * h;
				for(int y = 0; y < h; y++)
				{
					const uint16_t *src = (const uint16_t *)(luma + (ptrdiff_t)y * luma_stride);
					uint16_t *dst = (uint16_t *)(dst_y + y * y_pitch);
					for(int x = 0; x < w; x++)
						dst[x] = (uint16_t)(src[x] << 6);
				}
				for(int y = 0; y < ch; y++)
				{
					const uint16_t *src_u = (const uint16_t *)(frame->data[1] + (ptrdiff_t)y * frame->linesize[1]);
					const uint16_t *src_v = (const uint16_t *)(frame->data[2] + (ptrdiff_t)y * frame->linesize[2]);
					uint16_t *dst = (uint16_t *)(dst_uv + y * uv_pitch);
					for(int x = 0; x < cw; x++)
					{
						dst[2 * x] = (uint16_t)(src_u[x] << 6);
						dst[2 * x + 1] = (uint16_t)(src_v[x] << 6);
					}
				}
				if(ensure_texture(SDL_PIXELFORMAT_P010, w, h, cs))
					ok = SDL_UpdateNVTexture(texture_, nullptr, dst_y, (int)y_pitch, dst_uv, (int)uv_pitch);
			}
			else
				ok = upload_converted(frame);
			break;
		default:
			ok = upload_converted(frame);
			break;
	}

	if(!ok)
	{
		static Uint64 last_log = 0;
		Uint64 now = SDL_GetTicks();
		if(now - last_log > 2000)
		{
			last_log = now;
			LOGW("Could not upload a video frame: %s", SDL_GetError());
		}
		return false;
	}
	has_picture_ = fresh_ = true;
	return true;
}

void VideoRenderer::layout(int video_w, int video_h, const SDL_FRect &area, AspectMode mode, SDL_FRect &src, SDL_FRect &dst)
{
	src = SDL_FRect{0, 0, (float)video_w, (float)video_h};
	dst = area;
	if(video_w <= 0 || video_h <= 0 || area.w <= 0 || area.h <= 0)
		return;
	float video_aspect = (float)video_w / (float)video_h;
	float area_aspect = area.w / area.h;
	switch(mode)
	{
		case AspectMode::Stretch:
			break;
		case AspectMode::Zoom:
			// Fill the area and cut off what doesn't fit
			if(area_aspect > video_aspect)
			{
				float visible_h = (float)video_w / area_aspect;
				src.y = ((float)video_h - visible_h) / 2.0f;
				src.h = visible_h;
			}
			else
			{
				float visible_w = (float)video_h * area_aspect;
				src.x = ((float)video_w - visible_w) / 2.0f;
				src.w = visible_w;
			}
			break;
		case AspectMode::Fit:
		default:
			if(area_aspect > video_aspect)
			{
				dst.w = area.h * video_aspect;
				dst.x = area.x + (area.w - dst.w) / 2.0f;
			}
			else
			{
				dst.h = area.w / video_aspect;
				dst.y = area.y + (area.h - dst.h) / 2.0f;
			}
			break;
	}
}

void VideoRenderer::draw(const SDL_FRect &area, AspectMode mode)
{
	if(!has_frame())
		return;
	SDL_FRect src;
	layout(width_, height_, area, mode, src, dest_);
	const bool fresh = fresh_;
	fresh_ = false;
	if((enhance_.sharpen > 0 || enhance_.upscale) && enhancer_.draw(texture_, src, dest_, enhance_, fresh))
		return;
	SDL_RenderTexture(renderer_, texture_, &src, &dest_);
}

} // namespace fp
