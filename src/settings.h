// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <chiaki/common.h>
#include <chiaki/session.h>

#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace fp {

// A console this device has been paired with
struct RegisteredHost
{
	ChiakiTarget target = CHIAKI_TARGET_PS5_1;
	std::string nickname;
	std::array<uint8_t, 6> mac{};
	// Zero padded, as the session expects it
	std::array<char, CHIAKI_SESSION_AUTH_SIZE> regist_key{};
	std::array<uint8_t, 0x10> rp_key{};
	uint32_t rp_key_type = 0;
	// Login PIN of the console user, sent automatically when asked ("" = ask)
	std::string login_pin;
	// Where the console was last seen on the local network
	std::string last_address;
	// Device id reported by PSN for this console (hex), for internet play
	std::string duid;

	bool is_ps5() const { return chiaki_target_is_ps5(target); }
	std::string mac_string() const;
};

// A console address entered by hand (other subnet, VPN, port forward...)
struct ManualHost
{
	std::string address;
	// MAC (hex, no separators) of the registered console it belongs to, or empty
	std::string mac_hex;
};

// How many pictures are kept back so that an uneven network doesn't show
enum class Smoothness { Quickest = 0, Auto = 1, Smoothest = 2 };
enum class AspectMode { Fit = 0, Zoom = 1, Stretch = 2 };
// What to do during a stream whose connection stays bad
enum class BadConnection { Nothing = 0, Suggest = 1, Lower = 2 };
enum class DisconnectAction { Ask = 0, StayOn = 1, Sleep = 2 };
enum class TouchControlsMode { Auto = 0, Always = 1, Never = 2 };
enum class HapticsMode { Auto = 0, RumbleOnly = 1, Off = 2 };
// What the mouse does during a stream: a finger on the touchpad, or the right stick (camera)
enum class MouseMode { Touchpad = 0, Camera = 1, Off = 2 };
// Turning the controller (or the phone) moves the camera: never, always, or while L2 is held
enum class GyroAim { Off = 0, Always = 1, WhileL2 = 2 };

// What taking an automatic bitrate down has brought. A Wi-Fi that drops out now and then does so
// at any bitrate, and would have every stream take off another quarter.
struct BitrateFall
{
	int from = 0;         // kbit/s where it began, 0 = it isn't on its way down
	int unstable = 0;     // how much of the stream was unstable there, in thousandths
	bool useless = false; // much less data didn't help: it is something else
	bool operator==(const BitrateFall &o) const { return from == o.from && unstable == o.unstable && useless == o.useless; }
};

// What automatic bitrate has learned at one place (home or away): for each resolution by
// itself, as what is carried at 360p says little about 1080p. In kbit/s, 0 = nothing yet.
struct LearnedBitrates
{
	std::array<int, 4> kbps{}; // 360p, 540p, 720p, 1080p
	std::array<BitrateFall, 4> falls{};
	static size_t index(int resolution) { return resolution <= 360 ? 0 : resolution <= 540 ? 1 : resolution <= 720 ? 2 : 3; }
	int &of(int resolution) { return kbps[index(resolution)]; }
	int of(int resolution) const { return kbps[index(resolution)]; }
	BitrateFall &fall(int resolution) { return falls[index(resolution)]; }
};

struct VideoSettings
{
	// Height of the stream: 360, 540, 720 or 1080
	int resolution = 1080;
	int fps = 60;
	// kbit/s, 0 = the default for the resolution
	int bitrate = 0;
	ChiakiCodec codec = CHIAKI_CODEC_H265;

	// What a stream over the internet starts with: 720p, and 8 Mbit/s as long as nothing
	// else was learned
	static VideoSettings internet_default();
	bool operator==(const VideoSettings &other) const
	{
		return resolution == other.resolution && fps == other.fps && bitrate == other.bitrate && codec == other.codec;
	}

	ChiakiConnectVideoProfile to_profile(bool ps5) const;
	int default_bitrate() const;
	// What "automatic" (bitrate 0) stands for: what earlier streams showed the connection to
	// carry (0 = nothing yet), within limits that make sense for the resolution
	int automatic_bitrate(bool home, int learned) const;
	int automatic_bitrate(bool home, const LearnedBitrates &learned) const { return automatic_bitrate(home, learned.of(resolution)); }
	// The same settings some steps of resolution lower (1080 > 720 > 540 > 360), with a
	// bitrate that fits. 0 steps returns them unchanged.
	VideoSettings stepped_down(int steps) const;
};

