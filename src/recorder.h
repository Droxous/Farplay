// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fp {

// Length in milliseconds of the sound in one Opus packet (0 if it isn't one)
double opus_packet_ms(const uint8_t *data, size_t size);

// Keeps the stream as the console sends it, so it can be written to a video file without
// encoding anything again: a recording that runs until it is stopped, and the last seconds
// in memory for saving after something worth keeping has happened.
//
// A file has to start with a picture that stands by itself. A console only sends such a
// picture when the stream starts and when it is asked for one, so the owner of this object
// asks whenever wants_keyframe() says so: to have somewhere to start, and every few seconds
// after that, because these pictures are also the only places a player can jump to.
class StreamRecorder
{
	public:
		struct Config
		{
			bool hevc = false;
			int width = 0;
			int height = 0;
			int fps = 60;
			bool audio = true;
		};
		// A file that was completed, or that failed
		struct Finished
		{
			std::string path;
			bool ok = false;
			// Not everything could be written (a full disk), but what there is can be played
			bool partial = false;
			bool replay = false;
			double seconds = 0;
		};

		StreamRecorder();
		~StreamRecorder();
		StreamRecorder(const StreamRecorder &) = delete;
		StreamRecorder &operator=(const StreamRecorder &) = delete;

		void configure(const Config &config);
		// How much to keep in memory for saving afterwards; 0 keeps nothing
		void set_replay_seconds(int seconds);
		int replay_seconds() const { return replay_seconds_; }

		// --- From the streaming threads ---
		void on_video(const uint8_t *data, size_t size, int frames_lost);
		void on_audio(const uint8_t *data, size_t size);

		// --- From the main thread ---
		bool start_recording(const std::string &path, std::string &error);
		// The file is completed in the background; poll_finished() reports it
		void stop_recording();
		bool recording() const { return recording_; }
		// Time recorded so far, in milliseconds (0 while waiting for the first full picture)
		uint64_t recording_ms() const { return recorded_ms_; }
		// Writes what is kept in memory to a file, in the background
		bool save_replay(const std::string &path, std::string &error);
		// How much could be saved right now
		double replay_available_seconds();
		bool poll_finished(Finished &out);
		// Stops a running recording and waits until every file is complete
		void finish_all();
		// True when the console should be asked for a full picture now. now_ms: a steady clock.
		bool wants_keyframe(uint64_t now_ms);

		// For tests: the time of arrival in milliseconds, instead of the real clock
		void set_clock(std::function<int64_t()> clock) { clock_ = std::move(clock); }

	private:
		struct Packet
		{
			bool video = false;
			bool key = false;
			int64_t time_ms = 0;
			std::vector<uint8_t> data;
		};
		using PacketPtr = std::shared_ptr<const Packet>;

		int64_t clock_ms() const;
		void trim_replay_locked();
		void record_thread_main();
		void finish(const std::string &path, bool ok, bool partial, bool replay, double seconds);
		std::vector<uint8_t> parameter_sets_locked() const;

		Config config_;
		std::atomic<int> replay_seconds_{0};
		uint64_t start_ns_ = 0;
		std::function<int64_t()> clock_;

		std::mutex mutex_;
		// Parameter sets seen so far, by unit type
		std::map<int, std::vector<uint8_t>> sets_;
		std::deque<PacketPtr> replay_;
		size_t replay_bytes_ = 0;
		double video_time_ = -1, audio_time_ = -1;
		// How far apart the pictures really come, in ms. A console doesn't always send as many
		// as it was asked for.
		double video_step_ = 0;
		// The latest arrivals, each with how many pictures it stands for, for when the console
		// suddenly sends far more or fewer
		std::deque<std::pair<int64_t, int>> video_arrivals_;
		int video_off_ = 0; // for how many pictures in a row the times are far off, negative if ahead
		int64_t last_key_ms_ = -1;
		uint64_t last_request_ms_ = 0;

		// Recording
		std::atomic<bool> recording_{false};
		std::atomic<uint64_t> recorded_ms_{0};
		bool record_started_ = false; // the first full picture has arrived
		int64_t record_origin_ms_ = 0;
		std::string record_path_;
		std::deque<PacketPtr> record_queue_;
		bool record_stop_ = false;
		std::condition_variable record_cv_;
		std::thread record_thread_;
		std::unique_ptr<class MkvWriter> record_writer_;

		std::thread replay_thread_;
		std::atomic<bool> replay_busy_{false};

		std::mutex finished_mutex_;
		std::deque<Finished> finished_;
};

} // namespace fp
