// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "settings.h"

#include <chiaki/controller.h>

#include <array>
#include <cstdint>

namespace fp {

// What is done to the controller state on its way to the console, for people who can't
// or don't want to hold buttons down or hammer them, and for aiming by turning the
// controller: buttons that stay held after one press, buttons that repeat while held,
// and motion that moves the right stick.
class InputAssist
{
	public:
		void configure(const ControlSet &controls);
		// Changes the state. now_ms is any steadily running clock in milliseconds.
		void apply(ChiakiControllerState &state, uint64_t now_ms);
		// True while the result changes with time alone (a button is repeating)
		bool time_dependent() const;
		// Lets go of everything that is held
		void reset();

		// Angular speed of the controller (rad/s, axes as on a DualSense) -> right stick
		// deflection, each axis -1..1
		static void gyro_to_stick(float gyro_x, float gyro_y, int sensitivity_percent, bool invert_x, bool invert_y, float &x, float &y);

	private:
		struct Button
		{
			bool hold = false;
			bool turbo = false;
			bool was_down = false;
			bool latched = false;
			bool active = false;
			uint64_t active_since_ms = 0;
		};
		std::array<Button, kPadInputButtonCount> buttons_{};
		bool any_ = false;
		int turbo_rate_ = 10;
		GyroAim gyro_aim_ = GyroAim::Off;
		int gyro_sensitivity_ = 100;
		bool gyro_invert_x_ = false;
		bool gyro_invert_y_ = false;
};

} // namespace fp
