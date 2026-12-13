// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <cstdint>

namespace fp {

// Decides how the game's sound is handed to the sound device.
//
// Sound arrives from the network in small blocks, a little early or late each time, and the
// console's clock never runs at exactly the speed of this device's sound hardware. A small
// cushion of queued sound rides out late blocks. The pacer keeps that cushion at its size:
// playing a hair faster when too much has piled up (so sound never trails the picture),
// a hair slower when it is nearly used up, and starting over cleanly when it ran dry.
class AudioPacer
{
	public:
		struct Step
		{
			// Throw away what is queued: it is too old to be worth playing
			bool clear = false;
			// Quiet to put in front of the new block, to build the cushion up
			int silence_ms = 0;
			// Playback speed from now on (1 = as recorded)
			float ratio = 1.0f;
		};

		// Called for every block of sound before it is queued.
		// queued_ms: sound waiting to be played right now. block_ms: length of the new block.
		Step push(int queued_ms, int block_ms);
		void reset();

		// The least amount of queued sound the pacer currently aims to keep
		int cushion_ms() const { return cushion_ms_; }
		float ratio() const { return ratio_; }
		// Times the sound ran dry since the last reset (the first block does not count)
		uint64_t underruns() const { return underruns_; }
		uint64_t clears() const { return clears_; }

		static constexpr int kCushionMinMs = 30;
		static constexpr int kCushionMaxMs = 110;

	private:
		void start_window();

		int cushion_ms_ = kCushionMinMs;
		float ratio_ = 1.0f;
		bool primed_ = false;
		// Lowest queue level seen in the current window, and how much sound the window covers
		int window_low_ms_ = -1;
		int window_ms_ = 0;
		// Sound pushed since the last time it ran dry (it never did, to begin with) / since
		// the cushion last changed
		int64_t since_underrun_ms_ = 3600000;
		int64_t since_cushion_change_ms_ = 0;
		// Sound pushed since the cushion was last made smaller (-1: it never was)
		int64_t since_lowered_ms_ = -1;
		// How long things have to stay calm before the cushion is made smaller
		int64_t calm_needed_ms_ = 60000;
		uint64_t underruns_ = 0;
		uint64_t clears_ = 0;
};

// Notices when the picture is running one screen refresh late and gets it back.
//
// With vertical sync the display takes one picture per refresh. When two pictures arrive
// within the same refresh (a late packet is enough), the second has to wait its turn, and
// from then on every picture after it waits as well: the stream stays a whole refresh
// behind, and the app spends its time waiting for the display instead of reading the
// controller. Leaving a single picture out ends that. The pacer asks for this only when
// the waiting has gone on for a while, and less and less often when it doesn't help.
class FramePacer
{
	public:
		void set_refresh_rate(double hz);
		// Called after a new picture went to the display.
		// wait_ms: how long the display made the app wait for it. now_ms: any steady clock.
		void shown(double wait_ms, uint64_t now_ms);
		// True once when the next picture should be left out
		bool take_skip();
		void reset();

		uint64_t skips() const { return skips_; }
		// Whether pictures have currently been waiting for the display for a while
		bool waiting() const { return level_ >= kTriggerLevel / 2; }

		static constexpr int kTriggerLevel = 40;
		static constexpr uint64_t kBaseIntervalMs = 10000;
		static constexpr uint64_t kMaxIntervalMs = 80000;

	private:
		double period_ms_ = 1000.0 / 60.0;
		int level_ = 0;
		bool skip_pending_ = false;
		bool skipped_once_ = false;
		uint64_t streak_start_ms_ = 0;
		uint64_t last_skip_ms_ = 0;
		uint64_t interval_ms_ = kBaseIntervalMs;
		uint64_t skips_ = 0;
};

} // namespace fp
