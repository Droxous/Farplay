// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "connection_watch.h"
#include "link_probe.h"
#include "discovery.h"
#include "updates.h"
#include "gamepads.h"
#include "pacing.h"
#include "psn.h"
#include "registration.h"
#include "settings.h"
#include "stream_history.h"
#include "stream_session.h"
#include "ui.h"
#include "video_renderer.h"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <atomic>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace fp {

// One console as the home screen shows it, merged from everything known about it:
// what answers on the network, what is paired, what was typed in and what PSN lists.
struct ConsoleEntry
{
	std::string name;
	bool ps5 = true;

	bool discovered = false;
	DiscoveredHost host;

	bool registered = false;
	bool has_mac = false;
	std::array<uint8_t, 6> mac{};

	bool manual = false;
	std::string manual_address;

	// Listed by PSN for the signed-in account
	bool psn = false;
	std::string duid;

	// Best address for a direct connection, or empty
	std::string address;

	bool ready() const { return discovered && host.state == CHIAKI_DISCOVERY_HOST_STATE_READY; }
	bool standby() const { return discovered && host.state == CHIAKI_DISCOVERY_HOST_STATE_STANDBY; }
	// Not reachable directly, but PSN can broker a connection over the internet
	bool remote_only() const { return !discovered && psn; }
	std::string key() const;
};

// Builds the home screen list. Pure, so it can be tested.
std::vector<ConsoleEntry> merge_consoles(const std::vector<DiscoveredHost> &discovered,
	const Settings &settings, const std::vector<psn::Device> &psn_devices);

// What to tell the user when a session ends with the given reason
std::string describe_quit_reason(ChiakiQuitReason reason, const std::string &detail, bool psn);
// Whether trying again right away has a chance of working
bool quit_reason_is_retryable(ChiakiQuitReason reason);
// Getting back a stream that broke off, while the network may still be coming back: how
// long to wait before the next try in ms, or -1 when it has been tried for long enough.
// tries: the ones that failed. reached: of these, how many got as far as the console.
int next_try_ms(bool psn, int tries, int reached, uint64_t since_start_ms);
// How long until the account's consoles are asked for again when that failed this many times
uint64_t psn_retry_ms(int failures);

class App
{
	public:
		App();
		~App();
		App(const App &) = delete;
		App &operator=(const App &) = delete;

		bool init(int argc, char **argv);
		void handle_event(const SDL_Event &event);
		// Returns false when the app should exit
		bool iterate();
		void shutdown();
		static bool SDLCALL pad_event_watch(void *userdata, SDL_Event *event);
		// init() already did everything that was asked for on the command line (--wake)
		bool finished() const { return finished_; }

		// --- used by the screens ---
		enum class Screen { Home, Settings, Connecting, Stream, TouchEditor, History };
		enum class Dialog { None, PsnLogin, Pair, ManualHost, ConsoleMenu, LoginPin, ConsoleKeyboard, ConnectionTest, Message, Confirm, Log, About, Licences, StreamReport, PastReport, CrashReport };

		Settings settings;
		void save_settings();

	private:
		friend struct AppTestAccess;

