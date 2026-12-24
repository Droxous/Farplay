// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "gamepads.h"
#include "input_thread.h"
#include "log.h"

#include <cmath>
#include <algorithm>
#include <cstring>
#include <utility>

namespace fp {

namespace {

constexpr float kPS5TouchpadMaxX = 1919.0f;
constexpr float kPS5TouchpadMaxY = 1079.0f;
constexpr float kPS4TouchpadMaxX = 1920.0f;
constexpr float kPS4TouchpadMaxY = 942.0f;
constexpr uint16_t kUsbVendorSony = 0x054c;
constexpr uint16_t kUsbProductDualSense = 0x0ce6;
constexpr uint16_t kUsbProductDualSenseEdge = 0x0df2;
constexpr Uint32 kRumbleDurationMs = 5000;

} // namespace

void apply_radial_deadzone(int16_t &x, int16_t &y, float deadzone)
{
	if(deadzone <= 0.0f)
		return;
	float fx = (float)x / 32767.0f;
	float fy = (float)y / 32767.0f;
	float magnitude = std::sqrt(fx * fx + fy * fy);
	if(magnitude <= deadzone)
	{
		x = y = 0;
		return;
	}
	float scaled = (magnitude - deadzone) / (1.0f - deadzone);
	if(scaled > 1.0f)
		scaled = 1.0f;
	float factor = scaled / magnitude;
	x = (int16_t)SDL_clamp(fx * factor * 32767.0f, -32767.0f, 32767.0f);
	y = (int16_t)SDL_clamp(fy * factor * 32767.0f, -32767.0f, 32767.0f);
}

uint32_t pad_input_button(PadInput input)
{
	switch(input)
	{
		case PadInput::Cross: return CHIAKI_CONTROLLER_BUTTON_CROSS;
		case PadInput::Circle: return CHIAKI_CONTROLLER_BUTTON_MOON;
		case PadInput::Square: return CHIAKI_CONTROLLER_BUTTON_BOX;
		case PadInput::Triangle: return CHIAKI_CONTROLLER_BUTTON_PYRAMID;
		case PadInput::DpadUp: return CHIAKI_CONTROLLER_BUTTON_DPAD_UP;
		case PadInput::DpadDown: return CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN;
		case PadInput::DpadLeft: return CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT;
		case PadInput::DpadRight: return CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT;
		case PadInput::L1: return CHIAKI_CONTROLLER_BUTTON_L1;
		case PadInput::R1: return CHIAKI_CONTROLLER_BUTTON_R1;
		case PadInput::L3: return CHIAKI_CONTROLLER_BUTTON_L3;
		case PadInput::R3: return CHIAKI_CONTROLLER_BUTTON_R3;
		case PadInput::Options: return CHIAKI_CONTROLLER_BUTTON_OPTIONS;
		case PadInput::Create: return CHIAKI_CONTROLLER_BUTTON_SHARE;
		case PadInput::Touchpad: return CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;
		case PadInput::PS: return CHIAKI_CONTROLLER_BUTTON_PS;
		default: return 0;
	}
}

int pad_source_from_sdl(int sdl_gamepad_button)
{
	switch(sdl_gamepad_button)
	{
		case SDL_GAMEPAD_BUTTON_SOUTH: return (int)PadSource::South;
		case SDL_GAMEPAD_BUTTON_EAST: return (int)PadSource::East;
		case SDL_GAMEPAD_BUTTON_WEST: return (int)PadSource::West;
		case SDL_GAMEPAD_BUTTON_NORTH: return (int)PadSource::North;
		case SDL_GAMEPAD_BUTTON_DPAD_UP: return (int)PadSource::DpadUp;
		case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return (int)PadSource::DpadDown;
		case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return (int)PadSource::DpadLeft;
		case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return (int)PadSource::DpadRight;
		case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return (int)PadSource::LeftShoulder;
		case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return (int)PadSource::RightShoulder;
		case SDL_GAMEPAD_BUTTON_LEFT_STICK: return (int)PadSource::LeftStick;
		case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return (int)PadSource::RightStick;
		case SDL_GAMEPAD_BUTTON_START: return (int)PadSource::Start;
		case SDL_GAMEPAD_BUTTON_BACK: return (int)PadSource::Back;
		case SDL_GAMEPAD_BUTTON_GUIDE: return (int)PadSource::Guide;
		case SDL_GAMEPAD_BUTTON_TOUCHPAD: return (int)PadSource::Touchpad;
		case SDL_GAMEPAD_BUTTON_MISC1: return (int)PadSource::Misc;
		case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1: return (int)PadSource::PaddleRight1;
		case SDL_GAMEPAD_BUTTON_LEFT_PADDLE1: return (int)PadSource::PaddleLeft1;
		case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2: return (int)PadSource::PaddleRight2;
		case SDL_GAMEPAD_BUTTON_LEFT_PADDLE2: return (int)PadSource::PaddleLeft2;
		default: return -1;
	}
}

Gamepads::Options::Options()
{
	for(int i = 0; i < (int)PadSource::Count; i++)
		map[i] = default_pad_target((PadSource)i);
}

void Gamepads::set_options(const Options &options)
{
	InputLock lock;
	const bool triggers_before = triggers_on();
	options_ = options;
	changes_++;
	for(auto &pad : pads_)
	{
		// Buttons that are held right now follow the new assignment
		rebuild_buttons(*pad);
		// The triggers of the controller would stay stiff otherwise
		if(streaming_ && triggers_on() != triggers_before)
			apply_triggers(*pad);
	}
}

void Gamepads::rebuild_buttons(Pad &pad) const
{
	// A trigger given a button's job presses it from this far in
	const uint8_t trigger_as_button = 0x50;
	uint32_t buttons = 0;
	uint8_t l2 = 0, r2 = 0;
	for(int i = 0; i < (int)PadSource::Count; i++)
	{
		int target = options_.map[i];
		if(target < 0 || target >= kPadInputButtonCount)
			continue;
		bool analog = i == (int)PadSource::LeftTrigger || i == (int)PadSource::RightTrigger;
		uint8_t value = analog ? pad.triggers[i == (int)PadSource::LeftTrigger ? 0 : 1]
			: ((pad.held >> i) & 1) ? 0xff : 0;
		if(value == 0)
			continue;
		if(target == (int)PadInput::L2)
			l2 = SDL_max(l2, value);
		else if(target == (int)PadInput::R2)
			r2 = SDL_max(r2, value);
		else if(!analog || value >= trigger_as_button)
			buttons |= pad_input_button((PadInput)target);
	}
	pad.state.buttons = buttons;
	pad.state.l2_state = l2;
	pad.state.r2_state = r2;
}

Gamepads::~Gamepads()
{
	InputLock lock;
	clear_effects();
	for(auto &pad : pads_)
		SDL_CloseGamepad(pad->gamepad);
}

Gamepads::Pad *Gamepads::find(SDL_JoystickID id)
{
	for(auto &pad : pads_)
		if(pad->id == id)
			return pad.get();
	return nullptr;
}

const Gamepads::Pad *Gamepads::find(SDL_JoystickID id) const
{
	return const_cast<Gamepads *>(this)->find(id);
}

void Gamepads::note_used(const Pad &pad)
{
	used_last_ = pad.id;
	plays_without_haptics_ = !pad.feels_haptics;
}

void Gamepads::enable_sensors(Pad &pad, bool enabled)
{
	for(SDL_SensorType type : {SDL_SENSOR_ACCEL, SDL_SENSOR_GYRO})
	{
		if(SDL_GamepadHasSensor(pad.gamepad, type))
			SDL_SetGamepadSensorEnabled(pad.gamepad, type, enabled);
	}
}

void Gamepads::add(SDL_JoystickID id)
{
	if(find(id))
		return;
	SDL_Gamepad *gamepad = SDL_OpenGamepad(id);
	if(!gamepad)
	{
		LOGW("Could not open controller: %s", SDL_GetError());
		return;
	}
	auto pad = std::make_unique<Pad>();
	pad->id = id;
	pad->gamepad = gamepad;
	chiaki_controller_state_set_idle(&pad->state);
	uint16_t vendor = SDL_GetGamepadVendor(gamepad);
	uint16_t product = SDL_GetGamepadProduct(gamepad);
	pad->dualsense = vendor == kUsbVendorSony && product == kUsbProductDualSense;
	pad->dualsense_edge = vendor == kUsbVendorSony && product == kUsbProductDualSenseEdge;
	pad->feels_haptics = pad->is_dualsense() && SDL_GetGamepadConnectionState(gamepad) != SDL_JOYSTICK_CONNECTION_WIRELESS;
	pad->firmware = SDL_GetGamepadFirmwareVersion(gamepad);
	const char *name = SDL_GetGamepadName(gamepad);
	LOGI("Controller connected: %s (%04x:%04x)%s", name ? name : "unknown", vendor, product,
		pad->is_dualsense() ? " [DualSense features available]" : "");
	if(streaming_)
	{
		// It may be one that ran empty or was out of reach for a moment
		enable_sensors(*pad, true);
		if(led_known_)
			SDL_SetGamepadLED(gamepad, led_[0], led_[1], led_[2]);
		if(player_index_ >= 0)
			SDL_SetGamepadPlayerIndex(gamepad, player_index_);
		if(triggers_on())
			apply_triggers(*pad);
		if(mic_muted_ >= 0)
			apply_mic_led(*pad);
	}
	pads_.push_back(std::move(pad));
}

void Gamepads::remove(SDL_JoystickID id)
{
	for(auto it = pads_.begin(); it != pads_.end(); ++it)
	{
		if((*it)->id == id)
		{
			const char *name = SDL_GetGamepadName((*it)->gamepad);
			LOGI("Controller disconnected: %s", name ? name : "unknown");
			SDL_CloseGamepad((*it)->gamepad);
			pads_.erase(it);
			if(used_last_ == id)
			{
				used_last_ = 0;
				plays_without_haptics_ = false;
			}
			return;
		}
	}
}

void Gamepads::set_streaming(bool streaming)
{
	InputLock lock;
	if(streaming_ == streaming)
		return;
	streaming_ = streaming;
	changes_++;
	for(auto &pad : pads_)
	{
		enable_sensors(*pad, streaming);
		if(streaming)
		{
			// Forget anything held from before the stream started
			chiaki_controller_state_set_idle(&pad->state);
			pad->held = 0;
			pad->triggers[0] = pad->triggers[1] = 0;
			pad->touches.clear();
			pad->motion.reset_all();
		}
	}
	if(!streaming)
		clear_effects();
}

int Gamepads::count() const
{
	InputLock lock;
	return (int)pads_.size();
}

void Gamepads::set_rumble_scale(float scale)
{
	InputLock lock;
	console_rumble_scale_ = scale;
}

void Gamepads::set_dualsense_intensity(uint8_t value)
{
	InputLock lock;
	dualsense_intensity_ = value;
}

void Gamepads::rest_motion()
{
	InputLock lock;
	for(auto &pad : pads_)
	{
		if(pad->state.gyro_x == 0 && pad->state.gyro_y == 0 && pad->state.gyro_z == 0)
			continue;
		pad->state.gyro_x = pad->state.gyro_y = pad->state.gyro_z = 0;
		changes_++;
	}
}

bool Gamepads::handle_event(const SDL_Event &event)
{
	if(event.type < SDL_EVENT_GAMEPAD_AXIS_MOTION || event.type > SDL_EVENT_GAMEPAD_STEAM_HANDLE_UPDATED)
		return false;
	InputLock lock;
	if(!apply_event(event))
		return false;
	changes_++;
	return true;
}

bool Gamepads::apply_event(const SDL_Event &event)
{
	switch(event.type)
	{
		case SDL_EVENT_GAMEPAD_ADDED:
			add(event.gdevice.which);
			return true;
		case SDL_EVENT_GAMEPAD_REMOVED:
			remove(event.gdevice.which);
			return true;
		case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
		case SDL_EVENT_GAMEPAD_BUTTON_UP:
		{
			Pad *pad = find(event.gbutton.which);
			if(!pad)
				return false;
			int source = pad_source_from_sdl(event.gbutton.button);
			if(source < 0)
				return false;
			if(event.gbutton.down)
			{
				pad->held |= 1u << source;
				note_used(*pad);
			}
			else
				pad->held &= ~(1u << source);
			rebuild_buttons(*pad);
			return true;
		}
		case SDL_EVENT_GAMEPAD_AXIS_MOTION:
		{
			Pad *pad = find(event.gaxis.which);
			if(!pad)
				return false;
			// Far enough that it isn't a stick that rests a little off its centre
			if(event.gaxis.value > 8192 || event.gaxis.value < -8192)
				note_used(*pad);
			switch(event.gaxis.axis)
			{
				case SDL_GAMEPAD_AXIS_LEFT_TRIGGER:
					pad->triggers[0] = (uint8_t)(SDL_max(event.gaxis.value, 0) >> 7);
					rebuild_buttons(*pad);
					break;
				case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER:
					pad->triggers[1] = (uint8_t)(SDL_max(event.gaxis.value, 0) >> 7);
					rebuild_buttons(*pad);
					break;
				case SDL_GAMEPAD_AXIS_LEFTX: pad->state.left_x = event.gaxis.value; break;
				case SDL_GAMEPAD_AXIS_LEFTY: pad->state.left_y = event.gaxis.value; break;
				case SDL_GAMEPAD_AXIS_RIGHTX: pad->state.right_x = event.gaxis.value; break;
				case SDL_GAMEPAD_AXIS_RIGHTY: pad->state.right_y = event.gaxis.value; break;
				default: return false;
			}
			return true;
		}
		case SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN:
		case SDL_EVENT_GAMEPAD_TOUCHPAD_MOTION:
		case SDL_EVENT_GAMEPAD_TOUCHPAD_UP:
		{
			Pad *pad = find(event.gtouchpad.which);
			if(!pad)
				return false;
			auto key = std::make_pair((int)event.gtouchpad.touchpad, (int)event.gtouchpad.finger);
			float max_x = options_.ps5_touchpad ? kPS5TouchpadMaxX : kPS4TouchpadMaxX;
			float max_y = options_.ps5_touchpad ? kPS5TouchpadMaxY : kPS4TouchpadMaxY;
			uint16_t x = (uint16_t)(SDL_clamp(event.gtouchpad.x, 0.0f, 1.0f) * max_x);
			uint16_t y = (uint16_t)(SDL_clamp(event.gtouchpad.y, 0.0f, 1.0f) * max_y);
			auto it = pad->touches.find(key);
			if(event.type == SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN)
			{
				if(it != pad->touches.end() || pad->touches.size() >= CHIAKI_CONTROLLER_TOUCHES_MAX)
					return false;
				int8_t id = chiaki_controller_state_start_touch(&pad->state, x, y);
				if(id < 0)
					return false;
				pad->touches[key] = (uint8_t)id;
				note_used(*pad);
			}
			else if(it == pad->touches.end())
				return false;
			else if(event.type == SDL_EVENT_GAMEPAD_TOUCHPAD_MOTION)
				chiaki_controller_state_set_touch_pos(&pad->state, it->second, x, y);
			else
			{
				chiaki_controller_state_stop_touch(&pad->state, it->second);
				pad->touches.erase(it);
			}
			return true;
		}
		case SDL_EVENT_GAMEPAD_SENSOR_UPDATE:
		{
			Pad *pad = find(event.gsensor.which);
			if(!pad || !streaming_)
				return false;
			Uint64 ns = event.gsensor.sensor_timestamp ? event.gsensor.sensor_timestamp : event.gsensor.timestamp;
			uint32_t timestamp_us = (uint32_t)(ns / 1000);
			const float *d = event.gsensor.data;
			if(event.gsensor.sensor == SDL_SENSOR_ACCEL)
				pad->motion.accel(d[0] / SDL_STANDARD_GRAVITY, d[1] / SDL_STANDARD_GRAVITY, d[2] / SDL_STANDARD_GRAVITY, timestamp_us, pad->state);
			else if(event.gsensor.sensor == SDL_SENSOR_GYRO)
				pad->motion.gyro(d[0], d[1], d[2], timestamp_us, pad->state);
			else
				return false;
			return true;
		}
		default:
			return false;
	}
}

ChiakiControllerState Gamepads::state() const
{
	InputLock lock;
	ChiakiControllerState out;
	chiaki_controller_state_set_idle(&out);
	float deadzone = (float)options_.stick_deadzone / 100.0f;
	for(const auto &pad : pads_)
	{
		ChiakiControllerState s = pad->state;
		apply_radial_deadzone(s.left_x, s.left_y, deadzone);
		apply_radial_deadzone(s.right_x, s.right_y, deadzone);
		if(options_.swap_sticks)
		{
			std::swap(s.left_x, s.right_x);
			std::swap(s.left_y, s.right_y);
		}
		ChiakiControllerState merged;
		chiaki_controller_state_or(&merged, &out, &s);
		out = merged;
	}
	// Two movements can't be added up like buttons: it is the one of the controller in
	// somebody's hands, not of another that lies on the table
	const Pad *moved = find(used_last_);
	if(!moved || !moved->motion.active())
	{
		moved = nullptr;
		for(const auto &pad : pads_)
			if(pad->motion.active())
			{
				moved = pad.get();
				break;
			}
	}
	if(moved)
	{
		const ChiakiControllerState &m = moved->state;
		out.gyro_x = m.gyro_x;
		out.gyro_y = m.gyro_y;
		out.gyro_z = m.gyro_z;
		out.accel_x = m.accel_x;
		out.accel_y = m.accel_y;
		out.accel_z = m.accel_z;
		out.orient_x = m.orient_x;
		out.orient_y = m.orient_y;
		out.orient_z = m.orient_z;
		out.orient_w = m.orient_w;
	}
	return out;
}

bool Gamepads::has_motion() const
{
	InputLock lock;
	for(const auto &pad : pads_)
		if(pad->motion.active())
			return true;
	return false;
}

std::vector<std::string> Gamepads::names() const
{
	InputLock lock;
	std::vector<std::string> out;
	for(const auto &pad : pads_)
	{
		const char *name = SDL_GetGamepadName(pad->gamepad);
		out.push_back(name ? name : "Controller");
	}
	return out;
}

bool Gamepads::has_dualsense() const
{
	InputLock lock;
	for(const auto &pad : pads_)
		if(pad->is_dualsense())
			return true;
	return false;
}

int Gamepads::battery_percent() const
{
	InputLock lock;
	int lowest = -1;
	for(const auto &pad : pads_)
	{
		int percent = -1;
		if(SDL_GetGamepadPowerInfo(pad->gamepad, &percent) != SDL_POWERSTATE_ON_BATTERY || percent < 0)
			continue;
		if(lowest < 0 || percent < lowest)
			lowest = percent;
	}
	return lowest;
}

DualSenseEffects Gamepads::dualsense_effects(const Pad &pad) const
{
	DualSenseEffects effects;
	memset(&effects, 0, sizeof(effects));
	const uint8_t left = pad.rumble[0], right = pad.rumble[1];
	if(!left && !right)
	{
		// Leaving the bits for rumble out ends it, and lets the haptics through again, which
		// they would keep away
		return effects;
	}
	if(!pad.dualsense_edge && pad.firmware != 0 && pad.firmware < 0x0224)
	{
		effects.enable_bits1 |= 0x01; // legacy rumble emulation
		effects.rumble_left = left >> 1;
		effects.rumble_right = right >> 1;
	}
	else
	{
		effects.enable_bits3 |= 0x04; // improved rumble emulation (firmware 2.24+)
		effects.rumble_left = left;
		effects.rumble_right = right;
	}
	effects.enable_bits1 |= 0x02; // rumble instead of audio haptics
	return effects;
}

void Gamepads::dualsense_rumble(Pad &pad, uint8_t left, uint8_t right)
{
	// Sent as a raw report so the console's haptic/trigger intensity setting rides along
	pad.rumble[0] = left;
	pad.rumble[1] = right;
	DualSenseEffects effects = dualsense_effects(pad);
	effects.unknown1[4] = dualsense_intensity_;
	effects.enable_bits2 |= 0x40; // apply the intensity setting
	SDL_SendGamepadEffect(pad.gamepad, &effects, sizeof(effects));
}

void Gamepads::resume_rumble(Pad &pad)
{
	// SDL's own report for the lights knows nothing of it
	if(pad.rumble[0] || pad.rumble[1])
		dualsense_rumble(pad, pad.rumble[0], pad.rumble[1]);
}

void Gamepads::rumble(uint8_t left, uint8_t right, bool plain_only)
{
	InputLock lock;
	float user_scale = (float)options_.rumble_strength / 100.0f;
	for(auto &pad : pads_)
	{
		if(plain_only && pad->feels_haptics)
			continue;
		if(pad->is_dualsense())
		{
			// The pad applies the console's intensity itself
			dualsense_rumble(*pad, (uint8_t)((float)left * user_scale), (uint8_t)((float)right * user_scale));
		}
		else
		{
			float scale = user_scale * console_rumble_scale_;
			Uint16 low = (Uint16)SDL_clamp((float)left * 257.0f * scale, 0.0f, 65535.0f);
			Uint16 high = (Uint16)SDL_clamp((float)right * 257.0f * scale, 0.0f, 65535.0f);
			SDL_RumbleGamepad(pad->gamepad, low, high, kRumbleDurationMs);
		}
	}
}

void Gamepads::set_led(uint8_t r, uint8_t g, uint8_t b)
{
	InputLock lock;
	led_known_ = true;
	led_ = {r, g, b};
	for(auto &pad : pads_)
	{
		SDL_SetGamepadLED(pad->gamepad, r, g, b);
		resume_rumble(*pad);
	}
}

void Gamepads::set_player_index(int index)
{
	InputLock lock;
	player_index_ = index;
	for(auto &pad : pads_)
	{
		SDL_SetGamepadPlayerIndex(pad->gamepad, index);
		resume_rumble(*pad);
	}
}

void Gamepads::set_trigger_effects(uint8_t type_left, const uint8_t *left, uint8_t type_right, const uint8_t *right)
{
	InputLock lock;
	trigger_left_.type = type_left;
	std::copy(left, left + 10, trigger_left_.data.begin());
	trigger_right_.type = type_right;
	std::copy(right, right + 10, trigger_right_.data.begin());
	if(!triggers_on())
		return;
	for(auto &pad : pads_)
		apply_triggers(*pad);
}

void Gamepads::set_console_triggers(bool on)
{
	InputLock lock;
	const bool before = triggers_on();
	console_triggers_ = on;
	if(triggers_on() == before)
		return;
	for(auto &pad : pads_)
		apply_triggers(*pad);
}

void Gamepads::apply_triggers(Pad &pad)
{
	if(!pad.is_dualsense())
		return;
	const TriggerEffect none;
	const TriggerEffect &left = triggers_on() ? trigger_left_ : none;
	const TriggerEffect &right = triggers_on() ? trigger_right_ : none;
	DualSenseEffects effects = dualsense_effects(pad);
	effects.unknown1[4] = dualsense_intensity_;
	effects.enable_bits2 |= 0x40;
	effects.enable_bits1 |= 0x04 | 0x08; // left and right trigger
	effects.left_trigger_effect[0] = left.type;
	memcpy(effects.left_trigger_effect + 1, left.data.data(), left.data.size());
	effects.right_trigger_effect[0] = right.type;
	memcpy(effects.right_trigger_effect + 1, right.data.data(), right.data.size());
	SDL_SendGamepadEffect(pad.gamepad, &effects, sizeof(effects));
}

void Gamepads::set_mic_led(bool muted)
{
	InputLock lock;
	mic_muted_ = muted ? 1 : 0;
	for(auto &pad : pads_)
		apply_mic_led(*pad);
}

void Gamepads::apply_mic_led(Pad &pad)
{
	if(!pad.is_dualsense())
		return;
	const bool muted = mic_muted_ == 1;
	DualSenseEffects effects = dualsense_effects(pad);
	effects.enable_bits2 |= 0x01 | 0x02; // mic light and mic mute
	effects.mic_light_mode = muted ? 0x01 : 0x00;
	effects.audio_mute_bits = muted ? 0x08 : 0x00;
	SDL_SendGamepadEffect(pad.gamepad, &effects, sizeof(effects));
}

void Gamepads::recenter_motion()
{
	InputLock lock;
	changes_++;
	for(auto &pad : pads_)
		pad->motion.recenter(pad->state);
}

void Gamepads::clear_effects()
{
	InputLock lock;
	trigger_left_ = trigger_right_ = TriggerEffect();
	console_triggers_ = true;
	led_known_ = false;
	player_index_ = -1;
	const bool mic_told = mic_muted_ >= 0;
	mic_muted_ = -1;
	// The console only mentions these when they aren't at their usual values
	console_rumble_scale_ = 1.0f;
	dualsense_intensity_ = 0;
	const uint8_t none[10] = {0};
	for(auto &pad : pads_)
	{
		// Or the next report, for the lights of the next stream, would start it again
		pad->rumble[0] = pad->rumble[1] = 0;
		SDL_RumbleGamepad(pad->gamepad, 0, 0, 0);
		if(pad->is_dualsense())
		{
			DualSenseEffects effects;
			memset(&effects, 0, sizeof(effects));
			effects.enable_bits1 |= 0x04 | 0x08;
			effects.left_trigger_effect[0] = 0x05; // "off" effect
			memcpy(effects.left_trigger_effect + 1, none, 10);
			effects.right_trigger_effect[0] = 0x05;
			memcpy(effects.right_trigger_effect + 1, none, 10);
			effects.enable_bits2 |= 0x40; // the controller keeps the intensity it was told last
			effects.unknown1[4] = 0;
			if(mic_told)
				effects.enable_bits2 |= 0x01 | 0x02; // its light, and its own microphone's mute: both off
			SDL_SendGamepadEffect(pad->gamepad, &effects, sizeof(effects));
		}
	}
}

} // namespace fp
