// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace fp {

// Keeps track of how a stream went: when each picture arrived, how long decoding it took,
// how long it waited for the app and for the display, what the network lost and how the
// sound queue did. At the end this becomes a text with a summary in plain words and one
// line per second, which says where a problem was (the network, this device, the display)
// instead of leaving it at "it stuttered".
//
// Nothing in it identifies the user, the console or the network.
// arrived() may be called from any thread, everything else from one thread.
class StreamReport
{
	public:
		struct Setup
		{
			std::string app_version;
			std::string system; // "Windows", "iOS"...
			std::string when;   // date and time the stream started, as text
			int width = 0;
			int height = 0;
			int fps = 60;
			int bitrate_kbps = 0;
			std::string codec; // "H.265"
			bool home_network = true;
		};

		// What shows the picture. Can change during a stream (a decoder that gives up).
		struct Device
		{
			std::string decoder;
			// Direct video (Windows): "in use", or why not. Empty when it isn't switched on.
			std::string direct_video;
			std::string renderer;
			double refresh_hz = 0;
			bool vsync = true;
			// "automatic", "quickest"...: how uneven arrival is evened out. Empty = it isn't.
			std::string smoothness;
		};

		// One picture that made it to the display. Times on one steady clock, in nanoseconds.
		struct Picture
		{
			uint64_t arrival_ns = 0; // its data was complete
			uint64_t decoded_ns = 0; // ready to be shown
			uint64_t taken_ns = 0;   // the app picked it up
			uint64_t shown_ns = 0;   // handed to the display
			double decode_ms = 0;
			double display_wait_ms = 0; // of the time until shown_ns: waiting for the display to take it
		};

		// Readings taken about once a second. "total" counts from the start of the stream.
		struct Reading
		{
			double ping_ms = 0;
			double loss = 0; // 0..1
			uint64_t lost_total = 0;     // pictures that never arrived whole
			uint64_t replaced_total = 0; // decoded, but a newer one was ready before they were shown
			uint64_t skipped_total = 0;  // left out on purpose to get rid of a delay
			uint64_t decode_errors_total = 0;
			int audio_queue_ms = 0;
			double audio_speed = 1.0;
			uint64_t audio_dry_total = 0;     // times the sound ran dry
			uint64_t audio_dropped_total = 0; // times queued sound was thrown away as too old
		};

		struct Summary
		{
			double seconds = 0;
			uint64_t arrived = 0, shown = 0, lost = 0, replaced = 0, skipped = 0, decode_errors = 0;
			// Pictures the console sent that never reached the decoder, by its own numbering:
			// lost, or useless until a fresh one came after a loss. -1 = not known.
			int64_t missing = -1;
			// Milliseconds: typical (half are below), 95 % and 99 % are below, the worst
			struct Spread
			{
				double typical = 0, p95 = 0, p99 = 0, worst = 0;
			};
			Spread gap;          // between one picture's arrival and the next
			Spread shown_gap;    // between one picture shown and the next
			Spread decode;       // decoding
			Spread app_wait;     // decoded, waiting for the app to pick it up
			Spread draw;         // putting it into the frame, with whatever else is drawn
			Spread display_wait; // waiting for the display
			Spread in_app;       // from arrival to handed to the display
			Spread router;       // answers of the router here
			uint64_t router_asked = 0;
			// Seconds in which pictures were held up, and in how many of those the router was slow
			// to answer as well. (No answer at all counts as neither: routers skip some.)
			uint64_t held_up_seconds = 0, held_up_with_router = 0;
			// The share of all seconds with a hold-up long enough to show even with a reserve
			double held_up_share = 0;
			double ping_avg = 0, ping_worst = 0;
			double loss_avg = 0, loss_worst = 0; // 0..1
			// Video data as it arrived: over the whole stream, and in its busiest second
			double mbit_avg = 0, mbit_peak = 0;
			// Seconds in which several pictures were lost at once (when the app shows
			// "Unstable connection"), and when the first of them were
			uint64_t dropouts = 0;
			std::string dropout_times;
			// Pictures the console sent each second (arrived or missing), over the seconds
			// in which it was sending at all. 0 when there were too few of those.
			double sent_per_second = 0;
			// Times no picture came for more than a second, how many of those while the sound
			// went on (the console held the picture back), and the longest of either kind
			uint64_t pauses = 0, pauses_with_sound = 0;
			double longest_pause_ms = 0, longest_standstill_ms = 0;
			// Of the others: those in which the sound went on as well, but the pictures were lost
			uint64_t pauses_lost = 0;
			double longest_lost_ms = 0;
			int audio_typical_ms = 0, audio_low_ms = 0, audio_high_ms = 0;
			double audio_speed_low = 1.0, audio_speed_high = 1.0;
			uint64_t audio_dry = 0, audio_dropped = 0;
			// What the numbers mean, one sentence each
			std::vector<std::string> findings;
			// Whether any finding is about something that went wrong
			bool trouble = false;
		};

