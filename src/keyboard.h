// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "settings.h"

#include <chiaki/controller.h>

#include "motion.h"

#include <SDL3/SDL.h>

#include <map>
#include <vector>

namespace fp {

// Keyboard keys as controller buttons and sticks, and the mouse as the touchpad.
class KeyboardInput
{
	public:
		KeyboardInput() { reset(); }

		// Keys that are held right now follow the new assignment
		void set_key_map(const std::map<int, PadInput> &map);
		void set_mouse_mode(MouseMode mode);
		void set_mouse_sensitivity(int percent) { mouse_sensitivity_ = percent; }
		void set_ps5_touchpad(bool ps5) { ps5_touchpad_ = ps5; }

		// video_rect: where the picture is on screen, for mapping the mouse onto the touchpad.
		// Returns true if the state changed.
		bool handle_event(const SDL_Event &event, const SDL_FRect &video_rect);
		// Call regularly while streaming: turns the mouse movement since the last call into a
		// right stick position (camera mode). Returns true if the state changed.
		bool tick(Uint64 now_ms);
		const ChiakiControllerState &state() const { return state_; }
		void reset();

		static void apply(ChiakiControllerState &state, PadInput input, bool pressed);
		// Mouse movement (in counts, over dt_ms) -> stick deflection, each axis -1..1
		static void mouse_to_stick(float dx, float dy, float dt_ms, int sensitivity_percent, float &x, float &y);

	private:
		// Works out buttons, triggers and sticks from the keys and mouse buttons that are held
		void rebuild();

		std::map<int, PadInput> key_map_;
		std::vector<int> held_keys_;     // scancodes, in the order they were pressed
		uint32_t held_mouse_ = 0;        // one bit per SDL mouse button
		ChiakiControllerState state_;
		MouseMode mouse_mode_ = MouseMode::Touchpad;
		int mouse_sensitivity_ = 100;
		// Camera mode
		float mouse_dx_ = 0, mouse_dy_ = 0;
		float prev_dx_ = 0, prev_dy_ = 0, prev_dt_ms_ = 0;
		Uint64 mouse_window_start_ms_ = 0;
		float stick_x_ = 0, stick_y_ = 0;
		bool camera_driving_ = false;
		bool ps5_touchpad_ = true;
		int mouse_touch_id_ = -1;
};

// The motion sensors built into a phone or tablet, used as the controller's.
class DeviceMotion
{
	public:
		~DeviceMotion();
		void set_enabled(bool enabled);
		bool handle_event(const SDL_Event &event);
		const ChiakiControllerState &state() const { return state_; }
		bool active() const { return motion_.active(); }
		void recenter() { motion_.recenter(state_); }

		// Sensor axes of a hand-held device -> controller axes, for the given screen orientation.
		// The sensors' axes belong to the way the device is naturally held, which is upright
		// for phones and sideways for some tablets.
		static void remap(SDL_DisplayOrientation orientation, const float in[3], float out[3],
			SDL_DisplayOrientation natural = SDL_ORIENTATION_PORTRAIT);

	private:
		void close();
		SDL_Sensor *accel_ = nullptr;
		SDL_Sensor *gyro_ = nullptr;
		bool enabled_ = false;
		MotionTracker motion_;
		ChiakiControllerState state_{};
};

} // namespace fp
