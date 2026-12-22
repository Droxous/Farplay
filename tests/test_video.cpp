// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// Feeds the decoder a stream made on the spot and draws the result. Needs an H.264 / HEVC
// encoder in the FFmpeg the tests are linked against; without one the tests skip themselves.

#include "test.h"

#include "direct_video.h"
#include "screenshot.h"
#include "util.h"
#include "video_decoder.h"
#include "video_renderer.h"

#include <SDL3/SDL.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
#if defined(__linux__) && !defined(__ANDROID__)
#include <libavutil/hwcontext_drm.h>
#endif
}
#if defined(__linux__) && !defined(__ANDROID__)
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <functional>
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

// For the recording tests
std::vector<std::vector<uint8_t>> encode_test_stream(bool hevc, int count, bool separate_header)
{
	return encode_stream(hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264, count, separate_header);
}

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

TEST(decoder_collects_late_pictures)
{
	// Some hardware decoders finish a picture a little after its data went in. Then the
	// picture is asked for again when the renderer comes for it. With a decoder that
	// answers straight away that must change nothing: every picture once, none twice.
	const int count = 6;
	auto stream = encode_stream(AV_CODEC_ID_H264, count);
	if(stream.empty())
	{
		std::printf("    skipped: this FFmpeg has no software H.264 encoder\n");
		return;
	}
	VideoDecoder decoder;
	VideoDecoder::Config config;
	config.codec = CHIAKI_CODEC_H264;
	config.hardware = false;
	config.width = kWidth;
	config.height = kHeight;
	std::string error;
	CHECK(decoder.init(config, error));
	decoder.set_collect_on_take(true);
	CHECK(decoder.take_frame() == nullptr);
	int pictures = 0;
	for(const auto &sample : stream)
	{
		std::vector<uint8_t> copy = sample;
		CHECK(decoder.push_sample(copy.data(), copy.size()));
		AVFrame *frame = decoder.take_frame();
		CHECK(frame != nullptr);
		if(frame)
		{
			pictures++;
			av_frame_free(&frame);
		}
		CHECK(decoder.take_frame() == nullptr);
	}
	CHECK_EQ(pictures, count);
	CHECK_EQ(decoder.stats().frames_decoded, (uint64_t)count);
	CHECK_EQ(decoder.stats().decode_errors, (uint64_t)0);
	decoder.shutdown();
	// Asking a decoder that is shut down is harmless too
	decoder.set_collect_on_take(true);
	CHECK(decoder.take_frame() == nullptr);
}

