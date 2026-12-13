// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <chiaki/common.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
}

namespace fp {

// Decodes the H.264 / HEVC stream with FFmpeg, on the GPU when possible, and
// hands out the newest picture in system memory. Samples are fed from the
// streaming thread; pictures are collected by the render thread.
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
		};

		struct Stats
		{
			uint64_t frames_decoded = 0;
			uint64_t frames_dropped = 0; // decoded but replaced before being shown
			uint64_t decode_errors = 0;
			uint64_t frames_lost = 0; // never arrived whole from the network
			uint64_t bytes = 0;       // video data received
			double decode_ms = 0; // smoothed time per frame
		};

		VideoDecoder() = default;
		~VideoDecoder();
		VideoDecoder(const VideoDecoder &) = delete;
		VideoDecoder &operator=(const VideoDecoder &) = delete;

		bool init(const Config &config, std::string &error);
		void shutdown();

		// Called (from any thread) each time a new picture can be collected
		void set_frame_callback(std::function<void()> cb) { frame_cb_ = std::move(cb); }

		// Signature of ChiakiVideoSampleCallback; user is the VideoDecoder
		static bool sample_cb(uint8_t *buf, size_t buf_size, int32_t frames_lost, bool frame_recovered, void *user);
		bool push_sample(uint8_t *buf, size_t buf_size);

		// Newest undisplayed picture or nullptr. The caller frees it with av_frame_free.
		AVFrame *take_frame();
		// Also ask the decoder for finished pictures whenever one is collected. Set by
		// itself for decoders that need it.
		void set_collect_on_take(bool on) { async_output_ = on; }

		// e.g. "hevc (vaapi)" or "h264 (software)"
		std::string description();
		bool using_hardware();
		Stats stats();

		// Hardware decoders worth trying on this platform, best first
		static std::vector<AVHWDeviceType> preferred_hw_types();

	private:
		bool open(bool hardware, std::string &error);
		bool open_with_hw_type(const AVCodec *codec, AVHWDeviceType type);
		bool open_software(const AVCodec *codec, const char *label);
		void close_locked();
		bool decode_locked(uint8_t *buf, size_t buf_size, bool header_only = false);
		// Collects the pictures the decoder has ready. start: performance counter value from
		// before the data was sent, for the decode time statistic, or 0.
		bool collect_locked(uint64_t start);
		void deliver(AVFrame *frame);
		static enum AVPixelFormat get_format_cb(AVCodecContext *ctx, const enum AVPixelFormat *formats);

		Config config_;
		std::function<void()> frame_cb_;

		std::mutex mutex_; // codec state
		AVCodecContext *ctx_ = nullptr;
		AVBufferRef *hw_device_ = nullptr;
		enum AVPixelFormat hw_pix_fmt_ = AV_PIX_FMT_NONE;
		bool hardware_active_ = false;
		// The decoder returns pictures some time after their data went in (Android's MediaCodec)
		std::atomic<bool> async_output_{false};
		bool hw_format_refused_ = false;
		std::string description_;
		AVPacket *packet_ = nullptr;
		int consecutive_errors_ = 0;
		// The stream's parameter sets (sent once, apart from the pictures), padded for FFmpeg,
		// kept for a decoder that is started in the middle of the stream
		std::vector<uint8_t> header_;
		size_t header_size_ = 0;
		Stats stats_;

		std::mutex frame_mutex_; // the picture waiting to be shown
		AVFrame *pending_ = nullptr;
};

} // namespace fp
