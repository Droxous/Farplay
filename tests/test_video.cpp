// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// Feeds the decoder a stream made on the spot and draws the result. Needs an H.264 / HEVC
// encoder in the FFmpeg the tests are linked against; without one the tests skip themselves.

#include "test.h"

#include "video_decoder.h"
#include "video_renderer.h"

#include <SDL3/SDL.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
}

#include <cstring>
#include <string>
#include <vector>

using namespace fp;

namespace {

const int kWidth = 640;
const int kHeight = 360;

// A flat colour per frame: easy to recognise after lossy coding
void fill_frame(AVFrame *frame, int index)
{
	uint8_t y = (uint8_t)(60 + index * 12);
	for(int row = 0; row < frame->height; row++)
		std::memset(frame->data[0] + row * frame->linesize[0], y, (size_t)frame->width);
	for(int row = 0; row < frame->height / 2; row++)
	{
		std::memset(frame->data[1] + row * frame->linesize[1], 100, (size_t)frame->width / 2);
		std::memset(frame->data[2] + row * frame->linesize[2], 180, (size_t)frame->width / 2);
	}
}

// Encodes `count` frames, one access unit per returned packet. Empty if there is no encoder.
// With separate_header the parameter sets come first as a sample of their own and the
// pictures carry none, which is how a console sends its stream.
std::vector<std::vector<uint8_t>> encode_stream(AVCodecID id, int count, bool separate_header = false)
{
	std::vector<std::vector<uint8_t>> out;
	// Only the software encoders: what a platform's hardware encoder produces varies too much
	const AVCodec *codec = avcodec_find_encoder_by_name(id == AV_CODEC_ID_HEVC ? "libx265" : "libx264");
	if(!codec)
		return out;
	AVCodecContext *ctx = avcodec_alloc_context3(codec);
	ctx->width = kWidth;
	ctx->height = kHeight;
	ctx->pix_fmt = AV_PIX_FMT_YUV420P;
	ctx->time_base = AVRational{1, 60};
	ctx->framerate = AVRational{60, 1};
	ctx->gop_size = 600;
	ctx->max_b_frames = 0;
	ctx->bit_rate = 2000000;
	av_opt_set(ctx->priv_data, "preset", "ultrafast", 0);
	av_opt_set(ctx->priv_data, "tune", "zerolatency", 0);
	if(id == AV_CODEC_ID_HEVC)
		av_opt_set(ctx->priv_data, "x265-params", "log-level=error", 0);
	if(separate_header)
		ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	if(avcodec_open2(ctx, codec, nullptr) < 0)
	{
		avcodec_free_context(&ctx);
		return out;
	}
	if(separate_header)
	{
		if(!ctx->extradata || ctx->extradata_size < 8)
		{
			avcodec_free_context(&ctx);
			return out;
		}
		out.emplace_back(ctx->extradata, ctx->extradata + ctx->extradata_size);
	}
	AVFrame *frame = av_frame_alloc();
	frame->format = AV_PIX_FMT_YUV420P;
	frame->width = kWidth;
	frame->height = kHeight;
	av_frame_get_buffer(frame, 0);
	AVPacket *packet = av_packet_alloc();
	for(int i = 0; i <= count; i++)
	{
		if(i < count)
		{
			av_frame_make_writable(frame);
			fill_frame(frame, i);
			frame->pts = i;
			avcodec_send_frame(ctx, frame);
		}
		else
			avcodec_send_frame(ctx, nullptr);
		while(avcodec_receive_packet(ctx, packet) == 0)
		{
			out.emplace_back(packet->data, packet->data + packet->size);
			av_packet_unref(packet);
		}
	}
	av_packet_free(&packet);
	av_frame_free(&frame);
	avcodec_free_context(&ctx);
	return out;
}

void run_codec(AVCodecID id, ChiakiCodec chiaki_codec, const char *name)
{
	const int count = 12;
	auto stream = encode_stream(id, count);
	if(stream.empty())
	{
		std::printf("    skipped: this FFmpeg has no software %s encoder\n", name);
		return;
	}
	CHECK_EQ(stream.size(), (size_t)count);

	VideoDecoder decoder;
	VideoDecoder::Config config;
	config.codec = chiaki_codec;
	config.hardware = false;
	config.width = kWidth;
	config.height = kHeight;
	std::string error;
	CHECK(decoder.init(config, error));
	if(!error.empty())
		std::printf("    %s\n", error.c_str());
	int callbacks = 0;
	decoder.set_frame_callback([&callbacks] { callbacks++; });
	CHECK(!decoder.using_hardware());
	CHECK(decoder.description().find("software") != std::string::npos);

	SDL_Surface *target = SDL_CreateSurface(kWidth, kHeight, SDL_PIXELFORMAT_XRGB8888);
	SDL_Renderer *sdl_renderer = target ? SDL_CreateSoftwareRenderer(target) : nullptr;
	CHECK(sdl_renderer != nullptr);
	if(!sdl_renderer)
	{
		std::printf("    %s\n", SDL_GetError());
		return;
	}
	{
		VideoRenderer renderer(sdl_renderer);
		CHECK(!renderer.has_frame());

		int pictures = 0;
		int last_luma = -1;
		for(size_t i = 0; i < stream.size(); i++)
		{
			// The streaming thread hands over one access unit at a time
			CHECK(decoder.push_sample(stream[i].data(), stream[i].size()));
			AVFrame *frame = decoder.take_frame();
			if(!frame)
				continue;
			pictures++;
			CHECK_EQ(frame->width, kWidth);
			CHECK_EQ(frame->height, kHeight);
			int luma = frame->data[0][frame->linesize[0] * (kHeight / 2) + kWidth / 2];
			// A low-delay decoder returns each picture right after its data: no reordering, no lag
			CHECK_NEAR(luma, 60 + (int)i * 12, 6);
			CHECK(luma > last_luma);
			last_luma = luma;
			CHECK(renderer.upload(frame));
			av_frame_free(&frame);
		}
		CHECK_EQ(pictures, count);
		CHECK_EQ(callbacks, count);
		CHECK(decoder.take_frame() == nullptr);
		VideoDecoder::Stats stats = decoder.stats();
		CHECK_EQ(stats.frames_decoded, (uint64_t)count);
		CHECK_EQ(stats.decode_errors, (uint64_t)0);

		// Draw the last picture and look at what landed on the "screen"
		CHECK(renderer.has_frame());
		CHECK_EQ(renderer.width(), kWidth);
		SDL_SetRenderDrawColor(sdl_renderer, 0, 0, 0, 255);
		SDL_RenderClear(sdl_renderer);
		SDL_FRect area{0, 0, (float)kWidth, (float)kHeight};
		renderer.draw(area, AspectMode::Fit);
		SDL_RenderPresent(sdl_renderer);
		Uint8 r = 0, g = 0, b = 0, a = 0;
		CHECK(SDL_ReadSurfacePixel(target, kWidth / 2, kHeight / 2, &r, &g, &b, &a));
		// Y=192, Cb=100, Cr=180 in limited-range BT.709 is a strong pink: about (238, 160, 143)
		CHECK_NEAR(r, 238, 25);
		CHECK_NEAR(g, 160, 25);
		CHECK_NEAR(b, 143, 25);

		// Garbage in the stream is reported, survived, and the next key frame recovers
		std::vector<uint8_t> garbage(2000, 0x5a);
		decoder.push_sample(garbage.data(), garbage.size());
		AVFrame *junk = decoder.take_frame();
		av_frame_free(&junk);
		CHECK(decoder.push_sample(stream[0].data(), stream[0].size()));
		AVFrame *again = decoder.take_frame();
		CHECK(again != nullptr);
		av_frame_free(&again);
	}
	SDL_DestroyRenderer(sdl_renderer);
	SDL_DestroySurface(target);
	decoder.shutdown();
}

} // namespace

