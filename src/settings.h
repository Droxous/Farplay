// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <chiaki/common.h>
#include <chiaki/session.h>

#include <array>
#include <cstdint>
#include <map>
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

enum class AspectMode { Fit = 0, Zoom = 1, Stretch = 2 };
enum class DisconnectAction { Ask = 0, StayOn = 1, Sleep = 2 };
enum class TouchControlsMode { Auto = 0, Always = 1, Never = 2 };
enum class HapticsMode { Auto = 0, RumbleOnly = 1, Off = 2 };
// What the mouse does during a stream: a finger on the touchpad, or the right stick (camera)
enum class MouseMode { Touchpad = 0, Camera = 1, Off = 2 };

struct VideoSettings
{
	// Height of the stream: 360, 540, 720 or 1080
	int resolution = 1080;
	int fps = 60;
	// kbit/s, 0 = the default for the resolution
	int bitrate = 0;
	ChiakiCodec codec = CHIAKI_CODEC_H265;

	ChiakiConnectVideoProfile to_profile(bool ps5) const;
	int default_bitrate() const;
};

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

struct Settings
{
	// --- PSN account ---
	std::string psn_account_id; // base64 of the 8 byte account id
	std::string psn_online_id;  // display only
	std::string psn_access_token;
	std::string psn_refresh_token;
	int64_t psn_token_expiry = 0; // unix seconds

	// --- Video ---
	VideoSettings video_local;
	VideoSettings video_remote;
	bool hardware_decoding = true;
	bool vsync = true;
	bool fullscreen = false;
	AspectMode aspect = AspectMode::Fit;
	bool show_stats = false;

	// --- Audio ---
	int volume = 100; // percent
	bool start_mic_unmuted = false;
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
	int stick_deadzone = 0; // percent
	std::map<int, PadInput> key_map = default_key_map(); // SDL scancode -> input

	// --- Touch controls ---
	TouchControlsMode touch_controls = TouchControlsMode::Auto;
	int touch_opacity = 55; // percent
	int touch_scale = 100;  // percent

	// --- Behaviour ---
	DisconnectAction disconnect_action = DisconnectAction::Ask;
	bool wake_on_connect = true;
	bool auto_reconnect = true; // once, when a running stream is cut off
	bool verbose_log = false;
	bool port_guessing = false; // extra connection attempts for mobile hotspots and double NAT

	// --- Window ---
	int window_width = 1280;
	int window_height = 720;

	// --- Consoles ---
	std::vector<RegisteredHost> registered_hosts;
	std::vector<ManualHost> manual_hosts;

	static std::map<int, PadInput> default_key_map();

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
	bool save(const std::string &path) const;
};

} // namespace fp
