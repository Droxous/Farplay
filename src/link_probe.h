// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

// Finds out which part of the way between this device and the console is the weak one.
// While a stream runs, the router and (at home) the console are each asked for a sign of
// life a few times a second. When the stream has trouble, what is of interest is who
// stopped answering at that moment: if the router did as well, the trouble is between this
// device and the router; if only the console did, it is between the router and the console.

#include "discovery.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace fp {

enum class LinkMedium { Unknown, Wifi, Cable };

// The router of the network this device is in
struct RouterInfo
{
	// Where it may be, likeliest first (IPv4, network byte order). More than one if the
	// system doesn't say: then the usual addresses, to be tried out.
	std::vector<uint32_t> candidates;
	LinkMedium medium = LinkMedium::Unknown; // how this device is connected
};
// console_address: of several networks, the one the console is in counts. May be empty.
RouterInfo find_router(const std::string &console_address);

// Asks for a sign of life the way "ping" does. Without special rights, so some systems
// (a few kinds of Linux) don't allow it.
class Pinger
{
	public:
		Pinger();
		~Pinger();
		Pinger(const Pinger &) = delete;
		Pinger &operator=(const Pinger &) = delete;
		bool ok() const;
		// How long the answer took in milliseconds, -1 without one
		double ask(uint32_t address, int timeout_ms);

		// What is sent, and whether something that came in is the answer to it. For tests.
		static std::vector<uint8_t> question(uint16_t number, uint32_t token);
		static bool is_answer(const uint8_t *data, size_t size, uint16_t number, uint32_t token);

	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
};

// Asks the router again and again
class RouterProbe
{
	public:
		// Called from a background thread after every question; ms is -1 without an answer
		using Callback = std::function<void(double ms)>;
		// count: how often to ask (0 = until destroyed)
		RouterProbe(const std::string &console_address, int count, int interval_ms, Callback callback = nullptr);
		~RouterProbe();
		RouterProbe(const RouterProbe &) = delete;
		RouterProbe &operator=(const RouterProbe &) = delete;

		// sent stays 0 as long as no router was found; finished with sent = 0 means there is
		// none that answers
		ProbeResult result();
		LinkMedium medium();

	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
};

// Who answered within about a second
struct LinkSecond
{
	int router_asked = 0;
	int router_bad = 0; // no answer, or a very late one
	int console_asked = 0;
	int console_bad = 0;
	std::vector<float> router_ms; // how long each of the router's answers took, -1 = none came
};

enum class WeakLink
{
	Unknown,      // no trouble so far, or too little to go by
	ThisSide,     // between this device and the router
	ConsoleSide,  // between the router and the console
	BeyondRouter, // over the internet: neither this device's network nor known more exactly
	Neither       // both answered all along
};

// Puts the trouble a stream had and who answered at the time together. Fed once a second.
class LinkWatch
{
	public:
		explicit LinkWatch(bool home = true) : home_(home) {}
		void second(bool trouble, const LinkSecond &answers);
		WeakLink verdict() const;

	private:
		struct Tally
		{
			int windows = 0;
			int hit = 0; // with a missing answer in them
			double share() const { return windows ? (double)hit / windows : 0.0; }
		};
		static bool affected(const Tally &trouble, const Tally &calm);

		static constexpr int kSpan = 5;
		struct Entry
		{
			bool trouble = false;
			LinkSecond answers;
		};
		Entry last_[kSpan]; // the newest last
		int known_ = 0;
		bool home_;
		Tally router_trouble_, router_calm_, console_trouble_, console_calm_;
};

// In a few words, for the sign shown during a stream. Empty if there is nothing to add.
std::string weak_link_label(WeakLink link, LinkMedium medium);
// A sentence or two with what helps, for the report. Empty if there is nothing to say.
std::string weak_link_text(WeakLink link, LinkMedium medium);

// Both probes together, for the time of one stream
class LinkProbe
{
	public:
		using HostCallback = std::function<void(const DiscoveredHost &)>;
		// console_address: empty over the internet, where the console can't be asked.
		// on_host: called from a background thread with every answer of the console
		LinkProbe(const std::string &console_address, HostCallback on_host = nullptr);
		~LinkProbe();

		// What happened since the last call
		LinkSecond take();
		LinkMedium medium() { return router_ ? router_->medium() : LinkMedium::Unknown; }

	private:
		std::mutex mutex_;
		LinkSecond counted_;
		std::unique_ptr<HostProbe> console_;
		std::unique_ptr<RouterProbe> router_;
};

} // namespace fp