		// app.cpp
		void apply_ui_scale();
		void apply_settings();
		void apply_gamepad_options();
		void refresh_consoles();
		void update_discovery_hosts();
		void start_discovery();
		void scan_network();
		void mark_settings_dirty();
		bool streaming_input() const;
		void go_home();
		enum class ConnectHelp { None, TryHarder, PairAgain, SignIn };
		void fail_connect(const std::string &text, ConnectHelp help = ConnectHelp::None);
		void take_screenshot();
		void save_stream_screenshot();
		void toggle_microphone(bool announce);
		// Ends the picture's and the interface's use of a graphics device that is gone
		void graphics_reset();
		// Takes down the session. Over the internet this goes on in the background.
		void dispose_session();
		bool session_ending() const { return session_end_ && !session_end_->done; }
		// The window's close button. Returns false if the user is asked something first.
		bool close_requested();
		// The settings as they were last read from or written to the file
		void note_settings_saved() { settings_on_disk_ = settings.to_json(); }
		void watch_stream_health(Uint64 now);
		// One second of a stream has passed, with trouble on the network or without
		void note_stream_second(bool trouble, Uint64 now);
		// The resolution one step below the one in use, 0 if there is none
		int lower_resolution() const;
		// Starts the stream again with it. Lasts until the user is back at the consoles.
		void lower_stream_resolution();
		// Sends the wake-up signal to the console named on the command line
		bool run_wake();
		// Automatic quality: what the next stream uses, decided from how this one went
		void settle_auto_quality();
		VideoSettings stream_video(bool local) const;
		// Ends the running stream and starts it again, with the settings as they are now
		void reconnect_stream();
		void set_stream_resolution(int resolution);
		// Profiles
		void use_profile(const std::string &name, bool announce);
		void on_running_title(const std::string &title_id, const std::string &title_name);
		void apply_title_profile();
		// Recording
		void toggle_recording();
		void save_replay();
		void on_capture_finished(const StreamRecorder::Finished &file);
		void begin_connection_test(const ConsoleEntry &console);
		void make_shortcuts(const ConsoleEntry &console);
		void setup_demo();
		ConsoleEntry *find_console(const std::string &key);
		ConsoleEntry as_known_now(const ConsoleEntry &before);
		void toggle_stream_menu();
		void request_redraw(int frames = 3) { if(redraw_frames_ < frames) redraw_frames_ = frames; }
		void render();
		// After a new picture of the stream went to the display: keeps it from running late
		void pace_picture(Uint64 now);
		void set_fullscreen(bool fullscreen);
		// The stream in a small window that stays on top of the others, with the controller
		// still playing while another app is in front. Desktop only.
		void set_mini(bool mini);
		// Looks for a newer version now and then, or because the user asked
		void maybe_check_for_update(Uint64 now);
		void start_update_check(bool asked);
		void on_update_check(const UpdateCheck &result, bool asked);
		// The newer version there is, empty if none is known
		std::string newer_version() const;
		void open_releases_page();
		float window_scale() const; // window units for one unit at 100 %
		void toast(const std::string &text);
		void show_message(const std::string &title, const std::string &text);
		void show_confirm(const std::string &title, const std::string &text, const std::string &ok_label, std::function<void()> on_ok, bool danger = false);
		void close_dialog();
		// Keeps and saves the report of the stream that is ending
		void keep_stream_report();
		// Shows the report of the last stream, also one from before the app was started
		void open_stream_report();
		// The list of past streams, and the report of one of them
		StreamHistory &history();
		void open_history();
		void remember_stream(const StreamReport &report, const StreamReport::Summary &summary);
		void open_past_report(const StreamRecord &record);
		void draw_history();
		void close_history();
		// How evenly the last minute arrived. Returns that in words.
		std::string draw_arrivals(ImDrawList *dl, ImVec2 pos, float width, float height);
		// fresh: the app has just been started again after a crash
		void open_crash_report(bool fresh);
		// Tells the session what its pictures are shown with
		void report_display();
		void open_dialog(Dialog dialog);

		// Connection flow
		// patient: keep trying for a while instead of giving up at the first failure
		// went_psn: it had to go over the internet last time. At home only if the console answers there now.
		void connect_to(const ConsoleEntry &console, bool force_psn = false, bool controller_only = false, bool patient = false, bool went_psn = false);
		// The console can't be reached from here: says why, and what helps
		void explain_unreachable(const ConsoleEntry &console, bool controller_only);
		void begin_local_session();
		void look_up_console();
		// Over the internet: a fresh sign-in first if the last one has run out
		void begin_psn_connection();
		void begin_psn_session();
		// After a failure, when the attempt is a patient one. False if that was the last try.
		bool try_again_later(bool reached_console);
		// Leaves what went wrong on the connecting screen, with a way to try again
		void show_connect_failure(const std::string &title, const std::string &text, ConnectHelp help);
		void dismiss_connect_failure();
		// harder: with many more ports, for this visit to the console
		void retry_after_failure(bool harder = false);
		// The steps of the attempt that is going on (or failed), and which of them it is at
		enum class ConnectStep { Look, Wake, Account, Console, Path, Stream, Count };
		std::vector<ConnectStep> connect_steps() const;
		ConnectStep connect_step() const;
		void note_connect_step();
		void start_session(const StreamSession::Params &params);
		void end_session();
		void on_session_quit(ChiakiQuitReason reason, const std::string &message, bool error);
		void cancel_connect();
		void update_connect_flow();
		void wake_console(const ConsoleEntry &console);
		void request_disconnect();

