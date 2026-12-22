// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "video_decoder.h"
#include "direct_video.h"
#include "log.h"
#include "stream_tuning.h"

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
// Buffers of decoded-from samples kept for reuse
constexpr size_t kSpareBuffers = 8;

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
	config_.direct_device = nullptr;
	if(config.direct_device)
		direct_device_ = av_buffer_ref(config.direct_device);
	header_.clear();
	header_size_ = 0;
	{
		std::lock_guard<std::mutex> info(info_mutex_);
		stats_ = Stats();
	}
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
	stop_thread();
	{
		std::lock_guard<std::mutex> lock(mutex_);
		close_locked();
		if(packet_)
			av_packet_free(&packet_);
		if(direct_device_)
			av_buffer_unref(&direct_device_);
		direct_output_ = true;
	}
	std::lock_guard<std::mutex> lock(frame_mutex_);
	drop_pending((int)pending_.size());
}

void VideoDecoder::drop_pending(int count)
{
	for(; count > 0 && !pending_.empty(); count--)
	{
		av_frame_free(&pending_.front().first);
		pending_.pop_front();
	}
}

void VideoDecoder::set_reserve(int least, int most, uint64_t calm_ms)
{
	std::lock_guard<std::mutex> lock(frame_mutex_);
	reserve_.set(std::min(least, kReserveMost), std::min(most, kReserveMost), calm_ms);
}

void VideoDecoder::start_thread()
{
	std::lock_guard<std::mutex> lock(queue_mutex_);
	if(thread_running_)
		return;
	thread_stop_ = false;
	thread_running_ = true;
	wants_keyframe_ = false;
	intake_ = Intake();
	pictures_waiting_ = 0;
	thread_ = std::thread(&VideoDecoder::thread_main, this);
}

void VideoDecoder::stop_thread()
{
	{
		std::lock_guard<std::mutex> lock(queue_mutex_);
		if(!thread_running_)
			return;
		thread_stop_ = true;
	}
	queue_filled_.notify_all();
	thread_.join();
	std::lock_guard<std::mutex> lock(queue_mutex_);
	thread_running_ = false;
	queue_.clear();
}

void VideoDecoder::thread_main()
{
	stream_thread_raise_priority();
	for(;;)
	{
		Sample sample;
		{
			std::unique_lock<std::mutex> lock(queue_mutex_);
			queue_filled_.wait(lock, [this] { return thread_stop_ || !queue_.empty(); });
			if(thread_stop_)
				return;
			sample = std::move(queue_.front());
			queue_.pop_front();
			if(!sample.header && pictures_waiting_ > 0)
				pictures_waiting_--;
		}
		bool ok = push_sample(sample.data.data(), sample.size, sample.arrival_ns);
		std::lock_guard<std::mutex> lock(queue_mutex_);
		// With a keyframe waiting in the queue already there is no need for another one
		if(!ok && sample.epoch == epoch_)
			wants_keyframe_ = true;
		if(spare_buffers_.size() < kSpareBuffers)
			spare_buffers_.push_back(std::move(sample.data));
	}
}

void VideoDecoder::close_locked()
{
	if(ctx_)
		avcodec_free_context(&ctx_);
	if(hw_device_)
		av_buffer_unref(&hw_device_);
	hw_pix_fmt_ = AV_PIX_FMT_NONE;
	hardware_active_ = false;
	direct_active_ = false;
	async_output_ = false;
	hw_format_refused_ = false;
	consecutive_errors_ = 0;
}

void VideoDecoder::publish_info_locked()
{
	std::lock_guard<std::mutex> lock(info_mutex_);
	reported_hardware_ = hardware_active_ && !hw_format_refused_;
	reported_direct_ = direct_active_ && !hw_format_refused_;
	reported_description_ = hardware_active_ && hw_format_refused_ ? description_ + " -> software" : description_;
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
			self->publish_info_locked();
			return *p;
		}
	}
	return AV_PIX_FMT_NONE;
}

bool VideoDecoder::open_with_hw_type(const AVCodec *codec, AVHWDeviceType type, AVBufferRef *shared)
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
	int r = 0;
	if(shared)
	{
		device = av_buffer_ref(shared);
		if(!device)
			return false;
	}
	else
		r = av_hwdevice_ctx_create(&device, type, nullptr, nullptr, 0);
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
	// Pictures that stay on the graphics card are held on to for longer: one waiting to
	// be shown and those in reserve, the one on screen, one being handed over
	if(shared)
		ctx->extra_hw_frames = 3 + kReserveMost;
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
	direct_active_ = shared != nullptr;
	description_ = std::string(codec->name) + " (" + av_hwdevice_get_type_name(type) + (shared ? ", direct)" : ")");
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
			if(direct_device_)
			{
				if(open_with_hw_type(mc, AV_HWDEVICE_TYPE_MEDIACODEC, direct_device_))
				{
					async_output_ = true;
					publish_info_locked();
					LOGI("Video decoder: %s", description_.c_str());
					return true;
				}
				LOGW("The decoder couldn't draw for the renderer: decoding the usual way");
				av_buffer_unref(&direct_device_);
			}
			if(open_software(mc, "mediacodec"))
			{
				hardware_active_ = true;
				async_output_ = true;
				publish_info_locked();
				LOGI("Video decoder: %s", description_.c_str());
				return true;
			}
		}
