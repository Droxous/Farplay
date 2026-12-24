// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// What keeps the app going when something else gives way: the network, a file, a clock.

#include "test.h"

#include "app.h"
#include "discovery.h"
#include "log.h"
#include "motion.h"
#include "settings.h"
#include "stream_history.h"
#include "stream_watch.h"
#include "util.h"

#include <SDL3/SDL.h>

#include <chiaki/packetstats.h>

#include <cmath>
#include <string>

using namespace fp;

namespace {

std::string read_file(const std::string &path)
{
	size_t size = 0;
	void *data = SDL_LoadFile(path.c_str(), &size);
	std::string text = data ? std::string((const char *)data, size) : std::string();
	SDL_free(data);
	return text;
}

RegisteredHost paired(uint8_t last_byte, const char *name)
{
	RegisteredHost host;
	host.nickname = name;
	host.mac = {0x00, 0x1f, 0xa7, 0x01, 0x02, last_byte};
	SDL_strlcpy(host.regist_key.data(), "1a2b3c4d", host.regist_key.size());
	host.rp_key.fill(last_byte);
	return host;
}

} // namespace

TEST(silence_tells_a_pause_from_the_end)
{
	using State = SilenceWatch::State;
	SilenceWatch watch;
	uint64_t now = 10000, last = 0;
	size_t unanswered = 0;
	auto wait = [&](int ms, bool nothing_expected = false) {
		State state = State::Fine;
		for(int i = 0; i < ms; i += 50)
		{
			now += 50;
			state = watch.look({now, last, unanswered, nothing_expected});
		}
		return state;
	};
	watch.start(now, SilenceWatch::kPatienceHomeMs);
	// The first picture may take a moment
	CHECK(wait(1000) == State::Fine);
	last = now;
	CHECK(wait(1400) == State::Fine);
	CHECK(wait(200) == State::StandsStill);
	last = now;
	CHECK(wait(50) == State::Fine);

	// The console is quiet but still confirms what it gets: a pause, however long
	unanswered = 1;
	CHECK(wait(60000) == State::StandsStill);
	last = now;
	CHECK(wait(50) == State::Fine);

	// Nothing comes and nothing is confirmed any more
	unanswered = 5;
	CHECK(wait(7900) == State::StandsStill);
	CHECK(wait(200) == State::Lost);

	// Data coming in counts more than a confirmation that is missing
	last = now;
	CHECK(wait(1000) == State::Fine);

	// The device was asleep: the network gets its time to come back
	last = now;
	wait(1000);
	now += 3600 * 1000;
	CHECK(watch.look({now, last, unanswered, false}) != State::Lost);
	CHECK(wait(7800) != State::Lost);
	CHECK(wait(400) == State::Lost);

	// Only a controller: there is nothing to come, so confirmations are all there is to go by
	watch.start(now, SilenceWatch::kPatienceInternetMs);
	last = 0;
	unanswered = 0;
	CHECK(wait(60000, true) == State::Fine);
	unanswered = 6;
	CHECK(wait(14900, true) == State::Fine);
	unanswered = 2;
	CHECK(wait(100, true) == State::Fine);
	unanswered = 6;
	CHECK(wait(14900, true) == State::Fine);
	CHECK(wait(300, true) == State::Lost);
}

// Without a network of its own the core can't even send, so nothing counts as unanswered
TEST(messages_that_cant_be_sent_count_as_unanswered)
{
	FailedHeartbeats failed;
	uint64_t now = 100;
	CHECK_EQ(failed.count(now), (size_t)0);
	failed.failed(now);
	CHECK_EQ(failed.count(now), (size_t)1);
	for(int i = 0; i < 6; i++)
		failed.failed(now += 1000);
	CHECK_EQ(failed.count(now), (size_t)7);
	CHECK_EQ(failed.count(now - 1), (size_t)7); // the other thread's clock was a little ahead
	CHECK_EQ(failed.count(now + 2400), (size_t)7);
	// They go out again
	CHECK_EQ(failed.count(now + 2600), (size_t)0);
	failed.failed(now += 10000);
	CHECK_EQ(failed.count(now), (size_t)1);

	// Together with the silence: lost after the usual patience
	SilenceWatch watch;
	watch.start(now, SilenceWatch::kPatienceHomeMs);
	const uint64_t from = now;
	SilenceWatch::State state = SilenceWatch::State::Fine;
	while(state != SilenceWatch::State::Lost && now - from < 60000)
	{
		now += 50;
		if((now - from) % 1000 == 0)
			failed.failed(now);
		state = watch.look({now, from, failed.count(now), false});
	}
	CHECK_NEAR((double)(now - from), 8000, 100);
}

