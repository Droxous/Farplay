// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "test.h"

#include "report_files.h"
#include "stream_report.h"
#include "util.h"

#include <SDL3/SDL.h>

#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace fp;

namespace {

constexpr uint64_t kMs = 1000000ull;
constexpr uint64_t kSecond = 1000000000ull;

struct Scenario
{
	int seconds = 60;
	int fps = 60;
	double decode_ms = 2.0;
	double app_wait_ms = 1.0;
	double display_wait_ms = 2.0;
	// Every so many pictures one arrives this much late (0 = never)
	int late_every = 0;
	double late_ms = 0;
	// Every so many pictures one is lost on the way
	int lost_every = 0;
	double loss = 0;
	int audio_dry_every_s = 0;
	// After this many seconds no picture comes for a while, with or without the sound running dry
	int pause_at_s = 0;
	double pause_ms = 0;
	bool pause_dry = false;
	// Every so many pictures drawing one takes this much longer
	int draw_stall_every = 0;
	double draw_stall_ms = 0;
	// Every so many pictures the console leaves one out (nothing is lost)
	int unsent_every = 0;
	// Every so many pictures decoding one takes this long instead
	int decode_slow_every = 0;
	double decode_slow_ms = 0;
	// Every so many seconds this many pictures are lost at once
	int dropout_every_s = 0;
	int dropout_pictures = 0;
	std::string decoder = "hevc (d3d11va)";
	std::string direct_video;
};

void run(StreamReport &report, const Scenario &sc, const std::function<void(StreamReport &, uint64_t, int)> &each_second = nullptr)
{
	StreamReport::Setup setup;
	setup.app_version = "0.0.0";
	setup.system = "Test";
	setup.when = "2026-01-01 12:00";
	setup.width = 1920;
	setup.height = 1080;
	setup.fps = sc.fps;
	setup.bitrate_kbps = 15000;
	setup.codec = "H.265";
	uint64_t t0 = 5 * kSecond;
	report.begin(setup, t0);
	StreamReport::Device device;
	device.decoder = sc.decoder;
	device.direct_video = sc.direct_video;
	device.renderer = "direct3d11";
	device.refresh_hz = 60;
	report.set_device(device);

	const uint64_t frame_ns = kSecond / (uint64_t)sc.fps;
	StreamReport::Reading reading;
	int total = sc.seconds * sc.fps;
	int next_reading = 1;
	// By how much everything has moved back after a pause
	uint64_t shift = 0;
	bool dry_pending = false;
	for(int i = 0; i < total; i++)
	{
		if(sc.pause_at_s && i == sc.pause_at_s * sc.fps + sc.fps / 2)
		{
			shift += (uint64_t)(sc.pause_ms * (double)kMs);
			dry_pending = sc.pause_dry;
		}
		uint64_t arrival = t0 + shift + (uint64_t)i * frame_ns;
		if(sc.unsent_every && i % sc.unsent_every == sc.unsent_every - 1)
			continue;
		if(sc.lost_every && i % sc.lost_every == sc.lost_every - 1)
		{
			reading.lost_total++;
			continue;
		}
		if(sc.late_every && i % sc.late_every == sc.late_every - 1)
			arrival += (uint64_t)(sc.late_ms * (double)kMs);
		report.arrived(arrival, 30000);
		StreamReport::Picture p;
		p.arrival_ns = arrival;
		p.decode_ms = sc.decode_ms;
		if(sc.decode_slow_every && i % sc.decode_slow_every == sc.decode_slow_every - 1)
			p.decode_ms = sc.decode_slow_ms;
		p.decoded_ns = arrival + (uint64_t)(p.decode_ms * (double)kMs);
		p.taken_ns = p.decoded_ns + (uint64_t)(sc.app_wait_ms * (double)kMs);
		p.display_wait_ms = sc.display_wait_ms;
		p.shown_ns = p.taken_ns + kMs + (uint64_t)(sc.display_wait_ms * (double)kMs);
		if(sc.draw_stall_every && i % sc.draw_stall_every == sc.draw_stall_every - 1)
			p.shown_ns += (uint64_t)(sc.draw_stall_ms * (double)kMs);
		report.shown(p);
		if(i / sc.fps >= next_reading)
		{
			reading.ping_ms = 4;
			reading.loss = sc.loss;
			reading.audio_queue_ms = 45;
			if(sc.audio_dry_every_s && next_reading % sc.audio_dry_every_s == 0)
				reading.audio_dry_total++;
			if(sc.dropout_every_s && next_reading % sc.dropout_every_s == 0)
				reading.lost_total += (uint64_t)sc.dropout_pictures;
			if(dry_pending)
				reading.audio_dry_total++;
			dry_pending = false;
			report.reading(reading, t0 + shift + (uint64_t)next_reading * kSecond + kMs);
			if(each_second)
				each_second(report, t0 + shift + (uint64_t)next_reading * kSecond + kMs, next_reading);
			next_reading++;
		}
	}
	// As the session does: a last reading before it ends
	report.reading(reading, t0 + shift + (uint64_t)sc.seconds * kSecond - kMs);
	report.end(t0 + shift + (uint64_t)sc.seconds * kSecond);
}

bool mentions(const StreamReport::Summary &s, const char *what)
{
	for(const std::string &f : s.findings)
		if(f.find(what) != std::string::npos)
			return true;
	return false;
}

} // namespace