#endif
		if(codec)
		{
			// With the renderer's own device first, when there is one
			if(direct_device_)
			{
				AVHWDeviceType type = ((AVHWDeviceContext *)direct_device_->data)->type;
				if(open_with_hw_type(codec, type, direct_device_))
				{
					publish_info_locked();
					LOGI("Video decoder: %s", description_.c_str());
					return true;
				}
				LOGW("The decoder couldn't work with the renderer's device: decoding the usual way");
			}
			for(AVHWDeviceType type : preferred_hw_types())
			{
				if(open_with_hw_type(codec, type))
				{
					publish_info_locked();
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
	publish_info_locked();
	LOGI("Video decoder: %s", description_.c_str());
	return true;
}

bool VideoDecoder::sample_cb(uint8_t *buf, size_t buf_size, int32_t frames_lost, bool frame_recovered, void *user)
{
	(void)frame_recovered;
	VideoDecoder *self = (VideoDecoder *)user;
	uint64_t arrival_ns = SDL_GetTicksNS();
	{
		std::lock_guard<std::mutex> lock(self->info_mutex_);
		self->stats_.bytes += buf_size;
		if(frames_lost > 0)
			self->stats_.frames_lost += (uint64_t)frames_lost;
	}
	std::unique_lock<std::mutex> lock(self->queue_mutex_);
	if(!self->thread_running_)
	{
		lock.unlock();
		return self->push_sample(buf, buf_size, arrival_ns);
	}
	if(self->thread_stop_)
		return true;
	const bool hevc = self->config_.codec != CHIAKI_CODEC_H264;
	const bool header = is_header(buf, buf_size, hevc);
	const bool keyframe = !header && is_keyframe(buf, buf_size, hevc);
	bool ask = false;
	Intake::Do what = self->intake_.decide(self->pictures_waiting_, header, keyframe, ask);
	if(ask)
		self->wants_keyframe_ = true;
	if(what == Intake::Do::FlushAndQueue || what == Intake::Do::FlushAndDrop)
	{
		// The parameter sets stay: the keyframe that comes needs them
		std::deque<Sample> kept;
		for(Sample &waiting : self->queue_)
		{
			if(waiting.header)
				kept.push_back(std::move(waiting));
			else if(self->spare_buffers_.size() < kSpareBuffers)
				self->spare_buffers_.push_back(std::move(waiting.data));
		}
		self->queue_ = std::move(kept);
		self->pictures_waiting_ = 0;
		LOGW("The decoder fell behind: leaving pictures out up to the next keyframe");
		std::lock_guard<std::mutex> info(self->info_mutex_);
		self->stats_.fell_behind++;
	}
	if(what == Intake::Do::Drop || what == Intake::Do::FlushAndDrop)
		return true;
	if(keyframe)
	{
		// Whatever went wrong before it is over with this one
		self->epoch_++;
		self->wants_keyframe_ = false;
	}
	Sample sample;
	sample.header = header;
	sample.epoch = self->epoch_;
	if(!header)
		self->pictures_waiting_++;
	if(!self->spare_buffers_.empty())
	{
		sample.data = std::move(self->spare_buffers_.back());
		self->spare_buffers_.pop_back();
	}
	sample.data.resize(buf_size + AV_INPUT_BUFFER_PADDING_SIZE);
	memcpy(sample.data.data(), buf, buf_size);
	memset(sample.data.data() + buf_size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
	sample.size = buf_size;
	sample.arrival_ns = arrival_ns;
	self->queue_.push_back(std::move(sample));
	lock.unlock();
	self->queue_filled_.notify_one();
	return true;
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

namespace {

// Reads the first few values of a slice header. They come well before the first place where
// the format would put an escape byte.
class SliceBits
{
	public:
		SliceBits(const uint8_t *buf, size_t size) : buf_(buf), bits_(size * 8) {}
		unsigned bit()
		{
			if(pos_ >= bits_)
			{
				ok_ = false;
				return 0;
			}
			unsigned b = (buf_[pos_ / 8] >> (7 - pos_ % 8)) & 1;
			pos_++;
			return b;
		}
		// Exp-Golomb, as both formats write most numbers
		unsigned ue()
		{
			int zeros = 0;
			while(ok_ && !bit())
				if(++zeros > 31)
				{
					ok_ = false;
					return 0;
				}
			unsigned v = 1;
			for(int i = 0; i < zeros; i++)
				v = (v << 1) | bit();
			return v - 1;
		}
		bool ok() const { return ok_; }

	private:
		const uint8_t *buf_;
		size_t bits_;
		size_t pos_ = 0;
		bool ok_ = true;
};

} // namespace

bool VideoDecoder::is_keyframe(const uint8_t *buf, size_t buf_size, bool hevc)
{
	// The first slice says what kind of picture it is. One that is coded without reference
	// to others counts, whether or not it is labelled as a keyframe: that is what the
	// streaming core resumes at after it asked for one, and both have to agree. If only the
	// label counted here, a console that doesn't set it would leave the picture frozen.
	for(size_t i = 0; i + 3 < buf_size; i++)
	{
		if(buf[i] != 0 || buf[i + 1] != 0 || buf[i + 2] != 1)
			continue;
		uint8_t nal = buf[i + 3];
		if(hevc)
		{
			int type = (nal >> 1) & 0x3f;
			if(type < 32)
			{
				if(type >= 16 && type <= 23)
					return true;
				if(i + 5 >= buf_size)
					return false;
				SliceBits bits(buf + i + 5, buf_size - i - 5);
				bool first = bits.bit();
				bits.ue(); // slice_pic_parameter_set_id
				if(!first)
					return false; // the start of the picture is missing
				return bits.ue() == 2 && bits.ok(); // I
			}
		}
		else
		{
			int type = nal & 0x1f;
			if(type == 5)
				return true;
			if(type >= 1 && type <= 4)
			{
				SliceBits bits(buf + i + 4, buf_size - i - 4);
				bits.ue(); // first_mb_in_slice
				unsigned slice = bits.ue();
				return bits.ok() && (slice == 2 || slice == 7); // I
			}
		}
		i += 3;
	}
	return false;
}

VideoDecoder::Intake::Do VideoDecoder::Intake::decide(size_t waiting, bool header, bool keyframe, bool &ask)
{
	ask = false;
	// Parameter sets are a few bytes and nothing works without them
	if(header)
		return Do::Queue;
	if(awaiting_keyframe)
	{
		if(keyframe)
		{
			awaiting_keyframe = false;
			return Do::Queue;
		}
		// Normally nothing arrives until the keyframe does. If pictures keep coming,
		// the request didn't get through.
		if(++dropped_since_asked >= kAskAgainAfter)
		{
			dropped_since_asked = 0;
			ask = true;
		}
		return Do::Drop;
	}
	if(waiting < kLimit)
		return Do::Queue;
	if(keyframe)
		return Do::FlushAndQueue;
	awaiting_keyframe = true;
	dropped_since_asked = 0;
	ask = true;
	return Do::FlushAndDrop;
}

bool VideoDecoder::is_header(const uint8_t *buf, size_t buf_size, bool hevc)
{
	return buf_size <= 4096 && starts_with_parameter_sets(buf, buf_size, hevc) && !contains_picture(buf, buf_size, hevc);
}

bool VideoDecoder::push_sample(uint8_t *buf, size_t buf_size, uint64_t arrival_ns)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if(!ctx_ || !packet_)
		return false;
	if(!arrival_ns)
		arrival_ns = SDL_GetTicksNS();
	if(direct_active_ && !direct_output_ && !direct_video_readable(hw_device_))
	{
		LOGI("Direct video is off: opening the decoder anew, for pictures in memory");
		reopen_locked(true);
		if(!ctx_)
			return false;
	}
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
	if(skip_until_keyframe_ > 0)
	{
		// A decoder that has just been opened can't do anything with pictures that build on
		// earlier ones. The refusal makes the console send a full one. Not forever, in case
		// it isn't recognised as one.
		if(!is_keyframe(buf, buf_size, config_.codec != CHIAKI_CODEC_H264) && --skip_until_keyframe_ > 0)
			return false;
		skip_until_keyframe_ = 0;
	}
	bool ok = decode_locked(buf, buf_size, false, arrival_ns);
	if(ok)
	{
		consecutive_errors_ = 0;
		return true;
	}
	{
		std::lock_guard<std::mutex> info(info_mutex_);
		stats_.decode_errors++;
	}
	consecutive_errors_++;
	if(hardware_active_ && consecutive_errors_ >= kHardwareErrorLimit)
	{
		// The GPU decoder opened but can't actually decode this stream. Reporting the
		// failure makes the console send a fresh keyframe for the software decoder,
		// which first needs the parameter sets the old decoder was given.
		// With the renderer's device, the usual hardware decoder gets its turn first
		const bool was_direct = direct_active_;
		if(was_direct)
			LOGW("Decoding with the renderer's device keeps failing, switching to the usual hardware decoding");
		else
			LOGW("Hardware decoding keeps failing, switching to software decoding");
		reopen_locked(was_direct);
	}
	return false;
}

void VideoDecoder::reopen_locked(bool hardware)
{
	close_locked();
	if(direct_device_)
		av_buffer_unref(&direct_device_);
	std::string error;
	if(!open(hardware, error))
		LOGE("The decoder could not be started again: %s", error.c_str());
	else if(header_size_ > 0)
		decode_locked(header_.data(), header_size_, true);
	consecutive_errors_ = 0;
	skip_until_keyframe_ = 120;
}

bool VideoDecoder::decode_locked(uint8_t *buf, size_t buf_size, bool header_only, uint64_t arrival_ns)
{
	Uint64 start = SDL_GetTicksNS();
	packet_->data = buf;
	packet_->size = (int)buf_size;
	// The picture carries the time its data arrived through the decoder
	packet_->pts = (int64_t)((arrival_ns ? arrival_ns : start) / 1000);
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

bool VideoDecoder::collect_locked(uint64_t start_ns)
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
	// With the renderer's device the picture can stay where it is
	const bool stays = direct_active_ && direct_output_ && newest->format == hw_pix_fmt_;
	if(desc && (desc->flags & AV_PIX_FMT_FLAG_HWACCEL) && !stays)
	{
		// Copy the picture out of GPU memory so any renderer can show it
		AVFrame *sw = download(newest);
		av_frame_free(&newest);
		if(!sw)
			return false;
		newest = sw;
	}

	if(stays)
		direct_video_decoded(newest, hw_device_);

	Timing timing;
	timing.decoded_ns = SDL_GetTicksNS();
	timing.arrival_ns = newest->pts != AV_NOPTS_VALUE && newest->pts > 0 ? (uint64_t)newest->pts * 1000 : timing.decoded_ns;
	if(timing.arrival_ns > timing.decoded_ns)
		timing.arrival_ns = timing.decoded_ns;
	// A decoder that works on its own schedule was not timed here: all that is known is
	// how long the picture took from arriving to being ready
	timing.decode_ms = (double)(timing.decoded_ns - (start_ns ? start_ns : timing.arrival_ns)) / 1e6;
	{
		std::lock_guard<std::mutex> info(info_mutex_);
		stats_.decode_ms = stats_.frames_decoded ? stats_.decode_ms * 0.9 + timing.decode_ms * 0.1 : timing.decode_ms;
		stats_.frames_decoded++;
	}
	deliver(newest, timing);
	return true;
}

void VideoDecoder::deliver(AVFrame *frame, const Timing &timing)
{
	int replaced = 0;
	{
		std::lock_guard<std::mutex> lock(frame_mutex_);
		pending_.emplace_back(frame, timing);
		replaced = reserve_.arrived((int)pending_.size(), SDL_GetTicks());
		drop_pending(replaced);
	}
	if(replaced)
	{
		std::lock_guard<std::mutex> info(info_mutex_);
		stats_.frames_dropped += (uint64_t)replaced;
	}
	if(frame_cb_)
		frame_cb_();
}

AVFrame *VideoDecoder::take_frame(Timing *timing)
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
	AVFrame *frame = nullptr;
	int left_out = 0;
	{
		std::lock_guard<std::mutex> lock(frame_mutex_);
		left_out = reserve_.taking((int)pending_.size(), SDL_GetTicks());
		drop_pending(left_out);
		if(!pending_.empty())
		{
			frame = pending_.front().first;
			if(timing)
				*timing = pending_.front().second;
			pending_.pop_front();
		}
	}
	if(left_out)
	{
		std::lock_guard<std::mutex> info(info_mutex_);
		stats_.frames_dropped += (uint64_t)left_out;
	}
	return frame;
}

AVFrame *VideoDecoder::download(const AVFrame *frame)
{
	if(!frame || !frame->hw_frames_ctx)
		return nullptr;
	AVFrame *sw = av_frame_alloc();
	if(!sw)
		return nullptr;
	int r = av_hwframe_transfer_data(sw, frame, 0);
	if(r < 0)
	{
		LOGW("Could not read back a hardware decoded frame: %s", av_error(r).c_str());
		av_frame_free(&sw);
		return nullptr;
	}
	av_frame_copy_props(sw, frame);
	return sw;
}

bool VideoDecoder::direct()
{
	std::lock_guard<std::mutex> lock(info_mutex_);
	return reported_direct_;
}

std::string VideoDecoder::description()
{
	std::lock_guard<std::mutex> lock(info_mutex_);
	return reported_description_;
}

bool VideoDecoder::using_hardware()
{
	std::lock_guard<std::mutex> lock(info_mutex_);
	return reported_hardware_;
}

VideoDecoder::Stats VideoDecoder::stats()
{
	std::lock_guard<std::mutex> lock(info_mutex_);
	return stats_;
}

} // namespace fp
