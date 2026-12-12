// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "settings.h"

#include <chiaki/controller.h>

#include "motion.h"

#include <SDL3/SDL.h>

#include <map>

namespace fp {

// Keyboard keys as controller buttons and sticks, and the mouse as the touchpad.
class KeyboardInput
{
	public:
		KeyboardInput() { reset(); }

		void set_key_map(const std::map<int, PadInput> &map) { key_map_ = map; }
		void set_mouse_touchpad(bool enabled) { mouse_touchpad_ = enabled; }
		void set_ps5_touchpad(bool ps5) { ps5_touchpad_ = ps5; }

		// video_rect: where the picture is on screen, for mapping the mouse onto the touchpad.
		// Returns true if the state changed.
		bool handle_event(const SDL_Event &event, const SDL_FRect &video_rect);
		const ChiakiControllerState &state() const { return state_; }
		void reset();

		static void apply(ChiakiControllerState &state, PadInput input, bool pressed);

	private:
		std::map<int, PadInput> key_map_;
		ChiakiControllerState state_;
		bool mouse_touchpad_ = true;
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

		// Sensor axes of a hand-held device -> controller axes, for the given screen orientation
		static void remap(SDL_DisplayOrientation orientation, const float in[3], float out[3]);

	private:
		void close();
		SDL_Sensor *accel_ = nullptr;
		SDL_Sensor *gyro_ = nullptr;
		bool enabled_ = false;
		MotionTracker motion_;
		ChiakiControllerState state_{};
};

} // namespace fp