// How far automatic quality can go below the resolution that was chosen
constexpr int kQualityStepMax = 3;
// Where automatic quality goes after a stream: one step lower when a noticeable part of
// it was unstable, one step back up after a long clean one, otherwise it stays.
int next_quality_step(int step, double unstable_fraction, double stream_seconds);
// The same for an automatic bitrate: what the next stream uses, after one with these
// settings. peak_kbps: the most that really came in a second. A limit that was never
// reached hasn't shown that more would work.
// held_up_fraction: the part of the stream in which pictures came late in bunches, although
// none were lost (see StreamReport::Summary::held_up_share).
// fall: remembers from one stream to the next whether going down helped. When two steps down
// left things as they were, it goes back to where it began.
int next_automatic_bitrate(const VideoSettings &used, bool home, double unstable_fraction, double stream_seconds, double peak_kbps, double held_up_fraction = 0, BitrateFall *fall = nullptr);
// From here on hold-ups are frequent
constexpr double kOftenHeldUp = 0.3;

// Actions a key can be bound to
enum class PadInput
{
	Cross, Circle, Square, Triangle,
	DpadUp, DpadDown, DpadLeft, DpadRight,
	L1, R1, L2, R2, L3, R3,
	Options, Create, Touchpad, PS,
	LeftStickUp, LeftStickDown, LeftStickLeft, LeftStickRight,
	RightStickUp, RightStickDown, RightStickLeft, RightStickRight,
	Count
};
const char *pad_input_name(PadInput input);
const char *pad_input_id(PadInput input);
// The inputs up to here are buttons; the rest are stick directions
constexpr int kPadInputButtonCount = (int)PadInput::LeftStickUp;

// A button or trigger of a physical controller, whatever is printed on it
enum class PadSource
{
	South, East, West, North,
	DpadUp, DpadDown, DpadLeft, DpadRight,
	LeftShoulder, RightShoulder, LeftTrigger, RightTrigger,
	LeftStick, RightStick,
	Start, Back, Guide, Touchpad,
	Misc, PaddleRight1, PaddleLeft1, PaddleRight2, PaddleLeft2,
	Count
};
const char *pad_source_name(PadSource source);
const char *pad_source_id(PadSource source);
constexpr int kPadTargetNone = -1;
// Not a controller button: turns the microphone on and off
constexpr int kPadTargetMic = -2;
// Saves the last seconds of the stream as a video (instant replay)
constexpr int kPadTargetReplay = -3;
constexpr int kPadTargetScreenshot = -4;
constexpr int kPadTargetLowest = kPadTargetScreenshot;
// What a controller button does unless it was changed: a PadInput or one of the kPadTarget values
int default_pad_target(PadSource source);
// Whether a value is something a controller button can be given to do
bool pad_target_valid(int target);

// Where the user moved a group of on-screen controls
struct TouchPlacement
{
	float dx = 0, dy = 0; // offset, as a fraction of the screen's width and height
	float scale = 1.0f;
	bool hidden = false;
	bool is_default() const { return dx == 0 && dy == 0 && scale == 1.0f && !hidden; }
};
constexpr float kTouchScaleMin = 0.5f;
constexpr float kTouchScaleMax = 2.0f;

// Everything about how the game is controlled. One set is in use at a time; profiles
// keep others, for games that want different buttons.
struct ControlSet
{
	std::map<int, int> pad_map;
	bool swap_cross_circle = false;
	bool swap_sticks = false;
	int stick_deadzone = 0;
	std::map<int, PadInput> key_map;
	MouseMode mouse_mode = MouseMode::Touchpad;
	int mouse_sensitivity = 100;
	std::map<std::string, TouchPlacement> touch_layout;
	int touch_opacity = 55;
	int touch_scale = 100;
	GyroAim gyro_aim = GyroAim::Off;
	int gyro_sensitivity = 100;
	bool gyro_invert_x = false;
	bool gyro_invert_y = false;
	std::set<int> hold_buttons;
	std::set<int> turbo_buttons;
	int turbo_rate = 10;

	bool operator==(const ControlSet &o) const;
	bool operator!=(const ControlSet &o) const { return !(*this == o); }
};

struct GameProfile
{
	std::string name;
	// The game it is switched to by itself for (e.g. "PPSA01234"), or empty
	std::string title_id;
	// The game's name as the console reported it, for display
	std::string title_name;
	ControlSet controls;
};