TEST(report_of_a_clean_stream)
{
	StreamReport report;
	CHECK(!report.started());
	CHECK(report.text().empty());
	Scenario sc;
	run(report, sc);
	CHECK(report.started());
	StreamReport::Summary s = report.summary();
	CHECK_NEAR(s.seconds, 60.0, 0.01);
	CHECK_EQ(s.arrived, (uint64_t)3600);
	CHECK_EQ(s.shown, (uint64_t)3600);
	CHECK_EQ(s.lost, (uint64_t)0);
	CHECK_NEAR(s.gap.typical, 16.67, 0.3);
	CHECK_NEAR(s.gap.worst, 16.67, 0.3);
	CHECK_NEAR(s.decode.typical, 2.0, 0.26);
	CHECK_NEAR(s.app_wait.typical, 1.0, 0.26);
	CHECK_NEAR(s.display_wait.p99, 2.0, 0.26);
	// decoding 2 + waiting 1 + drawing 1 + display 2
	CHECK_NEAR(s.in_app.typical, 6.0, 0.26);
	CHECK_NEAR(s.in_app.worst, 6.0, 0.01);
	CHECK_NEAR(s.ping_avg, 4.0, 0.01);
	// 60 pictures of 30000 bytes a second
	CHECK_NEAR(s.mbit_avg, 14.4, 0.01);
	// 60 or 61 pictures fall into one second
	CHECK_NEAR(s.mbit_peak, 14.4, 0.3);
	CHECK_NEAR(s.draw.typical, 1.0, 0.26);
	CHECK_EQ(s.pauses, (uint64_t)0);
	CHECK_NEAR(s.sent_per_second, 60.0, 0.05);
	CHECK(!mentions(s, "sent fewer pictures"));
	CHECK_EQ(s.audio_typical_ms, 45);
	CHECK(!s.trouble);
	CHECK(mentions(s, "Nothing stood out"));
	CHECK(mentions(s, "typically spent"));

	std::string text = report.text();
	CHECK(text.find("Farplay stream report") == 0);
	CHECK(text.find("1920x1080 at 60 pictures a second, H.265, up to 15000 kbit/s, home network") != std::string::npos);
	CHECK(text.find("hevc (d3d11va)") != std::string::npos);
	CHECK(text.find("Length: 1 min 0 s") != std::string::npos);
	CHECK(text.find("Nothing stood out") != std::string::npos);
	// One line for each of the 60 seconds
	CHECK(text.find("\n   0:00 ") != std::string::npos);
	CHECK(text.find("\n   0:59 ") != std::string::npos);
	CHECK(text.find("\n   1:00 ") == std::string::npos);
	// Only the last ten of them when asked
	std::string last = report.text(10);
	CHECK(last.find("(the last 10 of 60)") != std::string::npos);
	CHECK(last.find("\n   0:49 ") == std::string::npos);
	CHECK(last.find("\n   0:50 ") != std::string::npos);
	CHECK(last.find("\n   0:59 ") != std::string::npos);
}

