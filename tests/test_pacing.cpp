// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// Sound and picture pacing, run against small models of a sound device and a display.

#include "test.h"

#include "audio.h"
#include "pacing.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

using namespace fp;

namespace {

// Repeatable "random" numbers
struct Rng
{
	uint32_t state = 12345;
	// 0 <= value < 1
	double next()
	{
		state = state * 1664525u + 1013904223u;
		return (double)(state >> 8) / (double)(1u << 24);
	}
};

// A sound device that takes a fixed amount of sound at fixed intervals, fed by blocks from
// the network. Times in milliseconds.
struct AudioSim
{
	AudioPacer pacer;
	// The device's clock compared to the console's: 1.001 plays a little too fast
	double device_speed = 1.0;
	int device_period_ms = 10;

	double queue_ms = 0;
	double ratio = 1.0;
	bool started = false;
	// Time the device had nothing to play, after the first sound
	double dry_ms = 0;
	double max_queue_ms = 0;
	double min_ratio = 1.0, max_ratio = 1.0;

	void block(int block_ms = 10)
	{
		AudioPacer::Step step = pacer.push((int)queue_ms, block_ms);
		if(step.clear)
			queue_ms = 0;
		queue_ms += step.silence_ms + block_ms;
		ratio = step.ratio;
		min_ratio = std::min(min_ratio, ratio);
		max_ratio = std::max(max_ratio, ratio);
		max_queue_ms = std::max(max_queue_ms, queue_ms);
		started = true;
	}

	void device_takes()
	{
		double want = device_period_ms * ratio * device_speed;
		if(queue_ms >= want)
			queue_ms -= want;
		else
		{
			if(started)
				dry_ms += (want - queue_ms) / (ratio * device_speed);
			queue_ms = 0;
		}
	}

	// Runs from from_ms to to_ms. delay(i) is how late block i (due at i * 10 ms) arrives.
	template<typename Delay> void run(int from_ms, int to_ms, Delay delay)
	{
		for(int t = from_ms; t < to_ms; t++)
		{
			while(true)
			{
				double arrival = next_block_ * 10.0 + delay(next_block_);
				// Blocks never overtake each other
				arrival = std::max(arrival, last_arrival_);
				if(arrival > t)
					break;
				last_arrival_ = arrival;
				next_block_++;
				block();
			}
			if(t % device_period_ms == 0)
				device_takes();
		}
	}

	void forget_measurements()
	{
		dry_ms = 0;
		max_queue_ms = queue_ms;
		min_ratio = max_ratio = ratio;
	}

	private:
		int next_block_ = 0;
		double last_arrival_ = 0;
};

double no_delay(int)
{
	return 0;
}

// A display that shows one picture per refresh. One kind takes a picture at once and
// lets at most one wait for its turn; the other kind keeps the app until the refresh.
struct DisplaySim
{
	double period_ms = 1000.0 / 60.0;
	double queued_until = -1;
	bool keeps_until_refresh = false;
	// What is handed over this shortly before a refresh only goes out with the next one
	double latch_ms = 0;

	// Hands a picture to the display at time t. Returns when the call comes back;
	// on_screen is when the picture becomes visible.
	double present(double t, double &on_screen)
	{
		if(keeps_until_refresh)
		{
			on_screen = (std::floor(t / period_ms + 1e-9) + 1.0) * period_ms;
			return on_screen;
		}
		double back = t;
		if(queued_until > t)
			back = queued_until; // the one before has to go out first
		on_screen = (std::floor((back + latch_ms) / period_ms + 1e-9) + 1.0) * period_ms;
		queued_until = on_screen;
		return back;
	}
};

struct FrameRun
{
	int shown = 0;
	int replaced = 0; // a newer picture arrived before this one could be shown
	int skipped = 0;
	double delay_sum = 0;
	// Average time from arrival to being visible, over the last pictures of the run
	double late_delay = 0;
	double average_delay() const { return shown ? delay_sum / shown : 0; }
};

// The app's loop: a picture is shown as soon as it has arrived and the last one was handed over
FrameRun run_frames(const std::vector<double> &arrivals, DisplaySim display, FramePacer *pacer, double extra_wait_ms = 0)
{
	FrameRun run;
	std::vector<double> delays;
	double free_at = 0;
	for(size_t i = 0; i < arrivals.size(); i++)
	{
		double t = std::max(arrivals[i], free_at);
		while(i + 1 < arrivals.size() && arrivals[i + 1] <= t)
		{
			i++;
			run.replaced++;
		}
		if(pacer && pacer->take_skip())
		{
			run.skipped++;
			continue;
		}
		double on_screen = 0;
		double back = display.present(t, on_screen) + extra_wait_ms;
		if(pacer)
			pacer->shown(t - arrivals[i], 0.0, back - t, (uint64_t)back);
		free_at = back;
		run.shown++;
		run.delay_sum += on_screen - arrivals[i];
		delays.push_back(on_screen - arrivals[i]);
	}
	size_t tail = std::min<size_t>(delays.size(), 60);
	for(size_t i = delays.size() - tail; i < delays.size(); i++)
		run.late_delay += delays[i] / (double)tail;
	return run;
}

std::vector<double> steady_arrivals(int count, double interval_ms, double phase_ms)
{
	std::vector<double> out;
	for(int i = 0; i < count; i++)
		out.push_back(phase_ms + i * interval_ms);
	return out;
}

} // namespace

TEST(audio_pacer_starts_with_a_cushion)
{
	AudioPacer pacer;
	AudioPacer::Step first = pacer.push(0, 10);
	CHECK(!first.clear);
	CHECK_EQ(first.silence_ms, AudioPacer::kCushionMinMs);
	CHECK_NEAR(first.ratio, 1.0f, 1e-6f);
	// The very first block is not sound running dry
	CHECK_EQ(pacer.underruns(), (uint64_t)0);
	AudioPacer::Step second = pacer.push(40, 10);
	CHECK_EQ(second.silence_ms, 0);
	CHECK(!second.clear);
}