TEST(names_and_addresses_are_told_apart)
{
	CHECK(Discovery::is_name("ps5.home"));
	CHECK(Discovery::is_name("localhost"));
	CHECK(Discovery::is_name("192.168.1.300")); // not an address, so only a name server could know
	CHECK(!Discovery::is_name("192.168.1.30"));
	CHECK(!Discovery::is_name("fe80::1"));
	CHECK(!Discovery::is_name(""));
	CHECK_EQ(Discovery::look_up("localhost"), std::string("127.0.0.1"));
	CHECK(Discovery::look_up("farplay-test.invalid").empty());
}

// The core says so nowhere but in its log. Should a newer one word it differently, this is
// where it shows.
TEST(the_core_still_says_it_in_these_words)
{
	const std::string source = read_file(FARPLAY_SOURCE_DIR "/third_party/chiaki-ng/lib/src/streamconnection.c");
	CHECK(source.find("CHIAKI_LOGE(stream_connection->log, \"StreamConnection failed to send heartbeat\")") != std::string::npos);
	const std::string stun = read_file(FARPLAY_SOURCE_DIR "/third_party/chiaki-ng/lib/src/remote/stun.h");
	CHECK(stun.find("Failed to receive STUN response, error was ") != std::string::npos);
	CHECK(stun.find("CHIAKI_LOGE(log, \"Failed to get external address from any STUN server.\")") != std::string::npos);
	const std::string pairing = read_file(FARPLAY_SOURCE_DIR "/third_party/chiaki-ng/lib/src/regist.c");
	CHECK(pairing.find("CHIAKI_LOGE(regist->log, \"Regist search failed\")") != std::string::npos);
	CHECK(pairing.find("CHIAKI_LOGE(regist->log, \"Reported Application Reason: %#x (%s)\"") != std::string::npos);
	CHECK_EQ((unsigned)CHIAKI_RP_APPLICATION_REASON_REGIST_FAILED, 0x80108b09u);
	CHECK_EQ((unsigned)CHIAKI_RP_APPLICATION_REASON_INVALID_PSN_ID, 0x80108b02u);
}

TEST(a_network_that_blocks_the_way_is_told_from_missing_names)
{
	using Sign = StunWatch::Sign;
	const char *no_answer = "remote/stun.h: Failed to receive STUN response, error was 11 (Resource temporarily unavailable)";
	const char *nobody = "Failed to get external address from any STUN server.";
	{
		// Names that aren't known, and in the end nobody was asked: there is no network at all
		StunWatch watch;
		for(int i = 0; i < 20; i++)
			CHECK(watch.heard("Failed to get external address from stun.example.org:3478, retrying with another STUN server...", 1000) == Sign::None);
		CHECK(watch.heard(nobody, 1100) == Sign::None);
	}
	{
		// Nobody answers, five seconds each
		StunWatch watch;
		CHECK(watch.heard(no_answer, 5000) == Sign::None);
		CHECK(watch.heard(no_answer, 10000) == Sign::None);
		CHECK(watch.heard(no_answer, 15000) == Sign::None);
		CHECK(watch.heard(no_answer, 20000) == Sign::Quiet);
		CHECK(watch.heard(no_answer, 25000) == Sign::None); // said once
		// The last ones may answer on another port, so it isn't over before all were asked
		CHECK(watch.heard(nobody, 60000) == Sign::Blocked);
		CHECK(watch.heard(nobody, 60001) == Sign::None);
	}
	{
		// Several at the same time say no more than one
		StunWatch watch;
		for(int i = 0; i < 10; i++)
			CHECK(watch.heard(no_answer, 5000) == Sign::None);
		CHECK(watch.heard(nobody, 5001) == Sign::Blocked);
	}
}