TEST(report_names_the_network)
{
	// A picture in fifty is lost and one in thirty comes 60 ms late
	StreamReport report;
	Scenario sc;
	sc.lost_every = 50;
	sc.late_every = 30;
	sc.late_ms = 60;
	sc.loss = 0.02;
	sc.audio_dry_every_s = 5;
	run(report, sc);
	StreamReport::Summary s = report.summary();
	CHECK(s.trouble);
	CHECK_EQ(s.lost, (uint64_t)72);
	CHECK_EQ(s.arrived, (uint64_t)3600 - 72);
	CHECK(s.gap.p99 > 60);
	CHECK(mentions(s, "The network lost data"));
	// What was lost had been sent
	CHECK_NEAR(s.sent_per_second, 60.0, 0.05);
	CHECK(!mentions(s, "sent fewer pictures"));
	CHECK(mentions(s, "arrived unevenly"));
	CHECK(mentions(s, "The sound ran dry 11 times"));
	CHECK(mentions(s, "That is the network as well."));
	CHECK(!mentions(s, "Decoding takes long"));
	CHECK(!mentions(s, "Nothing stood out"));
	CHECK_NEAR(s.loss_avg, 0.02, 0.001);
	CHECK(s.audio_dry >= 11);
	// The second by second part says when
	std::string text = report.text();
	CHECK(text.find("sound ran dry") != std::string::npos);
}

TEST(report_keeps_a_few_sound_gaps_in_proportion)
{
	// Five minutes in which the sound ran dry twice and nothing else happened
	StreamReport report;
	Scenario sc;
	sc.seconds = 300;
	sc.audio_dry_every_s = 100;
	run(report, sc);
	StreamReport::Summary s = report.summary();
	CHECK_EQ(s.audio_dry, (uint64_t)2);
	CHECK(!s.trouble);
	CHECK(mentions(s, "The sound ran dry 2 times after a short hold-up in the network, and caught up by itself."));
	CHECK(!mentions(s, "as well"));
	CHECK(mentions(s, "Nothing else stood out"));

	// Often, and with nothing else wrong: the network, but not "as well"
	StreamReport often;
	sc.seconds = 120;
	sc.audio_dry_every_s = 10;
	run(often, sc);
	s = often.summary();
	CHECK(s.trouble);
	CHECK(mentions(s, "its data came too late. That is the network."));
	CHECK(!mentions(s, "as well"));
}

TEST(report_tells_a_pause_of_the_console_from_a_standstill)
{
	// Two seconds without a picture while the sound went on: the console
	StreamReport report;
	Scenario sc;
	sc.seconds = 120;
	sc.pause_at_s = 40;
	sc.pause_ms = 2000;
	run(report, sc);
	StreamReport::Summary s = report.summary();
	CHECK_EQ(s.pauses, (uint64_t)1);
	CHECK_EQ(s.pauses_with_sound, (uint64_t)1);
	CHECK_NEAR(s.longest_pause_ms, 2016.7, 1.0);
	CHECK(!s.trouble);
	CHECK(mentions(s, "Once the console sent no picture for more than a second while the sound went on (the longest: 2.0 s)"));
	CHECK(!mentions(s, "stood still"));
	CHECK(!mentions(s, "arrived unevenly"));
	CHECK(mentions(s, "Nothing else stood out"));
	// The time of the pause carried no data
	CHECK_NEAR(s.seconds, 122.0, 0.01);
	CHECK_NEAR(s.mbit_avg, 14.4 * 120.0 / 122.0, 0.05);

	// The same with the sound running dry: nothing arrived at all
	StreamReport still;
	sc.pause_dry = true;
	run(still, sc);
	s = still.summary();
	CHECK_EQ(s.pauses, (uint64_t)1);
	CHECK_EQ(s.pauses_with_sound, (uint64_t)0);
	CHECK_NEAR(s.longest_standstill_ms, 2016.7, 1.0);
	CHECK_NEAR(s.longest_pause_ms, 0.0, 0.01);
	CHECK(s.trouble);
	CHECK(mentions(s, "Once nothing arrived for more than a second, neither picture nor sound (the longest: 2.0 s)"));
	CHECK(!mentions(s, "the console sent no picture"));
	CHECK(!mentions(s, "stood out"));

	// A sound gap long before the pause has nothing to do with it
	StreamReport apart;
	sc.pause_dry = false;
	sc.audio_dry_every_s = 50;
	run(apart, sc);
	s = apart.summary();
	CHECK_EQ(s.pauses_with_sound, (uint64_t)1);
	CHECK(!s.trouble);
}

