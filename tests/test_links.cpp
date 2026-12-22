// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// The weak link finder: which part of the way to the console the trouble is on

#include "test.h"

#include "link_probe.h"
#include "stream_report.h"

#include <SDL3/SDL.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

#include <atomic>

using namespace fp;

namespace {

// Four questions to the router and two to the console each second, some of them unanswered
LinkSecond answers(int router_bad, int console_bad)
{
	LinkSecond s;
	s.router_asked = 4;
	s.router_bad = router_bad;
	s.console_asked = 2;
	s.console_bad = console_bad;
	return s;
}

// Troubled seconds now and then, with what goes missing at those moments, "late" seconds after
WeakLink play(bool home, LinkSecond in_trouble, int late = 0, int times = 5, LinkSecond calm = answers(0, 0))
{
	LinkWatch watch(home);
	for(int i = 0; i < times * 20 + 5; i++)
	{
		const bool trouble = i % 20 == 12;
		watch.second(trouble, i % 20 == 12 + late ? in_trouble : calm);
	}
	return watch.verdict();
}

} // namespace

TEST(weak_link_is_where_the_answers_stop)
{
	CHECK(play(true, answers(2, 1)) == WeakLink::ThisSide); // cut off here means nothing gets through
	CHECK(play(true, answers(1, 0)) == WeakLink::ThisSide);
	CHECK(play(true, answers(0, 1)) == WeakLink::ConsoleSide);
	CHECK(play(true, answers(0, 0)) == WeakLink::Neither);
	// Given up on a little later
	CHECK(play(true, answers(0, 1), 1) == WeakLink::ConsoleSide);
	CHECK(play(true, answers(2, 2), 2) == WeakLink::ThisSide);
	// Over the internet the console can't be asked
	LinkSecond away;
	away.router_asked = 4;
	CHECK(play(false, away, 0, 5, away) == WeakLink::BeyondRouter);
	LinkSecond away_bad = away;
	away_bad.router_bad = 3;
	CHECK(play(false, away_bad, 0, 5, away) == WeakLink::ThisSide);
}

TEST(weak_link_says_nothing_without_reason)
{
	CHECK(LinkWatch().verdict() == WeakLink::Unknown);
	CHECK(play(true, answers(2, 2), 0, 2) == WeakLink::Unknown); // twice is not a pattern
	// Nobody to ask
	CHECK(play(true, LinkSecond(), 0, 5, LinkSecond()) == WeakLink::Unknown);
	// Only the console could be asked: that it fell silent could be either side
	LinkSecond console_only, console_silent;
	console_only.console_asked = console_silent.console_asked = 2;
	console_silent.console_bad = 2;
	CHECK(play(true, console_silent, 0, 5, console_only) == WeakLink::Unknown);
	// A router that hardly ever answers in time isn't evidence for anything
	CHECK(play(true, answers(2, 1), 0, 5, answers(1, 0)) == WeakLink::Unknown);
	// All trouble and never calm: nothing to compare with
	LinkWatch watch;
	for(int i = 0; i < 100; i++)
		watch.second(true, answers(2, 2));
	CHECK(watch.verdict() == WeakLink::Unknown);
	// Unless they answered all through it
	LinkWatch fine;
	for(int i = 0; i < 100; i++)
		fine.second(true, answers(0, 0));
	CHECK(fine.verdict() == WeakLink::Neither);
	CHECK(weak_link_text(WeakLink::Unknown, LinkMedium::Wifi).empty());
	CHECK(weak_link_label(WeakLink::Neither, LinkMedium::Wifi).empty());
	for(WeakLink link : {WeakLink::ThisSide, WeakLink::ConsoleSide, WeakLink::BeyondRouter, WeakLink::Neither})
		CHECK(!weak_link_text(link, LinkMedium::Unknown).empty());
}

TEST(answers_to_our_own_questions_only)
{
	std::vector<uint8_t> packet = Pinger::question(258, 0x01020304);
	CHECK_EQ((int)packet.size(), 12);
	// The checksum over everything, itself included, comes out as all ones
	uint32_t sum = 0;
	for(size_t i = 0; i + 1 < packet.size(); i += 2)
		sum += (uint32_t)packet[i] << 8 | packet[i + 1];
	while(sum >> 16)
		sum = (sum & 0xffff) + (sum >> 16);
	CHECK_EQ(sum, 0xffffu);
	CHECK(!Pinger::is_answer(packet.data(), packet.size(), 258, 0x01020304)); // the question itself
	packet[0] = 0;
	CHECK(Pinger::is_answer(packet.data(), packet.size(), 258, 0x01020304));
	CHECK(!Pinger::is_answer(packet.data(), packet.size(), 259, 0x01020304));
	CHECK(!Pinger::is_answer(packet.data(), packet.size(), 258, 0x01020305));
	for(size_t n = 0; n < packet.size(); n++)
		CHECK(!Pinger::is_answer(packet.data(), n, 258, 0x01020304));
	// With the IP header in front, as on a Mac
	std::vector<uint8_t> with_header(20, 0);
	with_header[0] = 0x45;
	with_header.insert(with_header.end(), packet.begin(), packet.end());
	CHECK(Pinger::is_answer(with_header.data(), with_header.size(), 258, 0x01020304));
	with_header[0] = 0x4f; // a header longer than what is there
	CHECK(!Pinger::is_answer(with_header.data(), with_header.size(), 258, 0x01020304));
}

TEST(asking_this_computer_itself)
{
	Pinger pinger;
	if(!pinger.ok())
	{
		std::printf("    skipped: this system doesn't allow it\n");
		return;
	}
	uint32_t self = 0, nobody = 0;
	inet_pton(AF_INET, "127.0.0.1", &self);
	inet_pton(AF_INET, "192.0.2.1", &nobody); // an address set aside for examples
	for(int i = 0; i < 3; i++)
	{
		const double ms = pinger.ask(self, 500);
		CHECK(ms >= 0 && ms < 500);
	}
	const Uint64 begin = SDL_GetTicks();
	CHECK(pinger.ask(nobody, 100) < 0);
	CHECK(SDL_GetTicks() - begin < 1000);
}

TEST(probes_start_and_stop_at_any_time)
{
	std::atomic<int> hosts{0};
	{
		LinkProbe probe("127.0.0.1", [&hosts](const DiscoveredHost &) { hosts++; });
		SDL_Delay(1300);
		const LinkSecond first = probe.take();
		CHECK(first.console_asked >= 1);
		CHECK_EQ(first.console_bad, first.console_asked); // there is no console here
		CHECK_EQ(probe.take().router_asked, 0); // counted once
	}
	CHECK_EQ(hosts.load(), 0);
	for(int i = 0; i < 5; i++)
	{
		LinkProbe away("");
		SDL_Delay(i * 5);
	}
	RouterProbe router("127.0.0.1", 3, 10);
	const Uint64 until = SDL_GetTicks() + 5000;
	while(!router.result().finished && SDL_GetTicks() < until)
		SDL_Delay(10);
	CHECK(router.result().finished);
	CHECK(router.result().sent == 0 || router.result().sent == 3);
	for(uint32_t candidate : find_router("127.0.0.1").candidates)
		CHECK(candidate != 0);
}