// The console is told how much got lost, and sends less when that is a lot
TEST(sound_loss_is_counted_right_when_the_numbers_start_over)
{
	for(double loss : {0.0, 0.02})
	{
		ChiakiPacketStats stats;
		CHECK_EQ((int)chiaki_packet_stats_init(&stats), (int)CHIAKI_ERR_SUCCESS);
		SoundCount count;
		uint32_t dice = 7;
		int late = 0, high = 0, readings = 0;
		double sum = 0;
		auto push = [&](int number) {
			chiaki_packet_stats_push_seq(&stats, (uint16_t)number);
			count.correct(stats); // with every sound and every picture that is handed on
		};
		for(int i = 1; i <= 200000; i++) // more than half an hour
		{
			dice = dice * 1664525u + 1013904223u;
			const double chance = (dice >> 8) / (double)(1 << 24);
			if(chance < loss)
				continue;
			if(chance > 0.999)
				late = i; // comes after the next one
			else
				push(i);
			if(late && late < i)
			{
				push(late);
				push(late); // even twice
				late = 0;
			}
			if(i % 20)
				continue;
			uint64_t received = 0, lost = 0;
			chiaki_packet_stats_get(&stats, true, &received, &lost);
			const double share = received + lost ? (double)lost / (double)(received + lost) : 0;
			sum += share;
			readings++;
			high += share > 0.4;
		}
		CHECK_EQ(high, 0);
		CHECK_NEAR(sum / readings, loss, 0.006);
		chiaki_packet_stats_fini(&stats);
	}
}

TEST(a_lost_stream_is_tried_again_for_a_while)
{
	for(bool psn : {false, true})
	{
		uint64_t time = 0;
		int tries = 0, last = 0;
		for(;;)
		{
			tries++;
			time += 500; // each one fails quickly: no network
			const int wait = next_try_ms(psn, tries, 0, time);
			if(wait < 0)
				break;
			CHECK(wait >= last || wait >= 8000);
			last = wait;
			time += (uint64_t)wait;
			CHECK(tries < 100);
			if(tries >= 100)
				break;
		}
		CHECK(time >= 30 * 1000);
		CHECK(time <= 5 * 60 * 1000);
	}
	// Every try over the internet that gets as far as the console wakes it
	CHECK(next_try_ms(true, 1, 1, 1000) > 0);
	CHECK_EQ(next_try_ms(true, 50, 50, 1000), -1);
	// The account isn't asked over and over
	CHECK(psn_retry_ms(1) < psn_retry_ms(2));
	CHECK(psn_retry_ms(3) < psn_retry_ms(4));
	CHECK_EQ(psn_retry_ms(4), psn_retry_ms(400));
}

TEST(settings_of_two_running_apps_come_together)
{
	Settings before;
	before.registered_hosts = {paired(1, "One"), paired(2, "Two")};
	before.psn_account_id = "account";
	before.psn_access_token = "a";
	before.psn_refresh_token = "b";

	// Nothing happened elsewhere
	Settings here = before;
	CHECK(!here.take_over(before, before));

	// Elsewhere: a new one, and the second one paired again. Here: the first one forgotten.
	Settings theirs = before;
	theirs.registered_hosts.push_back(paired(3, "Three"));
	theirs.registered_hosts[1].rp_key.fill(0x99);
	theirs.psn_access_token = "new";
	here.registered_hosts.erase(here.registered_hosts.begin());
	CHECK(here.take_over(before, theirs));
	CHECK_EQ(here.registered_hosts.size(), (size_t)2);
	CHECK(here.find_registered(paired(1, "").mac.data()) == nullptr);
	CHECK(here.find_registered(paired(3, "").mac.data()) != nullptr);
	const RegisteredHost *second = here.find_registered(paired(2, "").mac.data());
	CHECK(second && second->rp_key[0] == 0x99);
	CHECK_EQ(here.psn_access_token, std::string("new"));

	// What was changed here stays
	here = before;
	here.registered_hosts[1].rp_key.fill(0x55);
	here.psn_refresh_token.clear();
	here.take_over(before, theirs);
	second = here.find_registered(paired(2, "").mac.data());
	CHECK(second && second->rp_key[0] == 0x55);
	CHECK(here.psn_refresh_token.empty());
	CHECK_EQ(here.psn_access_token, std::string("a"));
}

