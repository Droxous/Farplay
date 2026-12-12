// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "video_decoder.h"
#include "log.h"

#include <SDL3/SDL.h>

#include <cstring>

extern "C" {
#include <libavutil/error.h>
#include <libavutil/pixdesc.h>
#ifdef __ANDROID__
#include <libavcodec/jni.h>
#endif
}

#ifdef __ANDROID__
#include <jni.h>
#endif

namespace fp {

namespace {

std::string av_error(int err)
{
	char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
	av_strerror(err, buf, sizeof(buf));
	return buf;
}

enum AVCodecID codec_id(ChiakiCodec codec)
{
	return chiaki_codec_is_h265(codec) ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
}

// After this many failed frames in a row a hardware decoder is given up on
constexpr int kHardwareErrorLimit = 5;

} // namespace

std::vector<AVHWDeviceType> VideoDecoder::preferred_hw_types()
{
#if defined(_WIN32)
	return {AV_HWDEVICE_TYPE_D3D11VA, AV_HWDEVICE_TYPE_DXVA2};
#elif defined(__APPLE__)
	return {AV_HWDEVICE_TYPE_VIDEOTOOLBOX};
#elif defined(__ANDROID__)
	return {AV_HWDEVICE_TYPE_MEDIACODEC};
#else
	return {AV_HWDEVICE_TYPE_VAAPI, AV_HWDEVICE_TYPE_VDPAU, AV_HWDEVICE_TYPE_VULKAN};
#endif
}

VideoDecoder::~VideoDecoder()
{
	shutdown();
}

bool VideoDecoder::init(const Config &config, std::string &error)
{
	shutdown();
	config_ = config;
	header_.clear();
	header_size_ = 0;
#ifdef __ANDROID__
	// FFmpeg reaches MediaCodec through Java and needs the VM for that
	if(JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv())
	{
		JavaVM *vm = nullptr;
		if(env->GetJavaVM(&vm) == 0 && vm)
			av_jni_set_java_vm(vm, nullptr);
	}
#endif
	std::lock_guard<std::mutex> lock(mutex_);
	packet_ = av_packet_alloc();
	if(!packet_)
	{
		error = "Out of memory";
		return false;
	}
	return open(config.hardware, error);
}

void VideoDecoder::shutdown()
{
	{
		std::lock_guard<std::mutex> lock(mutex_);
		close_locked();
		if(packet_)
			av_packet_free(&packet_);
	}
	std::lock_guard<std::mutex> lock(frame_mutex_);
	if(pending_)
		av_frame_free(&pending_);
}

void VideoDecoder::close_locked()
{
	if(ctx_)
		avcodec_free_context(&ctx_);
	if(hw_device_)
		av_buffer_unref(&hw_device_);
	hw_pix_fmt_ = AV_PIX_FMT_NONE;
	hardware_active_ = false;
	async_output_ = false;
	hw_format_refused_ = false;
	consecutive_errors_ = 0;
}

enum AVPixelFormat VideoDecoder::get_format_cb(AVCodecContext *ctx, const enum AVPixelFormat *formats)
{
	VideoDecoder *self = (VideoDecoder *)ctx->opaque;
	for(const enum AVPixelFormat *p = formats; *p != AV_PIX_FMT_NONE; p++)
	{
		if(*p == self->hw_pix_fmt_)
			return *p;
	}
	// The GPU can't take this stream (profile, size...). Decode it on the CPU instead:
	// the first format that isn't a hardware surface is the software one.
	for(const enum AVPixelFormat *p = formats; *p != AV_PIX_FMT_NONE; p++)
	{
		const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get(*p);
		if(desc && !(desc->flags & AV_PIX_FMT_FLAG_HWACCEL))
		{
			if(!self->hw_format_refused_)
				LOGW("Hardware decoder refused the stream format, decoding in software");
			self->hw_format_refused_ = true;
			return *p;
		}
	}
	return AV_PIX_FMT_NONE;
}

bool VideoDecoder::open_with_hw_type(const AVCodec *codec, AVHWDeviceType type)
{
	enum AVPixelFormat pix_fmt = AV_PIX_FMT_NONE;
	for(int i = 0;; i++)
	{
		const AVCodecHWConfig *hw_config = avcodec_get_hw_config(codec, i);
		if(!hw_config)
			break;
		if((hw_config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && hw_config->device_type == type)
		{
			pix_fmt = hw_config->pix_fmt;
			break;
		}
	}
	if(pix_fmt == AV_PIX_FMT_NONE)
		return false;

	AVBufferRef *device = nullptr;
	int r = av_hwdevice_ctx_create(&device, type, nullptr, nullptr, 0);
	if(r < 0)
	{
		LOGI("Hardware decoder %s is not available: %s", av_hwdevice_get_type_name(type), av_error(r).c_str());
		return false;
	}

	AVCodecContext *ctx = avcodec_alloc_context3(codec);
	if(!ctx)
	{
		av_buffer_unref(&device);
		return false;
	}
	ctx->opaque = this;
	ctx->get_format = get_format_cb;
	ctx->hw_device_ctx = av_buffer_ref(device);
	ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
	ctx->flags2 |= AV_CODEC_FLAG2_FAST;
	ctx->thread_count = 1;
	ctx->width = config_.width;
	ctx->height = config_.height;
	ctx->framerate = AVRational{config_.fps, 1};
	ctx->pkt_timebase = AVRational{1, 1000000};

	hw_pix_fmt_ = pix_fmt;
	r = avcodec_open2(ctx, codec, nullptr);
	if(r < 0)
	{
		LOGI("Could not open %s with %s: %s", codec->name, av_hwdevice_get_type_name(type), av_error(r).c_str());
		hw_pix_fmt_ = AV_PIX_FMT_NONE;
		avcodec_free_context(&ctx);
		av_buffer_unref(&device);
		return false;
	}
	ctx_ = ctx;
	hw_device_ = device;
	hardware_active_ = true;
	description_ = std::string(codec->name) + " (" + av_hwdevice_get_type_name(type) + ")";
	return true;
}

bool VideoDecoder::open_software(const AVCodec *codec, const char *label)
{
	AVCodecContext *ctx = avcodec_alloc_context3(codec);
	if(!ctx)
		return false;
	ctx->opaque = this;
	ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
	ctx->flags2 |= AV_CODEC_FLAG2_FAST;
	// Frame threading would hold back one picture per thread; slices don't delay anything
	ctx->thread_type = FF_THREAD_SLICE;
	ctx->thread_count = SDL_clamp(SDL_GetNumLogicalCPUCores(), 1, 8);
	ctx->width = config_.width;
	ctx->height = config_.height;
	ctx->framerate = AVRational{config_.fps, 1};
	ctx->pkt_timebase = AVRational{1, 1000000};
	int r = avcodec_open2(ctx, codec, nullptr);
	if(r < 0)
	{
		LOGW("Could not open decoder %s: %s", codec->name, av_error(r).c_str());
		avcodec_free_context(&ctx);
		return false;
	}
	ctx_ = ctx;
	hardware_active_ = false;
	description_ = std::string(codec->name) + " (" + label + ")";
	return true;
}

bool VideoDecoder::open(bool hardware, std::string &error)
{
	close_locked();
	enum AVCodecID id = codec_id(config_.codec);
	const AVCodec *codec = avcodec_find_decoder(id);

	if(hardware)
	{
#ifdef __ANDROID__
		// On Android the platform decoders are separate FFmpeg codecs rather than hwaccels
		const char *mc_name = id == AV_CODEC_ID_HEVC ? "hevc_mediacodec" : "h264_mediacodec";
		if(const AVCodec *mc = avcodec_find_decoder_by_name(mc_name))
		{
			if(open_software(mc, "mediacodec"))
			{
				hardware_active_ = true;
				async_output_ = true;
				LOGI("Video decoder: %s", description_.c_str());
				return true;
			}
		}
#endif
		if(codec)
		{
			for(AVHWDeviceType type : preferred_hw_types())
			{
				if(open_with_hw_type(codec, type))
				{
					LOGI("Video decoder: %s", description_.c_str());
					return true;
				}
			}
		}
		LOGW("No hardware video decoder could be used, falling back to software decoding");
	}

	if(!codec)
	{
		error = std::string("This build has no ") + (id == AV_CODEC_ID_HEVC ? "HEVC" : "H.264") + " decoder";
		return false;
	}
	if(!open_software(codec, "software"))
	{
		error = "Could not start the video decoder";
		return false;
	}
	LOGI("Video decoder: %s", description_.c_str());
	return true;
}

bool VideoDecoder::sample_cb(uint8_t *buf, size_t buf_size, int32_t frames_lost, bool frame_recovered, void *user)
{
	(void)frame_recovered;
	VideoDecoder *self = (VideoDecoder *)user;
	{
		std::lock_guard<std::mutex> lock(self->mutex_);
		self->stats_.bytes += buf_size;
		if(frames_lost > 0)
			self->stats_.frames_lost += (uint64_t)frames_lost;
	}
	return self->push_sample(buf, buf_size);
}

// Whether a sample starts with parameter sets (H.264 SPS/PPS, HEVC VPS/SPS/PPS)
static bool starts_with_parameter_sets(const uint8_t *buf, size_t size, bool hevc)
{
	for(size_t i = 0; i + 3 < size && i < 8; i++)
	{
		if(buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1)
		{
			uint8_t nal = buf[i + 3];
			if(hevc)
			{
				int type = (nal >> 1) & 0x3f;
				return type >= 32 && type <= 34;
			}
			int type = nal & 0x1f;
			return type == 7 || type == 8;
		}
	}
	return false;
}

// Whether a sample has coded picture data (a slice) in it
static bool contains_picture(const uint8_t *buf, size_t size, bool hevc)
{
	for(size_t i = 0; i + 3 < size; i++)
	{
		if(buf[i] != 0 || buf[i + 1] != 0 || buf[i + 2] != 1)
			continue;
		uint8_t nal = buf[i + 3];
		if(hevc)
		{
			if(((nal >> 1) & 0x3f) < 32)
				return true;
		}
		else
		{
			int type = nal & 0x1f;
			if(type >= 1 && type <= 5)
				return true;
		}
		i += 3;
	}
	return false;
}

bool VideoDecoder::push_sample(uint8_t *buf, size_t buf_size)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(!ctx_ || !packet_)
		return false;
	// The console sends the parameter sets on their own, once per stream profile
	if(buf_size <= 4096 && starts_with_parameter_sets(buf, buf_size, config_.codec != CHIAKI_CODEC_H264))
	{
		header_.assign(buf_size + AV_INPUT_BUFFER_PADDING_SIZE, 0);
		memcpy(header_.data(), buf, buf_size);
		header_size_ = buf_size;
		if(!contains_picture(buf, buf_size, config_.codec != CHIAKI_CODEC_H264))
		{
			// Nothing to show yet. The H.264 decoder keeps the parameter sets but answers
			// "no frame" to a packet without a picture, which is not a failure here.
			decode_locked(header_.data(), header_size_, true);
			return true;
		}
	}
	bool ok = decode_locked(buf, buf_size);
	if(ok)
	{
		consecutive_errors_ = 0;
		return true;
	}
	stats_.decode_errors++;
	consecutive_errors_++;
	if(hardware_active_ && consecutive_errors_ >= kHardwareErrorLimit)
	{
		// The GPU decoder opened but can't actually decode this stream. Reporting the
		// failure makes the console send a fresh keyframe for the software decoder,
		// which first needs the parameter sets the old decoder was given.
		LOGW("Hardware decoding keeps failing, switching to software decoding");
		std::string error;
		if(!open(false, error))
			LOGE("Software decoder could not be started: %s", error.c_str());
		else if(header_size_ > 0)
			decode_locked(header_.data(), header_size_, true);
		consecutive_errors_ = 0;
	}
	return false;
}

bool VideoDecoder::decode_locked(uint8_t *buf, size_t buf_size, bool header_only)
{
	Uint64 start = SDL_GetPerformanceCounter();
	packet_->data = buf;
	packet_->size = (int)buf_size;
	packet_->pts = (int64_t)(SDL_GetTicksNS() / 1000);
	packet_->dts = packet_->pts;

	int r = avcodec_send_packet(ctx_, packet_);
	if(r == AVERROR(EAGAIN))
	{
		// Output wasn't drained; drop it to make room, then try again
		AVFrame *drop = av_frame_alloc();
		while(drop && avcodec_receive_frame(ctx_, drop) == 0)
			av_frame_unref(drop);
		av_frame_free(&drop);
		r = avcodec_send_packet(ctx_, packet_);
	}
	packet_->data = nullptr;
	packet_->size = 0;
	if(r < 0)
	{
		if(!header_only)
			LOGW("Video decoder rejected a frame: %s", av_error(r).c_str());
		return false;
	}

	return collect_locked(start);
}

bool VideoDecoder::collect_locked(uint64_t start)
{
	// These streams have no reordering, so each packet yields its picture right away.
	// Take everything available and keep only the newest.
	int r = 0;
	AVFrame *newest = nullptr;
	while(true)
	{
		AVFrame *frame = av_frame_alloc();
		if(!frame)
			break;
		r = avcodec_receive_frame(ctx_, frame);
		if(r < 0)
		{
			av_frame_free(&frame);
			if(r != AVERROR(EAGAIN) && r != AVERROR_EOF)
			{
				LOGW("Video decoding failed: %s", av_error(r).c_str());
				if(newest)
					av_frame_free(&newest);
				return false;
			}
			break;
		}
		if(newest)
			av_frame_free(&newest);
		newest = frame;
	}
	if(!newest)
		return true; // parameter sets only, or the decoder is still buffering

	const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get((enum AVPixelFormat)newest->format);
	if(desc && (desc->flags & AV_PIX_FMT_FLAG_HWACCEL))
	{
		// Copy the picture out of GPU memory so any renderer can show it
		AVFrame *sw = av_frame_alloc();
		if(!sw)
		{
			av_frame_free(&newest);
			return false;
		}
		r = av_hwframe_transfer_data(sw, newest, 0);
		if(r < 0)
		{
			LOGW("Could not read back a hardware decoded frame: %s", av_error(r).c_str());
			av_frame_free(&sw);
			av_frame_free(&newest);
			return false;
		}
		av_frame_copy_props(sw, newest);
		av_frame_free(&newest);
		newest = sw;
	}

	if(start)
	{
		double ms = (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / (double)SDL_GetPerformanceFrequency();
		stats_.decode_ms = stats_.frames_decoded ? stats_.decode_ms * 0.9 + ms * 0.1 : ms;
	}
	stats_.frames_decoded++;
	deliver(newest);
	return true;
}

void VideoDecoder::deliver(AVFrame *frame)
{
	{
		std::lock_guard<std::mutex> lock(frame_mutex_);
		if(pending_)
		{
			av_frame_free(&pending_);
			stats_.frames_dropped++;
		}
		pending_ = frame;
	}
	if(frame_cb_)
		frame_cb_();
}

AVFrame *VideoDecoder::take_frame()
{
	if(async_output_)
	{
		// This kind of decoder finishes pictures on its own schedule, usually a few
		// milliseconds after it was given the data. Without asking again here, a picture
		// would only be collected when the data of the next one arrives: a whole frame late.
		std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
		if(lock.owns_lock() && ctx_)
			collect_locked(0);
	}
	std::lock_guard<std::mutex> lock(frame_mutex_);
	AVFrame *frame = pending_;
	pending_ = nullptr;
	return frame;
}

std::string VideoDecoder::description()
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(hardware_active_ && hw_format_refused_)
		return description_ + " -> software";
	return description_;
}

bool VideoDecoder::using_hardware()
{
	std::lock_guard<std::mutex> lock(mutex_);
	return hardware_active_ && !hw_format_refused_;
}

VideoDecoder::Stats VideoDecoder::stats()
{
	std::lock_guard<std::mutex> lock(mutex_);
	return stats_;
}

} // namespace fp
