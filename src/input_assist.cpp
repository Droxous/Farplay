// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "input_assist.h"
#include "gamepads.h"

#include <algorithm>
#include <cmath>

namespace fp {

namespace {

// How far a trigger has to be pulled to count as pressed
constexpr uint8_t kTriggerPressed = 0x50;

bool is_down(const ChiakiControllerState &state, int input)
{
	if(input == (int)PadInput::L2)
		return state.l2_state >= kTriggerPressed;
	if(input == (int)PadInput::R2)
		return state.r2_state >= kTriggerPressed;
	return (state.buttons & pad_input_button((PadInput)input)) != 0;
}

void set_down(ChiakiControllerState &state, int input, bool down)
{
	if(input == (int)PadInput::L2)
		state.l2_state = down ? 0xff : 0;
	else if(input == (int)PadInput::R2)
		state.r2_state = down ? 0xff : 0;
	else if(down)
		state.buttons |= pad_input_button((PadInput)input);
	else
		state.buttons &= ~pad_input_button((PadInput)input);
}

int16_t add_axis(int16_t value, float add)
{
	float sum = (float)value + add * 32767.0f;
	return (int16_t)std::min(32767.0f, std::max(-32767.0f, sum));
}

} // namespace

void InputAssist::configure(const ControlSet &controls)
{
	any_ = false;
	for(int i = 0; i < kPadInputButtonCount; i++)
	{
		Button &b = buttons_[i];
		bool hold = controls.hold_buttons.count(i) != 0;
		bool turbo = controls.turbo_buttons.count(i) != 0;
		if(hold != b.hold || turbo != b.turbo)
		{
			b = Button();
			b.hold = hold;
			b.turbo = turbo;
		}
		any_ = any_ || hold || turbo;
	}
	turbo_rate_ = std::clamp(controls.turbo_rate, 2, 20);
	gyro_aim_ = controls.gyro_aim;
	gyro_sensitivity_ = controls.gyro_sensitivity;
	gyro_invert_x_ = controls.gyro_invert_x;
	gyro_invert_y_ = controls.gyro_invert_y;
}

void InputAssist::reset()
{
	for(Button &b : buttons_)
	{
		b.was_down = false;
		b.latched = false;
		b.active = false;
		b.active_since_ms = 0;
	}
}

bool InputAssist::time_dependent() const
{
	if(!any_)
		return false;
	for(const Button &b : buttons_)
		if(b.turbo && b.active)
			return true;
	return false;
}

void InputAssist::gyro_to_stick(float gyro_x, float gyro_y, int sensitivity_percent, bool invert_x, bool invert_y, float &x, float &y)
{
	x = y = 0;
	// Turning the controller to the left is a positive rotation around its vertical axis and
	// tilting its far edge up a positive one around its sideways axis; the stick goes
	// left (negative) and up (negative) for those
	float vx = invert_x ? gyro_y : -gyro_y;
	float vy = invert_y ? gyro_x : -gyro_x;
	float speed = std::sqrt(vx * vx + vy * vy);
	// What a controller lying still or held in steady hands reports
	const float rest = 0.05f;
	if(!(speed > rest))
		return;
	float moving = speed - rest;
	// Games ignore small tilts of the stick: the first bit of movement brings the stick up
	// to the usual dead zone, so that slow turns still move the camera, without a jump
	const float dead_zone = 0.22f;
	float tilt = dead_zone * std::min(1.0f, moving / 0.2f);
	// At 100% a turn of about 2.5 rad/s (roughly 145 degrees a second) tilts the stick all the way
	tilt += moving * ((float)sensitivity_percent / 100.0f) / 2.5f * (1.0f - dead_zone);
	tilt = std::min(1.0f, tilt);
	x = vx / speed * tilt;
	y = vy / speed * tilt;
}

void InputAssist::apply(ChiakiControllerState &state, uint64_t now_ms)
{
	// Aiming first: "while L2 is held" means the trigger as the player holds it
	if(gyro_aim_ == GyroAim::Always || (gyro_aim_ == GyroAim::WhileL2 && state.l2_state >= 0x20))
	{
		float x, y;
		gyro_to_stick(state.gyro_x, state.gyro_y, gyro_sensitivity_, gyro_invert_x_, gyro_invert_y_, x, y);
		if(x != 0 || y != 0)
		{
			state.right_x = add_axis(state.right_x, x);
			state.right_y = add_axis(state.right_y, y);
		}
	}
	if(!any_)
		return;
	// One press and one release per period
	const uint64_t half_period = std::max<uint64_t>(1, 500 / (uint64_t)turbo_rate_);
	for(int i = 0; i < kPadInputButtonCount; i++)
	{
		Button &b = buttons_[i];
		if(!b.hold && !b.turbo)
			continue;
		bool down = is_down(state, i);
		bool pressed_now = down && !b.was_down;
		b.was_down = down;
		bool active = down;
		if(b.hold)
		{
			if(pressed_now)
				b.latched = !b.latched;
			active = b.latched;
		}
		if(active && !b.active)
			b.active_since_ms = now_ms;
		b.active = active;
		bool out = active;
		if(b.turbo && active)
			out = ((now_ms - b.active_since_ms) / half_period) % 2 == 0;
		set_down(state, i, out);
	}
}

} // namespace fp
