// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "direct_video.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include "log.h"

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_drm.h>
}

// SDL's own copies of these headers, so building needs no others
#define SDL_USE_BUILTIN_OPENGL_DEFINITIONS 1
#include <SDL3/SDL_egl.h>
#include <SDL3/SDL_opengl.h>

namespace fp {

namespace {

// From the kernel's drm_fourcc.h: one and two channels of 8 bit, the two planes of NV12
constexpr uint32_t fourcc(char a, char b, char c, char d)
{
	return (uint32_t)a | (uint32_t)b << 8 | (uint32_t)c << 16 | (uint32_t)d << 24;
}
constexpr uint32_t kFormatR8 = fourcc('R', '8', ' ', ' ');
constexpr uint32_t kFormatGR88 = fourcc('G', 'R', '8', '8');
constexpr uint64_t kModifierUnknown = 0x00ffffffffffffffull;

#ifndef GL_TEXTURE_SWIZZLE_A
#define GL_TEXTURE_SWIZZLE_A 0x8E45
#endif

typedef void (APIENTRY *ImageTargetTextureFn)(GLenum target, void *image);
typedef void (APIENTRY *ActiveTextureFn)(GLenum unit);
typedef void (APIENTRY *BindTextureFn)(GLenum target, GLuint texture);
typedef void (APIENTRY *TexParameteriFn)(GLenum target, GLenum name, GLint value);
typedef void (APIENTRY *GetIntegervFn)(GLenum name, GLint *value);
typedef GLenum (APIENTRY *GetErrorFn)(void);
typedef const char *(EGLAPIENTRY *QueryStringFn)(EGLDisplay display, EGLint name);
typedef EGLImageKHR (EGLAPIENTRY *CreateImageFn)(EGLDisplay display, EGLContext context, EGLenum target, EGLClientBuffer buffer, const EGLint *attributes);
typedef EGLBoolean (EGLAPIENTRY *DestroyImageFn)(EGLDisplay display, EGLImageKHR image);

struct Functions
{
	ImageTargetTextureFn image_target_texture = nullptr;
	ActiveTextureFn active_texture = nullptr;
	BindTextureFn bind_texture = nullptr;
	TexParameteriFn tex_parameter = nullptr;
	GetIntegervFn get_integer = nullptr;
	GetErrorFn get_error = nullptr;
	QueryStringFn query_string = nullptr;
	CreateImageFn create_image = nullptr;
	DestroyImageFn destroy_image = nullptr;
	bool modifiers = false;
	bool ok = false;
};

bool has_word(const char *list, const char *word)
{
	const size_t length = SDL_strlen(word);
	for(const char *at = list; at && (at = SDL_strstr(at, word)); at += length)
		if((at == list || at[-1] == ' ') && (at[length] == ' ' || !at[length]))
			return true;
	return false;
}

// For the renderer's OpenGL context, which is the current one on the main thread
Functions load_functions(EGLDisplay display)
{
	Functions f;
	f.image_target_texture = (ImageTargetTextureFn)SDL_GL_GetProcAddress("glEGLImageTargetTexture2DOES");
	f.active_texture = (ActiveTextureFn)SDL_GL_GetProcAddress("glActiveTexture");
	f.bind_texture = (BindTextureFn)SDL_GL_GetProcAddress("glBindTexture");
	f.tex_parameter = (TexParameteriFn)SDL_GL_GetProcAddress("glTexParameteri");
	f.get_integer = (GetIntegervFn)SDL_GL_GetProcAddress("glGetIntegerv");
	f.get_error = (GetErrorFn)SDL_GL_GetProcAddress("glGetError");
	f.query_string = (QueryStringFn)SDL_EGL_GetProcAddress("eglQueryString");
	f.create_image = (CreateImageFn)SDL_EGL_GetProcAddress("eglCreateImageKHR");
	f.destroy_image = (DestroyImageFn)SDL_EGL_GetProcAddress("eglDestroyImageKHR");
	if(!f.image_target_texture || !f.active_texture || !f.bind_texture || !f.tex_parameter || !f.get_integer || !f.get_error
		|| !f.query_string || !f.create_image || !f.destroy_image)
		return f;
	const char *extensions = f.query_string(display, EGL_EXTENSIONS);
	f.modifiers = has_word(extensions, "EGL_EXT_image_dma_buf_import_modifiers");
	f.ok = has_word(extensions, "EGL_EXT_image_dma_buf_import") && SDL_GL_ExtensionSupported("GL_OES_EGL_image");
	return f;
}

bool draws_with_opengl(SDL_Renderer *renderer)
{
	const char *name = renderer ? SDL_GetRendererName(renderer) : nullptr;
	return name && !SDL_strcmp(name, "opengl");
}

// One plane of the picture as the content of a texture
bool plane_to_texture(const Functions &f, EGLDisplay display, const AVDRMFrameDescriptor &desc, const AVDRMPlaneDescriptor &plane,
	uint32_t format, int width, int height, GLuint texture)
{
	if(plane.object_index < 0 || plane.object_index >= desc.nb_objects)
		return false;
	const AVDRMObjectDescriptor &object = desc.objects[plane.object_index];
	EGLint attributes[32];
	int n = 0;
	auto add = [&](EGLint name, EGLint value) {
		attributes[n++] = name;
		attributes[n++] = value;
	};
	add(EGL_LINUX_DRM_FOURCC_EXT, (EGLint)format);
	add(EGL_WIDTH, width);
	add(EGL_HEIGHT, height);
	add(EGL_DMA_BUF_PLANE0_FD_EXT, object.fd);
	add(EGL_DMA_BUF_PLANE0_OFFSET_EXT, (EGLint)plane.offset);
	add(EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)plane.pitch);
	if(f.modifiers && object.format_modifier != kModifierUnknown)
	{
		add(EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, (EGLint)(uint32_t)object.format_modifier);
		add(EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, (EGLint)(uint32_t)(object.format_modifier >> 32));
	}
	attributes[n] = EGL_NONE;
	EGLImageKHR image = f.create_image(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attributes);
	if(image == EGL_NO_IMAGE_KHR)
		return false;
	f.bind_texture(GL_TEXTURE_2D, texture);
	f.image_target_texture(GL_TEXTURE_2D, image);
	// The texture keeps what the image refers to
	f.destroy_image(display, image);
	return f.get_error() == GL_NO_ERROR;
}

} // namespace