TEST(screenshot_png)
{
	// Left half white, right half black, a red bar along the top (BT.709, video range)
	const int w = 64, h = 48;
	AVFrame *frame = av_frame_alloc();
	frame->format = AV_PIX_FMT_YUV420P;
	frame->width = w;
	frame->height = h;
	frame->colorspace = AVCOL_SPC_BT709;
	frame->color_range = AVCOL_RANGE_MPEG;
	CHECK(av_frame_get_buffer(frame, 0) == 0);
	for(int y = 0; y < h; y++)
		for(int x = 0; x < w; x++)
			frame->data[0][y * frame->linesize[0] + x] = y < 16 ? 63 : (x < w / 2 ? 235 : 16);
	for(int y = 0; y < h / 2; y++)
		for(int x = 0; x < w / 2; x++)
		{
			frame->data[1][y * frame->linesize[1] + x] = y < 8 ? 102 : 128;
			frame->data[2][y * frame->linesize[2] + x] = y < 8 ? 240 : 128;
		}

	std::string path = pref_path() + "screenshot-test.png";
	std::string error;
	CHECK(save_frame_png(frame, path, error));
	if(!error.empty())
		std::printf("    %s\n", error.c_str());
	SDL_Surface *loaded = SDL_LoadPNG(path.c_str());
	CHECK(loaded != nullptr);
	if(loaded)
	{
		CHECK_EQ(loaded->w, w);
		CHECK_EQ(loaded->h, h);
		auto pixel = [&](int x, int y, int &r, int &g, int &b) {
			Uint8 r8 = 0, g8 = 0, b8 = 0, a8 = 0;
			CHECK(SDL_ReadSurfacePixel(loaded, x, y, &r8, &g8, &b8, &a8));
			r = r8;
			g = g8;
			b = b8;
		};
		int r, g, b;
		pixel(8, 40, r, g, b); // white
		CHECK(r > 248 && g > 248 && b > 248);
		pixel(56, 40, r, g, b); // black
		CHECK(r < 8 && g < 8 && b < 8);
		pixel(32, 4, r, g, b); // red
		CHECK(r > 240 && g < 16 && b < 16);
		SDL_DestroySurface(loaded);
	}
	SDL_RemovePath(path.c_str());

	// An HDR picture: white of ordinary brightness, a highlight five times as bright,
	// BT.2020 red, black. PQ values worked out by hand from the curve.
	{
		AVFrame *hdr = av_frame_alloc();
		hdr->format = AV_PIX_FMT_P010;
		hdr->width = 64;
		hdr->height = 16;
		hdr->colorspace = AVCOL_SPC_BT2020_NCL;
		hdr->color_primaries = AVCOL_PRI_BT2020;
		hdr->color_trc = AVCOL_TRC_SMPTE2084;
		hdr->color_range = AVCOL_RANGE_MPEG;
		CHECK(av_frame_get_buffer(hdr, 0) == 0);
		const double white = 0.5807, bright = 0.7518; // 203 and 1000 nits
		const double colors[4][3] = {{white, white, white}, {bright, bright, bright}, {white, 0, 0}, {0, 0, 0}};
		for(int y = 0; y < 16; y++)
			for(int x = 0; x < 64; x++)
			{
				const double *c = colors[x / 16];
				double luma = 0.2627 * c[0] + 0.6780 * c[1] + 0.0593 * c[2];
				((uint16_t *)(hdr->data[0] + y * hdr->linesize[0]))[x] = (uint16_t)((int)std::lround(64 + 876 * luma) << 6);
				if(y % 2 == 0 && x % 2 == 0)
				{
					uint16_t *uv = (uint16_t *)(hdr->data[1] + y / 2 * hdr->linesize[1]) + x;
					uv[0] = (uint16_t)((int)std::lround(512 + 896 * (c[2] - luma) / 1.8814) << 6);
					uv[1] = (uint16_t)((int)std::lround(512 + 896 * (c[0] - luma) / 1.4746) << 6);
				}
			}
		error.clear();
		CHECK(save_frame_png(hdr, path, error));
		SDL_Surface *png = SDL_LoadPNG(path.c_str());
		CHECK(png != nullptr);
		if(png)
		{
			auto check = [&](int x, int r0, int r1, int g0, int g1, int b0, int b1) {
				Uint8 r = 0, g = 0, b = 0, a = 0;
				CHECK(SDL_ReadSurfacePixel(png, x, 8, &r, &g, &b, &a));
				bool in_range = r >= r0 && r <= r1 && g >= g0 && g <= g1 && b >= b0 && b <= b1;
				CHECK(in_range);
				if(!in_range)
					std::printf("    at %d: %d %d %d\n", x, r, g, b);
			};
			check(8, 236, 252, 236, 252, 236, 252);  // white looks white
			check(24, 250, 255, 250, 255, 250, 255); // the highlight is brighter still
			check(40, 235, 255, 0, 12, 0, 12);       // red is red
			check(56, 0, 3, 0, 3, 0, 3);
			SDL_DestroySurface(png);
		}
		SDL_RemovePath(path.c_str());
		av_frame_free(&hdr);
	}

	// Nothing to save, or nowhere to save it: an error, not a crash
	error.clear();
	CHECK(!save_frame_png(nullptr, path, error));
	CHECK(!error.empty());
	error.clear();
	CHECK(!save_frame_png(frame, pref_path() + "no-such-folder/x/y.png", error));
	CHECK(!error.empty());
	av_frame_free(&frame);

	// The name for the next one is in a folder that exists, and is not taken
	std::string next = next_screenshot_path();
	CHECK(!next.empty());
	if(!next.empty())
	{
		CHECK(next.size() > 4 && next.compare(next.size() - 4, 4, ".png") == 0);
		CHECK(!SDL_GetPathInfo(next.c_str(), nullptr));
		std::string dir = next.substr(0, next.find_last_of("/\\"));
		SDL_PathInfo info;
		CHECK(SDL_GetPathInfo(dir.c_str(), &info) && info.type == SDL_PATHTYPE_DIRECTORY);
	}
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

TEST(direct_video_on_the_renderers_device)
{
	// Pictures that stay on the graphics card need a renderer that shares its device with
	// the decoder: Windows with Direct3D 11. Anywhere else there is nothing to try.
	if(!SDL_InitSubSystem(SDL_INIT_VIDEO))
	{
		std::printf("    skipped: no display (%s)\n", SDL_GetError());
		return;
	}
	// As the app does: a device that drawing and decoding can share
	SDL_SetHint(SDL_HINT_RENDER_DIRECT3D_THREADSAFE, "1");
	SDL_Window *window = SDL_CreateWindow("Farplay test", kWidth, kHeight, SDL_WINDOW_HIDDEN);
	SDL_Renderer *sdl_renderer = window ? SDL_CreateRenderer(window, "direct3d11") : nullptr;
	if(!sdl_renderer)
	{
		std::printf("    skipped: no Direct3D 11 renderer here\n");
		if(window)
			SDL_DestroyWindow(window);
		SDL_QuitSubSystem(SDL_INIT_VIDEO);
		return;
	}
	const int count = 12;
	auto stream = encode_stream(AV_CODEC_ID_H264, count);
	{
		VideoRenderer renderer(sdl_renderer);
		std::string why;
		AVBufferRef *device = renderer.direct_device(false, &why);
		if(!device)
			std::printf("    this renderer's device can't be used for decoding: %s\n", why.c_str());
		else
			CHECK(why.empty());
		if(!stream.empty())
		{
			VideoDecoder decoder;
			VideoDecoder::Config config;
			config.codec = CHIAKI_CODEC_H264;
			config.hardware = true;
			config.width = kWidth;
			config.height = kHeight;
			config.direct_device = device;
			std::string error;
			CHECK(decoder.init(config, error));
			// The decoder holds on to the device by itself
			av_buffer_unref(&device);
			int pictures = 0;
			int direct = 0;
			for(size_t i = 0; i < stream.size(); i++)
			{
				// Not every graphics card takes a picture this small: a decoder that gives up
				// and is replaced along the way is fine, a picture that can't be shown is not
				decoder.push_sample(stream[i].data(), stream[i].size());
				AVFrame *frame = decoder.take_frame();
				if(!frame)
					continue;
				pictures++;
				if(frame->hw_frames_ctx)
					direct++;
				CHECK_EQ(frame->width, kWidth);
				CHECK_EQ(frame->height, kHeight);
				CHECK(renderer.upload(frame));
				av_frame_free(&frame);
			}
			std::printf("    %s: %d of %d pictures came out, %d stayed on the graphics card\n",
				decoder.description().c_str(), pictures, count, direct);
			if(pictures == count)
			{
				// The last picture on the "screen" is the pink it should be, whichever way it got there
				SDL_SetRenderDrawColor(sdl_renderer, 0, 0, 0, 255);
				SDL_RenderClear(sdl_renderer);
				SDL_FRect area{0, 0, (float)kWidth, (float)kHeight};
				renderer.draw(area, AspectMode::Stretch);
				SDL_Rect middle{kWidth / 2, kHeight / 2, 1, 1};
				SDL_Surface *pixel = SDL_RenderReadPixels(sdl_renderer, &middle);
				CHECK(pixel != nullptr);
				if(pixel)
				{
					Uint8 r = 0, g = 0, b = 0, a = 0;
					CHECK(SDL_ReadSurfacePixel(pixel, 0, 0, &r, &g, &b, &a));
					CHECK_NEAR(r, 238, 25);
					CHECK_NEAR(g, 160, 25);
					CHECK_NEAR(b, 143, 25);
					SDL_DestroySurface(pixel);
				}
			}
			decoder.shutdown();
		}
		else
			av_buffer_unref(&device);
	}
	SDL_DestroyRenderer(sdl_renderer);
	SDL_DestroyWindow(window);
	SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

namespace {

// A picture with colours and edges in it, in memory
AVFrame *colourful_picture(int w, int h)
{
	AVFrame *frame = av_frame_alloc();
	frame->format = AV_PIX_FMT_NV12;
	frame->width = w;
	frame->height = h;
	frame->colorspace = AVCOL_SPC_BT709;
	if(av_frame_get_buffer(frame, 0) < 0)
	{
		av_frame_free(&frame);
		return nullptr;
	}
	for(int y = 0; y < h; y++)
		for(int x = 0; x < w; x++)
			frame->data[0][y * frame->linesize[0] + x] = (uint8_t)(40 + (x * 4 / w) * 50);
	for(int y = 0; y < h / 2; y++)
		for(int x = 0; x < w / 2; x++)
		{
			frame->data[1][y * frame->linesize[1] + x * 2] = y < h / 4 ? 90 : 170;
			frame->data[1][y * frame->linesize[1] + x * 2 + 1] = x < w / 4 ? 180 : 100;
		}
	return frame;
}

} // namespace

TEST(a_wrong_picture_is_told_from_the_right_one)
{
	// What direct video is checked with at the start of a stream
	SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
	const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
	SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
	CHECK(video);
	SDL_Window *window = SDL_CreateWindow("Farplay test", 640, 360, SDL_WINDOW_HIDDEN);
	SDL_Renderer *sdl_renderer = window ? SDL_CreateRenderer(window, "software") : nullptr;
	CHECK(sdl_renderer != nullptr);
	if(sdl_renderer)
	{
		VideoRenderer renderer(sdl_renderer);
		AVFrame *right = colourful_picture(320, 180);
		AVFrame *green = colourful_picture(320, 180);
		AVFrame *dark = colourful_picture(320, 180);
		CHECK(right && green && dark);
		if(right && green && dark)
		{
			std::memset(green->data[1], 0, (size_t)green->linesize[1] * 90); // the usual mistake
			std::memset(dark->data[0], 17, (size_t)dark->linesize[0] * 180);
			std::memset(dark->data[1], 128, (size_t)dark->linesize[1] * 90);
			CHECK(renderer.upload(right));
			CHECK(renderer.compare_with(right) == VideoRenderer::Match::Same);
			CHECK(renderer.upload(green));
			CHECK(renderer.compare_with(right) == VideoRenderer::Match::Different);
			CHECK(renderer.upload(dark));
			CHECK(renderer.compare_with(right) == VideoRenderer::Match::Different);
			// Black on both sides says nothing yet
			CHECK(renderer.upload(dark));
			CHECK(renderer.compare_with(dark) == VideoRenderer::Match::Unclear);
			CHECK(renderer.has_frame());
			CHECK_EQ(renderer.width(), 320);
			// Read back as a whole, for a screenshot
			CHECK(renderer.upload(right));
			AVFrame *back = renderer.read_back();
			CHECK(back != nullptr);
			if(back)
			{
				CHECK_EQ(back->width, 320);
				CHECK_EQ(back->height, 180);
				std::string error;
				const std::string path = std::string("farplay-test-read-back.png");
				CHECK(save_frame_png(back, path, error));
				SDL_RemovePath(path.c_str());
				// The colours the picture stands for, in two corners
				const uint8_t *first = back->data[0] + 10 * back->linesize[0] + 10 * 4;
				const uint8_t *last = back->data[0] + 170 * back->linesize[0] + 310 * 4;
				CHECK_NEAR(first[0], 121, 6);
				CHECK_NEAR(first[1], 8, 6);
				CHECK_NEAR(first[2], 0, 6);
				CHECK_NEAR(last[0], 152, 6);
				CHECK_NEAR(last[1], 209, 6);
				CHECK_NEAR(last[2], 255, 6);
				av_frame_free(&back);
			}
		}
		av_frame_free(&right);
		av_frame_free(&green);
		av_frame_free(&dark);
	}
	SDL_DestroyRenderer(sdl_renderer);
	SDL_DestroyWindow(window);
	SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

#if defined(__linux__) && !defined(__ANDROID__)
TEST(direct_video_from_a_shared_buffer)
{
	// Linux: the decoder's picture comes as a buffer other parts of the system can use, and
	// becomes the content of the renderer's textures. Here the buffer is ordinary memory,
	// which the software version of OpenGL accepts. Needs an X11 or Wayland display.
	direct_video_prepare_window(true);
	const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
	SDL_Window *window = video ? SDL_CreateWindow("Farplay test", 640, 360, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN) : nullptr;
	SDL_Renderer *sdl_renderer = window ? SDL_CreateRenderer(window, "opengl") : nullptr;
	SDL_ResetHint(SDL_HINT_VIDEO_FORCE_EGL);
	if(!sdl_renderer)
		std::printf("    skipped: no OpenGL window here (%s)\n", SDL_GetError());
	else
	{
		VideoRenderer renderer(sdl_renderer);
		std::string why;
		AVBufferRef *device = renderer.direct_device(true, &why);
		CHECK(!device && !why.empty()); // HDR has to be converted
		device = renderer.direct_device(false, &why);
		std::printf("    decoding device: %s\n", device ? "yes" : why.c_str());
		av_buffer_unref(&device);

		constexpr int w = 320, h = 180, pitch = 512, rows = 192; // as large as a decoder would make it
		AVFrame *right = colourful_picture(w, h);
		const int fd = memfd_create("picture", 0);
		const size_t size = (size_t)pitch * rows * 3 / 2;
		CHECK(right && fd >= 0 && ftruncate(fd, (off_t)size) == 0);
		uint8_t *memory = (uint8_t *)mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		CHECK(memory != MAP_FAILED);
		if(right && memory != MAP_FAILED)
		{
			for(int y = 0; y < h; y++)
				std::memcpy(memory + y * pitch, right->data[0] + y * right->linesize[0], w);
			for(int y = 0; y < h / 2; y++)
				std::memcpy(memory + (rows + y) * pitch, right->data[1] + y * right->linesize[1], w);
			AVDRMFrameDescriptor desc = {};
			desc.nb_objects = 1;
			desc.objects[0].fd = fd;
			desc.objects[0].size = size;
			desc.objects[0].format_modifier = 0;
			desc.nb_layers = 1;
			desc.layers[0].nb_planes = 2;
			desc.layers[0].planes[0].pitch = pitch;
			desc.layers[0].planes[1].offset = (ptrdiff_t)pitch * rows;
			desc.layers[0].planes[1].pitch = pitch;
			AVFrame *frame = av_frame_alloc();
			frame->format = AV_PIX_FMT_DRM_PRIME;
			frame->width = w;
			frame->height = h;
			frame->colorspace = AVCOL_SPC_BT709;
			frame->buf[0] = av_buffer_alloc(sizeof(desc));
			frame->data[0] = frame->buf[0]->data;
			std::memcpy(frame->data[0], &desc, sizeof(desc));
			if(!renderer.upload(frame))
				std::printf("    skipped: this OpenGL doesn't take ordinary memory (%s)\n", SDL_GetError());
			else
			{
				std::printf("    the picture went in without a copy\n");
				CHECK(renderer.compare_with(right) == VideoRenderer::Match::Same);
				// Several in a row, with drawing in between
				for(int i = 0; i < 5; i++)
				{
					CHECK(renderer.upload(frame));
					renderer.draw(SDL_FRect{0, 0, 640, 360}, AspectMode::Fit);
					SDL_RenderPresent(sdl_renderer);
				}
				CHECK(renderer.compare_with(right) == VideoRenderer::Match::Same);
				// And what comes from memory afterwards is still right
				CHECK(renderer.upload(right));
				CHECK(renderer.compare_with(right) == VideoRenderer::Match::Same);
			}
			av_frame_free(&frame);
			munmap(memory, size);
		}
		av_frame_free(&right);
		if(fd >= 0)
			close(fd);
	}
	SDL_DestroyRenderer(sdl_renderer);
	SDL_DestroyWindow(window);
	if(video)
		SDL_QuitSubSystem(SDL_INIT_VIDEO);
}
#endif

TEST(sharpened_and_enlarged_pictures_keep_their_colours)
{
	// Through whatever the renderer offers here: the graphics card with Direct3D 11 (on
	// Windows always there, if need be as its software device), memory elsewhere
	if(!SDL_InitSubSystem(SDL_INIT_VIDEO))
	{
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
		CHECK(SDL_InitSubSystem(SDL_INIT_VIDEO));
		SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
	}
	SDL_Window *window = SDL_CreateWindow("Farplay test", 640, 360, SDL_WINDOW_HIDDEN);
	SDL_Renderer *sdl_renderer = window ? SDL_CreateRenderer(window, "direct3d11") : nullptr;
	if(window && !sdl_renderer)
	{
		SDL_SetHint(SDL_HINT_RENDER_DIRECT3D11_WARP, "1");
		sdl_renderer = SDL_CreateRenderer(window, "direct3d11");
		SDL_ResetHint(SDL_HINT_RENDER_DIRECT3D11_WARP);
	}
	if(window && !sdl_renderer)
		sdl_renderer = SDL_CreateRenderer(window, "software");
	CHECK(sdl_renderer != nullptr);
	if(sdl_renderer)
	{
		VideoRenderer renderer(sdl_renderer);
		std::printf("    renderer %s, sharpening %s\n", SDL_GetRendererName(sdl_renderer), renderer.sharpens_on_card() ? "on the graphics card" : "in memory");
		AVFrame *frame = av_frame_alloc();
		frame->format = AV_PIX_FMT_NV12;
		frame->width = 320;
		frame->height = 180;
		frame->colorspace = AVCOL_SPC_BT709;
		CHECK(av_frame_get_buffer(frame, 0) >= 0);
		// Pink on the left, a dark blue on the right
		for(int y = 0; y < frame->height; y++)
			for(int x = 0; x < frame->width; x++)
				frame->data[0][y * frame->linesize[0] + x] = x < 160 ? 168 : 60;
		for(int y = 0; y < frame->height / 2; y++)
			for(int x = 0; x < frame->width / 2; x++)
			{
				frame->data[1][y * frame->linesize[1] + x * 2] = x < 80 ? 110 : 160;
				frame->data[1][y * frame->linesize[1] + x * 2 + 1] = x < 80 ? 170 : 110;
			}
		struct Colour
		{
			Uint8 r = 0, g = 0, b = 0, a = 0;
		};
		auto show = [&](int sharpen, bool upscale, int x, int y) {
			renderer.set_sharpen(sharpen);
			renderer.set_upscale(upscale);
			CHECK(renderer.upload(frame));
			SDL_SetRenderDrawColor(sdl_renderer, 0, 0, 0, 255);
			SDL_RenderClear(sdl_renderer);
			SDL_FRect area{0, 0, 640, 360};
			renderer.draw(area, AspectMode::Fit);
			SDL_Rect one{x, y, 1, 1};
			SDL_Surface *pixel = SDL_RenderReadPixels(sdl_renderer, &one);
			Colour c;
			CHECK(pixel && SDL_ReadSurfacePixel(pixel, 0, 0, &c.r, &c.g, &c.b, &c.a));
			SDL_DestroySurface(pixel);
			return c;
		};
		for(int x : {100, 540})
		{
			const Colour plain = show(0, false, x, 200), fine = show(70, true, x, 200);
			CHECK_NEAR(plain.r, fine.r, 2);
			CHECK_NEAR(plain.g, fine.g, 2);
			CHECK_NEAR(plain.b, fine.b, 2);
			if(x == 100)
				CHECK(plain.r > 200 && plain.g > 100 && plain.g < 190);
			else
				CHECK(plain.b > plain.r + 40);
		}
		// Asked to start over, as after the graphics driver was reset
		renderer.graphics_reset();
		CHECK(!renderer.has_frame());
		const Colour again = show(30, true, 100, 200);
		CHECK(again.r > 200);
		av_frame_free(&frame);
	}
	if(sdl_renderer)
		SDL_DestroyRenderer(sdl_renderer);
	if(window)
		SDL_DestroyWindow(window);
	SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

namespace {

bool wait_for(int timeout_ms, const std::function<bool()> &condition)
{
	Uint64 deadline = SDL_GetTicks() + (Uint64)timeout_ms;
	while(!condition())
	{
		if(SDL_GetTicks() >= deadline)
			return false;
		SDL_Delay(1);
	}
	return true;
}

} // namespace

TEST(decoder_thread_decodes_everything_in_order)
{
	// Many samples at once, as after a hold-up in the network: they wait for the decoder,
	// and nothing may get lost or out of order on the way
	const int count = 16;
	auto stream = encode_stream(AV_CODEC_ID_H264, count, true);
	if(stream.empty())
	{
		std::printf("    skipped: this FFmpeg has no software H.264 encoder\n");
		return;
	}
	VideoDecoder decoder;
	VideoDecoder::Config config;
	config.codec = CHIAKI_CODEC_H264;
	config.hardware = false;
	config.width = kWidth;
	config.height = kHeight;
	std::string error;
	CHECK(decoder.init(config, error));
	std::atomic<int> callbacks{0};
	decoder.set_frame_callback([&callbacks] { callbacks++; });
	decoder.start_thread();
	decoder.start_thread(); // once is enough, twice is harmless

	Uint64 before_ns = SDL_GetTicksNS();
	for(auto &sample : stream)
		CHECK(VideoDecoder::sample_cb(sample.data(), sample.size(), 0, false, &decoder));
	CHECK(wait_for(10000, [&] { return decoder.stats().frames_decoded == (uint64_t)count; }));
	Uint64 after_ns = SDL_GetTicksNS();

	VideoDecoder::Stats stats = decoder.stats();
	CHECK_EQ(stats.frames_decoded, (uint64_t)count);
	CHECK_EQ(stats.decode_errors, (uint64_t)0);
	CHECK_EQ(callbacks.load(), count);
	CHECK(!decoder.take_keyframe_request());
	size_t bytes = 0;
	for(auto &sample : stream)
		bytes += sample.size();
	CHECK_EQ(stats.bytes, (uint64_t)bytes);

	// What is waiting to be shown is the last picture, and it knows when it came in
	VideoDecoder::Timing timing;
	AVFrame *frame = decoder.take_frame(&timing);
	CHECK(frame != nullptr);
	if(frame)
	{
		int luma = frame->data[0][frame->linesize[0] * (kHeight / 2) + kWidth / 2];
		CHECK_NEAR(luma, 60 + (count - 1) * 12, 6);
		CHECK(timing.arrival_ns >= before_ns);
		CHECK(timing.decoded_ns >= timing.arrival_ns);
		CHECK(timing.decoded_ns <= after_ns);
		CHECK(timing.decode_ms >= 0.0);
		CHECK(timing.decode_ms <= (double)(timing.decoded_ns - timing.arrival_ns) / 1e6 + 0.001);
		av_frame_free(&frame);
	}
	CHECK(decoder.take_frame() == nullptr);
	// The others were replaced before anyone collected them
	CHECK_EQ(decoder.stats().frames_dropped, (uint64_t)count - 1);
	decoder.shutdown();
}

TEST(decoder_hands_out_the_reserve_in_order)
{
	const int count = 10;
	auto stream = encode_stream(AV_CODEC_ID_H264, count, true);
	if(stream.empty())
	{
		std::printf("    skipped: this FFmpeg has no software H.264 encoder\n");
		return;
	}
	VideoDecoder decoder;
	VideoDecoder::Config config;
	config.codec = CHIAKI_CODEC_H264;
	config.hardware = false;
	config.width = kWidth;
	config.height = kHeight;
	std::string error;
	CHECK(decoder.init(config, error));
	decoder.set_reserve(3, 3, 60000);
	for(auto &sample : stream)
		CHECK(VideoDecoder::sample_cb(sample.data(), sample.size(), 0, false, &decoder));
	const int decoded = (int)decoder.stats().frames_decoded;
	CHECK(decoded >= 4);
	CHECK_EQ(decoder.stats().frames_dropped, (uint64_t)decoded - 3);
	uint64_t last_ns = 0;
	int last_luma = 0;
	for(int i = 0; i < 3; i++)
	{
		VideoDecoder::Timing timing;
		AVFrame *frame = decoder.take_frame(&timing);
		CHECK(frame != nullptr);
		if(!frame)
			continue;
		const int luma = frame->data[0][frame->linesize[0] * (kHeight / 2) + kWidth / 2];
		CHECK(luma > last_luma); // each picture of the stream is brighter than the last
		CHECK(timing.decoded_ns > last_ns);
		last_luma = luma;
		last_ns = timing.decoded_ns;
		av_frame_free(&frame);
	}
	CHECK(decoder.take_frame() == nullptr);
	// Pictures left waiting go away with the decoder
	for(auto &sample : stream)
		VideoDecoder::sample_cb(sample.data(), sample.size(), 0, false, &decoder);
	decoder.shutdown();
	CHECK(decoder.take_frame() == nullptr);
}

TEST(decoder_intake_never_waits_and_lets_go_when_far_behind)
{
	typedef VideoDecoder::Intake Intake;
	Intake intake;
	bool ask = true;
	// Whatever arrives joins the queue, a burst of pictures after a hold-up included
	for(size_t waiting = 0; waiting < Intake::kLimit; waiting++)
	{
		CHECK(intake.decide(waiting, false, false, ask) == Intake::Do::Queue);
		CHECK(!ask);
	}
	// Half a second behind: what waits is let go, and a keyframe asked for
	CHECK(intake.decide(Intake::kLimit, false, false, ask) == Intake::Do::FlushAndDrop);
	CHECK(ask);
	CHECK(intake.awaiting_keyframe);
	// Pictures that build on what was let go are no use, however few are waiting now
	CHECK(intake.decide(0, false, false, ask) == Intake::Do::Drop);
	CHECK(!ask);
	// The parameter sets always get through
	CHECK(intake.decide(0, true, false, ask) == Intake::Do::Queue);
	CHECK(intake.awaiting_keyframe);
	// If pictures keep coming, the request didn't arrive: it is made again
	int asked = 0;
	for(int i = 0; i < 2 * Intake::kAskAgainAfter; i++)
	{
		CHECK(intake.decide(0, false, false, ask) == Intake::Do::Drop);
		asked += ask ? 1 : 0;
	}
	CHECK_EQ(asked, 2);
	// The keyframe ends it
	CHECK(intake.decide(0, false, true, ask) == Intake::Do::Queue);
	CHECK(!ask);
	CHECK(!intake.awaiting_keyframe);
	CHECK(intake.decide(1, false, false, ask) == Intake::Do::Queue);

	// Far behind when a keyframe happens to arrive: it starts afresh without asking
	Intake lucky;
	CHECK(lucky.decide(Intake::kLimit + 3, false, true, ask) == Intake::Do::FlushAndQueue);
	CHECK(!ask);
	CHECK(!lucky.awaiting_keyframe);

	// Telling the kinds of sample apart
	const uint8_t h264_key[] = {0, 0, 0, 1, 0x67, 1, 2, 0, 0, 1, 0x68, 3, 0, 0, 1, 0x65, 9, 9};
	const uint8_t h264_other[] = {0, 0, 0, 1, 0x41, 9, 9, 9};
	const uint8_t h264_sets[] = {0, 0, 0, 1, 0x67, 1, 2, 0, 0, 1, 0x68, 3};
	CHECK(VideoDecoder::is_keyframe(h264_key, sizeof(h264_key), false));
	CHECK(!VideoDecoder::is_keyframe(h264_other, sizeof(h264_other), false));
	CHECK(!VideoDecoder::is_keyframe(h264_sets, sizeof(h264_sets), false));
	CHECK(VideoDecoder::is_header(h264_sets, sizeof(h264_sets), false));
	CHECK(!VideoDecoder::is_header(h264_key, sizeof(h264_key), false));
	// H.265: the kind is in bits 1 to 6. 19 is a keyframe, 1 an ordinary picture, 32 to 34 the sets
	const uint8_t hevc_key[] = {0, 0, 0, 1, 0x40, 1, 0, 0, 1, 0x42, 1, 0, 0, 1, 0x44, 1, 0, 0, 1, 19 << 1, 1, 9};
	const uint8_t hevc_other[] = {0, 0, 0, 1, 1 << 1, 1, 9, 9};
	CHECK(VideoDecoder::is_keyframe(hevc_key, sizeof(hevc_key), true));
	CHECK(!VideoDecoder::is_keyframe(hevc_other, sizeof(hevc_other), true));
	CHECK(!VideoDecoder::is_keyframe(nullptr, 0, true));
	// A picture coded on its own counts without the label too: the streaming core goes on
	// from it, and nothing would ever be shown again if the decoder kept waiting
	const uint8_t h264_own[] = {0, 0, 0, 1, 0x41, 0x88, 9, 9};       // first_mb 0, slice type 7 (I)
	const uint8_t h264_building[] = {0, 0, 0, 1, 0x41, 0x98, 9, 9};  // slice type 5 (P)
	const uint8_t hevc_own[] = {0, 0, 0, 1, 1 << 1, 1, 0xd8, 9, 9};      // first slice, set 0, type 2 (I)
	const uint8_t hevc_building[] = {0, 0, 0, 1, 1 << 1, 1, 0xd0, 9, 9}; // type 1 (P)
	CHECK(VideoDecoder::is_keyframe(h264_own, sizeof(h264_own), false));
	CHECK(!VideoDecoder::is_keyframe(h264_building, sizeof(h264_building), false));
	CHECK(VideoDecoder::is_keyframe(hevc_own, sizeof(hevc_own), true));
	CHECK(!VideoDecoder::is_keyframe(hevc_building, sizeof(hevc_building), true));
	// Cut off anywhere it is not a keyframe, and nothing is read past the end
	for(size_t size = 0; size < 7; size++)
	{
		std::vector<uint8_t> cut(hevc_own, hevc_own + size);
		CHECK(!VideoDecoder::is_keyframe(cut.data(), cut.size(), true));
	}
	// And in real streams: the first picture is one, the others are not
	for(AVCodecID id : {AV_CODEC_ID_H264, AV_CODEC_ID_HEVC})
	{
		auto stream = encode_stream(id, 5, true);
		int keys = 0;
		for(auto &sample : stream)
			keys += VideoDecoder::is_keyframe(sample.data(), sample.size(), id == AV_CODEC_ID_HEVC) ? 1 : 0;
		if(!stream.empty())
			CHECK_EQ(keys, 1);
	}
}

TEST(decoder_thread_does_not_ask_for_a_keyframe_it_already_has)
{
	auto stream = encode_stream(AV_CODEC_ID_H264, 6, true);
	if(stream.empty())
	{
		std::printf("    skipped: this FFmpeg has no software H.264 encoder\n");
		return;
	}
	VideoDecoder decoder;
	VideoDecoder::Config config;
	config.codec = CHIAKI_CODEC_H264;
	config.hardware = false;
	config.width = kWidth;
	config.height = kHeight;
	std::string error;
	CHECK(decoder.init(config, error));
	decoder.start_thread();
	// Bad data with a keyframe right behind it: by the time the failure is noticed, what
	// would be asked for is there. Asking all the same would freeze the picture once more.
	std::vector<uint8_t> garbage(2000, 0x5a);
	for(int i = 0; i < 3; i++)
		CHECK(VideoDecoder::sample_cb(garbage.data(), garbage.size(), 0, false, &decoder));
	for(auto &sample : stream)
		CHECK(VideoDecoder::sample_cb(sample.data(), sample.size(), 0, false, &decoder));
	CHECK(wait_for(10000, [&] { return decoder.stats().frames_decoded == 6; }));
	CHECK_EQ(decoder.stats().decode_errors, (uint64_t)3);
	CHECK(!decoder.take_keyframe_request());
	decoder.shutdown();
}

TEST(decoder_thread_survives_a_flood)
{
	// Far more at once than the decoder can have waiting, handed over without a pause:
	// the one handing over is never held up for long, and the decoder ends up with a
	// picture again once a keyframe has come
	const int count = 12;
	auto stream = encode_stream(AV_CODEC_ID_H264, count, true);
	if(stream.empty())
	{
		std::printf("    skipped: this FFmpeg has no software H.264 encoder\n");
		return;
	}
	VideoDecoder decoder;
	VideoDecoder::Config config;
	config.codec = CHIAKI_CODEC_H264;
	config.hardware = false;
	config.width = kWidth;
	config.height = kHeight;
	std::string error;
	CHECK(decoder.init(config, error));
	decoder.start_thread();
	Uint64 before = SDL_GetTicks();
	const int rounds = 40;
	for(int round = 0; round < rounds; round++)
		for(auto &sample : stream)
			CHECK(VideoDecoder::sample_cb(sample.data(), sample.size(), 0, false, &decoder));
	Uint64 handing_over_ms = SDL_GetTicks() - before;
	std::printf("    %d samples handed over in %d ms, the decoder fell behind %d times\n", rounds * (int)stream.size(),
		(int)handing_over_ms, (int)decoder.stats().fell_behind);
	// Decoding them all takes far longer than taking them in may
	CHECK(handing_over_ms < 2000);
	CHECK(decoder.stats().fell_behind > 0);
	// Whatever came before: a stream that starts with a keyframe is shown to its last
	// picture again. Handed over while the decoder is still busy with the flood it may be
	// let go as well, so it gets several goes at it.
	bool whole = false;
	for(int attempt = 0; attempt < 20 && !whole; attempt++)
	{
		uint64_t last_ns = 0;
		for(auto &sample : stream)
		{
			last_ns = SDL_GetTicksNS();
			CHECK(VideoDecoder::sample_cb(sample.data(), sample.size(), 0, false, &decoder));
		}
		whole = wait_for(500, [&] {
			VideoDecoder::Timing timing;
			AVFrame *frame = decoder.take_frame(&timing);
			// Times pass through the decoder in microseconds
			bool last = frame && timing.arrival_ns / 1000 >= last_ns / 1000
				&& std::abs((int)frame->data[0][frame->linesize[0] * (kHeight / 2) + kWidth / 2] - (60 + (count - 1) * 12)) <= 6;
			av_frame_free(&frame);
			return last;
		});
	}
	CHECK(whole);
	decoder.shutdown();
}

TEST(decoder_thread_asks_for_a_keyframe_after_bad_data)
{
	const int count = 6;
	auto stream = encode_stream(AV_CODEC_ID_H264, count, true);
	if(stream.empty())
	{
		std::printf("    skipped: this FFmpeg has no software H.264 encoder\n");
		return;
	}
	VideoDecoder decoder;
	VideoDecoder::Config config;
	config.codec = CHIAKI_CODEC_H264;
	config.hardware = false;
	config.width = kWidth;
	config.height = kHeight;
	std::string error;
	CHECK(decoder.init(config, error));
	decoder.start_thread();

	// Handing over never fails: what went wrong is only known once the thread got to it
	std::vector<uint8_t> garbage(2000, 0x5a);
	CHECK(VideoDecoder::sample_cb(garbage.data(), garbage.size(), 0, false, &decoder));
	CHECK(wait_for(10000, [&] { return decoder.stats().decode_errors >= 1; }));
	CHECK(decoder.take_keyframe_request());
	CHECK(!decoder.take_keyframe_request());

	// A keyframe (here: the stream from its start) puts things right
	for(auto &sample : stream)
		CHECK(VideoDecoder::sample_cb(sample.data(), sample.size(), 0, false, &decoder));
	CHECK(wait_for(10000, [&] { return decoder.stats().frames_decoded == (uint64_t)count; }));
	CHECK(!decoder.take_keyframe_request());
	AVFrame *frame = decoder.take_frame();
	CHECK(frame != nullptr);
	av_frame_free(&frame);

	// Stopping with samples still waiting doesn't hang, and the decoder can be used again
	for(int round = 0; round < 3; round++)
		for(auto &sample : stream)
			VideoDecoder::sample_cb(sample.data(), sample.size(), 0, false, &decoder);
	decoder.shutdown();
	CHECK(decoder.init(config, error));
	for(auto &sample : stream)
		CHECK(decoder.push_sample(sample.data(), sample.size()));
	CHECK_EQ(decoder.stats().frames_decoded, (uint64_t)count);
	decoder.shutdown();
}