TEST(settings_renewed_by_themselves_dont_bring_an_account_back)
{
	Settings before;
	before.psn_account_id = "first";
	before.psn_access_token = "a1";
	before.psn_refresh_token = "r1";
	// Signed out there, renewed here, which happens every hour or so
	Settings here = before, theirs = before;
	here.psn_access_token = "a2";
	theirs.psn_account_id.clear();
	theirs.psn_access_token.clear();
	theirs.psn_refresh_token.clear();
	CHECK(here.take_over(before, theirs));
	CHECK(here.psn_account_id.empty() && here.psn_access_token.empty() && here.psn_refresh_token.empty());
	// Somebody else there
	here = before;
	here.psn_access_token = "a2";
	theirs.psn_account_id = "second";
	theirs.psn_access_token = "x";
	theirs.psn_refresh_token = "y";
	CHECK(here.take_over(before, theirs));
	CHECK_EQ(here.psn_account_id, std::string("second"));
	CHECK_EQ(here.psn_refresh_token, std::string("y"));
	// Signed out here
	here = before;
	here.psn_account_id.clear();
	here.psn_access_token.clear();
	here.psn_refresh_token.clear();
	theirs = before;
	theirs.psn_access_token = "a3";
	here.take_over(before, theirs);
	CHECK(here.psn_account_id.empty() && here.psn_access_token.empty());
	// Only renewed, there or here
	here = before;
	CHECK(here.take_over(before, theirs));
	CHECK_EQ(here.psn_access_token, std::string("a3"));
	here = before;
	here.psn_access_token = "a2";
	CHECK(!here.take_over(before, before));
	CHECK_EQ(here.psn_access_token, std::string("a2"));
}

TEST(settings_changed_in_another_copy_arrive)
{
	Settings before;
	before.registered_hosts = {paired(1, "One"), paired(2, "Two")};
	before.manual_hosts = {{"10.0.0.1", ""}, {"10.0.0.2", ""}};
	before.profiles.resize(2);
	before.profiles[0].name = "Racing";
	before.profiles[1].name = "Old";
	before.last_console = "001fa7010202";
	before.connect_on_start = "Two";

	Settings theirs = before;
	theirs.registered_hosts.pop_back();
	theirs.registered_hosts[0].login_pin = "1234";
	theirs.connect_on_start.clear();
	theirs.manual_hosts = {{"10.0.0.2", ""}, {"10.0.0.3", ""}};
	theirs.profiles[1].name = "New";
	theirs.video_local.resolution = 720;
	theirs.volume = 20;
	theirs.glow = before.glow + 10;
	theirs.window_width = 555;

	Settings here = before;
	here.volume = 70;
	here.record_audio = !before.record_audio;
	CHECK(here.take_over(before, theirs));
	// Forgotten there, with its keys
	CHECK_EQ(here.registered_hosts.size(), (size_t)1);
	CHECK_EQ(here.registered_hosts[0].nickname, std::string("One"));
	CHECK_EQ(here.registered_hosts[0].login_pin, std::string("1234"));
	CHECK(here.last_console.empty());
	CHECK(here.connect_on_start.empty());
	CHECK_EQ(here.manual_hosts.size(), (size_t)2);
	CHECK_EQ(here.manual_hosts[0].address, std::string("10.0.0.2"));
	CHECK_EQ(here.manual_hosts[1].address, std::string("10.0.0.3"));
	CHECK_EQ(here.profiles.size(), (size_t)2);
	CHECK_EQ(here.profiles[0].name, std::string("Racing"));
	CHECK_EQ(here.profiles[1].name, std::string("New"));
	CHECK_EQ((int)here.video_local.resolution, 720);
	CHECK_EQ(here.glow, before.glow + 10);
	// Changed here: that stays. And the window is this one's own.
	CHECK_EQ(here.volume, 70);
	CHECK_EQ(here.record_audio, !before.record_audio);
	CHECK_EQ(here.window_width, before.window_width);
	// Once is enough
	Settings again = here;
	CHECK(!again.take_over(theirs, theirs));
	CHECK_EQ(again.to_json(), here.to_json());

	// Paired again here meanwhile: not taken away
	here = before;
	here.registered_hosts[1].rp_key.fill(0x77);
	here.take_over(before, theirs);
	CHECK_EQ(here.registered_hosts.size(), (size_t)2);
	// The profile that is in use here isn't either
	here = before;
	here.active_profile = "Old";
	here.take_over(before, theirs);
	CHECK_EQ(here.profiles.size(), (size_t)3);
	CHECK_EQ(here.active_profile, std::string("Old"));
	// During a stream its switches stay as they are
	here = before;
	CHECK(here.take_over(before, theirs, false));
	CHECK_EQ(here.volume, before.volume);
	CHECK_EQ((int)here.video_local.resolution, (int)before.video_local.resolution);
	CHECK_EQ(here.manual_hosts[1].address, std::string("10.0.0.3"));
}