TEST(audio_pacer_counts_what_comes_right_behind_a_late_block)
{
	for(bool grown : {false, true})
	{
		AudioPacer pacer;
		pacer.push(0, 10);
		// Sound that keeps running dry gets the largest cushion
		for(int i = 0; grown && i < 20; i++)
		{
			pacer.push(40, 10);
			pacer.push(0, 10);
		}
		const int cushion = pacer.cushion_ms();
		CHECK_EQ(cushion, grown ? AudioPacer::kCushionMaxMs : AudioPacer::kCushionMinMs);
		pacer.push(cushion, 10);
		// Held up for a tenth of a second: the blocks of that time are there in a moment
		CHECK_EQ(pacer.push(0, 10, 100).silence_ms, AudioPacer::kCushionMinMs);
		pacer.push(pacer.cushion_ms(), 10);
		int full = pacer.push(0, 10, 0).silence_ms;
		CHECK_EQ(full, pacer.cushion_ms());
		// The console paused for a second: nothing comes behind this one
		pacer.push(pacer.cushion_ms(), 10);
		full = pacer.push(0, 10, 1000).silence_ms;
		CHECK_EQ(full, pacer.cushion_ms());
	}
}

TEST(audio_pacer_is_quiet_on_a_steady_stream)
{
	AudioSim sim;
	sim.run(0, 120000, no_delay);
	CHECK_EQ(sim.pacer.underruns(), (uint64_t)0);
	CHECK_EQ(sim.pacer.clears(), (uint64_t)0);
	CHECK_NEAR(sim.dry_ms, 0.0, 1e-9);
	CHECK_NEAR(sim.min_ratio, 1.0, 1e-6);
	CHECK_NEAR(sim.max_ratio, 1.0, 1e-6);
	CHECK(sim.max_queue_ms <= AudioPacer::kCushionMinMs + 25);
}

TEST(audio_pacer_follows_a_slow_sound_device)
{
	// The device plays 0.2 % too slowly: 2 ms more piles up every second
	AudioSim sim;
	sim.device_speed = 0.998;
	sim.run(0, 600000, no_delay);
	CHECK_EQ(sim.pacer.clears(), (uint64_t)0);
	CHECK_EQ(sim.pacer.underruns(), (uint64_t)0);
	CHECK_NEAR(sim.dry_ms, 0.0, 1e-9);
	// Sound never trails the picture by much, in ten minutes
	CHECK(sim.max_queue_ms < 90);
	CHECK(sim.max_ratio > 1.0);
	CHECK(sim.max_ratio <= 1.03 + 1e-6);
}

TEST(audio_pacer_follows_a_fast_sound_device)
{
	// The device plays 0.2 % too fast: the queue would be empty within seconds
	AudioSim sim;
	sim.device_speed = 1.002;
	sim.run(0, 600000, no_delay);
	CHECK_EQ(sim.pacer.underruns(), (uint64_t)0);
	CHECK_EQ(sim.pacer.clears(), (uint64_t)0);
	CHECK_NEAR(sim.dry_ms, 0.0, 1e-9);
	CHECK(sim.min_ratio < 1.0);
	CHECK(sim.min_ratio >= 0.98);
	CHECK_EQ(sim.pacer.cushion_ms(), (int)AudioPacer::kCushionMinMs);
}

TEST(audio_pacer_catches_up_after_a_short_stall)
{
	AudioSim sim;
	// Blocks 500..511 (due from 5.00 s) all arrive together at 5.12 s
	auto delay = [](int i) { return i >= 500 && i < 512 ? 5120.0 - i * 10.0 : 0.0; };
	sim.run(0, 5200, delay);
	// The stall itself can be heard, once; nothing is thrown away
	CHECK_EQ(sim.pacer.underruns(), (uint64_t)1);
	CHECK_EQ(sim.pacer.clears(), (uint64_t)0);
	CHECK(sim.queue_ms > 100);
	sim.run(5200, 6200, delay);
	CHECK(sim.ratio > 1.0);
	// A few seconds later the sound is back in step with the picture, without a cut
	sim.run(6200, 12000, delay);
	sim.forget_measurements();
	sim.run(12000, 20000, delay);
	CHECK(sim.max_queue_ms <= AudioPacer::kCushionMinMs + 45);
	CHECK_NEAR(sim.ratio, 1.0, 1e-6);
	CHECK_EQ(sim.pacer.underruns(), (uint64_t)1);
	CHECK_EQ(sim.pacer.clears(), (uint64_t)0);
	CHECK_NEAR(sim.dry_ms, 0.0, 1e-9);
}

TEST(audio_pacer_drops_what_is_far_too_old)
{
	AudioSim sim;
	// Nothing for 0.8 s, then everything at once
	auto delay = [](int i) { return i >= 500 && i < 580 ? 5800.0 - i * 10.0 : 0.0; };
	sim.run(0, 5810, delay);
	CHECK(sim.pacer.clears() >= 1);
	// Not 800 ms behind: what is left is the newest part
	CHECK(sim.queue_ms <= AudioPacer::kCushionMaxMs + 130 + 20);
	sim.run(5810, 12000, delay);
	sim.forget_measurements();
	sim.run(12000, 20000, delay);
	CHECK(sim.max_queue_ms <= AudioPacer::kCushionMaxMs);
	CHECK_NEAR(sim.dry_ms, 0.0, 1e-9);
}

