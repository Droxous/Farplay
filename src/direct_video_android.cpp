// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "direct_video.h"

#if defined(__ANDROID__)

#include "log.h"

extern "C" {
#include <libavcodec/mediacodec.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_mediacodec.h>
}

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>
#include <android/native_window_jni.h>
#include <media/NdkImageReader.h>

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace fp {

namespace {

// What the decoder draws into. Its pictures wait in a queue, from which the newest is taken.
// It belongs to the decoding device and goes with the last reference to that.
struct PictureQueue
{
	AImageReader *reader = nullptr;
	jobject surface = nullptr; // the decoder's side of it, as Java knows it
	std::mutex mutex;
	std::condition_variable arrived;
	unsigned arrivals = 0;
	// The picture that is shown, and the one before it, which the graphics chip may still be
	// busy with. Only used on the main thread, like everything that draws.
	AImage *shown = nullptr;
	AImage *before = nullptr;

	~PictureQueue()
	{
		if(before)
			AImage_delete(before);
		if(shown)
			AImage_delete(shown);
		if(reader)
			AImageReader_delete(reader);
		if(surface)
			if(JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv())
				env->DeleteGlobalRef(surface);
	}

	static void on_image(void *context, AImageReader *)
	{
		PictureQueue *self = (PictureQueue *)context;
		{
			std::lock_guard<std::mutex> lock(self->mutex);
			self->arrivals++;
		}
		self->arrived.notify_all();
	}

	// Moves on to the newest picture; true if it is the one from that time or a later one
	bool take(int64_t wanted_ns)
	{
		AImage *image = nullptr;
		if(AImageReader_acquireLatestImage(reader, &image) == AMEDIA_OK && image)
		{
			if(before)
				AImage_delete(before);
			before = shown;
			shown = image;
		}
		int64_t time = 0;
		return shown && AImage_getTimestamp(shown, &time) == AMEDIA_OK && time >= wanted_ns;
	}

	// The decoder hands a picture over in the background, usually well within a millisecond
	// or two. False if it takes longer.
	bool wait_for(int64_t wanted_ns)
	{
		const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(12);
		for(;;)
		{
			unsigned seen;
			{
				std::lock_guard<std::mutex> lock(mutex);
				seen = arrivals;
			}
			if(take(wanted_ns))
				return true;
			std::unique_lock<std::mutex> lock(mutex);
			if(!arrived.wait_until(lock, until, [&] { return arrivals != seen; }))
				return false;
		}
	}
};

void free_device(AVHWDeviceContext *device)
{
	delete (PictureQueue *)device->user_opaque;
	device->user_opaque = nullptr;
}

PictureQueue *queue_of(const AVFrame *frame)
{
	if(!frame || frame->format != AV_PIX_FMT_MEDIACODEC || !frame->opaque_ref)
		return nullptr;
	return (PictureQueue *)((AVHWDeviceContext *)frame->opaque_ref->data)->user_opaque;
}

struct Functions
{
	PFNEGLCREATEIMAGEKHRPROC create_image = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
	PFNEGLDESTROYIMAGEKHRPROC destroy_image = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
	PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC client_buffer = (PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC)eglGetProcAddress("eglGetNativeClientBufferANDROID");
	PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_target_texture = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
	bool ok() const { return create_image && destroy_image && client_buffer && image_target_texture; }
};

bool draws_external(SDL_Renderer *renderer)
{
	const char *name = renderer ? SDL_GetRendererName(renderer) : nullptr;
	if(!name || SDL_strcmp(name, "opengles2") != 0)
		return false;
	const SDL_PixelFormat *formats = (const SDL_PixelFormat *)SDL_GetPointerProperty(
		SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_TEXTURE_FORMATS_POINTER, nullptr);
	for(; formats && *formats != SDL_PIXELFORMAT_UNKNOWN; formats++)
		if(*formats == SDL_PIXELFORMAT_EXTERNAL_OES)
			return true;
	return false;
}

} // namespace

void direct_video_prepare_window(bool)
{
}

AVBufferRef *direct_video_device(SDL_Renderer *renderer, bool hdr, std::string *why)
{
	auto no = [why](const char *reason) -> AVBufferRef * {
		if(why)
			*why = reason;
		return nullptr;
	};
	if(!draws_external(renderer))
		return no("the renderer can't draw the decoder's pictures");
	if(hdr)
		return no("HDR pictures have to be converted here before they can be shown");
	if(!Functions().ok())
		return no("the graphics driver can't show the decoder's pictures");
	JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
	if(!env)
		return no("the system doesn't offer it");

	AVBufferRef *ref = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_MEDIACODEC);
	if(!ref)
		return no("this build can't do it");
	AVHWDeviceContext *device = (AVHWDeviceContext *)ref->data;
	PictureQueue *queue = new PictureQueue();
	device->user_opaque = queue;
	device->free = free_device;
	// The size is only a start, the decoder sets the one it needs. Two pictures are held on
	// to, and taking the newest needs room for two more.
	ANativeWindow *window = nullptr;
	if(AImageReader_newWithUsage(1920, 1080, AIMAGE_FORMAT_PRIVATE, AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, 5, &queue->reader) == AMEDIA_OK
		&& AImageReader_getWindow(queue->reader, &window) == AMEDIA_OK && window)
	{
		AImageReader_ImageListener listener = {queue, PictureQueue::on_image};
		AImageReader_setImageListener(queue->reader, &listener);
		if(jobject local = ANativeWindow_toSurface(env, window))
		{
			queue->surface = env->NewGlobalRef(local);
			env->DeleteLocalRef(local);
		}
	}
	((AVMediaCodecDeviceContext *)device->hwctx)->surface = queue->surface;
	if(!queue->surface || av_hwdevice_ctx_init(ref) < 0)
	{
		if(env->ExceptionCheck())
			env->ExceptionClear();
		// What was made up to here has to go in any case; whether the reference does it
		// depends on how far it got
		if(device->free)
			free_device(device);
		device->free = nullptr;
		av_buffer_unref(&ref);
		return no("the system gave no place for the decoder's pictures");
	}
	return ref;
}

