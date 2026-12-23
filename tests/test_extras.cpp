// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// Night mode, the glow around the picture, the last minute of a stream and the list of past ones
#include "test.h"

#include "glow.h"
#include "night_sound.h"
#include "report_files.h"
#include "settings.h"
#include "stream_history.h"
#include "stream_report.h"
#include "util.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

using namespace fp;

namespace {

constexpr int kRate = 48000;
constexpr size_t kPacket = 480;

// Stereo, from a function of the time in seconds that gives -1..1 for the left side;
// the right side is half as loud
std::vector<int16_t> sound(double seconds, const std::function<double(double)> &left)
{
	std::vector<int16_t> out;
	for(size_t i = 0; i < (size_t)(seconds * kRate); i++)
	{
		const double v = std::clamp(left((double)i / kRate), -1.0, 1.0) * 32767.0;
		out.push_back((int16_t)std::lrint(v));
		out.push_back((int16_t)std::lrint(v * 0.5));
	}
	return out;
}

double tone(double t, double db) { return std::pow(10.0, db / 20.0) * std::sin(2 * 3.14159265358979 * 440 * t); }

void play(NightSound &night, std::vector<int16_t> &samples)
{
	for(size_t at = 0; at < samples.size(); at += kPacket * 2)
		night.process(samples.data() + at, std::min(kPacket, (samples.size() - at) / 2), 2, kRate);
}

// Loudest sample of one side between two times, in decibels
double peak_db(const std::vector<int16_t> &samples, double from, double to, int side = 0)
{
	int peak = 0;
	for(size_t i = (size_t)(from * kRate); i < (size_t)(to * kRate) && i * 2 + 1 < samples.size(); i++)
		peak = std::max(peak, std::abs((int)samples[i * 2 + (size_t)side]));
	return 20.0 * std::log10(std::max(peak, 1) / 32768.0);
}

struct SoftWindow
{
	SDL_Surface *surface;
	SDL_Renderer *renderer;
	SoftWindow(int w, int h) : surface(SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32)), renderer(SDL_CreateSoftwareRenderer(surface)) {}
	~SoftWindow()
	{
		SDL_DestroyRenderer(renderer);
		SDL_DestroySurface(surface);
	}
	SDL_Color at(int x, int y)
	{
		SDL_Color c = {};
		SDL_ReadSurfacePixel(surface, x, y, &c.r, &c.g, &c.b, &c.a);
		return c;
	}
};

} // namespace

TEST(night_sound_brings_loud_and_quiet_together)
{
	auto change = [](double db) {
		NightSound night;
		night.set_on(true);
		std::vector<int16_t> s = sound(4, [&](double t) { return tone(t, db); });
		const double before = peak_db(s, 3, 4), before_right = peak_db(s, 3, 4, 1);
		play(night, s);
		// Both sides by the same amount
		CHECK_NEAR(peak_db(s, 3, 4) - before, peak_db(s, 3, 4, 1) - before_right, 0.6);
		return peak_db(s, 3, 4) - before;
	};
	CHECK(change(-40) > 8);
	CHECK(change(-30) > 3);
	CHECK(change(-3) < -7);
	// What was louder stays louder
	double last = -200;
	for(double db = -90; db <= 0; db += 0.5)
	{
		const double out = db + NightSound::settled_gain_db(db);
		CHECK(out > last);
		last = out;
	}
	// Hiss isn't brought up
	CHECK_NEAR(NightSound::settled_gain_db(-70), 0, 1e-9);
	CHECK_NEAR(change(-75), 0, 1.0);
	NightSound night;
	night.set_on(true);
	std::vector<int16_t> silence(kRate * 2, 0);
	play(night, silence);
	CHECK(std::all_of(silence.begin(), silence.end(), [](int16_t v) { return v == 0; }));
}

TEST(night_sound_catches_an_explosion)
{
	NightSound night;
	night.set_on(true);
	// Whispering, then a bang at full loudness in the middle of a packet, then whispering
	std::vector<int16_t> s = sound(5, [](double t) { return t > 2.003 && t < 2.5 ? tone(t, 0) : tone(t, -38); });
	play(night, s);
	const double quiet = peak_db(s, 1.5, 1.9), bang = peak_db(s, 2.1, 2.4), after = peak_db(s, 4.5, 5);
	CHECK(quiet > -31);
	CHECK(bang < -8);
	CHECK(bang > quiet);
	CHECK_NEAR(after, quiet, 1.0);
	// Its first moment must not turn into the harsh noise of samples cut off at full scale
	int cut = 0;
	for(int16_t v : s)
		cut += v >= 32767 || v <= -32768;
	CHECK(cut < 20);
}