		// PSN
		void psn_begin_sign_in();
		void psn_finish_sign_in(const std::string &redirect_url);
		void psn_sign_out();
		// Another account from here on, or none: answers for the one before are ignored
		std::vector<std::function<void(bool ok)>> psn_account_changed();
		// Runs then() with a usable access token, refreshing it first when needed
		void psn_with_token(std::function<void(bool ok)> then);
		void psn_refresh_devices();
		void psn_check_failed(const std::string &error);
		// Takes over what another running Farplay put into the settings file
		void take_over_outside_changes();

		// Pairing
		void begin_pairing(const ConsoleEntry &console);
		void start_pairing();

		// ui_theme.cpp
		void setup_fonts();
		void setup_style(float scale);

		// ui_home.cpp
		// How much room there is: a phone lying on its side is low, a slim window is narrow
		enum class PageShape { Wide, Low, Narrow };
		PageShape page_shape() const;
		void draw_home();
		void draw_first_start();
		void draw_home_bar(float x, float right, bool plain);
		size_t main_console();
		void draw_main_card(const ConsoleEntry &console, ImVec2 a, ImVec2 b, bool column);
		void draw_console_row(const ConsoleEntry &console, ImVec2 a, ImVec2 size);
		void draw_next_card(ImVec2 a, ImVec2 size, bool home);
		void draw_past_card(ImVec2 a, ImVec2 size);
		void play_console(const ConsoleEntry &console);
		void open_console_details(const ConsoleEntry &console);
		// tab: the page of the settings, -1 for the last one
		void open_settings(int tab = -1);
		// The button of a controller that means "back", on screens and not in dialogs
		bool back_pressed() const;
		bool draw_pad_hints(float x, std::initializer_list<std::pair<ui::PadButton, const char *>> hints);

		// ui_dialogs.cpp
		void draw_dialogs();
		void draw_psn_login_dialog();
		void draw_pair_dialog();
		void draw_manual_host_dialog();
		void draw_console_menu_dialog();
		void draw_login_pin_dialog();
		void draw_console_keyboard_dialog();
		void draw_connection_test_dialog();
		void draw_message_dialog();
		void draw_confirm_dialog();
		void draw_log_dialog();
		void draw_stream_report_dialog(const std::vector<std::string> &report_lines, const std::string &report_text, const std::string &report_path);
		void draw_crash_report_dialog();
		void draw_about_dialog();
		void draw_licences_dialog();
		void draw_toasts();
		void end_dialog(Dialog shown);
		bool dialog_cancel_pressed() const;

		// ui_settings.cpp
		void draw_settings();
		void draw_video_settings(bool &changed);
		void draw_sound_settings(bool &changed);
		void draw_controller_settings(bool &changed);
		void draw_touch_settings(bool &changed);
		void draw_connection_settings(bool &changed);
		void draw_help_settings(bool &changed);
		void leave_settings();
		void draw_profile_settings();

		// ui_touch_editor.cpp
		void open_touch_editor();
		void close_touch_editor();
		void touch_editor_changed();
		void draw_touch_editor();

		// ui_stream.cpp
		void draw_connecting();
		void draw_connect_steps(ImVec2 at, float width, float each);
		void draw_stream();
		void draw_stream_menu();
		void draw_controller_only();
		void draw_stats_overlay();
		StreamSession::Stats stream_stats() const;
		Uint64 stream_seconds() const;
		float draw_stream_numbers(ImDrawList *dl, ImVec2 pos, const StreamSession::Stats &s, int count) const;
		bool stream_handle_hotkey(const SDL_Event &event);
		void draw_root_begin(const char *id, bool background = true);
		void draw_root_end();
		// Returns true when the back button was pressed
		bool draw_top_bar(const char *title_text, float x, float width);
		float top_bar_height() const;