void direct_video_prepare_window(bool wanted)
{
	// With X11 the window's OpenGL otherwise comes through GLX, which can't take pictures
	// from the decoder. Wayland always uses EGL.
	if(wanted)
		SDL_SetHint(SDL_HINT_VIDEO_FORCE_EGL, "1");
}

AVBufferRef *direct_video_device(SDL_Renderer *renderer, bool hdr, std::string *why)
{
	auto no = [why](const char *reason) -> AVBufferRef * {
		if(why)
			*why = reason;
		return nullptr;
	};
	if(!draws_with_opengl(renderer))
		return no("the app isn't drawing with OpenGL");
	if(hdr)
		return no("HDR pictures have to be converted here before they can be shown");
	EGLDisplay display = SDL_EGL_GetCurrentDisplay();
	if(!display)
		return no("the window wasn't made for it; that happens when Farplay is started again");
	if(!load_functions(display).ok)
		return no("the graphics driver can't show the decoder's pictures");
	AVBufferRef *device = nullptr;
	if(av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_VAAPI, nullptr, nullptr, 0) < 0)
		return no("there is no VA-API decoder");
	return device;
}

void direct_video_decoded(AVFrame *, AVBufferRef *)
{
}

bool direct_video_readable(const AVBufferRef *)
{
	return true;
}

bool direct_video_frame(const AVFrame *frame)
{
	return frame && ((frame->format == AV_PIX_FMT_VAAPI && frame->hw_frames_ctx) || (frame->format == AV_PIX_FMT_DRM_PRIME && frame->data[0]));
}

