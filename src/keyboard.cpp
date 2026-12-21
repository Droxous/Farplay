// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "keyboard.h"
#include "log.h"

#include <algorithm>
#include <cmath>

namespace fp {

namespace {
// Mouse movement is looked at in slices of this length: long enough to even out how
// irregularly the events arrive, short enough not to be felt
const Uint64 kMouseSliceMs = 8;
} // namespace

void KeyboardInput::reset()
{
	chiaki_controller_state_set_idle(&state_);
	held_keys_.clear();
	held_mouse_ = 0;
	mouse_touch_id_ = -1;
	mouse_dx_ = mouse_dy_ = 0;
	prev_dx_ = prev_dy_ = prev_dt_ms_ = 0;
	mouse_window_start_ms_ = 0;
	stick_x_ = stick_y_ = 0;
	camera_driving_ = false;
}

void KeyboardInput::set_key_map(const std::map<int, PadInput> &map)
{
	if(map == key_map_)
		return;
	key_map_ = map;
	rebuild();
}

void KeyboardInput::rebuild()
{
	state_.buttons = 0;
	state_.l2_state = state_.r2_state = 0;
	state_.left_x = state_.left_y = 0;
	int16_t camera_x = state_.right_x, camera_y = state_.right_y;
	state_.right_x = state_.right_y = 0;
	// In the order they were pressed: of two opposite directions the newer one counts, and
	// letting go of it goes back to the older one
	for(int key : held_keys_)
	{
		auto it = key_map_.find(key);
		if(it != key_map_.end())
			apply(state_, it->second, true);
	}
	if(camera_driving_)
	{
		state_.right_x = camera_x;
		state_.right_y = camera_y;
	}
	auto mouse = [this](int button) { return (held_mouse_ & (1u << button)) != 0; };
	if(mouse_mode_ == MouseMode::Camera)
	{
		// The usual layout of shooters: fire, aim, and a click of the stick
		if(mouse(SDL_BUTTON_LEFT))
			state_.r2_state = 0xff;
		if(mouse(SDL_BUTTON_RIGHT))
			state_.l2_state = 0xff;
		if(mouse(SDL_BUTTON_MIDDLE))
			apply(state_, PadInput::R3, true);
		if(mouse(SDL_BUTTON_X1) || mouse(SDL_BUTTON_X2))
			apply(state_, PadInput::Touchpad, true);
	}
	else if(mouse_mode_ == MouseMode::Touchpad && (held_mouse_ & ~(1u << SDL_BUTTON_LEFT)) != 0)
		// Any button but the left one clicks the touchpad
		apply(state_, PadInput::Touchpad, true);
}

void KeyboardInput::set_mouse_mode(MouseMode mode)
{
	if(mode == mouse_mode_)
		return;
	mouse_mode_ = mode;
	// Nothing the previous mode was holding may stay held
	if(mouse_touch_id_ >= 0)
		chiaki_controller_state_stop_touch(&state_, (uint8_t)mouse_touch_id_);
	mouse_touch_id_ = -1;
	held_mouse_ = 0;
	mouse_dx_ = mouse_dy_ = 0;
	prev_dx_ = prev_dy_ = prev_dt_ms_ = 0;
	stick_x_ = stick_y_ = 0;
	camera_driving_ = false;
	rebuild();
}

void KeyboardInput::mouse_to_stick(float dx, float dy, float dt_ms, int sensitivity_percent, float &x, float &y)
{
	x = y = 0;
	float length = std::sqrt(dx * dx + dy * dy);
	if(dt_ms <= 0 || length <= 0)
		return;
	// At 100% the stick is fully tilted at about 2.5 counts per millisecond
	float tilt = (length / dt_ms) * ((float)sensitivity_percent / 100.0f) / 2.5f;
	// Games ignore small tilts. Start above the usual dead zone, so that slow, precise
	// movements of the mouse still move the camera.
	const float dead_zone = 0.22f;
	tilt = std::min(1.0f, dead_zone + tilt * (1.0f - dead_zone));
	x = dx / length * tilt;
	y = dy / length * tilt;
}

bool KeyboardInput::tick(Uint64 now_ms)
{
	if(mouse_mode_ != MouseMode::Camera)
		return false;
	if(mouse_window_start_ms_ == 0)
		mouse_window_start_ms_ = now_ms;
	Uint64 elapsed = now_ms - mouse_window_start_ms_;
	if(elapsed < kMouseSliceMs)
		return false;
	float target_x = 0, target_y = 0;
	// After a pause (menu open, window in the background) old movement doesn't count
	bool fresh = elapsed < 100;
	// Speed is measured over this slice and the one before: a mouse that reports 125 times
	// a second puts none, one or two reports into a slice, which would otherwise shake the stick
	if(fresh)
		mouse_to_stick(mouse_dx_ + prev_dx_, mouse_dy_ + prev_dy_, (float)elapsed + prev_dt_ms_,
				mouse_sensitivity_, target_x, target_y);
	prev_dx_ = fresh ? mouse_dx_ : 0;
	prev_dy_ = fresh ? mouse_dy_ : 0;
	prev_dt_ms_ = fresh ? (float)elapsed : 0;
	mouse_dx_ = mouse_dy_ = 0;
	mouse_window_start_ms_ = now_ms;

	// A little smoothing takes the jitter out without adding noticeable delay
	stick_x_ = stick_x_ * 0.35f + target_x * 0.65f;
	stick_y_ = stick_y_ * 0.35f + target_y * 0.65f;
	if(target_x == 0 && target_y == 0 && std::fabs(stick_x_) < 0.08f && std::fabs(stick_y_) < 0.08f)
		stick_x_ = stick_y_ = 0;

	bool moving = stick_x_ != 0 || stick_y_ != 0;
	if(!moving && !camera_driving_)
		return false; // the stick stays with the keys bound to it
	int16_t x = (int16_t)(stick_x_ * 32767.0f);
	int16_t y = (int16_t)(stick_y_ * 32767.0f);
	bool changed = x != state_.right_x || y != state_.right_y;
	state_.right_x = x;
	state_.right_y = y;
	camera_driving_ = moving;
	if(!moving)
	{
		// The stick goes back to the keys bound to it, should any be held
		rebuild();
		changed = changed || state_.right_x != x || state_.right_y != y;
	}
	return changed;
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
			const int key = (int)event.key.scancode;
			auto held = std::find(held_keys_.begin(), held_keys_.end(), key);
			if(event.key.down == (held != held_keys_.end()))
				return false;
			if(event.key.down)
				held_keys_.push_back(key);
			else
				held_keys_.erase(held);
			if(key_map_.find(key) == key_map_.end())
				return false;
			rebuild();
			return true;
		}
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
		{
			// Touches arrive as their own events; don't also treat their emulated mouse as one
			if(mouse_mode_ == MouseMode::Off || event.button.which == SDL_TOUCH_MOUSEID)
				return false;
			if(event.button.button < 1 || event.button.button > SDL_BUTTON_X2)
				return false;
			const uint32_t bit = 1u << event.button.button;
			held_mouse_ = event.button.down ? held_mouse_ | bit : held_mouse_ & ~bit;
			if(mouse_mode_ == MouseMode::Camera)
			{
				rebuild();
				return true;
			}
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
			rebuild();
			return true;
		}
		case SDL_EVENT_MOUSE_MOTION:
		{
			if(mouse_mode_ == MouseMode::Off || event.motion.which == SDL_TOUCH_MOUSEID)
				return false;
			if(mouse_mode_ == MouseMode::Camera)
			{
				// Collected here, turned into a stick position by tick()
				mouse_dx_ += event.motion.xrel;
				mouse_dy_ += event.motion.yrel;
				return false;
			}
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

void DeviceMotion::remap(SDL_DisplayOrientation orientation, const float in[3], float out[3], SDL_DisplayOrientation natural)
{
	if(natural == SDL_ORIENTATION_LANDSCAPE)
	{
		// The orientation is given as for a phone. Seen from the way this device is naturally
		// held it is a quarter turn less.
		switch(orientation)
		{
			case SDL_ORIENTATION_LANDSCAPE: orientation = SDL_ORIENTATION_PORTRAIT; break;
			case SDL_ORIENTATION_PORTRAIT_FLIPPED: orientation = SDL_ORIENTATION_LANDSCAPE; break;
			case SDL_ORIENTATION_LANDSCAPE_FLIPPED: orientation = SDL_ORIENTATION_PORTRAIT_FLIPPED; break;
			case SDL_ORIENTATION_PORTRAIT: orientation = SDL_ORIENTATION_LANDSCAPE_FLIPPED; break;
			default: break;
		}
	}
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
#ifdef __ANDROID__
	SDL_DisplayOrientation natural = SDL_GetNaturalDisplayOrientation(SDL_GetPrimaryDisplay());
#else
	// Apple's sensors always count from the device held upright
	SDL_DisplayOrientation natural = SDL_ORIENTATION_PORTRAIT;
#endif
	remap(orientation, event.sensor.data, v, natural);
	Uint64 ns = event.sensor.sensor_timestamp ? event.sensor.sensor_timestamp : event.sensor.timestamp;
	uint32_t timestamp_us = (uint32_t)(ns / 1000);
	if(is_accel)
		motion_.accel(v[0] / SDL_STANDARD_GRAVITY, v[1] / SDL_STANDARD_GRAVITY, v[2] / SDL_STANDARD_GRAVITY, timestamp_us, state_);
	else
		motion_.gyro(v[0], v[1], v[2], timestamp_us, state_);
	return true;
}

} // namespace fp
