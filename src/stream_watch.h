// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <chiaki/packetstats.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace fp {

// Tells a stream that merely stands still for a moment from one whose connection is gone.
//
// The streaming core only ends a running stream when the console says so. When the network
// dies, nobody says anything any more, and it would wait for ever.
class SilenceWatch
{
	public:
		enum class State { Fine, StandsStill, Lost };

		struct Look
		{
			uint64_t now_ms = 0;
			// When the last picture or sound arrived, 0 if none did yet
			uint64_t last_arrival_ms = 0;
			// Messages the console should have confirmed and hasn't. One goes out every second,
			// so with a console that is there this is nearly always 0 or 1.
			size_t unanswered = 0;
			// Neither picture nor sound comes in any case (this device is only a controller)
			bool nothing_expected = false;
		};

		// patience_ms: how long nothing may arrive before the connection counts as lost
		void start(uint64_t now_ms, uint64_t patience_ms)
		{
			since_ms_ = last_look_ms_ = now_ms;
			patience_ms_ = patience_ms;
			unanswered_since_ms_ = 0;
		}

		State look(const Look &l)
		{
			// Nobody looked for a while: this device was asleep. The network gets its time to
			// come back from here on.
			if(l.now_ms - last_look_ms_ > kAsleepMs)
			{
				since_ms_ = l.now_ms;
				unanswered_since_ms_ = 0;
			}
			last_look_ms_ = l.now_ms;
			const bool unanswered = l.unanswered >= kUnanswered;
			if(!unanswered)
				unanswered_since_ms_ = 0;
			else if(!unanswered_since_ms_)
				unanswered_since_ms_ = l.now_ms;
			if(l.nothing_expected)
				return unanswered && l.now_ms - unanswered_since_ms_ >= patience_ms_ ? State::Lost : State::Fine;
			const uint64_t from = std::max(since_ms_, l.last_arrival_ms);
			const uint64_t silence = l.now_ms > from ? l.now_ms - from : 0;
			// Both signs together: a console that is quiet but confirms what it gets is there
			if(silence >= patience_ms_ && unanswered)
				return State::Lost;
			return silence >= kStandsStillMs ? State::StandsStill : State::Fine;
		}

		static constexpr uint64_t kStandsStillMs = 1500;
		static constexpr uint64_t kAsleepMs = 2000;
		static constexpr size_t kUnanswered = 4;
		static constexpr uint64_t kPatienceHomeMs = 8000;
		static constexpr uint64_t kPatienceInternetMs = 15000;

	private:
		uint64_t since_ms_ = 0, last_look_ms_ = 0, unanswered_since_ms_ = 0;
		uint64_t patience_ms_ = kPatienceHomeMs;
};

// Heartbeats the core couldn't even send. They never count as unanswered, and it only
// mentions them in its log: this device has no network, or the socket was closed after an
// error on it.
class FailedHeartbeats
{
	public:
		// On whatever thread the core writes its log
		void failed(uint64_t now_ms)
		{
			const uint64_t last = last_ms_.exchange(now_ms);
			count_ = last && now_ms < last + kInARowMs ? count_ + 1 : 1;
		}
		size_t count(uint64_t now_ms) const
		{
			const uint64_t last = last_ms_;
			return last && now_ms < last + kInARowMs ? count_.load() : 0;
		}

		static constexpr uint64_t kInARowMs = 2500; // one is due every second

	private:
		std::atomic<uint64_t> last_ms_{0};
		std::atomic<size_t> count_{0};
};

// Listens to the core while it asks one STUN server after another how this network looks from
// outside. Behind a network that lets nothing of the kind through, that takes up to two minutes.
// Some networks only block the usual port, and the servers with another one come last.
class StunWatch
{
	public:
		enum class Sign
		{
			None,
			Quiet,   // several said nothing: it looks as if the network were in the way
			Blocked, // all of them were asked, and it is
		};

		// With every line of its log. Each sign comes once.
		Sign heard(const char *text, uint64_t now_ms)
		{
			if(over_)
				return Sign::None;
			if(strstr(text, "Failed to get external address from any STUN server"))
			{
				over_ = true;
				// Without any network nobody was even asked
				return silent_ ? Sign::Blocked : Sign::None;
			}
			// A server whose name isn't known says nothing about the network
			if(!strstr(text, "Failed to receive STUN response"))
				return Sign::None;
			if(silent_++ == 0)
				first_ms_ = now_ms;
			if(quiet_ || silent_ < kSilent || now_ms - first_ms_ < kSilentMs)
				return Sign::None;
			quiet_ = true;
			return Sign::Quiet;
		}

		static constexpr int kSilent = 4;
		static constexpr uint64_t kSilentMs = 14000; // each gets five seconds

	private:
		std::atomic<bool> over_{false};
		// Of the thread that asks
		int silent_ = 0;
		uint64_t first_ms_ = 0;
		bool quiet_ = false;
};

// Keeps the streaming core's count of sound packets right.
//
// It works out the loss from the packets' numbers, which have 16 bits and start over every
// eleven minutes. At that point, and whenever a packet came late or twice, it took a perfect
// connection for one that loses half of everything, and told the console so.
class SoundCount
{
	public:
		// To be called on the thread that counts, between one packet and the next
		void correct(ChiakiPacketStats &stats)
		{
			chiaki_mutex_lock(&stats.mutex);
			// Around the turn everything counts as old, and counting starts cleanly at number 1
			turning_ = stats.seq_max > 65280 || (turning_ && stats.seq_max == 0);
			if(turning_)
			{
				stats.seq_min = stats.seq_max = 0;
				stats.seq_received = 0;
			}
			else
				stats.seq_received = std::min<uint64_t>(stats.seq_received, (uint16_t)(stats.seq_max - stats.seq_min));
			chiaki_mutex_unlock(&stats.mutex);
		}

	private:
		bool turning_ = false;
};

} // namespace fp