TEST(night_sound_changes_without_a_click)
{
	NightSound night;
	std::vector<int16_t> s = sound(3, [](double t) { return tone(t, -30); });
	const std::vector<int16_t> sent = s;
	CHECK(!night.busy());
	for(size_t at = 0; at < s.size(); at += kPacket * 2)
	{
		if(at == kPacket * 2 * 100)
			night.set_on(true);
		if(at == kPacket * 2 * 200)
			night.set_on(false);
		night.process(s.data() + at, kPacket, 2, kRate);
	}
	CHECK(!night.busy());
	// Untouched before, and again a moment after
	CHECK(std::equal(s.begin(), s.begin() + (std::ptrdiff_t)(kPacket * 2 * 100), sent.begin()));
	CHECK(std::equal(s.end() - (std::ptrdiff_t)(kPacket * 2 * 60), s.end(), sent.end() - (std::ptrdiff_t)(kPacket * 2 * 60)));
	// The steepest step of the loudest it gets, and hardly more than that anywhere
	int peak = 0, step = 0;
	for(size_t i = 2; i < s.size(); i += 2)
	{
		peak = std::max(peak, std::abs((int)s[i]));
		step = std::max(step, std::abs(s[i] - s[i - 2]));
	}
	CHECK(peak > 1200);
	CHECK(step < peak * 2 * 3.1416 * 440 / kRate * 1.1);
	// Nonsense does nothing
	night.set_on(true);
	night.process(nullptr, 480, 2, kRate);
	night.process(s.data(), 0, 2, kRate);
	night.process(s.data(), 480, 0, kRate);
	night.process(s.data(), 7, 2, kRate); // an odd size is fine
	// An hour of it must not take noticeable time
	std::vector<int16_t> minute = sound(60, [](double t) { return tone(t, -20); });
	const Uint64 started = SDL_GetTicksNS();
	play(night, minute);
	const double ms = (double)(SDL_GetTicksNS() - started) / 1e6;
	std::printf("    a minute of sound takes %.0f ms (%.2f %% of a processor)\n", ms, ms / 600.0);
	CHECK(ms < 3000);
}

TEST(glow_knows_the_bars)
{
	SDL_FRect bars[2];
	// A 16:9 picture in a wider, a taller and a fitting window
	CHECK_EQ(PictureGlow::bars({100, 0, 800, 450}, {0, 0, 1000, 450}, bars), 2);
	CHECK_NEAR(bars[0].w, 100, 1e-3);
	CHECK_NEAR(bars[1].x, 900, 1e-3);
	CHECK_NEAR(bars[1].h, 450, 1e-3);
	CHECK_EQ(PictureGlow::bars({0, 60, 800, 450}, {0, 0, 800, 570}, bars), 2);
	CHECK_NEAR(bars[0].h, 60, 1e-3);
	CHECK_NEAR(bars[1].y, 510, 1e-3);
	CHECK_EQ(PictureGlow::bars({0, 0, 800, 450}, {0, 0, 800, 450}, bars), 0);
	CHECK_EQ(PictureGlow::bars({0.5f, 0, 799, 450}, {0, 0, 800, 450}, bars), 0);
	CHECK_EQ(PictureGlow::bars({-50, 0, 900, 450}, {0, 0, 800, 450}, bars), 0);
}