TEST(audio_pacer_rides_out_blocks_that_are_always_a_bit_late)
{
	// Every block up to 45 ms late. Keeping the queue's low point up is enough for this.
	AudioSim sim;
	Rng rng;
	std::vector<double> delays(30000);
	for(double &d : delays)
		d = rng.next() * 45.0;
	auto delay = [&](int i) { return delays[(size_t)i]; };
	sim.run(0, 20000, delay);
	sim.forget_measurements();
	uint64_t before = sim.pacer.underruns();
	sim.run(20000, 290000, delay);
	CHECK_EQ(sim.pacer.underruns(), before);
	CHECK_NEAR(sim.dry_ms, 0.0, 1e-9);
	CHECK_EQ(sim.pacer.clears(), (uint64_t)0);
	CHECK(sim.max_queue_ms < 160);
}

TEST(audio_pacer_grows_the_cushion_on_an_uneven_network)
{
	// Every 2.5 seconds the network holds everything back for 75 ms: more than the
	// starting cushion covers
	AudioSim sim;
	auto delay = [](int i) { return i < 24000 && i % 250 == 249 ? 75.0 : 0.0; };
	sim.run(0, 60000, delay);
	CHECK(sim.pacer.cushion_ms() > AudioPacer::kCushionMinMs);
	CHECK(sim.pacer.underruns() >= 2);
	CHECK(sim.pacer.underruns() <= 6);
	// Once the cushion fits the network the sound stops running dry at every hold-up,
	// of which there are 72 in these three minutes
	sim.forget_measurements();
	uint64_t before = sim.pacer.underruns();
	sim.run(60000, 240000, delay);
	CHECK(sim.pacer.underruns() - before <= 3);
	CHECK(sim.dry_ms < 60);
	CHECK(sim.pacer.cushion_ms() <= AudioPacer::kCushionMaxMs);
	// And when the network is calm again the cushion shrinks back, to keep the delay small
	sim.run(240000, 1500000, delay);
	CHECK_EQ(sim.pacer.cushion_ms(), (int)AudioPacer::kCushionMinMs);
	sim.forget_measurements();
	sim.run(1500000, 1560000, delay);
	CHECK(sim.max_queue_ms <= AudioPacer::kCushionMinMs + 45);
	CHECK_NEAR(sim.dry_ms, 0.0, 1e-9);
}

TEST(audio_pacer_handles_blocks_arriving_in_bundles)
{
	// Wi-Fi often delivers three blocks together every 30 ms
	AudioSim sim;
	sim.device_period_ms = 21;
	auto delay = [](int i) { return (double)((2 - i % 3) * 10); };
	sim.run(0, 30000, delay);
	sim.forget_measurements();
	uint64_t before = sim.pacer.underruns();
	sim.run(30000, 300000, delay);
	CHECK_EQ(sim.pacer.underruns(), before);
	CHECK_NEAR(sim.dry_ms, 0.0, 1e-9);
	CHECK_EQ(sim.pacer.clears(), (uint64_t)0);
	CHECK(sim.max_queue_ms < 140);
}

// The same loop, with the app waiting for its turn before it takes a picture. The app's clock
// is a little rough, handing over takes a moment by itself, and the display's real rate isn't
// quite the one it states.
struct TurnRun
{
	double delay = 0;    // from arrival to being visible, on average
	double blocked = 0;  // of the time, in the driver
	int shown = 0, replaced = 0;
};

TurnRun run_turns(const std::vector<double> &arrivals, DisplaySim display, bool wait_for_turn)
{
	TurnRun run;
	DisplayTurn turn;
	turn.set_refresh_rate(60);
	double now = 0;
	for(size_t i = 0; i < arrivals.size(); i++)
	{
		now = std::max(now, arrivals[i]);
		if(wait_for_turn)
			now += turn.wait_ms(now) + (double)(i % 3) * 0.05;
		while(i + 1 < arrivals.size() && arrivals[i + 1] <= now)
		{
			i++;
			run.replaced++;
		}
		double on_screen = 0;
		const double begin = now;
		now = display.present(begin, on_screen) + 0.1 + (double)(i % 5) * 0.04;
		turn.handed_over(begin, now);
		run.blocked += now - begin;
		run.shown++;
		run.delay += on_screen - arrivals[i];
	}
	run.delay /= run.shown;
	run.blocked /= now;
	return run;
}

TEST(display_turn_waits_outside_of_the_driver)
{
	// A network that lets nothing through now and then, and then everything at once
	std::vector<double> arrivals;
	double last = 0;
	for(int i = 0; i < 6000; i++)
	{
		double at = i * 16.68 + (double)(i * 7 % 5);
		if(i % 40 < 3)
			at = (double)(i - i % 40) * 16.68 + 50.0;
		last = std::max(at, last + 0.3);
		arrivals.push_back(last);
	}
	for(double hz : {59.94, 60.0, 60.05})
	{
		DisplaySim display;
		display.period_ms = 1000.0 / hz;
		const TurnRun before = run_turns(arrivals, display, false), after = run_turns(arrivals, display, true);
		std::printf("    %.2f Hz: delay %.1f -> %.1f ms, in the driver %.0f %% -> %.0f %%, shown %d -> %d\n", hz, before.delay, after.delay, before.blocked * 100, after.blocked * 100, before.shown, after.shown);
		CHECK(before.blocked > 0.3);
		CHECK(after.blocked < 0.12);
		CHECK(after.delay <= before.delay);
		CHECK(after.shown > 0.9 * arrivals.size());
	}
	// Few pictures: there is always room, so nothing is held back
	const auto slow = steady_arrivals(600, 1000.0 / 30.0, 3.0);
	CHECK_NEAR(run_turns(slow, DisplaySim(), true).delay, run_turns(slow, DisplaySim(), false).delay, 0.3);
	// Nor does an even stream get any worse
	const auto even = steady_arrivals(3000, 16.68, 3.0);
	CHECK(run_turns(even, DisplaySim(), true).delay <= run_turns(even, DisplaySim(), false).delay + 1.2);
	CHECK(run_turns(even, DisplaySim(), true).replaced <= 6);
}