void direct_video_decoded(AVFrame *frame, AVBufferRef *device)
{
	if(!frame || frame->format != AV_PIX_FMT_MEDIACODEC || !frame->data[3] || !device)
		return;
	// Off to the queue with it, so that it is there by the time it is to be shown
	av_mediacodec_release_buffer((AVMediaCodecBuffer *)frame->data[3], 1);
	av_buffer_unref(&frame->opaque_ref);
	frame->opaque_ref = av_buffer_ref(device);
}

bool direct_video_readable(const AVBufferRef *device)
{
	return !device || ((const AVHWDeviceContext *)device->data)->type != AV_HWDEVICE_TYPE_MEDIACODEC;
}

bool direct_video_frame(const AVFrame *frame)
{
	return frame && frame->format == AV_PIX_FMT_MEDIACODEC;
}

bool direct_video_target(const AVFrame *frame, DirectTarget &target)
{
	PictureQueue *queue = queue_of(frame);
	// Its time is the one that was given to the decoder, in millionths of a second
	target = DirectTarget();
	if(!queue)
		return false;
	const bool in_time = queue->wait_for(frame->pts == AV_NOPTS_VALUE ? 0 : frame->pts * 1000);
	// Late: the one that did arrive last is shown for another moment. If there is none, or
	// it is still one of another size, this picture is left out.
	target.late = !in_time;
	if(!queue->shown)
		return false;
	AHardwareBuffer *buffer = nullptr;
	AImageCropRect crop = {};
	if(AImage_getHardwareBuffer(queue->shown, &buffer) != AMEDIA_OK || !buffer || AImage_getCropRect(queue->shown, &crop) != AMEDIA_OK)
		return false;
	AHardwareBuffer_Desc desc = {};
	AHardwareBuffer_describe(buffer, &desc);
	// The picture has to be in the upper left corner, and all of it
	if(crop.left != 0 || crop.top != 0 || (int)desc.width < frame->width || (int)desc.height < frame->height)
		return false;
	target.late = false;
	target.format = SDL_PIXELFORMAT_EXTERNAL_OES;
	target.width = (int)desc.width;
	target.height = (int)desc.height;
	return true;
}

bool direct_video_copy(SDL_Renderer *renderer, SDL_Texture *texture, const AVFrame *frame)
{
	PictureQueue *queue = queue_of(frame);
	if(!renderer || !texture || !queue || !queue->shown || texture->format != SDL_PIXELFORMAT_EXTERNAL_OES)
		return false;
	const Functions f;
	const GLuint name = (GLuint)SDL_GetNumberProperty(SDL_GetTextureProperties(texture), SDL_PROP_TEXTURE_OPENGLES2_TEXTURE_NUMBER, 0);
	const EGLDisplay display = eglGetCurrentDisplay();
	AHardwareBuffer *buffer = nullptr;
	if(!f.ok() || !name || display == EGL_NO_DISPLAY || AImage_getHardwareBuffer(queue->shown, &buffer) != AMEDIA_OK || !buffer)
		return false;
	// Whatever the renderer still has queued comes first, and it must not count on what it
	// knew about the state of OpenGL
	SDL_FlushRenderer(renderer);
	while(glGetError() != GL_NO_ERROR)
	{
	}
	const EGLint attributes[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
	EGLImageKHR image = f.create_image(display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, f.client_buffer(buffer), attributes);
	if(image == EGL_NO_IMAGE_KHR)
		return false;
	GLint unit = GL_TEXTURE0;
	glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_EXTERNAL_OES, name);
	f.image_target_texture(GL_TEXTURE_EXTERNAL_OES, image);
	const bool ok = glGetError() == GL_NO_ERROR;
	glBindTexture(GL_TEXTURE_EXTERNAL_OES, 0);
	glActiveTexture((GLenum)unit);
	f.destroy_image(display, image);
	return ok;
}

} // namespace fp

#endif