		// --- state ---
		SDL_Window *window_ = nullptr;
		SDL_Renderer *renderer_ = nullptr;
		bool headless_ = false;
		bool finished_ = false;
		std::string wake_target_;
		bool quit_ = false;
		// The window was closed during a stream; the app ends together with it
		bool quit_after_stream_ = false;
		// Something lies over the app (iOS: control centre, a call), which has no input then
		bool covered_ = false;
		// The stream that ended because the app went to the background
		bool resume_offer_ = false;
		ConsoleEntry resume_console_;
		bool resume_psn_ = false, resume_psn_forced_ = false, resume_controller_only_ = false;
		// The last input came from a controller: show where it is on the screen
		bool pad_navigation_ = false;
		bool key_navigation_ = false;
		bool background_ = false;
		bool was_away_ = false; // was in the background since the window last got the focus
		bool controller_sound_told_ = false;
		bool initialized_ = false;
		std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
		// Part of the window not covered by notches and system bars, in ImGui units
		ImVec2 safe_min_{0, 0}, safe_max_{0, 0};
		float scale_override_ = 0.0f;
		bool settings_dirty_ = false;
		std::string settings_on_disk_;
		// The file is there but couldn't be read: it must not be replaced
		bool settings_locked_ = false;
		Uint64 settings_dirty_ms_ = 0;
		Uint64 last_mouse_activity_ms_ = 0;
		bool menu_chord_down_ = false;
		// Per controller: which of its sticks and triggers are moved far enough to matter here
		std::map<SDL_JoystickID, uint32_t> pad_axes_moved_;
		// Whether this movement can change anything on the screen
		bool axis_matters(const SDL_GamepadAxisEvent &axis);
		Uint64 discovery_started_ms_ = 0;
		bool auto_scanned_ = false;
		std::vector<DiscoveredHost> demo_hosts_;
		std::unique_ptr<TouchControls> demo_touch_;
		// Arranging the on-screen controls
		std::unique_ptr<TouchControls> editor_touch_;
		std::string editor_group_;
		bool editor_dragging_ = false;
		bool editor_moved_ = false;
		ImVec2 editor_last_{0, 0};
		ImVec2 editor_bar_min_{0, 0}, editor_bar_max_{0, 0};
		ImVec2 editor_bar_at_{0.5f, 0.5f}; // where the bar stands, as a share of the free room
		std::string editor_bar_for_;       // the group it was placed for
		int frame_count_ = 0;
		float ui_scale_ = 1.0f;
		float applied_scale_ = 0.0f;
		int redraw_frames_ = 3;
		Uint64 last_render_ms_ = 0;
		// When the stream last had a new picture, and how long the display took to accept the last frame
		Uint64 last_picture_ms_ = 0;
		double last_present_wait_ms_ = 0;
		FramePacer frame_pacer_;
		DisplayTurn display_turn_;
		PicturePace picture_pace_;
		double display_hz_ = 60.0;
		// Whether the renderer lets exactly one picture wait for its turn, so that DisplayTurn
		// can tell when that is
		bool one_picture_waits() const;
		// How long to leave the next picture with the decoder, in ms
		double picture_wait_ms() const;
		// Whether pictures are kept in reserve right now
		bool keeps_reserve() const;
		Smoothness smoothness() const { return stream_is_local_ ? settings.smoothness_local : settings.smoothness_remote; }
		Uint64 refresh_checked_ms_ = 0;
		std::string settings_path_;
		std::string screenshot_path_;
		int screenshot_after_frames_ = 0;
		std::string demo_mode_;
		// Console (name or address) to connect to right after starting, from --connect
		std::string auto_connect_;
		// ...taken from the settings rather than asked for on the command line
		bool auto_connect_from_settings_ = false;

		ImFont *font_regular_ = nullptr;
		ImFont *font_bold_ = nullptr;
		// Every character the same width, for tables of numbers
		ImFont *font_mono_ = nullptr;

		std::unique_ptr<VideoRenderer> video_;
		std::unique_ptr<Discovery> discovery_;
		Gamepads gamepads_;
		std::unique_ptr<StreamSession> session_;
		// A session that is being taken down in the background
		struct SessionEnd
		{
			std::thread thread;
			std::atomic<bool> done{false};
			~SessionEnd()
			{
				if(thread.joinable())
					thread.join();
			}
		};
		std::unique_ptr<SessionEnd> session_end_;
		// Writes the last screenshot; joined before the next one
		std::thread screenshot_thread_;
		bool screenshot_busy_ = false;
		// A recording was running when the connection was lost or started again
		bool continue_recording_ = false;

		Screen screen_ = Screen::Home;
		Dialog dialog_ = Dialog::None;
		bool dialog_just_opened_ = false;

		std::vector<ConsoleEntry> consoles_;
		std::vector<psn::Device> psn_devices_;
		// The account's consoles are known (the list may be empty). Until then a paired one
		// counts as reachable over the internet.
		bool psn_listed_ = false;
		bool consoles_dirty_ = true;

		// Toasts
		struct Toast
		{
			std::string text;
			Uint64 until_ms;
		};
		std::vector<Toast> toasts_;