// The whole way: pictures arrive and wait in the reserve, the app takes one per turn
struct ReserveRun
{
	double delay = 0;      // from arrival to being visible, on average
	double uneven = 0;     // refreshes a minute that didn't show the picture after the last one
	double left_out = 0;   // of all pictures
	int limit = 0;
};

ReserveRun run_reserve(const std::vector<double> &arrivals, int least, int most, uint64_t calm_ms)
{
	ReserveRun run;
	PictureReserve reserve;
	reserve.set(least, most, calm_ms);
	DisplayTurn turn;
	turn.set_refresh_rate(60);
	DisplaySim display;
	display.latch_ms = 3.0;
	std::vector<size_t> waiting;
	size_t next = 0, shown = 0;
	double now = 0, last_on = 0;
	size_t last_picture = 0;
	int uneven = 0, left_out = 0;
	auto let_go = [&](int count) {
		left_out += count;
		waiting.erase(waiting.begin(), waiting.begin() + count);
	};
	auto take_in = [&](double until) {
		for(; next < arrivals.size() && arrivals[next] <= until; next++)
		{
			waiting.push_back(next);
			let_go(reserve.arrived((int)waiting.size(), 1000 + (uint64_t)arrivals[next]));
		}
	};
	while(next < arrivals.size() || !waiting.empty())
	{
		if(waiting.empty() && next < arrivals.size())
			now = std::max(now, arrivals[next]);
		now += turn.wait_ms(now);
		take_in(now);
		let_go(reserve.taking((int)waiting.size(), 1000 + (uint64_t)now));
		const size_t picture = waiting.front();
		waiting.erase(waiting.begin());
		double on_screen = 0;
		const double begin = now;
		now = display.present(begin, on_screen) + 0.1;
		turn.handed_over(begin, now);
		run.delay += on_screen - arrivals[picture];
		if(shown++ && (on_screen - last_on > display.period_ms * 1.5 || picture != last_picture + 1))
			uneven++;
		last_on = on_screen;
		last_picture = picture;
	}
	run.delay /= (double)shown;
	run.uneven = uneven / (now / 60000.0);
	run.left_out = (double)left_out / (double)arrivals.size();
	run.limit = reserve.limit();
	return run;
}

// Pictures as they come over a network that holds everything up now and then
std::vector<double> held_up_arrivals(int count, double fps, int hold_up_per_mille, double shortest, double longest)
{
	std::vector<double> out;
	uint32_t seed = 12345;
	auto roll = [&seed]() {
		seed = seed * 1664525u + 1013904223u;
		return (double)(seed >> 8) / (double)(1u << 24);
	};
	double last = 0, held_until = 0;
	for(int i = 0; i < count; i++)
	{
		const double due = i * 1000.0 / fps;
		if(due > held_until && roll() * 1000.0 < hold_up_per_mille)
			held_until = due + shortest + roll() * (longest - shortest);
		last = std::max(std::max(due + roll() * 3.0, held_until), last + 0.3);
		out.push_back(last);
	}
	return out;
}

TEST(picture_reserve_evens_out_a_network_that_comes_in_bunches)
{
	const auto uneven = held_up_arrivals(9000, 58.9, 50, 22, 52);
	const auto quiet = held_up_arrivals(9000, 59.94, 2, 15, 40);
	auto line = [](const char *name, const ReserveRun &r) {
		std::printf("    %-24s delay %5.1f ms, uneven %4.0f a minute, left out %4.1f %%, limit %d\n", name, r.delay, r.uneven, r.left_out * 100, r.limit);
		return r;
	};
	const ReserveRun quickest = line("uneven, quickest", run_reserve(uneven, 1, 1, 1000));
	const ReserveRun automatic = line("uneven, automatic", run_reserve(uneven, 2, 3, 1000));
	const ReserveRun smoothest = line("uneven, smoothest", run_reserve(uneven, 4, 4, 5000));
	CHECK(automatic.uneven < quickest.uneven * 0.5);
	CHECK(automatic.left_out < quickest.left_out * 0.4);
	CHECK(automatic.delay < quickest.delay + 28.0);
	CHECK(smoothest.uneven <= automatic.uneven);
	const ReserveRun quiet_quickest = line("quiet, quickest", run_reserve(quiet, 1, 1, 1000));
	const ReserveRun quiet_automatic = line("quiet, automatic", run_reserve(quiet, 2, 3, 1000));
	line("quiet, smoothest", run_reserve(quiet, 4, 4, 5000));
	// On a good line the reserve isn't there, and neither is its delay
	CHECK_EQ(quiet_automatic.limit, 2);
	CHECK(quiet_automatic.delay < quiet_quickest.delay + 9.0);
	CHECK(quiet_automatic.uneven <= quiet_quickest.uneven);
}

// The same with other displays and drivers: faster ones, and drivers that take several
// pictures at once and keep them for their turn.
struct DriverSim
{
	double period_ms = 1000.0 / 60.0;
	size_t depth = 1; // pictures it takes before it makes the app wait
	bool keeps_until_refresh = false;
	std::vector<double> out; // when those it has go on the screen

	double present(double t, double &on_screen)
	{
		auto next_refresh = [this](double from) { return (std::floor(from / period_ms + 1e-9) + 1.0) * period_ms; };
		while(!out.empty() && out.front() <= t)
			out.erase(out.begin());
		double back = t;
		if(out.size() >= depth)
			back = out[out.size() - depth];
		on_screen = next_refresh(back);
		if(!out.empty())
			on_screen = std::max(on_screen, out.back() + period_ms);
		out.push_back(on_screen);
		return keeps_until_refresh ? on_screen : back;
	}
};