TEST(decode_and_draw_h264)
{
	run_codec(AV_CODEC_ID_H264, CHIAKI_CODEC_H264, "H.264");
}

TEST(decode_and_draw_hevc)
{
	run_codec(AV_CODEC_ID_HEVC, CHIAKI_CODEC_H265, "HEVC");
}

void run_separate_header(AVCodecID id, ChiakiCodec chiaki_codec, const char *name)
{
	const int count = 6;
	auto stream = encode_stream(id, count, true);
	if(stream.empty())
	{
		std::printf("    skipped: this FFmpeg has no software %s encoder\n", name);
		return;
	}
	CHECK_EQ(stream.size(), (size_t)count + 1);
	VideoDecoder decoder;
	VideoDecoder::Config config;
	config.codec = chiaki_codec;
	config.hardware = false;
	config.width = kWidth;
	config.height = kHeight;
	std::string error;
	CHECK(decoder.init(config, error));
	// The header alone is accepted and gives no picture
	CHECK(decoder.push_sample(stream[0].data(), stream[0].size()));
	CHECK(decoder.take_frame() == nullptr);
	int pictures = 0;
	for(size_t i = 1; i < stream.size(); i++)
	{
		CHECK(decoder.push_sample(stream[i].data(), stream[i].size()));
		AVFrame *frame = decoder.take_frame();
		if(!frame)
			continue;
		pictures++;
		int luma = frame->data[0][frame->linesize[0] * (kHeight / 2) + kWidth / 2];
		CHECK_NEAR(luma, 60 + (int)(i - 1) * 12, 6);
		av_frame_free(&frame);
	}
	CHECK_EQ(pictures, count);
	CHECK_EQ(decoder.stats().decode_errors, (uint64_t)0);

	// A new decoder that never saw the header can't show these pictures: the reason the
	// header is kept and replayed when the decoder has to be replaced mid-stream
	VideoDecoder fresh;
	CHECK(fresh.init(config, error));
	fresh.push_sample(stream[1].data(), stream[1].size());
	AVFrame *none = fresh.take_frame();
	CHECK(none == nullptr);
	av_frame_free(&none);
	CHECK(fresh.push_sample(stream[0].data(), stream[0].size()));
	CHECK(fresh.push_sample(stream[1].data(), stream[1].size()));
	AVFrame *now = fresh.take_frame();
	CHECK(now != nullptr);
	av_frame_free(&now);
}

TEST(decode_with_separate_header_h264)
{
	run_separate_header(AV_CODEC_ID_H264, CHIAKI_CODEC_H264, "H.264");
}

TEST(decode_with_separate_header_hevc)
{
	run_separate_header(AV_CODEC_ID_HEVC, CHIAKI_CODEC_H265, "HEVC");
}

TEST(decoder_falls_back_from_hardware)
{
	// Whatever this machine has, asking for hardware decoding must end with a working decoder
	VideoDecoder decoder;
	VideoDecoder::Config config;
	config.codec = CHIAKI_CODEC_H265;
	config.hardware = true;
	std::string error;
	CHECK(decoder.init(config, error));
	CHECK(!decoder.description().empty());
	decoder.shutdown();
	// And shutting down twice, or never starting, is harmless
	decoder.shutdown();
	VideoDecoder unused;
	CHECK(unused.take_frame() == nullptr);
}