TEST(settings_given_up_dont_stay_in_the_copies)
{
	const std::string path = pref_path() + "farplay-test-copies.json";
	Settings s;
	s.psn_refresh_token = "very-secret";
	CHECK(s.save(path));
	CHECK(s.save(path));
	CHECK(SDL_SaveFile((path + ".damaged").c_str(), "very-secret", 11));
	s.psn_refresh_token.clear();
	CHECK(s.save(path));
	Settings::forget_copies(path);
	CHECK(read_file(path).size() > 100);
	CHECK(read_file(path).find("very-secret") == std::string::npos);
	CHECK(read_file(path + ".bak").find("very-secret") == std::string::npos);
	CHECK(read_file(path + ".damaged").empty());
	Settings r;
	CHECK(r.load(path));
	// Without the file itself the copy is all there is
	CHECK(SDL_SaveFile((path + ".bak").c_str(), "x", 1));
	SDL_RemovePath(path.c_str());
	Settings::forget_copies(path);
	CHECK_EQ(read_file(path + ".bak"), std::string("x"));
	SDL_RemovePath((path + ".bak").c_str());
}

TEST(settings_keep_the_numbers_the_size_and_the_last_console)
{
	Settings s, r;
	CHECK(s.stats == StatsView::Off);
	CHECK_EQ(s.ui_size, 100);
	s.stats = StatsView::Figures;
	s.ui_size = 125;
	s.last_console = "001fa7010203";
	CHECK(r.from_json(s.to_json()));
	CHECK(r.stats == StatsView::Figures);
	CHECK_EQ(r.ui_size, 125);
	CHECK_EQ(r.last_console, s.last_console);
	// From a version that only knew on and off
	Settings old;
	CHECK(old.from_json(R"({"video":{"show_stats":true}})"));
	CHECK(old.stats == StatsView::Full);
	CHECK(old.from_json(R"({"video":{"show_stats":false}})"));
	CHECK(old.stats == StatsView::Off);
	// And nonsense
	Settings odd;
	CHECK(odd.from_json(R"({"video":{"statistics":77},"behaviour":{"interface_size":9000,"last_console":5}})"));
	CHECK((int)odd.stats >= 0 && (int)odd.stats <= 2);
	CHECK(odd.ui_size >= 100 && odd.ui_size <= 150);
}

TEST(history_survives_a_damaged_file)
{
	const std::string path = pref_path() + "farplay-test-history2.json", kept = path + ".damaged";
	SDL_RemovePath(kept.c_str());
	const std::string broken = "{\"streams\": [{\"when\": \"2026-12-";
	CHECK(SDL_SaveFile(path.c_str(), broken.data(), broken.size()));
	StreamHistory history;
	CHECK(!history.load(path));
	CHECK(history.records().empty());
	CHECK_EQ(read_file(kept), broken);
	StreamRecord r;
	r.when = "2026-12-22 22:20";
	r.seconds = 600;
	CHECK(history.add(r));
	CHECK(history.save(path));
	StreamHistory again;
	CHECK(again.load(path));
	CHECK_EQ(again.records().size(), (size_t)1);
	SDL_RemovePath(path.c_str());
	SDL_RemovePath(kept.c_str());

	// Something that can't be opened as a file isn't written over
	CHECK(SDL_CreateDirectory(path.c_str()));
	StreamHistory locked;
	if(!locked.load(path))
	{
		locked.add(r);
		CHECK(!locked.save(path));
	}
	SDL_RemovePath(path.c_str());
}