TEST(report_shows_when_drawing_stalled)
{
	// Twice in two minutes drawing one picture took 180 ms
	StreamReport report;
	Scenario sc;
	sc.seconds = 120;
	sc.draw_stall_every = 3000;
	sc.draw_stall_ms = 180;
	run(report, sc);
	StreamReport::Summary s = report.summary();
	CHECK_NEAR(s.draw.typical, 1.0, 0.26);
	CHECK_NEAR(s.draw.worst, 181.0, 0.01);
	CHECK(!s.trouble);
	CHECK(mentions(s, "Now and then drawing a picture took long, 181 ms at the worst."));
	std::string text = report.text();
	CHECK(text.find("drawing") != std::string::npos);
	CHECK(text.find("draw_max") != std::string::npos);
	CHECK(text.find("Video data: 14.4 Mbit/s on average") != std::string::npos);

	// One picture in fifty: this device is busy with something
	StreamReport busy;
	sc.draw_stall_every = 50;
	sc.draw_stall_ms = 30;
	run(busy, sc);
	s = busy.summary();
	CHECK(s.trouble);
	CHECK(mentions(s, "Drawing took long"));
}

TEST(report_says_when_the_console_sent_fewer_pictures)
{
	// One picture in forty is left out by the console: 58.5 a second instead of 60
	StreamReport report;
	Scenario sc;
	sc.seconds = 120;
	sc.unsent_every = 40;
	run(report, sc);
	StreamReport::Summary s = report.summary();
	CHECK_EQ(s.lost, (uint64_t)0);
	CHECK_NEAR(s.sent_per_second, 58.5, 0.1);
	CHECK(!s.trouble);
	CHECK(mentions(s, "The console sent fewer pictures than the 60 a second it was asked for: 58.5 on average"));
	CHECK(mentions(s, "decided on the console's side"));
	CHECK(!mentions(s, "bitrate"));
	CHECK(!mentions(s, "arrived unevenly"));
	CHECK(report.text().find("Sent by the console: 58.5 pictures a second") != std::string::npos);

	// One in ten: that shows
	StreamReport many;
	sc.unsent_every = 10;
	run(many, sc);
	s = many.summary();
	CHECK_NEAR(s.sent_per_second, 54.0, 0.1);
	CHECK(s.trouble);

	// A pause of the console is not counted as pictures left out
	StreamReport paused;
	sc.unsent_every = 0;
	sc.pause_at_s = 40;
	sc.pause_ms = 2000;
	run(paused, sc);
	s = paused.summary();
	CHECK_NEAR(s.sent_per_second, 60.0, 0.05);
	CHECK(!mentions(s, "sent fewer pictures"));

	// Too short to say
	StreamReport brief;
	sc = Scenario();
	sc.seconds = 20;
	sc.unsent_every = 10;
	run(brief, sc);
	CHECK_NEAR(brief.summary().sent_per_second, 0.0, 0.001);
	CHECK(!mentions(brief.summary(), "sent fewer pictures"));
}

TEST(report_knows_a_standstill_without_a_sound_device)
{
	// Nothing runs dry where nothing is played. What counts is whether sound data came.
	for(bool sound_goes_on : {true, false})
	{
		StreamReport report;
		StreamReport::Setup setup;
		setup.fps = 50;
		report.begin(setup, kSecond);
		for(int ms = 0; ms < 60000; ms += 10)
		{
			const uint64_t now = kSecond + (uint64_t)ms * kMs;
			const bool standing = ms >= 20300 && ms < 22700;
			if(!standing || sound_goes_on)
				report.sound_arrived(now);
			if(!standing && ms % 20 == 0)
				report.arrived(now, 20000);
		}
		report.end(kSecond + 60 * kSecond);
		StreamReport::Summary s = report.summary();
		CHECK_EQ(s.pauses, (uint64_t)1);
		CHECK_EQ(s.pauses_with_sound, (uint64_t)(sound_goes_on ? 1 : 0));
	}
}

TEST(report_doesnt_count_repaired_losses_as_trouble)
{
	StreamReport report;
	Scenario sc;
	sc.loss = 0.012;
	run(report, sc);
	StreamReport::Summary s = report.summary();
	CHECK(!s.trouble);
	CHECK(mentions(s, "1.2 % of the data was lost on the way"));
	CHECK(!mentions(s, "never arrived whole"));
}

