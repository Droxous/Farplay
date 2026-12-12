// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "keyboard.h"
#include "log.h"

namespace fp {

void KeyboardInput::reset()
{
	chiaki_controller_state_set_idle(&state_);
	mouse_touch_id_ = -1;
}

void KeyboardInput::apply(ChiakiControllerState &state, PadInput input, bool pressed)
{
	auto button = [&](uint32_t b) {
		if(pressed)
			state.buttons |= b;
		else
			state.buttons &= ~b;
	};
	// Releasing a direction only centres the stick if it still points that way, so that
	// rolling from one key to the opposite one doesn't leave the stick dead
	auto axis = [&](int16_t &value, int16_t target) {
		if(pressed)
			value = target;
		else if(value == target)
			value = 0;
	};
	switch(input)
	{
		case PadInput::Cross: button(CHIAKI_CONTROLLER_BUTTON_CROSS); break;
		case PadInput::Circle: button(CHIAKI_CONTROLLER_BUTTON_MOON); break;
		case PadInput::Square: button(CHIAKI_CONTROLLER_BUTTON_BOX); break;
		case PadInput::Triangle: button(CHIAKI_CONTROLLER_BUTTON_PYRAMID); break;
		case PadInput::DpadUp: button(CHIAKI_CONTROLLER_BUTTON_DPAD_UP); break;
		case PadInput::DpadDown: button(CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN); break;
		case PadInput::DpadLeft: button(CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT); break;
		case PadInput::DpadRight: button(CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT); break;
		case PadInput::L1: button(CHIAKI_CONTROLLER_BUTTON_L1); break;
		case PadInput::R1: button(CHIAKI_CONTROLLER_BUTTON_R1); break;
		case PadInput::L2: state.l2_state = pressed ? 0xff : 0; break;
		case PadInput::R2: state.r2_state = pressed ? 0xff : 0; break;
		case PadInput::L3: button(CHIAKI_CONTROLLER_BUTTON_L3); break;
		case PadInput::R3: button(CHIAKI_CONTROLLER_BUTTON_R3); break;
		case PadInput::Options: button(CHIAKI_CONTROLLER_BUTTON_OPTIONS); break;
		case PadInput::Create: button(CHIAKI_CONTROLLER_BUTTON_SHARE); break;
		case PadInput::Touchpad: button(CHIAKI_CONTROLLER_BUTTON_TOUCHPAD); break;
		case PadInput::PS: button(CHIAKI_CONTROLLER_BUTTON_PS); break;
		case PadInput::LeftStickUp: axis(state.left_y, -0x7fff); break;
		case PadInput::LeftStickDown: axis(state.left_y, 0x7fff); break;
		case PadInput::LeftStickLeft: axis(state.left_x, -0x7fff); break;
		case PadInput::LeftStickRight: axis(state.left_x, 0x7fff); break;
		case PadInput::RightStickUp: axis(state.right_y, -0x7fff); break;
		case PadInput::RightStickDown: axis(state.right_y, 0x7fff); break;
		case PadInput::RightStickLeft: axis(state.right_x, -0x7fff); break;
		case PadInput::RightStickRight: axis(state.right_x, 0x7fff); break;
		default: break;
	}
}

bool KeyboardInput::handle_event(const SDL_Event &event, const SDL_FRect &video_rect)
{
	switch(event.type)
	{
		case SDL_EVENT_KEY_DOWN:
		case SDL_EVENT_KEY_UP:
		{
			if(event.key.repeat)
				return false;
			auto it = key_map_.find((int)event.key.scancode);
			if(it == key_map_.end())
				return false;
			apply(state_, it->second, event.key.down);
			return true;
		}
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
		{
			// Touches arrive as their own events; don't also treat their emulated mouse as one
			if(!mouse_touchpad_ || event.button.which == SDL_TOUCH_MOUSEID)
				return false;
			if(event.button.button == SDL_BUTTON_LEFT)
			{
				if(!event.button.down && mouse_touch_id_ >= 0)
				{
					chiaki_controller_state_stop_touch(&state_, (uint8_t)mouse_touch_id_);
					mouse_touch_id_ = -1;
					return true;
				}
				if(event.button.down && mouse_touch_id_ < 0 && video_rect.w > 0 && video_rect.h > 0)
				{
					// The finger goes down where the pointer is, also when it doesn't move afterwards
					float max_x = ps5_touchpad_ ? 1919.0f : 1920.0f;
					float max_y = ps5_touchpad_ ? 1079.0f : 942.0f;
					float nx = SDL_clamp((event.button.x - video_rect.x) / video_rect.w, 0.0f, 1.0f);
					float ny = SDL_clamp((event.button.y - video_rect.y) / video_rect.h, 0.0f, 1.0f);
					mouse_touch_id_ = chiaki_controller_state_start_touch(&state_, (uint16_t)(nx * max_x), (uint16_t)(ny * max_y));
					return mouse_touch_id_ >= 0;
				}
				return false;
			}
			// Any other button clicks the touchpad
			if(event.button.down)
				state_.buttons |= CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;
			else
				state_.buttons &= ~CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;
			return true;
		}
		case SDL_EVENT_MOUSE_MOTION:
		{
			if(!mouse_touchpad_ || event.motion.which == SDL_TOUCH_MOUSEID)
				return false;
			if(!(event.motion.state & SDL_BUTTON_LMASK) || video_rect.w <= 0 || video_rect.h <= 0)
				return false;
			float max_x = ps5_touchpad_ ? 1919.0f : 1920.0f;
			float max_y = ps5_touchpad_ ? 1079.0f : 942.0f;
			float nx = SDL_clamp((event.motion.x - video_rect.x) / video_rect.w, 0.0f, 1.0f);
			float ny = SDL_clamp((event.motion.y - video_rect.y) / video_rect.h, 0.0f, 1.0f);
			uint16_t x = (uint16_t)(nx * max_x);
			uint16_t y = (uint16_t)(ny * max_y);
			if(mouse_touch_id_ >= 0)
				chiaki_controller_state_set_touch_pos(&state_, (uint8_t)mouse_touch_id_, x, y);
			else
				mouse_touch_id_ = chiaki_controller_state_start_touch(&state_, x, y);
			return true;
		}
		case SDL_EVENT_WINDOW_FOCUS_LOST:
		{
			// Key releases won't reach us any more; don't leave anything held down
			ChiakiControllerState idle;
			chiaki_controller_state_set_idle(&idle);
			bool changed = !chiaki_controller_state_equals(&state_, &idle);
			reset();
			return changed;
		}
		default:
			return false;
	}
}

// --- DeviceMotion ----------------------------------------------------------

DeviceMotion::~DeviceMotion()
{
	close();
}

void DeviceMotion::close()
{
	if(accel_)
		SDL_CloseSensor(accel_);
	if(gyro_)
		SDL_CloseSensor(gyro_);
	accel_ = gyro_ = nullptr;
}

void DeviceMotion::set_enabled(bool enabled)
{
	if(enabled == enabled_)
		return;
	enabled_ = enabled;
	close();
	chiaki_controller_state_set_idle(&state_);
	motion_.reset_all();
	if(!enabled)
		return;
	int count = 0;
	SDL_SensorID *ids = SDL_GetSensors(&count);
	for(int i = 0; ids && i < count; i++)
	{
		SDL_SensorType type = SDL_GetSensorTypeForID(ids[i]);
		if(type == SDL_SENSOR_ACCEL && !accel_)
			accel_ = SDL_OpenSensor(ids[i]);
		else if(type == SDL_SENSOR_GYRO && !gyro_)
			gyro_ = SDL_OpenSensor(ids[i]);
	}
	SDL_free(ids);
	if(accel_ && gyro_)
		LOGI("Using this device's motion sensors for the controller");
	else
		close(); // orientation needs both
}

void DeviceMotion::remap(SDL_DisplayOrientation orientation, const float in[3], float out[3])
{
	// First into screen space: x to the right of the picture, y to its top, z out of the screen
	float sx = in[0], sy = in[1], sz = in[2];
	switch(orientation)
	{
		case SDL_ORIENTATION_LANDSCAPE:
			sx = -in[1];
			sy = in[0];
			break;
		case SDL_ORIENTATION_LANDSCAPE_FLIPPED:
			sx = in[1];
			sy = -in[0];
			break;
		case SDL_ORIENTATION_PORTRAIT_FLIPPED:
			sx = -in[0];
			sy = -in[1];
			break;
		default:
			break;
	}
	// A controller's "up" comes out of its face, which for a phone is the screen
	out[0] = sx;
	out[1] = sz;
	out[2] = -sy;
}

bool DeviceMotion::handle_event(const SDL_Event &event)
{
	if(event.type != SDL_EVENT_SENSOR_UPDATE || !enabled_ || !accel_ || !gyro_)
		return false;
	bool is_accel = event.sensor.which == SDL_GetSensorID(accel_);
	bool is_gyro = event.sensor.which == SDL_GetSensorID(gyro_);
	if(!is_accel && !is_gyro)
		return false;
	SDL_DisplayOrientation orientation = SDL_GetCurrentDisplayOrientation(SDL_GetPrimaryDisplay());
	float v[3];
	remap(orientation, event.sensor.data, v);
	Uint64 ns = event.sensor.sensor_timestamp ? event.sensor.sensor_timestamp : event.sensor.timestamp;
	uint32_t timestamp_us = (uint32_t)(ns / 1000);
	if(is_accel)
		motion_.accel(v[0] / SDL_STANDARD_GRAVITY, v[1] / SDL_STANDARD_GRAVITY, v[2] / SDL_STANDARD_GRAVITY, timestamp_us, state_);
	else
		motion_.gyro(v[0], v[1], v[2], timestamp_us, state_);
	return true;
}

} // namespace fp