enum class StatsView { Off, Figures, Full };

struct Settings
{
	// The console played last: its MAC address as hex. It is the big one on the start screen.
	std::string last_console;

	// --- PSN account ---
	std::string psn_account_id; // base64 of the 8 byte account id
	std::string psn_online_id;  // display only
	std::string psn_access_token;
	std::string psn_refresh_token;
	int64_t psn_token_expiry = 0; // unix seconds

	// --- Video ---
	VideoSettings video_local;
	// Over the internet the stream has to fit through the upload of the connection at
	// home, which is usually the narrowest part of the way
	VideoSettings video_remote = VideoSettings::internet_default();
	bool hardware_decoding = true;
	// Windows: the graphics card decodes the pictures and they stay on it until they are
	// shown, instead of being copied to memory and back. Experimental.
	// Pictures stay on the graphics chip. On by default where it has been tried (Windows).
	static bool direct_video_default();
	bool direct_video = direct_video_default();
	bool vsync = true;
	bool fullscreen = false;
	// At home, where the least delay counts, and over the internet
	Smoothness smoothness_local = Smoothness::Auto;
	Smoothness smoothness_remote = Smoothness::Auto;
	AspectMode aspect = AspectMode::Fit;
	// Numbers about the stream over the picture: none, the four that matter, or everything
	StatsView stats = StatsView::Off;
	// Size of texts and buttons, percent. The display's own scale comes on top of it.
	int ui_size = 100;
	int glow = 50; // soft light where the picture leaves bars, percent
	int sharpen = 0; // percent, 0 = off
	// Enlarges the picture with care for edges (Windows, on the graphics card)
	bool upscale = false;
	// Ask the graphics system for an HDR picture instead of flattening HDR video to SDR.
	// Experimental; read when the app starts.
	bool hdr_output = false;
	// Start lower than the chosen resolution after an unstable stream, and go back up
	// after a clean one
	bool auto_quality = false;
	BadConnection bad_connection = BadConnection::Suggest;
	int auto_step_local = 0;  // steps below video_local.resolution, 0..kQualityStepMax
	int auto_step_remote = 0;
	LearnedBitrates learned_bitrate_local;
	LearnedBitrates learned_bitrate_remote;

	// --- Recording ---
	// Seconds of the stream kept in memory so they can be saved afterwards (0 = off)
	int replay_seconds = 0;
	bool record_audio = true;

	// --- Audio ---
	int volume = 100; // percent
	bool night_sound = false; // quiet sounds louder, loud ones softer
	bool start_mic_unmuted = false;
	bool mic_noise_reduction = true;
	std::string audio_out_device; // "" = system default
	std::string audio_in_device;

	// --- Controller ---
	HapticsMode haptics = HapticsMode::Auto;
	int rumble_strength = 100; // percent
	bool adaptive_triggers = true;
	bool device_motion = true; // use the phone/tablet's own gyro when no pad provides one
	MouseMode mouse_mode = MouseMode::Touchpad;
	int mouse_sensitivity = 100; // percent, for MouseMode::Camera
	bool swap_cross_circle = false;
	bool swap_sticks = false;
	int stick_deadzone = 0; // percent
	// Controllers are read and sent without waiting for the picture (Windows and Linux)
	bool fast_input = true;
	// Controller buttons that do something else than usual: PadSource -> PadInput (buttons
	// only), kPadTargetNone or kPadTargetMic
	std::map<int, int> pad_map;
	std::map<int, PadInput> key_map = default_key_map(); // SDL scancode -> input
	// Motion of the controller (or of the phone) moves the right stick
	GyroAim gyro_aim = GyroAim::Off;
	int gyro_sensitivity = 100; // percent
	bool gyro_invert_x = false;
	bool gyro_invert_y = false;
	// Buttons (PadInput, buttons only) that stay held after one press until pressed again
	std::set<int> hold_buttons;
	// Buttons that press themselves over and over while held
	std::set<int> turbo_buttons;
	int turbo_rate = 10; // presses per second

	// --- Touch controls ---
	TouchControlsMode touch_controls = TouchControlsMode::Auto;
	int touch_opacity = 55; // percent
	int touch_scale = 100;  // percent
	// Moved, resized or hidden controls, by group name (see TouchControls)
	std::map<std::string, TouchPlacement> touch_layout;