TEST(report_names_the_dropouts_the_app_showed)
{
	// Twice in two minutes a handful of pictures were lost at once
	StreamReport report;
	Scenario sc;
	sc.seconds = 120;
	sc.dropout_every_s = 50;
	sc.dropout_pictures = 6;
	run(report, sc);
	StreamReport::Summary s = report.summary();
	CHECK_EQ(s.dropouts, (uint64_t)2);
	CHECK_EQ(s.lost, (uint64_t)12);
	CHECK(!s.trouble);
	CHECK(mentions(s, "2 times several pictures were lost at once (at 0:50, 1:40): short dropouts of the network"));
	CHECK(mentions(s, "Unstable connection"));
	CHECK(mentions(s, "for the console above all"));
	// Knowing where it was, the advice is about that instead
	report.set_weak_link("The weak link is this device's Wi-Fi.");
	s = report.summary();
	CHECK(mentions(s, "The weak link is this device's Wi-Fi."));
	CHECK(!mentions(s, "for the console above all"));

	// Every ten seconds: that is trouble, and more of them than are listed
	StreamReport often;
	sc.dropout_every_s = 10;
	run(often, sc);
	s = often.summary();
	CHECK_EQ(s.dropouts, (uint64_t)11);
	CHECK(s.trouble);
	CHECK(mentions(s, "(at 0:10, 0:20, 0:30, 0:40 and 7 more)"));

	// A picture lost here and there is not a dropout
	StreamReport single;
	sc.dropout_pictures = 2;
	run(single, sc);
	CHECK_EQ(single.summary().dropouts, (uint64_t)0);
	CHECK(!mentions(single.summary(), "Unstable connection"));
}

TEST(report_says_whether_direct_video_was_used)
{
	// Not switched on: not a word about it
	StreamReport off;
	Scenario sc;
	run(off, sc);
	CHECK(off.text().find("Direct video") == std::string::npos);

	StreamReport used;
	sc.decoder = "hevc (d3d11va, direct)";
	sc.direct_video = "in use";
	run(used, sc);
	CHECK(used.text().find("\nDirect video: in use\n") != std::string::npos);
	CHECK(!mentions(used.summary(), "Direct video"));
	CHECK(mentions(used.summary(), "Nothing stood out"));

	// Switched on, and declined without anything else going wrong
	StreamReport declined;
	sc.decoder = "hevc (d3d11va)";
	sc.direct_video = "not used: the decoder couldn't work with the graphics device the app draws with";
	run(declined, sc);
	StreamReport::Summary s = declined.summary();
	CHECK(!s.trouble);
	CHECK(mentions(s, "Direct video is switched on but was not used: the decoder couldn't work with the graphics device the app draws with. "
		"Pictures took the usual way through memory."));
	CHECK(mentions(s, "Nothing else stood out"));
	CHECK(declined.text().find("\nDirect video: not used: the decoder") != std::string::npos);
}

TEST(report_tells_pictures_kept_back_from_a_busy_device)
{
	StreamReport report;
	Scenario sc;
	sc.app_wait_ms = 20;
	run(report, sc);
	StreamReport::Device device;
	device.renderer = "direct3d11";
	device.refresh_hz = 60;
	device.smoothness = "automatic";
	report.set_device(device);
	StreamReport::Summary s = report.summary();
	CHECK(!s.trouble);
	CHECK(mentions(s, "kept back for 20 ms typically"));
	CHECK(!mentions(s, "keeping this device busy"));
	CHECK_NEAR(s.shown_gap.typical, 16.7, 0.5);
	CHECK(report.text().find("Smoothness: automatic") != std::string::npos);
	device.smoothness = "quickest";
	report.set_device(device);
	CHECK(mentions(report.summary(), "keeping this device busy"));
}

TEST(report_says_which_side_of_the_router_the_hold_ups_are_on)
{
	// slow_every: in every so many seconds one answer takes long. silent_every: or never comes.
	auto report_with = [](int slow_every, int silent_every, bool wifi, int seconds) {
		auto report = std::make_unique<StreamReport>();
		Scenario sc;
		sc.late_every = 20;
		sc.late_ms = 45;
		run(*report, sc, [&](StreamReport &r, uint64_t now_ns, int second) {
			if(second > seconds)
				return;
			std::vector<float> ms(4, 5.0f);
			if(slow_every && second % slow_every == 0)
				ms[1] = 35;
			if(silent_every && second % silent_every == 0)
				ms[2] = -1;
			r.router_answered(ms, wifi, now_ns);
		});
		return report;
	};
	auto here = report_with(3, 0, true, 60);
	CHECK(mentions(here->summary(), "between this device and its router, on its Wi-Fi"));
	CHECK(here->text().find("The router here: answered in 5.") != std::string::npos);
	CHECK(mentions(report_with(3, 0, false, 60)->summary(), "worth a look first"));
	// Quick all along, or nearly, and now and then no answer, which says nothing
	auto beyond = report_with(20, 9, true, 60);
	CHECK(mentions(beyond->summary(), "not on this device's own connection"));
	CHECK(mentions(beyond->summary(), "A network cable for the console"));
	// Too little to go by, and somewhere in between: nothing is said
	CHECK(!mentions(report_with(3, 0, true, 10)->summary(), "router here"));
	CHECK(!mentions(report_with(6, 0, true, 60)->summary(), "router here"));
	// Nor when there was nothing to explain
	StreamReport even;
	run(even, Scenario());
	CHECK(!mentions(even.summary(), "router here"));
}