struct Way
{
	int least = 1, most = 1;
	uint64_t calm_ms = 1000;
	bool turn = false, pace = false, pacer = false;
};

ReserveRun run_driver(const std::vector<double> &arrivals, DriverSim display, double hz, const Way &way, double fps = 60)
{
	ReserveRun run;
	display.period_ms = 1000.0 / hz;
	PictureReserve reserve;
	reserve.set(way.least, way.most, way.calm_ms);
	DisplayTurn turn;
	turn.set_refresh_rate(hz);
	PicturePace pace;
	pace.set(way.pace ? fps : 0);
	FramePacer pacer;
	pacer.set_refresh_rate(hz);
	std::vector<size_t> waiting;
	size_t next = 0, shown = 0, last_picture = 0;
	double now = 0, last_on = 0;
	int uneven = 0, left_out = 0;
	auto let_go = [&](int count) {
		left_out += count;
		waiting.erase(waiting.begin(), waiting.begin() + count);
	};
	while(next < arrivals.size() || !waiting.empty())
	{
		if(waiting.empty() && next < arrivals.size())
			now = std::max(now, arrivals[next]);
		now += std::max(way.turn ? turn.wait_ms(now) : 0.0, pace.wait_ms(now)) + (double)(shown % 3) * 0.05;
		for(; next < arrivals.size() && arrivals[next] <= now; next++)
		{
			waiting.push_back(next);
			let_go(reserve.arrived((int)waiting.size(), 1000 + (uint64_t)arrivals[next]));
		}
		let_go(reserve.taking((int)waiting.size(), 1000 + (uint64_t)now));
		const size_t picture = waiting.front();
		waiting.erase(waiting.begin());
		pace.taken(now);
		if(way.pacer && pacer.take_skip())
		{
			left_out++;
			continue;
		}
		double on_screen = 0;
		const double begin = now;
		now = display.present(begin, on_screen) + 0.1;
		turn.handed_over(begin, now);
		pacer.shown(way.most > 1 ? 0.0 : begin - arrivals[picture], 0.0, now - begin, 1000 + (uint64_t)now);
		run.delay += on_screen - arrivals[picture];
		// Uneven: a picture was left out, or the last one stayed for half a picture's time too
		// long or too short
		if(shown++ && (picture != last_picture + 1 || std::fabs(on_screen - last_on - 1000.0 / fps) > 500.0 / fps + 0.1))
			uneven++;
		last_on = on_screen;
		last_picture = picture;
	}
	run.delay /= (double)shown;
	run.uneven = uneven / (now / 60000.0);
	run.left_out = (double)left_out / (double)arrivals.size();
	run.limit = reserve.limit();
	return run;
}

TEST(picture_pace_evens_out_fast_displays)
{
	const auto uneven = held_up_arrivals(9000, 58.9, 50, 22, 52);
	const auto quiet = held_up_arrivals(9000, 59.94, 2, 15, 40);
	const Way quickest{1, 1, 1000, true, false, true}, unpaced{2, 3, 1000, true, false, false}, paced{2, 3, 1000, true, true, false};
	for(double hz : {90.0, 120.0, 144.0, 240.0})
	{
		const ReserveRun before = run_driver(uneven, DriverSim(), hz, unpaced), after = run_driver(uneven, DriverSim(), hz, paced);
		std::printf("    %3.0f Hz: uneven %4.0f -> %3.0f a minute, delay %4.1f -> %4.1f ms\n", hz, before.uneven, after.uneven, before.delay, after.delay);
		CHECK(after.uneven < before.uneven * 0.5);
		CHECK(after.left_out < 0.01);
		// Where there is nothing to even out it hardly costs anything
		const ReserveRun calm = run_driver(quiet, DriverSim(), hz, paced);
		CHECK(calm.delay < run_driver(quiet, DriverSim(), hz, quickest).delay + 6.0);
		CHECK(calm.uneven < 20);
	}
	// 30 pictures a second on an ordinary display are the same thing
	const auto half = held_up_arrivals(4500, 29.97, 50, 22, 60);
	CHECK(run_driver(half, DriverSim(), 60, paced, 30).uneven < run_driver(half, DriverSim(), 60, unpaced, 30).uneven * 0.6);
}

TEST(picture_pace_works_with_any_driver)
{
	// Drivers that keep the app until the refresh, and ones that take one, two or three
	// pictures first. The pacer looks after what they pile up.
	const auto uneven = held_up_arrivals(9000, 58.9, 50, 22, 52);
	const auto quiet = held_up_arrivals(9000, 59.94, 2, 15, 40);
	const Way today{1, 1, 1000, false, false, true}, paced{2, 3, 1000, false, true, true};
	for(int kind = 0; kind < 4; kind++)
		for(double hz : {59.94, 60.0, 120.0})
		{
			DriverSim driver;
			driver.depth = (size_t)std::max(kind, 1);
			driver.keeps_until_refresh = kind == 0;
			const ReserveRun before = run_driver(uneven, driver, hz, today), after = run_driver(uneven, driver, hz, paced);
			const ReserveRun calm_before = run_driver(quiet, driver, hz, today), calm = run_driver(quiet, driver, hz, paced);
			CHECK(after.uneven < 80);
			CHECK(after.uneven < before.uneven + 15);
			CHECK(after.left_out < 0.01);
			CHECK(after.delay < 42);
			CHECK(calm.uneven < 20);
			CHECK(calm.delay < calm_before.delay + 9.0);
		}
}