	// --- Behaviour ---
	DisconnectAction disconnect_action = DisconnectAction::Ask;
	bool wake_on_connect = true;
	bool auto_reconnect = true; // once, when a running stream is cut off
	bool verbose_log = false;
	// Keep a record of how each stream went, see StreamReport
	bool stream_reports = true;
	// Asking GitHub, at most once a day, whether there is a newer Farplay
	bool update_check = true;
	int64_t update_checked = 0; // unix seconds
	std::string update_version; // the newer version found, empty if there is none
	bool port_guessing = false; // extra connection attempts for mobile hotspots and double NAT
	// Text fields on the console are filled in from this device instead of with the
	// console's on-screen keyboard. Experimental: untested by the streaming core's authors on PS5.
	bool console_keyboard = false;
	// Name of the console to connect to when the app starts ("" = none)
	std::string connect_on_start;

	// --- Profiles ---
	// The fields above always hold the controls in use. While a profile is in use, the
	// standard controls wait in standard_controls and the profile's entry in the list is
	// brought up to date whenever the settings are written.
	std::vector<GameProfile> profiles;
	std::string active_profile; // name, "" = the standard controls
	ControlSet standard_controls;
	// Switch to a game's profile when the console reports that the game is running
	bool auto_profiles = true;

	// --- Window ---
	int window_width = 1280;
	int window_height = 720;
	// The mini window: its width (the height follows from it), and where it was left
	int mini_width = 0; // 0: not used yet
	int mini_x = 0;
	int mini_y = 0;

	// --- Consoles ---
	std::vector<RegisteredHost> registered_hosts;
	std::vector<ManualHost> manual_hosts;

	static std::map<int, PadInput> default_key_map();
	// The controls in use, as one value
	ControlSet controls() const;
	void set_controls(const ControlSet &set);
	GameProfile *find_profile(const std::string &name);
	const GameProfile *find_profile_for_title(const std::string &title_id) const;
	// Puts another set of controls in use ("" = the standard ones). False if there is no such profile.
	bool activate_profile(const std::string &name);
	// A new profile holding the controls in use now; it becomes the one in use. Empty
	// names and names already taken are refused.
	bool add_profile(const std::string &name, const std::string &title_id = std::string(), const std::string &title_name = std::string());
	void remove_profile(const std::string &name);
	// pad_map and swap_cross_circle put together: the target of every PadSource
	std::array<int, (int)PadSource::Count> resolved_pad_map() const;

	RegisteredHost *find_registered(const uint8_t mac[6]);
	RegisteredHost *find_registered_by_nickname(const std::string &nickname);
	RegisteredHost *find_registered_by_duid(const std::string &duid);
	void upsert_registered(const RegisteredHost &host);
	void remove_registered(const uint8_t mac[6]);
	bool psn_signed_in() const { return !psn_account_id.empty(); }
	bool psn_token_valid(int64_t now) const { return !psn_access_token.empty() && psn_token_expiry - 60 > now; }

	std::string to_json() const;
	// Leaves fields it can't find at their defaults; false if the text isn't JSON at all
	bool from_json(const std::string &text);

	bool load(const std::string &path);
	enum class LoadResult
	{
		Loaded,
		Missing,   // there is none yet
		Recovered, // it was damaged; an earlier state was used instead
		Damaged,   // it was damaged and there was nothing to go back to
		Locked,    // it is there but can't be read right now: it must not be written over
	};
	// Like load(), and doesn't give up on a damaged file: it is put aside under another name
	// and the state from the last start (or an unfinished save) used. A file that is fine
	// is kept as that state for the next time.
	LoadResult load_or_recover(const std::string &path);
	bool save(const std::string &path) const;
	// Overwrites the copies kept next to the settings file with what is in it now, so that a
	// sign-in or a pairing the user gave up isn't left in them
	static void forget_copies(const std::string &path);
	// Another running app changed the settings file: takes over what it changed, unless that was
	// changed here as well. before: what both started from. The controls and the window are
	// this app's own business. plain: also the ordinary switches, not only consoles, sign-in
	// and profiles. Returns true if there was something to take over.
	bool take_over(const Settings &before, const Settings &theirs, bool plain = true);
	// The account that is signed in, whatever its passes are at the moment
	std::string account() const { return psn_account_id + (psn_refresh_token.empty() ? "" : "+"); }
};

} // namespace fp
