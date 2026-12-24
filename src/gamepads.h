// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "motion.h"
#include "settings.h"

#include <chiaki/controller.h>

#include <SDL3/SDL.h>

#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace fp {

// Output report of a DualSense, as SDL_SendGamepadEffect expects it
#pragma pack(push, 1)
struct DualSenseEffects
{
	uint8_t enable_bits1;             // 0
	uint8_t enable_bits2;             // 1
	uint8_t rumble_right;             // 2
	uint8_t rumble_left;              // 3
	uint8_t headphone_volume;         // 4
	uint8_t speaker_volume;           // 5
	uint8_t microphone_volume;        // 6
	uint8_t audio_enable_bits;        // 7
	uint8_t mic_light_mode;           // 8
	uint8_t audio_mute_bits;          // 9
	uint8_t right_trigger_effect[11]; // 10
	uint8_t left_trigger_effect[11];  // 21
	uint8_t unknown1[6];              // 32
	uint8_t enable_bits3;             // 38
	uint8_t unknown2[2];              // 39
	uint8_t led_anim;                 // 41
	uint8_t led_brightness;           // 42
	uint8_t pad_lights;               // 43
	uint8_t led_red;                  // 44
	uint8_t led_green;                // 45
	uint8_t led_blue;                 // 46
};
#pragma pack(pop)
static_assert(sizeof(DualSenseEffects) == 47, "DualSense effect report must be 47 bytes");

// All connected game controllers, merged into one PlayStation controller state.
// Every method may be called from any thread.
class Gamepads
{
	public:
		struct Options
		{
			Options();
			// What each button and trigger of the controller does: a PadInput (buttons only)
			// or kPadTargetNone, indexed by PadSource
			std::array<int, (int)PadSource::Count> map;
			bool swap_sticks = false;
			int stick_deadzone = 0;    // percent
			int rumble_strength = 100; // percent
			bool adaptive_triggers = true;
			bool ps5_touchpad = true; // PS5 touchpad coordinates (PS4's is shorter)
		};

		Gamepads() = default;
		~Gamepads();
		Gamepads(const Gamepads &) = delete;
		Gamepads &operator=(const Gamepads &) = delete;

		void set_options(const Options &options);
		// Motion sensors drain controller batteries, so they are only on while streaming
		void set_streaming(bool streaming);

		// Returns true if the event changed the controller state
		bool handle_event(const SDL_Event &event);
		// Goes up with every change of the state
		uint32_t changes() const { return changes_; }
		// Without the keyboard focus no more motion is reported. What was reported last must
		// not go on for as long as that lasts: a turn would never end.
		void rest_motion();

		// Combined state of all controllers
		ChiakiControllerState state() const;
		bool has_motion() const;
		int count() const;
		std::vector<std::string> names() const;
		bool has_dualsense() const;
		// Charge of the controller that has the least left, 0..100, or -1 if none reports
		// running on battery
		int battery_percent() const;

		// --- Feedback from the console ---
		// plain_only: leave out a DualSense on a cable, which feels the haptics themselves
		void rumble(uint8_t left, uint8_t right, bool plain_only = false);
		// The controller used last is one that can't play the PS5's haptics
		bool plays_without_haptics() const { return plays_without_haptics_; }
		// Console side intensity settings (see ChiakiDualSenseEffectIntensity)
		void set_rumble_scale(float scale);
		void set_dualsense_intensity(uint8_t value);
		void set_led(uint8_t r, uint8_t g, uint8_t b);
		void set_player_index(int index);
		void set_trigger_effects(uint8_t type_left, const uint8_t *left, uint8_t type_right, const uint8_t *right);
		// Off when trigger resistance is turned off on the console
		void set_console_triggers(bool on);
		void set_mic_led(bool muted);
		void recenter_motion();
		// Stops rumble and trigger resistance, e.g. when the stream ends, and forgets what
		// the console wanted
		void clear_effects();

	private:
		friend struct GamepadsTestAccess;
		struct Pad
		{
			SDL_JoystickID id = 0;
			SDL_Gamepad *gamepad = nullptr;
			ChiakiControllerState state{};
			// What is physically held, before any remapping
			uint32_t held = 0;      // one bit per PadSource
			uint8_t triggers[2]{};  // left, right
			bool dualsense = false;
			bool dualsense_edge = false;
			// The haptics are sound, and only a DualSense on a cable has a sound device
			bool feels_haptics = false;
			uint16_t firmware = 0;
			uint8_t rumble[2]{}; // what a DualSense was told last
			MotionTracker motion;
			std::map<std::pair<int, int>, uint8_t> touches;
			bool is_dualsense() const { return dualsense || dualsense_edge; }
		};

		bool apply_event(const SDL_Event &event);
		void add(SDL_JoystickID id);
		void remove(SDL_JoystickID id);
		Pad *find(SDL_JoystickID id);
		const Pad *find(SDL_JoystickID id) const;
		// This is the controller somebody has in their hands
		void note_used(const Pad &pad);
		void enable_sensors(Pad &pad, bool enabled);
		// Works out the buttons and triggers of pad.state from what is held
		void rebuild_buttons(Pad &pad) const;
		void dualsense_rumble(Pad &pad, uint8_t left, uint8_t right);
		void resume_rumble(Pad &pad);
		// Starts a report for a DualSense. One that doesn't mention the rumble would end it.
		DualSenseEffects dualsense_effects(const Pad &pad) const;
		bool triggers_on() const { return options_.adaptive_triggers && console_triggers_; }
		// Sends the trigger resistance the game asked for last, or none
		void apply_triggers(Pad &pad);
		void apply_mic_led(Pad &pad);

		// Everything below is only touched with the InputLock held
		std::atomic<uint32_t> changes_{0};
		std::vector<std::unique_ptr<Pad>> pads_;
		Options options_;
		// With several connected: the one used last, which motion is taken from (0: none yet)
		SDL_JoystickID used_last_ = 0;
		std::atomic<bool> plays_without_haptics_{false};
		bool streaming_ = false;
		float console_rumble_scale_ = 1.0f;
		uint8_t dualsense_intensity_ = 0;

		// What the console asked for last. It says so once: a controller that is connected
		// during the stream, or an effect that is turned back on, needs it again.
		struct TriggerEffect
		{
			uint8_t type = 0x05; // "off"
			std::array<uint8_t, 10> data{};
		};
		TriggerEffect trigger_left_, trigger_right_;
		bool console_triggers_ = true;
		bool led_known_ = false;
		std::array<uint8_t, 3> led_{};
		int player_index_ = -1;
		int mic_muted_ = -1; // -1: not known yet
};

// Scales a stick position so that everything inside the dead zone reads as centred
// and the rest still reaches full deflection. deadzone is a fraction of full scale.
void apply_radial_deadzone(int16_t &x, int16_t &y, float deadzone);

// The controller button a PadInput stands for (0 for the triggers and stick directions)
uint32_t pad_input_button(PadInput input);
// Which PadSource an SDL gamepad button is, or -1
int pad_source_from_sdl(int sdl_gamepad_button);

} // namespace fp