TEST(glow_goes_on_where_the_picture_ends)
{
	SoftWindow window(1000, 450);
	CHECK(window.renderer != nullptr);
	if(!window.renderer)
		return;
	// Red on the left, blue on the right
	SDL_Surface *surface = SDL_CreateSurface(1280, 720, SDL_PIXELFORMAT_RGBA32);
	const SDL_Rect left{0, 0, 640, 720};
	SDL_FillSurfaceRect(surface, nullptr, SDL_MapSurfaceRGB(surface, 0, 0, 200));
	SDL_FillSurfaceRect(surface, &left, SDL_MapSurfaceRGB(surface, 200, 0, 0));
	SDL_Texture *picture = SDL_CreateTextureFromSurface(window.renderer, surface);
	SDL_DestroySurface(surface);
	const SDL_FRect src{0, 0, 1280, 720}, at{100, 0, 800, 450}, area{0, 0, 1000, 450};
	auto draw = [&](PictureGlow &glow, int strength) {
		SDL_SetRenderDrawColor(window.renderer, 0, 0, 0, 255);
		SDL_RenderClear(window.renderer);
		glow.draw(at, area, strength);
		SDL_FlushRenderer(window.renderer);
	};
	{
		PictureGlow glow(window.renderer);
		// Not with this renderer, unless asked for
		glow.prepare(picture, src);
		CHECK(glow.empty());
		draw(glow, 100);
		CHECK_EQ((int)window.at(90, 200).r, 0);

		glow.allow_software();
		glow.prepare(picture, src);
		CHECK(!glow.empty());
		CHECK(SDL_GetRenderTarget(window.renderer) == nullptr);
		draw(glow, 100);
		const SDL_Color near_left = window.at(90, 200), far_left = window.at(10, 200), near_right = window.at(909, 200), middle = window.at(500, 200);
		CHECK(near_left.r > 120 && near_left.r < 200 && near_left.b < 10);
		CHECK(near_right.b > 120 && near_right.b < 200 && near_right.r < 10);
		CHECK(far_left.r > 15 && far_left.r < near_left.r / 2);
		CHECK(middle.r == 0 && middle.g == 0 && middle.b == 0); // the picture goes there
		draw(glow, 50);
		CHECK_NEAR(window.at(90, 200).r, near_left.r / 2.0, 6);
		draw(glow, 0);
		CHECK_EQ((int)window.at(90, 200).r, 0);

		// A flash of white shows a little, and more and more if it stays
		SDL_SetTextureColorMod(picture, 0, 0, 0);
		glow.prepare(picture, src);
		draw(glow, 100);
		const int first = window.at(90, 200).r;
		CHECK(first < near_left.r && first > 0);
		for(int i = 0; i < 80; i++)
			glow.prepare(picture, src);
		draw(glow, 100);
		CHECK(window.at(90, 200).r < 8);
		glow.reset();
		CHECK(glow.empty());
	}
	SDL_DestroyTexture(picture);
}

TEST(report_shows_the_last_minute)
{
	StreamReport report;
	const uint64_t ms = 1000000ull, start = 5000 * ms;
	CHECK(report.recent(240, start).empty());
	StreamReport::Setup setup;
	setup.fps = 60;
	setup.when = "2026-12-22 22:20";
	report.begin(setup, start);
	CHECK_EQ(report.setup().when, setup.when);
	// Ten seconds of even pictures, a wait of 600 ms, then two more seconds, one with a loss
	uint64_t t = start;
	auto go = [&](int seconds) {
		for(int i = 0; i < seconds * 50; i++)
			report.arrived(t += 20 * ms, 1000, 0);
	};
	go(10);
	t += 580 * ms;
	report.arrived(t += 20 * ms, 1000, 3);
	go(2);
	std::vector<StreamReport::Moment> moments = report.recent(240, t);
	CHECK_EQ(moments.size(), (size_t)240);
	// Nothing before the start, 12.6 seconds of something at the end
	CHECK(moments[100].gap_ms < 0);
	int filled = 0, held = 0;
	uint32_t missing = 0;
	for(const auto &m : moments)
	{
		filled += m.gap_ms >= 0;
		held += m.gap_ms > 500;
		missing += m.missing;
	}
	CHECK(filled >= 50 && filled <= 52);
	CHECK(held >= 2 && held <= 3); // the wait shows for as long as it was
	CHECK_EQ(missing, 3u);
	CHECK_NEAR(moments[238].gap_ms, 20, 0.01);
	// No more pictures: that shows while it is going on
	moments = report.recent(240, t + 2000 * ms);
	CHECK(moments.back().gap_ms > 1900);
	CHECK(moments[234].gap_ms > 1900);
	CHECK_NEAR(moments[225].gap_ms, 20, 0.01);
	// After a pause longer than what is remembered nothing old is left
	t += 100000 * ms;
	report.arrived(t, 1000, 0);
	go(1);
	moments = report.recent(240, t);
	CHECK(moments[0].gap_ms > 99000);
	CHECK_EQ(moments[239].missing, 0u);
	missing = 0;
	for(const auto &m : moments)
		missing += m.missing;
	CHECK_EQ(missing, 0u);
}

