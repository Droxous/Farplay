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
		// late_ms: how much later than expected it came. As much sound again comes right behind it.
		Step push(int queued_ms, int block_ms, int late_ms = 0);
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
// behind. Leaving a single picture out ends that. The pacer asks for this only when the
// waiting has gone on for a while, and less and less often when it doesn't help.
//
// Displays differ in how this shows, so the pacer looks for it in two ways:
//  - Held up: the picture was there, but the app was still handing the one before it to
//    the display. That is the state itself wherever handing over lasts until the refresh.
//  - Waiting: the display made the app wait for long when handing over. Where the
//    display takes a picture at once and keeps it for its turn, that is the state as
//    well; where every picture waits for the refresh, it means nothing. Leaving a picture
//    out shows which: when the waiting is back right away, this is asked for ever more
//    rarely.
class FramePacer
{
	public:
		void set_refresh_rate(double hz);
		// Called after a new picture went to the display.
		// held_ms: the time from the picture's arrival until the app took it to show it.
		// work_ms: what decoding and drawing this picture took. Some of the first is always
		// the second; only what goes beyond the least it ever takes counts as held up.
		// wait_ms: how long the display made the app wait for it. now_ms: any steady clock.
		void shown(double held_ms, double work_ms, double wait_ms, uint64_t now_ms);
		// True once when the next picture should be left out
		bool take_skip();
		void reset();

		uint64_t skips() const { return skips_; }
		// Whether pictures have currently been held up or waiting for a while
		bool waiting() const { return held_.level >= kTriggerLevel / 2 || wait_.level >= kTriggerLevel / 2; }

		static constexpr int kTriggerLevel = 40;
		static constexpr uint64_t kBaseIntervalMs = 10000;
		static constexpr uint64_t kMaxIntervalMs = 80000;
		// For the waiting alone, which may mean nothing on this display
		static constexpr uint64_t kMaxWaitIntervalMs = 600000;

	private:
		// One of the two ways of looking
		struct Watch
		{
			int level = 0;
			bool skipped_once = false;
			// The state was back soon after the last picture left out for it
			bool back_soon = false;
			uint64_t last_skip_ms = 0;
			uint64_t interval_ms = kBaseIntervalMs;
			// True when a picture should be left out now
			bool step(bool seen, uint64_t now_ms, uint64_t max_interval_ms);
		};

		double period_ms_ = 1000.0 / 60.0;
		// The least a picture's work took, over this stretch of pictures and the one before
		double work_low_ = -1, work_low_before_ = -1;
		int work_count_ = 0;
		Watch held_, wait_;
		bool skip_pending_ = false;
		uint64_t skips_ = 0;
};

// Knows when the display has room for another picture, for displays that let one picture
// wait for its turn and make the app wait with the next.
//
// That wait happens inside the graphics driver. It keeps the graphics card from the decoder,
// and the picture handed over is an old one by the time the wait is over. So the app waits
// before it takes a picture instead, until the turn of the one it handed over last. When that
// is follows from the times handing over took: where the display made the app wait, it ended
// with a refresh. It aims a little early, so that there always is a short wait to learn from.
class DisplayTurn
{
	public:
		void set_refresh_rate(double hz);
		// After a picture was handed over, with when that began and ended, on any steady clock
		void handed_over(double begin_ms, double end_ms);
		// How long to wait before taking the next picture. 0 = no need to, or not known.
		double wait_ms(double now_ms) const;
		void reset();

		static constexpr double kLeadMs = 1.0;     // how much too early it aims
		static constexpr double kBlockedMs = 0.45; // handing over takes less than this by itself

	private:
		double period_ms_ = 1000.0 / 60.0;
		double refresh_ms_ = 0; // when some refresh was
		double learned_ms_ = 0; // when that was found out
		bool known_ = false;
		double room_ms_ = 0;
		bool waited_ = false;   // there is a time to wait for
		// This display makes the app wait even when nothing else is waiting for its turn
		int always_waits_ = 0;
};

// Decides how many decoded pictures may wait to be shown.
//
// A network that holds everything up for a moment delivers two or three pictures at once
// afterwards. Showing only the newest of them keeps the delay as short as it can be, but the
// picture hops each time. With a picture or two in reserve they are shown one after another,
// and the next hold-up is bridged with them. That costs a refresh of delay for each, so a
// reserve that wasn't needed for a while is given up again.
class PictureReserve
{
	public:
		// least/most: how many pictures may wait, counting the one that is shown next. It
		// starts with the least and goes up while pictures keep being lost to it.
		// calm_ms: how long the reserve must go unused before one is left out of it.
		void set(int least, int most, uint64_t calm_ms);
		int limit() const { return limit_; }
		int most() const { return most_; }

		// A picture was added; waiting counts it. Returns how many of the oldest to let go.
		int arrived(int waiting, uint64_t now_ms);
		// A picture is about to be taken. Returns how many of the oldest to leave out first.
		int taking(int waiting, uint64_t now_ms);

		static constexpr uint64_t kWatchMs = 10000; // over this long...
		static constexpr int kTooMany = 5;          // ...this many overflows ask for more room
		static constexpr uint64_t kGiveBackMs = 30000;

	private:
		int least_ = 1, most_ = 1, limit_ = 1;
		uint64_t calm_ms_ = 1000;
		uint64_t last_low_ms_ = 0; // when the last one waiting was taken
		uint64_t watch_since_ms_ = 0, last_overflow_ms_ = 0, last_full_ms_ = 0;
		int overflows_ = 0;
};

// Spreads the pictures of the reserve over time, one for each that the stream has a second.
//
// Where the display shows one picture per refresh and the refresh is as long as a picture, the
// display does that by itself. A faster one, or a driver that takes several pictures at once,
// would empty the reserve in no time and then stand still.
class PicturePace
{
	public:
		// fps: pictures a second in the stream, 0 = no pacing
		void set(double fps);
		// A picture was taken from the reserve
		void taken(double now_ms);
		// How long to wait before taking the next one
		double wait_ms(double now_ms) const;

		// A little faster than the stream, so that a delay that built up goes away again
		static constexpr double kFaster = 0.997;
		// A picture this much too late, as a share of its time, doesn't move the ones after it
		static constexpr double kTolerance = 0.25;

	private:
		double fps_ = 0, interval_ms_ = 0;
		double due_ms_ = 0; // when the next one has its turn
};

} // namespace fp
