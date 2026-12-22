// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "pacing.h"

#include <chiaki/common.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
}

namespace fp {

// Decodes the H.264 / HEVC stream with FFmpeg, on the GPU when possible, and
// hands out the newest picture in system memory. Samples are fed from the
// streaming thread; pictures are collected by the render thread.
//
// With start_thread() the decoding itself happens on a thread of the decoder's own, so
// the streaming thread is back with the network (and the sound) right away instead of
// waiting for every picture to be decoded.
class VideoDecoder
{
	public:
		struct Config
		{
			ChiakiCodec codec = CHIAKI_CODEC_H264;
			bool hardware = true;
			int width = 1920;
			int height = 1080;
			int fps = 60;
			// A hardware device to decode with instead of one of the decoder's own, for
			// pictures that stay on the graphics card (see direct_video.h), or nullptr.
			// Only looked at during init(); the decoder keeps a reference of its own.
			AVBufferRef *direct_device = nullptr;
		};

		struct Stats
		{
			uint64_t frames_decoded = 0;
			uint64_t frames_dropped = 0; // decoded but replaced before being shown
			uint64_t decode_errors = 0;
			uint64_t frames_lost = 0; // never arrived whole from the network
			uint64_t bytes = 0;       // video data received
			uint64_t fell_behind = 0; // times so much was waiting that it was let go
			double decode_ms = 0; // smoothed time per frame
		};

		// What happens to a sample that arrives for the decoder's thread. The thread the
		// stream arrives on never waits for the decoder: it has the network to read, and
		// what it doesn't read in time is lost. So samples queue up, and that is fine after
		// a hold-up, when many come at once and the decoder works them off. Only when the
		// decoder is this far behind is what waits let go, and everything after it up to
		// the next keyframe, which is asked for: pictures build on the ones before them.
		struct Intake
		{
			enum class Do
			{
				Queue,
				Drop,          // waiting for a keyframe, and this isn't one
				FlushAndQueue, // too much is waiting, and this keyframe starts afresh
				FlushAndDrop,  // too much is waiting: a keyframe is needed
			};
			// Half a second of pictures at 60 a second
			static constexpr size_t kLimit = 30;
			// While waiting, the keyframe is asked for again after this many samples
			static constexpr int kAskAgainAfter = 30;

			bool awaiting_keyframe = false;
			int dropped_since_asked = 0;
			// waiting: pictures in the queue. ask is set when a keyframe has to be asked for.
			Do decide(size_t waiting, bool header, bool keyframe, bool &ask);
		};
		// Whether the sample starts a picture that needs none before it
		static bool is_keyframe(const uint8_t *buf, size_t buf_size, bool hevc);

		// When the picture handed out by take_frame() passed through the decoder
		struct Timing
		{
			uint64_t arrival_ns = 0; // its data arrived from the network (SDL_GetTicksNS clock)
			uint64_t decoded_ns = 0; // it was ready to be shown
			double decode_ms = 0;    // of that, the decoding itself
		};

		VideoDecoder() = default;
		~VideoDecoder();
		VideoDecoder(const VideoDecoder &) = delete;
		VideoDecoder &operator=(const VideoDecoder &) = delete;

		bool init(const Config &config, std::string &error);
		void shutdown();
		// From here on sample_cb only queues the data and returns; a thread decodes it, in
		// order. A picture that can't be decoded is reported through take_keyframe_request(),
		// and so is decoding that can't keep up (see Intake).
		void start_thread();
		// True once after decoding failed on the thread: the stream needs a fresh keyframe
		bool take_keyframe_request() { return wants_keyframe_.exchange(false); }

		// Called (from any thread) each time a new picture can be collected
		void set_frame_callback(std::function<void()> cb) { frame_cb_ = std::move(cb); }

		// Signature of ChiakiVideoSampleCallback; user is the VideoDecoder
		static bool sample_cb(uint8_t *buf, size_t buf_size, int32_t frames_lost, bool frame_recovered, void *user);
		// Decodes right here. arrival_ns: when the data arrived, 0 = now.
		bool push_sample(uint8_t *buf, size_t buf_size, uint64_t arrival_ns = 0);

		// How many pictures may wait to be shown, see PictureReserve. Only the newest one
		// unless this is called.
		void set_reserve(int least, int most, uint64_t calm_ms);
		// The most that can be asked for; the decoder has to have that many pictures to spare
		static constexpr int kReserveMost = 4;

		// The next undisplayed picture or nullptr. The caller frees it with av_frame_free.
		AVFrame *take_frame(Timing *timing = nullptr);
		// Also ask the decoder for finished pictures whenever one is collected. Set by
		// itself for decoders that need it.
		void set_collect_on_take(bool on) { async_output_ = on; }