TEST(history_leaves_out_a_ping_nobody_measured)
{
	StreamHistory history;
	StreamRecord r;
	r.when = "2026-12-22 22:20";
	r.seconds = 600;
	r.ping_ms = 0;
	history.add(r);
	CHECK_NEAR(history.average(true).ping_ms, 0, 1e-9);
	r.ping_ms = 8;
	history.add(r);
	r.ping_ms = 4;
	r.seconds = 1800;
	history.add(r);
	CHECK_NEAR(history.average(true).ping_ms, 5, 1e-9);
}

TEST(dates_as_people_say_them)
{
	const std::string now = "2027-01-01 00:10";
	CHECK_EQ(friendly_date("2027-01-01 00:05", now), std::string("Today 00:05"));
	CHECK_EQ(friendly_date("2026-12-31 23:59", now), std::string("Yesterday 23:59"));
	CHECK_EQ(friendly_date("2026-12-30 09:00", now), std::string("Wed 30 Dec 2026, 09:00"));
	CHECK_EQ(friendly_date("2026-12-22 22:20", "2026-12-24 10:00"), std::string("Tue 22 Dec, 22:20"));
	CHECK_EQ(friendly_date("2028-02-29 12:00", "2028-03-01 12:00"), std::string("Yesterday 12:00"));
	CHECK_EQ(friendly_date("some day", now), std::string("some day"));
	CHECK_EQ(friendly_date("", now), std::string());
	CHECK_EQ(friendly_date("2026-99-99 10:00", now), std::string("2026-99-99 10:00"));
}

TEST(the_log_counts_what_comes_again_and_again)
{
	const std::string path = pref_path() + "farplay-test-quiet.log";
	log_init(path);
	for(int i = 0; i < 500; i++)
		CHIAKI_LOGW(quiet_log(), "farplay-test: the network is gone");
	CHIAKI_LOGW(quiet_log(), "farplay-test: something else");
	log_init(std::string());
	const std::string text = read_file(path);
	size_t lines = 0;
	for(size_t at = 0; (at = text.find("the network is gone", at)) != std::string::npos; at++)
		lines++;
	CHECK_EQ(lines, (size_t)1);
	CHECK(text.find("something else") != std::string::npos);
	SDL_RemovePath(path.c_str());
}

// While another window is in front a controller's movement isn't reported. Afterwards it
// has to point where it is held, not where the last movement would have taken it.
TEST(motion_starts_over_after_a_pause)
{
	for(uint32_t pause_ms : {1500u, 30000u, 2400000u, 3600000u})
	{
		MotionTracker tracker;
		ChiakiControllerState state;
		chiaki_controller_state_set_idle(&state);
		uint32_t us = 1000;
		for(int i = 0; i < 250; i++, us += 4000)
		{
			tracker.gyro(0, 0, 0, us, state);
			tracker.accel(0, 1, 0, us, state);
		}
		// Interrupted in the middle of a movement
		tracker.gyro(0, 0, 2.0f, us, state);
		us += pause_ms * 1000;
		for(int i = 0; i < 25; i++, us += 4000)
		{
			tracker.gyro(0, 0, 0, us, state);
			tracker.accel(0, 1, 0, us, state);
		}
		// Held level: no tilt, whatever the direction it points in
		const double tilt = 2 * std::acos(std::min(1.0, std::sqrt((double)state.orient_w * state.orient_w + (double)state.orient_y * state.orient_y))) * 180 / 3.14159265;
		CHECK_NEAR(tilt, 0, 6);
	}
}