TEST(history_compares_streams)
{
	StreamHistory history;
	CHECK(history.verdict().empty());
	auto stream = [](bool home, int seconds, double smooth) {
		StreamRecord r;
		r.when = "2026-12-22 22:20";
		r.home = home;
		r.seconds = seconds;
		r.smooth = smooth;
		r.delay_ms = home ? 10 : 30;
		return r;
	};
	CHECK(!history.add(stream(true, 59, 1)));
	CHECK(history.add(stream(false, 600, 0.6)));
	CHECK(history.verdict().empty()); // nothing to compare with
	CHECK(history.add(stream(true, 1200, 0.98)));
	CHECK(history.verdict().empty()); // the other one was somewhere else
	CHECK(history.add(stream(false, 1800, 0.8)));
	StreamAverage away = history.average(false);
	CHECK_EQ(away.streams, (size_t)2);
	CHECK_EQ(away.seconds, 2400);
	CHECK_NEAR(away.smooth, 0.75, 1e-9); // the longer one counts for more
	CHECK_NEAR(away.delay_ms, 30, 1e-9);
	CHECK_EQ(history.average(true).streams, (size_t)1);
	CHECK(history.verdict().find("was smoother than the one before it: smooth 80 %") != std::string::npos);
	history.add(stream(false, 900, 0.77));
	CHECK(history.verdict().find("about as smooth as the 2 before it (77 %, before that 75 %)") != std::string::npos);
	history.add(stream(false, 900, 0.4));
	CHECK(history.verdict().find("less smooth than the 3 before it") != std::string::npos);
	history.add(stream(false, 90, 0.9)); // too short to say anything
	CHECK(history.verdict().empty());

	for(size_t i = 0; i < StreamHistory::kMost + 20; i++)
		history.add(stream(true, 100 + (int)i, 1));
	CHECK_EQ(history.records().size(), StreamHistory::kMost);
	CHECK_EQ(history.records().back().seconds, 100 + (int)StreamHistory::kMost + 19);

	CHECK_EQ(duration_text(20), std::string("1 min"));
	CHECK_EQ(duration_text(250), std::string("4 min"));
	CHECK_EQ(duration_text(72 * 60), std::string("1 h 12 min"));
}

TEST(history_is_kept)
{
	const std::string path = pref_path() + "farplay-test-history.json";
	SDL_RemovePath(path.c_str());
	StreamHistory a, b;
	CHECK(!b.load(path));
	StreamRecord r;
	r.when = "2026-12-22 22:20";
	r.file = "Stream 2026-12-22 22.31.07.txt";
	r.home = false;
	r.link = "Wi-Fi";
	r.seconds = 660;
	r.height = 720;
	r.fps = 60;
	r.mbit = 9.76;
	r.smooth = 0.7123;
	r.lost = 0.00042;
	r.delay_ms = 33.6;
	r.ping_ms = 28;
	a.add(r);
	a.add(r);
	CHECK(a.save(path));
	CHECK(b.load(path));
	CHECK_EQ(b.records().size(), (size_t)2);
	if(b.records().size() == 2)
	{
		const StreamRecord &q = b.records()[1];
		CHECK_EQ(q.when, r.when);
		CHECK_EQ(q.file, r.file);
		CHECK_EQ(q.link, r.link);
		CHECK(!q.home);
		CHECK_EQ(q.seconds, 660);
		CHECK_EQ(q.height, 720);
		CHECK_NEAR(q.mbit, 9.8, 1e-9);
		CHECK_NEAR(q.smooth, 0.712, 1e-9);
		CHECK_NEAR(q.lost, 0.00042, 1e-9);
		CHECK_NEAR(q.delay_ms, 33.6, 1e-9);
	}
	SDL_RemovePath(path.c_str());
	// Whatever is in the file, it neither crashes nor gets anywhere
	for(const char *bad : {"", "[]", "{", "{\"streams\": 3}", "{\"version\": 1}"})
		CHECK(!b.from_json(bad));
	CHECK(b.records().empty());
	CHECK(b.from_json("{\"streams\": [7, {\"seconds\": 1e300, \"smooth\": -4, \"ping_ms\": \"x\", \"when\": 5, \"file\": \"../../secrets.txt\", \"home\": \"no\"}, {\"seconds\": 5}]}"));
	CHECK_EQ(b.records().size(), (size_t)1);
	CHECK(b.records()[0].file.empty());
	CHECK_NEAR(b.records()[0].smooth, 0, 1e-9);
	std::string text;
	CHECK(!load_report(pref_path(), "", text));
	CHECK(!load_report("", "x.txt", text));
	CHECK(!load_report(pref_path(), "there is no such file.txt", text));
}

TEST(settings_keep_glow_and_night_mode)
{
	Settings s;
	CHECK_EQ(s.glow, 50);
	CHECK(!s.night_sound);
	s.glow = 0;
	s.night_sound = true;
	Settings r;
	CHECK(r.from_json(s.to_json()));
	CHECK_EQ(r.glow, 0);
	CHECK(r.night_sound);
	CHECK(r.from_json("{\"video\": {\"glow\": 900}}"));
	CHECK(r.glow >= 0 && r.glow <= 100);
}