		void begin(const Setup &setup, uint64_t now_ns);
		void set_device(const Device &device);
		// missing: how many pictures the console numbered between the last one that got here
		// and this one, -1 = not known
		void arrived(uint64_t now_ns, size_t bytes, int missing = -1);
		// Sound data came in, whether or not there is a device to play it
		void sound_arrived(uint64_t now_ns);
		void shown(const Picture &picture);
		void reading(const Reading &reading, uint64_t now_ns);
		// A sentence about which part of the network was the weak one, empty = not known
		void set_weak_link(const std::string &text);
		// How long the router of the network this device is in took to answer, a few times a
		// second; -1 = it didn't. Tells which side of it the hold-ups are on.
		void router_answered(const std::vector<float> &ms, bool wifi, uint64_t now_ns);
		// Something worth knowing when it happened ("asked for a keyframe")
		void note(const std::string &text, uint64_t now_ns);
		void end(uint64_t now_ns);

		bool started() const;
		Summary summary() const;
		// The last moments of a running stream, the newest last, a quarter of a second each: the
		// longest time without a new picture in them, and pictures that never got here.
		struct Moment
		{
			float gap_ms = -1; // -1 = before the stream
			uint32_t missing = 0;
		};
		static constexpr uint64_t kMomentNs = 250000000ull;
		std::vector<Moment> recent(size_t count, uint64_t now_ns) const;
		Setup setup() const;
		// The whole report. max_rows: how many of the per-second lines to include, the
		// latest ones; 0 = all of them.
		std::string text(size_t max_rows = 0) const;

	private:
		// Counts values in steps of a quarter millisecond, for the spread of each measurement
		struct Histogram
		{
			static constexpr int kBins = 1600; // up to 400 ms; anything longer counts as that
			std::vector<uint32_t> bins;
			uint64_t count = 0;
			double sum = 0;
			double worst = 0;
			void add(double ms);
			double percentile(double share) const;
			Summary::Spread spread() const;
		};

		struct Row
		{
			uint32_t arrived = 0, shown = 0, bytes = 0;
			uint32_t lost = 0, missing = 0, replaced = 0, skipped = 0, errors = 0;
			float gap_max = 0, sound_gap_max = 0, decode_sum = 0, decode_max = 0, app_wait_max = 0, draw_max = 0, display_wait_max = 0, in_app_sum = 0, in_app_max = 0;
			float ping = 0, loss = 0;
			float router_max = -1;      // -1 = not asked
			float router_slowest = -1;  // of the answers that did come
			int audio_ms = -1;
			float audio_speed = 1.0f;
			uint32_t audio_dry = 0, audio_dropped = 0;
			bool has_reading = false;
		};

		Row &row_at(uint64_t now_ns);
		void remember_moment(uint64_t now_ns, float gap_ms, int missing);
		Summary summary_locked() const;

		mutable std::mutex mutex_;
		bool started_ = false;
		Setup setup_;
		Device device_;
		std::string weak_link_;
		uint64_t begin_ns_ = 0;
		uint64_t end_ns_ = 0;
		uint64_t last_arrival_ns_ = 0;
		uint64_t last_sound_ns_ = 0;
		std::vector<Row> rows_;
		std::vector<std::pair<size_t, std::string>> notes_;
		std::vector<Moment> moments_; // a ring, by time
		uint64_t newest_moment_ = 0;
		uint64_t last_shown_ns_ = 0;
		Histogram router_;
		uint64_t router_asked_ = 0;
		bool wifi_ = false;
		Histogram gap_, shown_gap_, decode_, app_wait_, draw_, display_wait_, in_app_, audio_queue_;
		uint64_t arrived_ = 0, shown_ = 0, bytes_ = 0, missing_ = 0;
		bool numbered_ = false; // missing_ is known
		Reading last_reading_;
		bool has_reading_ = false;
		double ping_sum_ = 0, ping_worst_ = 0, loss_sum_ = 0, loss_worst_ = 0;
		uint64_t readings_ = 0;
		double audio_speed_low_ = 1.0, audio_speed_high_ = 1.0;
		int audio_low_ms_ = -1, audio_high_ms_ = 0;
};

} // namespace fp