TEST(picture_pace_keeps_time)
{
	PicturePace pace;
	pace.taken(100);
	CHECK_NEAR(pace.wait_ms(100), 0.0, 1e-9); // off
	pace.set(50);
	CHECK_NEAR(pace.wait_ms(100), 0.0, 1e-9); // nothing shown yet
	pace.taken(1000);
	CHECK_NEAR(pace.wait_ms(1005), 15.0, 0.1);
	CHECK_NEAR(pace.wait_ms(1030), 0.0, 1e-9);
	// A little late: the next one is due as if it hadn't been
	pace.taken(1022);
	CHECK_NEAR(pace.wait_ms(1022), 18.0, 0.2);
	// Much too late: the clock starts anew
	pace.taken(1100);
	CHECK_NEAR(pace.wait_ms(1100), 20.0, 0.1);
	// Setting the same again changes nothing, and it never waits longer than for one picture
	pace.set(50);
	CHECK_NEAR(pace.wait_ms(1100), 20.0, 0.1);
	CHECK(pace.wait_ms(0) <= 20.0);
	pace.set(0);
	CHECK_NEAR(pace.wait_ms(1100), 0.0, 1e-9);
}

TEST(picture_reserve_grows_and_shrinks)
{
	PictureReserve reserve;
	CHECK_EQ(reserve.arrived(1, 1000), 0);
	CHECK_EQ(reserve.arrived(2, 1001), 1); // only the newest, unless told otherwise
	reserve.set(2, 3, 1000);
	uint64_t now = 5000;
	// One long standstill is a single event
	for(int i = 0; i < 25; i++)
		CHECK_EQ(reserve.arrived(3, now + (uint64_t)i), 1);
	CHECK_EQ(reserve.limit(), 2);
	for(int i = 0; i < 4; i++)
		reserve.arrived(3, now += 500);
	CHECK_EQ(reserve.limit(), 3);
	CHECK_EQ(reserve.arrived(3, now += 500), 0);
	CHECK_EQ(reserve.arrived(1, now += 29000), 0);
	CHECK_EQ(reserve.limit(), 3);
	CHECK_EQ(reserve.arrived(1, now += 2000), 0);
	CHECK_EQ(reserve.limit(), 2);
	// What goes unused for long enough is left out, one at a time
	CHECK_EQ(reserve.taking(1, now), 0);
	CHECK_EQ(reserve.taking(2, now += 900), 0);
	CHECK_EQ(reserve.taking(2, now += 200), 1);
	CHECK_EQ(reserve.taking(2, now += 20), 0);
	// Setting the same again changes nothing
	reserve.set(2, 3, 1000);
	CHECK_EQ(reserve.taking(2, now += 1100), 1);
	CHECK_EQ(reserve.taking(0, now), 0);
	reserve.set(1, 1, 1000);
	CHECK_EQ(reserve.arrived(3, now), 2);
}

TEST(display_turn_leaves_other_displays_alone)
{
	// A display that always keeps the app until the refresh: waiting before would only
	// risk missing it
	DisplaySim display;
	display.keeps_until_refresh = true;
	std::vector<double> arrivals;
	for(int i = 0; i < 2000; i++)
		arrivals.push_back(i * 16.68 + (i % 10 == 0 ? 22.0 : (double)(i % 4)));
	std::sort(arrivals.begin(), arrivals.end());
	const TurnRun before = run_turns(arrivals, display, false), after = run_turns(arrivals, display, true);
	CHECK_NEAR(after.delay, before.delay, 1.0);
	// Handing over that takes far longer, as with a hidden window, says nothing
	DisplayTurn turn;
	turn.handed_over(100, 400);
	CHECK_NEAR(turn.wait_ms(401), 0.0, 1e-9);
	turn.reset();
	CHECK_NEAR(turn.wait_ms(0), 0.0, 1e-9);
}

TEST(frame_pacer_display_model_stays_late_after_a_hiccup)
{
	// What the pacer is for: without it, one late picture leaves every later one a refresh late
	const double period = 1000.0 / 60.0;
	std::vector<double> arrivals = steady_arrivals(600, period, 5.0);
	FrameRun before = run_frames(arrivals, DisplaySim(), nullptr);
	CHECK_NEAR(before.late_delay, period - 5.0, 0.01);
	CHECK_EQ(before.replaced, 0);

	arrivals[120] += 14.0; // now two pictures fall into the same refresh
	FrameRun after = run_frames(arrivals, DisplaySim(), nullptr);
	CHECK_NEAR(after.late_delay, 2 * period - 5.0, 0.01);
}

TEST(frame_pacer_recovers_after_a_hiccup)
{
	const double period = 1000.0 / 60.0;
	std::vector<double> arrivals = steady_arrivals(600, period, 5.0);
	arrivals[120] += 14.0;
	FramePacer pacer;
	pacer.set_refresh_rate(60.0);
	FrameRun run = run_frames(arrivals, DisplaySim(), &pacer);
	CHECK_EQ(run.skipped, 1);
	CHECK_EQ(pacer.skips(), (uint64_t)1);
	CHECK_NEAR(run.late_delay, period - 5.0, 0.01);
	CHECK_EQ(run.shown, 599);
}

TEST(frame_pacer_leaves_a_steady_stream_alone)
{
	const double period = 1000.0 / 60.0;
	for(double phase : {0.5, 5.0, 10.0, 16.0})
	{
		FramePacer pacer;
		pacer.set_refresh_rate(60.0);
		FrameRun run = run_frames(steady_arrivals(36000, period, phase), DisplaySim(), &pacer);
		CHECK_EQ(run.skipped, 0);
		CHECK_EQ(run.shown, 36000);
	}
}