TEST(report_counts_the_seconds_with_hold_ups)
{
	StreamReport even, uneven, pauses;
	run(even, Scenario());
	CHECK_NEAR(even.summary().held_up_share, 0.0, 1e-9);
	Scenario sc;
	sc.late_every = 120; // every other second
	sc.late_ms = 55;
	run(uneven, sc);
	CHECK_NEAR(uneven.summary().held_up_share, 0.5, 0.05);
	// The console changing screens is none
	Scenario pause;
	pause.pause_at_s = 20;
	pause.pause_ms = 400;
	run(pauses, pause);
	CHECK_NEAR(pauses.summary().held_up_share, 0.0, 1e-9);
}

TEST(report_names_this_device)
{
	// Decoding needs 14 ms of the 16.7 there are, and pictures wait for the app
	StreamReport report;
	Scenario sc;
	sc.decode_ms = 14;
	sc.app_wait_ms = 12;
	sc.decoder = "hevc (software)";
	run(report, sc);
	StreamReport::Summary s = report.summary();
	CHECK(s.trouble);
	CHECK(mentions(s, "Decoding takes long"));
	CHECK(mentions(s, "decoded by the processor"));
	CHECK(mentions(s, "had to wait for the app"));
	CHECK(!mentions(s, "The network lost data"));
	CHECK(!mentions(s, "arrived unevenly"));

	// With direct video, a decoder that is quick but sometimes kept waiting is not slow
	StreamReport direct;
	Scenario shared;
	shared.decode_ms = 1;
	shared.decode_slow_every = 10;
	shared.decode_slow_ms = 14;
	shared.decoder = "hevc (d3d11va, direct)";
	shared.direct_video = "in use";
	run(direct, shared);
	CHECK(!direct.summary().trouble);
	CHECK(!mentions(direct.summary(), "Decoding takes long"));
	CHECK(mentions(direct.summary(), "Decoding itself was quick, "));
	CHECK(mentions(direct.summary(), "One picture in twenty took more than 14.0 ms: the decoder had to wait"));
	// Without it, the same numbers are a decoder that stumbles
	StreamReport usual;
	shared.decoder = "hevc (d3d11va)";
	shared.direct_video.clear();
	run(usual, shared);
	CHECK(usual.summary().trouble);
	CHECK(mentions(usual.summary(), "Decoding takes long"));

	// The same decoding time is no problem at 30 pictures a second
	StreamReport slow;
	sc.fps = 30;
	run(slow, sc);
	CHECK(!mentions(slow.summary(), "Decoding takes long"));
}

TEST(report_counts_pictures_that_were_not_shown)
{
	StreamReport report;
	StreamReport::Setup setup;
	setup.fps = 60;
	report.begin(setup, kSecond);
	StreamReport::Reading reading;
	for(int i = 0; i < 1800; i++)
	{
		uint64_t at = kSecond + (uint64_t)i * (kSecond / 60);
		report.arrived(at, 1000);
		if(i % 60 == 59)
		{
			reading.replaced_total += 3;
			reading.skipped_total += 1;
			reading.decode_errors_total += 1;
			reading.audio_dropped_total += 1;
			report.reading(reading, at);
		}
	}
	report.note("left a picture out to shorten the delay", kSecond + 3 * kSecond + kMs);
	report.end(31 * kSecond);
	StreamReport::Summary s = report.summary();
	CHECK_EQ(s.replaced, (uint64_t)90);
	CHECK_EQ(s.skipped, (uint64_t)30);
	CHECK_EQ(s.decode_errors, (uint64_t)30);
	CHECK(s.trouble);
	CHECK(mentions(s, "were ready but never shown"));
	CHECK(mentions(s, "could not be decoded"));
	CHECK(mentions(s, "too old"));
	std::string text = report.text();
	CHECK(text.find("# left a picture out to shorten the delay") != std::string::npos);
	// Nothing is added once it has ended
	report.arrived(40 * kSecond, 1000);
	CHECK_EQ(report.summary().arrived, (uint64_t)1800);
}