bool direct_video_target(const AVFrame *frame, DirectTarget &target)
{
	if(!direct_video_frame(frame) || frame->width % 2 || frame->height % 2)
		return false;
	target = DirectTarget();
	target.format = SDL_PIXELFORMAT_NV12;
	target.width = frame->width;
	target.height = frame->height;
	if(frame->hw_frames_ctx)
	{
		const AVHWFramesContext *frames = (const AVHWFramesContext *)frame->hw_frames_ctx->data;
		if(frames->sw_format != AV_PIX_FMT_NV12)
			return false;
		target.width = SDL_max(frames->width, frame->width);
		target.height = SDL_max(frames->height, frame->height);
	}
	return target.width % 2 == 0 && target.height % 2 == 0;
}

bool direct_video_copy(SDL_Renderer *renderer, SDL_Texture *texture, const AVFrame *frame)
{
	DirectTarget target;
	if(!renderer || !texture || !draws_with_opengl(renderer) || !direct_video_target(frame, target))
		return false;
	if(texture->format != target.format || texture->w != target.width || texture->h != target.height)
		return false;
	EGLDisplay display = SDL_EGL_GetCurrentDisplay();
	if(!display)
		return false;
	const Functions f = load_functions(display);
	const SDL_PropertiesID props = SDL_GetTextureProperties(texture);
	const GLuint textures[2] = {
		(GLuint)SDL_GetNumberProperty(props, SDL_PROP_TEXTURE_OPENGL_TEXTURE_NUMBER, 0),
		(GLuint)SDL_GetNumberProperty(props, SDL_PROP_TEXTURE_OPENGL_TEXTURE_UV_NUMBER, 0)};
	if(!f.ok || !textures[0] || !textures[1]
		|| SDL_GetNumberProperty(props, SDL_PROP_TEXTURE_OPENGL_TEXTURE_TARGET_NUMBER, GL_TEXTURE_2D) != GL_TEXTURE_2D)
		return false;

	// The picture as buffers other parts of the system can use
	AVFrame *mapped = nullptr;
	const AVFrame *source = frame;
	if(frame->format == AV_PIX_FMT_VAAPI)
	{
		mapped = av_frame_alloc();
		if(!mapped)
			return false;
		mapped->format = AV_PIX_FMT_DRM_PRIME;
		if(av_hwframe_map(mapped, frame, AV_HWFRAME_MAP_READ | AV_HWFRAME_MAP_DIRECT) < 0)
		{
			av_frame_free(&mapped);
			return false;
		}
		source = mapped;
	}
	const AVDRMFrameDescriptor &desc = *(const AVDRMFrameDescriptor *)source->data[0];

	// Whatever the renderer still has queued comes first, and it must not count on what it
	// knew about the state of OpenGL
	SDL_FlushRenderer(renderer);
	while(f.get_error() != GL_NO_ERROR)
	{
	}
	GLint unit = GL_TEXTURE0, bound = 0;
	f.get_integer(GL_ACTIVE_TEXTURE, &unit);
	f.active_texture(GL_TEXTURE0);
	f.get_integer(GL_TEXTURE_BINDING_2D, &bound);
	// The brightness, then the colours at half the size: as two layers of one plane each, or
	// one layer with two
	int found = 0;
	bool ok = true;
	for(int l = 0; ok && l < desc.nb_layers; l++)
		for(int p = 0; ok && p < desc.layers[l].nb_planes; p++)
		{
			if(found == 2)
			{
				ok = false;
				break;
			}
			ok = plane_to_texture(f, display, desc, desc.layers[l].planes[p], found ? kFormatGR88 : kFormatR8,
				target.width >> found, target.height >> found, textures[found]);
			// The renderer looks for the second colour value in the alpha channel
			if(ok && found == 1)
				f.tex_parameter(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_GREEN);
			found++;
		}
	f.bind_texture(GL_TEXTURE_2D, (GLuint)bound);
	f.active_texture((GLenum)unit);
	av_frame_free(&mapped);
	return ok && found == 2 && f.get_error() == GL_NO_ERROR;
}

} // namespace fp

#endif