TEST(frame_pacer_is_idle_on_fast_displays)
{
	// 60 pictures a second on a 120 Hz or 144 Hz display never have to queue, hiccup or not
	for(double hz : {120.0, 144.0})
	{
		std::vector<double> arrivals = steady_arrivals(7200, 1000.0 / 60.0, 3.0);
		Rng rng;
		for(double &a : arrivals)
			a += rng.next() * 6.0;
		std::sort(arrivals.begin(), arrivals.end());
		FramePacer pacer;
		pacer.set_refresh_rate(hz);
		DisplaySim display;
		display.period_ms = 1000.0 / hz;
		FrameRun run = run_frames(arrivals, display, &pacer);
		CHECK_EQ(run.skipped, 0);
	}
}

TEST(frame_pacer_backs_off_when_skipping_does_not_help)
{
	// A late picture every two seconds: the pictures queue up again right after every skip
	const double period = 1000.0 / 60.0;
	std::vector<double> arrivals = steady_arrivals(60 * 600, period, 5.0);
	for(size_t i = 60; i < arrivals.size(); i += 120)
		arrivals[i] += 14.0;
	FramePacer pacer;
	pacer.set_refresh_rate(60.0);
	FrameRun run = run_frames(arrivals, DisplaySim(), &pacer);
	// Ten minutes: at 10 s, then 20, 40, 80 s and more apart, not every two seconds
	CHECK(run.skipped >= 5);
	CHECK(run.skipped <= 11);

	// Pictures arriving all over the place: never more often than that either
	std::vector<double> uneven = steady_arrivals(60 * 600, period, 2.0);
	Rng rng;
	for(double &a : uneven)
		a += rng.next() * 24.0;
	std::sort(uneven.begin(), uneven.end());
	FramePacer second;
	second.set_refresh_rate(60.0);
	CHECK(run_frames(uneven, DisplaySim(), &second).skipped <= 11);

	// The same when showing a picture is simply slow on this device, with nothing queued
	FramePacer slow;
	slow.set_refresh_rate(60.0);
	DisplaySim fast_display;
	fast_display.period_ms = 0.001; // never makes anything wait
	FrameRun slow_run = run_frames(steady_arrivals(60 * 600, period, 2.0), fast_display, &slow, 9.0);
	CHECK(slow_run.skipped >= 1);
	CHECK(slow_run.skipped <= 7);
}

TEST(frame_pacer_keeps_up_with_a_slightly_slower_display)
{
	// 60 pictures a second on a 59.94 Hz display: one picture too many every 17 seconds.
	// Without the pacer the stream runs a refresh or two late nearly all the time.
	DisplaySim display;
	display.period_ms = 1000.0 / 59.94;
	std::vector<double> arrivals = steady_arrivals(60 * 300, 1000.0 / 60.0, 4.0);
	FrameRun without = run_frames(arrivals, display, nullptr);
	FramePacer pacer;
	pacer.set_refresh_rate(59.94);
	FrameRun with = run_frames(arrivals, display, &pacer);
	CHECK(with.average_delay() < without.average_delay() - 8.0);
	// No more pictures are lost than the display could not have shown anyway (about 18), give or take
	CHECK(with.skipped + with.replaced <= without.replaced + 4);
	CHECK(with.skipped <= 22);
}

TEST(frame_pacer_reset_keeps_the_refresh_rate)
{
	FramePacer pacer;
	pacer.set_refresh_rate(60.0);
	for(int i = 0; i < 100; i++)
		pacer.shown(12.0, 0.0, 0.0, (uint64_t)(i * 17));
	CHECK(pacer.take_skip());
	CHECK(!pacer.take_skip());
	pacer.reset();
	CHECK_EQ(pacer.skips(), (uint64_t)0);
	CHECK(!pacer.waiting());
	// Still judged against a 60 Hz refresh: 3 ms would not count on a 24 Hz display
	for(int i = 0; i < 39; i++)
		pacer.shown(3.0, 0.0, 0.0, (uint64_t)(i * 17));
	CHECK(pacer.waiting());
	CHECK(!pacer.take_skip());
	pacer.shown(3.0, 0.0, 0.0, 700);
	CHECK(pacer.take_skip());
	FramePacer cinema;
	cinema.set_refresh_rate(24.0);
	for(int i = 0; i < 100; i++)
		cinema.shown(3.0, 0.0, 0.0, (uint64_t)(i * 42));
	CHECK(!cinema.waiting());

	// What a picture needs anyway is not being held up: 7 ms of work, taken after 8
	FramePacer busy;
	busy.set_refresh_rate(60.0);
	for(int i = 0; i < 200; i++)
		busy.shown(8.0, 7.0, 0.0, (uint64_t)(i * 17));
	CHECK(!busy.waiting());
	CHECK_EQ(busy.skips(), (uint64_t)0);
	// Taken after 14 with the same work, it was
	for(int i = 200; i < 300; i++)
		busy.shown(14.0, 13.0, 0.0, (uint64_t)(i * 17));
	CHECK_EQ(busy.skips(), (uint64_t)1);
}