TEST(report_says_when_it_knows_too_little)
{
	StreamReport report;
	Scenario sc;
	sc.seconds = 4;
	sc.decode_ms = 30;
	run(report, sc);
	StreamReport::Summary s = report.summary();
	CHECK(!s.trouble);
	CHECK_EQ(s.findings.size(), (size_t)1);
	CHECK(mentions(s, "too short"));
	// Starting again forgets the stream before
	sc.seconds = 20;
	sc.decode_ms = 2;
	run(report, sc);
	CHECK_EQ(report.summary().arrived, (uint64_t)1200);
	CHECK(mentions(report.summary(), "Nothing stood out"));
}

TEST(report_survives_odd_input)
{
	StreamReport report;
	// Before it has begun nothing counts
	report.arrived(kSecond, 100);
	report.note("x", kSecond);
	CHECK_EQ(report.summary().arrived, (uint64_t)0);
	StreamReport::Setup setup;
	setup.fps = 0;
	report.begin(setup, 10 * kSecond);
	// Times before the start, enormous values, counters that go backwards
	report.arrived(kSecond, 100);
	report.arrived(2 * kSecond, 100);
	StreamReport::Picture p;
	p.arrival_ns = 9 * kSecond;
	p.decoded_ns = 8 * kSecond;
	p.taken_ns = 7 * kSecond;
	p.shown_ns = 6 * kSecond;
	p.decode_ms = -5;
	p.display_wait_ms = 1e12;
	report.shown(p);
	StreamReport::Reading r;
	r.lost_total = 10;
	report.reading(r, 11 * kSecond);
	r.lost_total = 3;
	report.reading(r, 12 * kSecond);
	// A stream longer than the table has lines for
	report.arrived(10 * kSecond + 100000 * kSecond, 100);
	report.end(0);
	StreamReport::Summary s = report.summary();
	CHECK_EQ(s.arrived, (uint64_t)3);
	CHECK(s.seconds > 0);
	CHECK(s.display_wait.worst > 400);
	CHECK(s.display_wait.typical <= 400.0);
	CHECK(!report.text(5).empty());
}

TEST(report_takes_arrivals_from_another_thread)
{
	StreamReport report;
	StreamReport::Setup setup;
	report.begin(setup, 0);
	std::thread feeder([&] {
		for(int i = 0; i < 20000; i++)
			report.arrived((uint64_t)i * kMs, 500);
	});
	StreamReport::Reading r;
	for(int i = 0; i < 2000; i++)
	{
		StreamReport::Picture p;
		p.arrival_ns = (uint64_t)i * kMs;
		p.decoded_ns = p.taken_ns = p.shown_ns = p.arrival_ns + kMs;
		report.shown(p);
		if(i % 100 == 0)
		{
			report.reading(r, (uint64_t)i * kMs);
			report.summary();
		}
	}
	feeder.join();
	CHECK_EQ(report.summary().arrived, (uint64_t)20000);
	CHECK_EQ(report.summary().shown, (uint64_t)2000);
}

TEST(report_files_are_saved_and_the_oldest_removed)
{
	std::string folder = pref_path() + "farplay-test-reports/";
	SDL_CreateDirectory(folder.c_str());
	auto clear = [&] {
		int count = 0;
		char **names = SDL_GlobDirectory(folder.c_str(), nullptr, 0, &count);
		for(int i = 0; names && i < count; i++)
			SDL_RemovePath((folder + names[i]).c_str());
		SDL_free(names);
	};
	clear();
	std::string text, path;
	CHECK(!load_newest_report(folder, text, path));
	// A file that isn't a report stays where it is
	std::string other = folder + "notes.txt";
	CHECK(SDL_SaveFile(other.c_str(), "mine", 4));

	std::vector<std::string> paths;
	for(int i = 0; i < 5; i++)
	{
		std::string saved = save_report(folder, "report " + std::to_string(i), 3);
		CHECK(!saved.empty());
		paths.push_back(saved);
	}
	// All five within a second or two: each got a name of its own
	for(size_t i = 1; i < paths.size(); i++)
		CHECK(paths[i] > paths[i - 1]);
	CHECK(!SDL_GetPathInfo(paths[0].c_str(), nullptr));
	CHECK(!SDL_GetPathInfo(paths[1].c_str(), nullptr));
	CHECK(SDL_GetPathInfo(paths[2].c_str(), nullptr));
	CHECK(SDL_GetPathInfo(paths[4].c_str(), nullptr));
	CHECK(SDL_GetPathInfo(other.c_str(), nullptr));
	CHECK(load_newest_report(folder, text, path));
	CHECK_EQ(text, std::string("report 4"));
	CHECK_EQ(path, paths[4]);
	CHECK(save_report(std::string(), "x").empty());
	CHECK(save_report(folder, std::string()).empty());
	clear();
	SDL_RemovePath(folder.c_str());
}