		// The report of the last stream: its text, split into lines for the dialog, and
		// the file it was saved to
		std::string report_text_;
		std::vector<std::string> report_lines_;
		// The crash report being shown
		std::string crash_text_;
		std::string crash_path_;
		std::vector<std::string> crash_lines_;
		bool crash_fresh_ = false;
		std::string report_path_;
		StreamHistory history_;
		bool history_loaded_ = false;
		bool history_clear_asked_ = false;
		bool history_focus_pending_ = false;
		std::string past_report_when_, past_report_text_, past_report_path_;
		std::vector<std::string> past_report_lines_;

		// Message / confirm dialogs
		std::string message_title_, message_text_;
		std::string confirm_ok_label_;
		std::function<void()> confirm_action_;
		bool confirm_danger_ = false; // it can't be undone

		// Connection flow
		enum class ConnectPhase { Idle, Looking, LookingUp, RefreshingToken, Waking, WaitingAfterWake, Starting, Retrying };
		struct ConnectFlow
		{
			ConnectPhase phase = ConnectPhase::Idle;
			ConsoleEntry console;
			bool psn = false;
			bool psn_forced = false; // asked for, although it may be right here
			bool went_psn = false;   // while it is looked for: see connect_to
			bool went_over = false;  // from home to the internet, once in one attempt
			Uint64 seen_ms = 0;      // when it last answered on this network
			Uint64 started_ms = 0;
			Uint64 phase_started_ms = 0;
			Uint64 last_wake_ms = 0;
			Uint64 ready_since_ms = 0;
			Uint64 cancel_ms = 0;
			int attempts = 0;
			// Linking with a console through PSN is a session of its own that ends once the
			// console is paired; the stream then needs a second one
			bool linking = false;
			bool linked = false;
			// No picture and no sound: this device is a controller for the console
			bool controller_only = false;
			// The stream was there a moment ago, or nobody is waiting at the screen: keep trying
			bool patient = false;
			int tries = 0;         // that failed, for a patient one
			int reached = 0;       // of these, the ones the console had a part in
			Uint64 retry_wait_ms = 0;
			bool woken = false;    // it was in rest mode
			std::string status;
			std::string address;   // where it is, once a name has been looked up
			// For the list of steps on the connecting screen
			ConnectStep step = ConnectStep::Count;
			Uint64 step_began_ms[(int)ConnectStep::Count] = {};
			Uint64 step_took_ms[(int)ConnectStep::Count] = {};
		};
		ConnectFlow flow_;
		// What went wrong last, for as long as the connecting screen shows it
		struct ConnectFailure
		{
			bool active = false;
			std::string title, text;
			ConnectHelp help = ConnectHelp::None;
			bool network = false; // the one here is what is in the way
		};
		ConnectFailure failure_;
		// A connection to make as soon as the session before it is gone
		struct PendingConnect
		{
			bool active = false;
			ConsoleEntry console;
			bool psn = false, psn_forced = false;
			bool controller_only = false;
			bool patient = false;
			bool stay = false; // on the way the stream was on: another resolution was picked for that one
		};
		PendingConnect pending_connect_;
		bool session_connected_once_ = false;
		bool flow_cancelled_ = false;
		unsigned flow_generation_ = 0;
		bool try_harder_ = false;
		int connecting_focus_ = 0; // which state of the page has had its button focused
		std::function<void()> after_psn_login_;
		bool pending_session_delete_ = false;
		bool stream_menu_open_ = false;
		Uint64 stream_menu_since_ms_ = 0;
		bool stream_menu_focus_ = false;
		// A resolution picked in the menu that has yet to be confirmed, 0 for none
		int menu_resolution_ = 0;
		bool menu_resolution_focus_ = false;
		bool was_fullscreen_before_stream_ = false;
		bool mini_ = false;
		bool update_busy_ = false;
		std::string update_answer_; // what the About window says about the last check
		// The window as it was before, to go back to
		SDL_Rect before_mini_{};
		bool before_mini_fullscreen_ = false;
		bool before_mini_maximized_ = false;
		std::string before_mini_background_; // SDL's setting for controllers in the background
		Uint64 stream_hint_until_ms_ = 0;
		Uint64 stream_connected_ms_ = 0;
		Uint64 volume_shown_until_ms_ = 0;
		// The pointer is held by the stream (mouse as camera)
		bool mouse_captured_ = false;
		Uint64 last_auto_reconnect_ms_ = 0;
		// By the time of day, as the other clocks stand still while a Mac or a Linux device sleeps
		int64_t last_turn_s_ = 0;
		Uint64 slept_until_ms_ = 0;
		// Once a second while streaming: is the connection struggling, is the controller running low
		Uint64 health_checked_ms_ = 0;
		int health_frames_lost_ = 0;
		Uint64 unstable_until_ms_ = 0;
		bool stood_still_ = false;
		// For automatic quality: how much of the stream was unstable
		int health_seconds_ = 0;
		int health_unstable_seconds_ = 0;
		// Help for a connection that stays bad: the resolution that is on offer (0: none),
		// until when that is shown over the picture, and where
		ConnectionWatch connection_watch_;
		// Who stopped answering when the stream had trouble
		std::unique_ptr<LinkProbe> link_probe_;
		LinkWatch link_watch_;
		WeakLink weak_link_ = WeakLink::Unknown;
		LinkMedium link_medium_ = LinkMedium::Unknown;
		int quality_offer_ = 0;
		Uint64 quality_offer_until_ms_ = 0;
		Uint64 next_quality_offer_ms_ = 0;
		Uint64 quality_lowered_ms_ = 0;
		SDL_FRect quality_offer_rect_{};
		int live_step_ = 0; // steps taken during this visit to the console
		bool stream_is_local_ = true;
		// What the console says it is running, asked now and then during a stream at home
		std::string running_title_id_, running_title_name_;
		bool title_switch_pending_ = false;
		char new_profile_name_[64] = "";
		bool new_profile_for_game_ = true;
		bool demo_controller_only_ = false;
		bool demo_recording_ = false;
		bool demo_pad_ = false;
		bool low_battery_warned_ = false;
		Uint64 menu_chord_since_ms_ = 0;