		// With a direct device: whether pictures are handed out as they are on the graphics
		// card (on by default) or copied into memory like without one. Can be changed at
		// any time; applies from the next picture. Where the pictures can't be copied (Android)
		// the decoder is opened anew instead and the stream needs a keyframe; from then on it
		// works without the direct device.
		void set_direct_output(bool on) { direct_output_ = on; }
		// Whether the decoder is working with the direct device
		bool direct();
		// A copy in memory of a picture that is on the graphics card, or nullptr. The
		// picture itself stays as it is.
		static AVFrame *download(const AVFrame *frame);

		// e.g. "hevc (vaapi)" or "h264 (software)"
		std::string description();
		bool using_hardware();
		Stats stats();

		// Whether a sample is only the stream's parameter sets, without a picture
		static bool is_header(const uint8_t *buf, size_t buf_size, bool hevc);

		// Hardware decoders worth trying on this platform, best first
		static std::vector<AVHWDeviceType> preferred_hw_types();

	private:
		bool open(bool hardware, std::string &error);
		// Opens the decoder without the direct device and gives it the parameter sets
		void reopen_locked(bool hardware);
		// shared: the device to use, instead of making one
		bool open_with_hw_type(const AVCodec *codec, AVHWDeviceType type, AVBufferRef *shared = nullptr);
		bool open_software(const AVCodec *codec, const char *label);
		void close_locked();
		// Copies what description() and using_hardware() report; with the codec state locked
		void publish_info_locked();
		bool decode_locked(uint8_t *buf, size_t buf_size, bool header_only = false, uint64_t arrival_ns = 0);
		// Collects the pictures the decoder has ready. start_ns: when the data was sent to
		// the decoder, for the decode time statistic, or 0.
		bool collect_locked(uint64_t start_ns);
		void deliver(AVFrame *frame, const Timing &timing);
		void thread_main();
		void stop_thread();
		static enum AVPixelFormat get_format_cb(AVCodecContext *ctx, const enum AVPixelFormat *formats);

		Config config_;
		std::function<void()> frame_cb_;

		std::mutex mutex_; // codec state
		AVCodecContext *ctx_ = nullptr;
		AVBufferRef *hw_device_ = nullptr;
		enum AVPixelFormat hw_pix_fmt_ = AV_PIX_FMT_NONE;
		bool hardware_active_ = false;
		// What description() and using_hardware() report, readable while a picture is being decoded
		bool reported_hardware_ = false;
		bool reported_direct_ = false;
		// The device given in the configuration, and whether it is the one in use
		AVBufferRef *direct_device_ = nullptr;
		bool direct_active_ = false;
		std::atomic<bool> direct_output_{true};
		std::string reported_description_;
		// The decoder returns pictures some time after their data went in (Android's MediaCodec)
		std::atomic<bool> async_output_{false};
		bool hw_format_refused_ = false;
		std::string description_;
		AVPacket *packet_ = nullptr;
		int consecutive_errors_ = 0;
		int skip_until_keyframe_ = 0; // how many more pictures to refuse until one comes
		// The stream's parameter sets (sent once, apart from the pictures), padded for FFmpeg,
		// kept for a decoder that is started in the middle of the stream
		std::vector<uint8_t> header_;
		size_t header_size_ = 0;

		std::mutex info_mutex_; // statistics and what is reported about the decoder
		Stats stats_;

		std::mutex frame_mutex_; // the pictures waiting to be shown, oldest first
		std::deque<std::pair<AVFrame *, Timing>> pending_;
		PictureReserve reserve_;
		void drop_pending(int count); // with frame_mutex_ held

		// The decoding thread and the samples waiting for it
		struct Sample
		{
			std::vector<uint8_t> data; // padded as FFmpeg wants it
			size_t size = 0;
			uint64_t arrival_ns = 0;
			bool header = false;
			uint64_t epoch = 0;
		};
		uint64_t epoch_ = 0; // counts the keyframes that were queued
		Intake intake_;
		// Pictures in the queue, without the parameter sets: those are a few bytes each
		// and must not make it look full
		size_t pictures_waiting_ = 0;
		std::thread thread_;
		std::mutex queue_mutex_;
		std::condition_variable queue_filled_;
		std::deque<Sample> queue_;
		std::vector<std::vector<uint8_t>> spare_buffers_;
		bool thread_running_ = false; // guarded by queue_mutex_
		bool thread_stop_ = false;
		std::atomic<bool> wants_keyframe_{false};
};

} // namespace fp