TEST(report_is_shortened_for_passing_on)
{
	StreamReport report;
	Scenario sc;
	sc.seconds = 120;
	run(report, sc);
	std::string text = report.text();
	std::string cut = shorten_report(text, 30);
	CHECK(cut.size() < text.size());
	CHECK(cut.find("What it says") != std::string::npos);
	CHECK(cut.find("time arrived shown") != std::string::npos);
	CHECK(cut.find("\n   0:00 ") == std::string::npos);
	CHECK(cut.find("\n   1:29 ") == std::string::npos);
	CHECK(cut.find("\n   1:30 ") != std::string::npos);
	CHECK(cut.find("\n   1:59 ") != std::string::npos);
	// Short enough already, or not a report at all: unchanged
	CHECK_EQ(shorten_report(text, 500), text);
	CHECK_EQ(shorten_report("hello\nthere\n", 1), std::string("hello\nthere\n"));
}

TEST(report_tells_lost_pictures_from_a_pause_of_the_console)
{
	for(double a_second : {60.0, 30.0}) // a game that makes fewer than were asked for
	for(bool lost : {true, false})
	{
		StreamReport report;
		StreamReport::Setup setup;
		report.begin(setup, 1000000000ull);
		auto ns = [](double ms) { return 1000000000ull + (uint64_t)(ms * 1e6); };
		double next = 0;
		int gone = 0;
		for(double t = 0; t < 120000; t += 10)
		{
			report.sound_arrived(ns(t)); // goes on all the time
			for(; next <= t; next += 1000 / a_second)
			{
				if(next >= 60000 && next < 61200)
				{
					gone++;
					continue;
				}
				report.arrived(ns(next), 16000, lost ? gone : 0);
				gone = 0;
			}
		}
		report.end(ns(120000));
		const StreamReport::Summary s = report.summary();
		CHECK_EQ(s.pauses, (uint64_t)1);
		CHECK_EQ(s.pauses_lost, (uint64_t)(lost ? 1 : 0));
		CHECK_EQ(s.pauses_with_sound, (uint64_t)(lost ? 0 : 1));
		if(a_second > 59) // fewer than asked for are worth a word of their own
			CHECK_EQ(s.trouble, lost);
	}
}

TEST(report_counts_pictures_by_the_consoles_numbering)
{
	// Every second a picture is lost and three more are useless until a fresh one comes.
	// The core only counts the first as lost; the console did send all sixty.
	StreamReport report;
	StreamReport::Setup setup;
	setup.fps = 60;
	report.begin(setup, 1000000000ull);
	int missing = 0;
	uint64_t gone = 0;
	for(int i = 0; i < 60 * 60; i++)
	{
		uint64_t now = 1000000000ull + (uint64_t)((i + 0.5) * 1e9 / 60.0);
		if(i % 60 >= 30 && i % 60 < 34)
		{
			missing++;
			gone++;
			continue;
		}
		report.arrived(now, 40000, missing);
		missing = 0;
		if(i % 60 == 59)
		{
			StreamReport::Reading r;
			r.lost_total = (uint64_t)(i / 60 + 1);
			report.reading(r, now);
		}
	}
	report.end(61000000000ull);
	StreamReport::Summary s = report.summary();
	CHECK_EQ(s.lost, (uint64_t)60);
	CHECK_EQ(s.missing, (int64_t)gone);
	CHECK_NEAR(s.sent_per_second, 60.0, 0.05);
	CHECK(!mentions(s, "sent fewer pictures"));
	CHECK(report.text().find("by the console's own numbering: 240 (") != std::string::npos);
}