		// PSN sign-in dialog
		struct PsnLoginState
		{
			char redirect[2048] = "";
			bool busy = false;
			std::string error;
			std::string url;
			bool opened_browser = false;
		};
		PsnLoginState psn_login_;
		bool psn_busy_ = false;
		bool psn_devices_loading_ = false;
		// Counts sign-ins and sign-outs: an answer to a question from before one is ignored
		unsigned psn_generation_ = 0;
		// Everyone waiting for the sign-in to be renewed, which is only asked for once
		std::vector<std::function<void(bool ok)>> psn_token_waiters_;
		Uint64 psn_next_check_ms_ = 0;
		int psn_failed_checks_ = 0;
		// A sign-in that was refused before its time has been renewed; once is enough
		bool psn_renewed_after_refusal_ = false;
		std::string psn_devices_error_;

		// Pair dialog
		struct PairState
		{
			ConsoleEntry console;
			char pin[16] = "";
			char login_pin[16] = "";
			char account_id[64] = "";
			bool busy = false;
			std::string error;
		};
		PairState pair_;
		std::unique_ptr<Registration> registration_;

		// Manual host dialog
		struct ManualHostState
		{
			char address[256] = "";
			int registered_index = -1;
			std::string error;
		};
		ManualHostState manual_;

		// Console menu dialog
		ConsoleEntry menu_console_;
		char menu_login_pin_[16] = "";

		// Login PIN prompt during a session
		struct LoginPinState
		{
			char pin[16] = "";
			bool incorrect = false;
			bool remember = false;
		};
		LoginPinState login_pin_;

		// Text asked for by the console, typed here
		struct ConsoleKeyboardState
		{
			char text[1024] = "";
			std::string sent;
		};
		ConsoleKeyboardState console_keyboard_;

		// Connection test dialog
		struct ConnectionTestState
		{
			ConsoleEntry console;
			std::unique_ptr<HostProbe> probe;
			ProbeResult result;
			std::unique_ptr<RouterProbe> router_probe;
			ProbeResult router;
			LinkMedium medium = LinkMedium::Unknown;
		};
		ConnectionTestState test_;

		// Settings screen
		int settings_tab_ = 0;
		int rebinding_input_ = -1;
		Screen settings_return_ = Screen::Home;
		Dialog drawn_dialog_ = Dialog::None;
		bool home_focus_pending_ = true;
		bool home_was_empty_ = true;
		std::string main_key_; // the console on the big card
		bool settings_focus_pending_ = false;
		bool settings_scroll_up_ = false;
		bool ui_size_changed_ = false; // takes effect before the next frame
		std::string home_focused_key_; // the console the controller is on
		bool first_start_ps4_ = false;
		// A list, a text field or a slider had the input when the last frame ended
		bool input_was_taken_ = false;
		Screen history_return_ = Screen::Home;
		Screen editor_return_ = Screen::Settings;
};

} // namespace fp
