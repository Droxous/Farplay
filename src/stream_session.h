// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "audio.h"
#include "gamepads.h"
#include "input_assist.h"
#include "keyboard.h"
#include "input_thread.h"
#include "noise_reducer.h"
#include "recorder.h"
#include "settings.h"
#include "stream_report.h"
#include "stream_watch.h"
#include "touch_controls.h"
#include "video_decoder.h"
#include "video_renderer.h"

#include <chiaki/opusdecoder.h>
#include <chiaki/opusencoder.h>
#include <chiaki/session.h>

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace fp {

// One Remote Play connection: the protocol session plus everything that
// presents it (video, sound, haptics) and feeds it (controllers, mic).
// All methods are for the main thread; callbacks arrive on the main thread.
class StreamSession
{
	public:
		struct Params
		{
			std::string nickname;
			ChiakiTarget target = CHIAKI_TARGET_PS5_1;
			// Local network / direct address
			std::string address;
			std::array<char, CHIAKI_SESSION_AUTH_SIZE> regist_key{};
			std::array<uint8_t, 0x10> morning{};
			// The address is on this device's own network (not reached over the internet)
			bool local = true;
			// Over the internet through PSN
			bool psn = false;
			std::string duid;           // console device id, hex
			std::string psn_token;      // access token
			std::string account_id_b64;
			bool auto_regist = false;   // console isn't paired yet: pair through PSN first
			bool port_guessing = false; // try many ports when the router rewrites them
			VideoSettings video;
			// This device is only a controller (and keyboard): no picture, no sound.
			// The console keeps sending a small stream, which is thrown away on arrival.
			bool controller_only = false;
		};

		struct Callbacks
		{
			std::function<void()> connected;
			// The session ended. error tells whether that was unexpected.
			std::function<void(ChiakiQuitReason reason, const std::string &message, bool error)> quit;
			std::function<void(bool incorrect)> login_pin_requested;
			std::function<void(const RegisteredHost &host)> auto_registered;
			std::function<void(const std::string &nickname)> nickname_received;
			// The console wants text typed (only when Settings::console_keyboard is on).
			// text: what the field holds already.
			std::function<void(const std::string &text)> keyboard_opened;
			// The console closed its text field by itself
			std::function<void()> keyboard_closed;
			// A recording or a saved replay was completed, or failed
			std::function<void(const StreamRecorder::Finished &file)> capture_finished;
		};

		struct Stats
		{
			double bitrate_mbps = 0;
			double packet_loss = 0; // 0..1
			double fps = 0;
			int frames_lost = 0;
			// Pictures the console sent that never got here whole. More than the ones above when
			// it took a while until a fresh one came.
			int pictures_missed = 0;
			// Pictures left out on purpose to get rid of a delay
			int frames_skipped = 0;
			VideoDecoder::Stats decoder;
			std::string decoder_name;
			int width = 0, height = 0;
			int audio_queue_ms = 0;
			// From a picture's arrival to handing it to the display, smoothed. 0 = not known yet.
			double app_ms = 0;
			double rtt_ms = 0; // measured while connecting, 0 if that didn't work
			int controller_battery = -1; // percent, -1 unknown or on a cable
		};

		StreamSession(const Settings &settings, Gamepads &gamepads, VideoRenderer &renderer);
		~StreamSession();
		// Lets go of everything that belongs to the main thread (controllers, picture, sound)
		// and answers no more. What is left, the network side, may then be taken down by
		// destroying the object on any thread: over the internet that can take many seconds.
		void detach();
		StreamSession(const StreamSession &) = delete;
		StreamSession &operator=(const StreamSession &) = delete;

		bool start(const Params &params, Callbacks callbacks, std::string &error);
		// Asks the session to end; the quit callback follows
		void stop();
		// Asks the console to go into rest mode
		void sleep_console();
		// Puts the console into rest mode and ends the session. Over the internet it goes on for
		// a moment, so that the request can be repeated if it got lost on the way.
		void sleep_and_stop();
		bool going_to_rest() const { return rest_until_ms_ != 0; }
		void go_home();
		void set_login_pin(const std::string &pin);
		// Text entry on the console: what the field should hold now, then accept or cancel
		void keyboard_set_text(const std::string &text);
		void keyboard_finish(bool accept);
		// Returns false if no microphone could be opened
		bool toggle_mic();
		bool mic_muted() const { return mic_muted_; }
		bool mic_allowed() const { return audio_ready_; }

		bool connected() const { return connected_; }
		bool quit_received() const { return quit_received_; }
		bool is_psn() const { return params_.psn; }
		bool is_ps5() const { return chiaki_target_is_ps5(params_.target); }
		bool controller_only() const { return params_.controller_only; }
		const Params &params() const { return params_; }
		// What is going on while not connected yet, for the connecting screen
		const std::string &status() const { return status_; }
		// How far connecting has got. At home it all happens in one go.
		enum class Stage { Account, Console, Path, Stream };
		Stage stage() const { return stage_; }
		// It failed because the network here lets nothing through but web pages and the like
		bool network_blocks() const { return network_blocks_; }
		// At home: it at least took the call, whatever it said then
		bool reached_console() const;
		// Nothing has arrived for a moment, although the stream should be running
		bool stands_still() const { return silence_ == SilenceWatch::State::StandsStill; }
		// The longest time without picture or sound since this was last asked, including one
		// that isn't over
		Uint64 take_silence_ms();
		// The console is showing something that may not be streamed (e.g. a protected video)
		bool cant_display() const { return cant_display_; }

		// Feeds keyboard, mouse, touch and device sensors. Returns true if input changed.
		bool handle_event(const SDL_Event &event);
		// While set, the console sees an untouched controller (the app's menu has the input)
		void set_input_blocked(bool blocked);
		// Per loop iteration: uploads a new picture if there is one, sends input.
		// Returns true if a new picture was uploaded.
		// take_picture: whether there is room on the display for another picture. Without it
		// the newest one stays with the decoder.
		bool update(bool take_picture = true);
		// Leaves the next picture out, once. See FramePacer.
		// How uneven arrival is evened out; on = false: only ever the newest picture
		// Whether pictures stay on the graphics chip right now
		bool direct_video() const { return direct_video_; }
		void set_smoothness(Smoothness smoothness, bool on);
		void skip_next_picture() { skip_next_picture_ = true; }
		// Whether the last update() found a picture, shown or left out
		bool picture_arrived() const { return picture_arrived_; }
		// Call when the picture update() returned true for has been handed to the display.
		// display_wait_ms: how long the display took to accept it.
		void picture_presented(double display_wait_ms);
		// Of the picture shown last: the time from its arrival until the app took it, and
		// what decoding and drawing it took, in milliseconds
		double picture_held_ms() const { return picture_held_ms_; }
		double picture_work_ms() const { return picture_work_ms_; }
		// What the pictures are shown with, for the stream report
		void set_display(const std::string &renderer, double refresh_hz, bool vsync);
		// How the stream went, see StreamReport. Empty when reports are turned off.
		const StreamReport &report() const { return report_; }
		void set_weak_link(const std::string &text) { report_.set_weak_link(text); }
		void router_answered(const std::vector<float> &ms, bool wifi);
		// Closes the report: nothing is added to it from here on
		void finish_report();
		// Re-reads volume, key map and similar from the settings
		void apply_settings();
		// Where the picture is on screen, in the coordinates mouse events use
		void set_video_rect(const SDL_FRect &rect) { video_rect_ = rect; }

		TouchControls &touch() { return touch_; }
		Stats stats();
		// The picture currently shown, in memory, for saving it (see save_frame_png).
		// The caller frees it.
		AVFrame *screenshot_frame(std::string &error);
		// Recording to a video file, and saving the last seconds kept in memory
		bool start_recording(const std::string &path, std::string &error);
		void stop_recording() { recorder_.stop_recording(); }
		bool recording() const { return recorder_.recording(); }
		uint64_t recording_ms() const { return recorder_.recording_ms(); }
		bool replay_enabled() const { return recorder_.replay_seconds() > 0; }
		bool save_replay(const std::string &path, std::string &error);
		// Completes files that are still being written and reports them
		void finish_captures();

	private:
		friend struct StreamSessionTestAccess;
		static void event_cb(ChiakiEvent *event, void *user);
		static void audio_settings_cb(uint32_t channels, uint32_t rate, void *user);
		static void audio_frame_cb(int16_t *buf, size_t samples_count, void *user);
		// How many pictures the console numbered since the last one that got here
		int pictures_missing();
		static bool video_sample_cb(uint8_t *buf, size_t buf_size, int32_t frames_lost, bool frame_recovered, void *user);
		static void opus_header_cb(ChiakiAudioHeader *header, void *user);
		static void opus_frame_cb(uint8_t *buf, size_t buf_size, void *user);
		static void haptics_frame_cb(uint8_t *buf, size_t buf_size, void *user);
		static void cant_display_cb(void *user, bool cant_display);

		void handle_event_main(const ChiakiEvent &event, const std::string &text);
		void psn_connect_thread(std::string duid, bool ps5);
		// Puts together what the keyboard, the mouse, the screen and the device's sensors say
		void collect_local_input();
		// Adds the controllers to that and sends it, if it is anything new. From the main
		// thread and the input thread.
		void send_input(bool force);
		void input_tick();
		void run_input_thread();
		void post(std::function<void()> fn);
		void update_dualsense_intensity();
		void stop_rumble();
		void report_reading(Uint64 now);
		// Picture or sound got here (streaming thread)
		void note_arrival();
		// Ends the session when the console is out of reach
		void watch_silence(Uint64 now);
		// The way to the console and back in ms, 0 if it couldn't be measured
		double ping_ms() const;
		// Goes on with the microphone there is now, or says that it is off
		void follow_mic();

		const Settings &settings_;
		Gamepads &gamepads_;
		VideoRenderer &renderer_;
		Params params_;
		Callbacks callbacks_;

		// The core's log goes where all of it goes, by way of here
		ChiakiLog core_log_{};
		static void core_log_cb(ChiakiLogLevel level, const char *text, void *user);
		ChiakiLog path_log_{}; // while it looks for a way through PlayStation Network
		static void path_log_cb(ChiakiLogLevel level, const char *text, void *user);
		StunWatch stun_watch_;
		void network_blocked();
		bool network_blocks_ = false;
		ChiakiSession session_{};
		bool session_initialized_ = false;
		bool session_started_ = false;
		ChiakiOpusDecoder opus_decoder_{};
		ChiakiOpusEncoder opus_encoder_{};
		bool opus_initialized_ = false;
		std::thread psn_thread_;
		std::thread stop_thread_;
		std::atomic<bool> psn_cancelled_{false};

		VideoDecoder decoder_;
		AudioOutput audio_;
		HapticsOutput haptics_;
		NoiseReducer noise_reducer_; // the microphone's thread only, once that is open
		std::atomic<bool> reduce_noise_{true};
		MicInput mic_;
		KeyboardInput keyboard_;
		InputAssist assist_;
		StreamRecorder recorder_;
		// Where sound goes after the recorder has had a look at it
		ChiakiAudioSink opus_sink_{};
		bool sound_made_up_ = false; // the block being decoded was lost (streaming thread)
		DeviceMotion device_motion_;
		TouchControls touch_;

		// Lets queued main thread work notice that the session is gone
		std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

		bool connected_ = false;
		bool quit_received_ = false;
		bool stop_requested_ = false;
		bool cant_display_ = false;
		std::string status_;
		Stage stage_ = Stage::Account;
		// The console is to go into rest mode; the session ends at this time
		Uint64 rest_until_ms_ = 0;

		SilenceWatch silence_watch_;
		FailedHeartbeats failed_heartbeats_;
		SilenceWatch::State silence_ = SilenceWatch::State::Fine;
		std::atomic<Uint64> last_arrival_ms_{0};
		std::atomic<Uint64> longest_gap_ms_{0};
		// The app gave the session up because nothing came any more
		bool lost_ = false;
		SoundCount sound_count_; // streaming thread

		bool audio_ready_ = false;
		bool mic_connected_ = false;
		bool mic_muted_ = true;
		Uint64 mic_muted_since_ms_ = 0;
		// Cleared before the session's connection goes away, so the audio thread stops feeding it
		std::atomic<bool> mic_live_{false};
		bool open_mic();

		SDL_FRect video_rect_{};
		std::atomic<int> haptics_mode_{0};
		std::atomic<int> rumble_strength_{100};

		// The keyboard, the mouse, the screen or the sensors have something new
		bool input_dirty_ = true;
		// The rest up to last_send_ms_, and assist_, belong to whoever holds the InputLock
		InputThread input_thread_;
		ChiakiControllerState local_input_{};
		bool local_motion_ = false;
		uint32_t pad_changes_seen_ = 0;
		bool input_blocked_ = false;
		// What was held on a controller when the menu closed. The press was meant for the
		// menu, so the game only sees it once it has been let go and pressed again.
		uint32_t held_over_buttons_ = 0;
		bool held_over_l2_ = false, held_over_r2_ = false;
		bool detached_ = false;
		ChiakiControllerState last_sent_{};
		std::atomic<Uint64> last_send_ms_{0};

		// Console side DualSense settings
		std::atomic<int> rumble_intensity_{0x00}; // negative = turned off on the console
		int trigger_intensity_ = 0x00;
		Uint64 last_haptics_probe_ms_ = 0;
		static constexpr int kHapticsProbes = 4;
		int haptics_probes_ = kHapticsProbes;

		// Haptics -> rumble for controllers without audio haptics (streaming thread)
		float rumble_accum_left_ = 0, rumble_accum_right_ = 0;
		int rumble_accum_count_ = 0;
		std::atomic<bool> rumble_active_{false};
		// The console set the motors going and hasn't stopped them (main thread)
		bool console_rumble_ = false;

		// The picture on screen, kept for screenshots
		AVFrame *shown_frame_ = nullptr;

		// Frame rate measurement
		Uint64 fps_window_start_ = 0;
		int fps_window_frames_ = 0;
		bool skip_next_picture_ = false;
		int frames_skipped_ = 0;

		// What the stream was started with
		ChiakiConnectVideoProfile profile_{};
		StreamReport report_;
		StreamReport::Device report_device_;
		// The picture last uploaded, until it has been handed to the display
		StreamReport::Picture picture_;
		bool picture_pending_ = false;
		bool picture_arrived_ = false;
		// Pictures stay on the graphics card (Settings::direct_video), until that fails once
		bool direct_video_ = false;
		// It was asked for when the stream began, and what stood in its way if anything did
		bool direct_asked_ = false;
		std::string direct_why_;
		// For the report: "in use", or why not. Empty when it wasn't asked for.
		std::string direct_text();
		std::string direct_stopped_;
		// Whether what direct video shows is right, see check_direct_picture()
		static constexpr int kDirectChecks = 30;
		int direct_checks_left_ = 0;
		int direct_shown_ = 0;
		int direct_late_ = 0; // pictures in a row
		void check_direct_picture(const AVFrame *frame);
		void stop_direct_video(const char *why);
		// Sharpening that needs the picture in memory, where a direct picture never is
		bool sharpens_in_memory() { return settings_.sharpen != 0 && !renderer_.sharpens_on_card(); }
		double app_ms_ = 0;
		double picture_held_ms_ = 0, picture_work_ms_ = 0;
		Uint64 last_reading_ms_ = 0;
		// Keyframes asked for because a picture couldn't be decoded (streaming thread)
		std::atomic<int> keyframe_requests_{0};
		int keyframe_requests_noted_ = 0;
		int last_picture_number_ = -1; // only used on the thread the stream arrives on
		std::atomic<int> pictures_missed_{0};
		uint64_t fell_behind_noted_ = 0;
		double fps_ = 0;
};

} // namespace fp