TEST(frame_pacer_on_a_display_that_keeps_the_app_until_the_refresh)
{
	// There every picture waits for the refresh when handed over, whether anything is
	// queued or not: a stream a little slower than the display runs through every wait
	// there is, again and again
	const double period = 1000.0 / 60.0;
	DisplaySim display;
	display.keeps_until_refresh = true;
	std::vector<double> drifting = steady_arrivals(60 * 600, period * 1.003, 5.0);
	FrameRun alone = run_frames(drifting, display, nullptr);
	FramePacer pacer;
	pacer.set_refresh_rate(60.0);
	FrameRun run = run_frames(drifting, display, &pacer);
	// Nothing is queued, so nothing is gained by leaving pictures out: it is tried at
	// 10 s, then 20, 40, 80... apart, six times in these ten minutes
	CHECK(run.skipped <= 7);
	CHECK(run.average_delay() > alone.average_delay() - 1.0);

	// A late picture, and the next one arrives while the app is still handing it over:
	// from then on each is shown a refresh later than it could be
	std::vector<double> arrivals = steady_arrivals(600, period, 5.0);
	FrameRun before = run_frames(arrivals, display, nullptr);
	CHECK_NEAR(before.late_delay, period - 5.0, 0.01);
	arrivals[120] += 14.0;
	FrameRun stuck = run_frames(arrivals, display, nullptr);
	CHECK_NEAR(stuck.late_delay, 2 * period - 5.0, 0.01);
	// One picture left out, well within a second, puts that right
	FramePacer second;
	second.set_refresh_rate(60.0);
	FrameRun fixed = run_frames(arrivals, display, &second);
	// (one more may go at the very start, to find out what the waiting means here)
	CHECK(fixed.skipped >= 1);
	CHECK(fixed.skipped <= 2);
	CHECK_NEAR(fixed.late_delay, period - 5.0, 0.01);
	CHECK(fixed.average_delay() < stuck.average_delay() - 10.0);

	// Held up again and again, every 15 seconds: put right every time
	std::vector<double> often = steady_arrivals(60 * 300, period, 5.0);
	for(size_t i = 300; i < often.size(); i += 900)
		often[i] += 14.0;
	FramePacer third;
	third.set_refresh_rate(60.0);
	FrameRun repaired = run_frames(often, display, &third);
	FrameRun left = run_frames(often, display, nullptr);
	CHECK(repaired.average_delay() < left.average_delay() - 12.0);
	CHECK(repaired.skipped >= 18);
	CHECK(repaired.skipped <= 26);
}

// The real sound code, on SDL's device that plays into nothing. That device takes 1024
// samples every 21 ms, which makes it 1.6 % fast: a clock that is off, as real ones are
// by less.
namespace {

struct DummyAudio
{
	bool ok;
	DummyAudio()
	{
		SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
		ok = SDL_InitSubSystem(SDL_INIT_AUDIO);
	}
	~DummyAudio()
	{
		if(ok)
			SDL_QuitSubSystem(SDL_INIT_AUDIO);
		SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
	}
};

// Pushes 10 ms of sound every 10 ms from block from to block to (counted from start).
// Returns the queue levels found right before each push. late counts the pushes that came
// much too late because the machine running the test was busy with something else.
std::vector<int> feed(AudioOutput &out, Uint64 start, int from, int to, int *late = nullptr)
{
	std::vector<int16_t> block(480 * 2, 1000);
	std::vector<int> levels;
	for(int i = from; i < to; i++)
	{
		Uint64 due = start + (Uint64)(i + 1) * 10000000ull;
		Uint64 now = SDL_GetTicksNS();
		if(due > now)
			SDL_DelayPrecise(due - now);
		if(late && SDL_GetTicksNS() > due + 15000000ull)
			(*late)++;
		levels.push_back(out.queued_ms());
		out.push(block.data(), 480);
	}
	return levels;
}

} // namespace

TEST(audio_output_catches_up_without_a_cut)
{
	DummyAudio audio;
	CHECK(audio.ok);
	AudioOutput out;
	CHECK(out.open("", 2, 48000));
	// For comparison: the same sound on the same device, queued as it comes
	SDL_AudioSpec spec;
	spec.format = SDL_AUDIO_S16;
	spec.channels = 2;
	spec.freq = 48000;
	SDL_AudioStream *plain = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
	CHECK(plain != nullptr);
	if(!plain)
		return;
	SDL_ResumeAudioStreamDevice(plain);
	const int bytes_per_ms = 48000 * 2 * 2 / 1000;
	std::vector<int16_t> block(480 * 2, 1000); // 10 ms

	// 120 ms arrive at once, as after a hold-up in the network
	for(int i = 0; i < 12; i++)
	{
		out.push(block.data(), 480);
		SDL_PutAudioStreamData(plain, block.data(), 480 * 4);
	}
	int after_burst = out.queued_ms();
	CHECK(after_burst >= 110);
	CHECK(after_burst <= 120 + AudioPacer::kCushionMinMs);
	int ahead_before = after_burst - SDL_GetAudioStreamQueued(plain) / bytes_per_ms;

	// Then 10 ms every 10 ms, for three seconds
	Uint64 start = SDL_GetTicksNS();
	for(int i = 0; i < 300; i++)
	{
		Uint64 due = start + (Uint64)(i + 1) * 10000000ull;
		Uint64 now = SDL_GetTicksNS();
		if(due > now)
			SDL_DelayPrecise(due - now);
		out.push(block.data(), 480);
		SDL_PutAudioStreamData(plain, block.data(), 480 * 4);
	}
	int after = out.queued_ms();
	int ahead_after = after - SDL_GetAudioStreamQueued(plain) / bytes_per_ms;
	// The paced sound has been played off faster than the device alone did it, by more
	// than the device takes in one go, and without anything being thrown away
	CHECK(ahead_after <= ahead_before - 25);
	CHECK(after >= 10);
	CHECK_EQ(out.underruns(), (uint64_t)0);
	SDL_DestroyAudioStream(plain);
}

TEST(audio_output_does_not_run_dry_on_a_fast_device)
{
	DummyAudio audio;
	CHECK(audio.ok);
	AudioOutput out;
	CHECK(out.open("", 2, 48000));
	// Left alone, this device has emptied the queue after two and a half seconds, and
	// again after five. (One is allowed for the machine running this being busy.)
	int late = 0;
	feed(out, SDL_GetTicksNS(), 0, 800, &late);
	CHECK(out.underruns() <= (uint64_t)late + 1);
}
