// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "settings.h"
#include "log.h"
#include "util.h"

#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>

using nlohmann::json;

namespace fp {

std::string RegisteredHost::mac_string() const
{
	return format_mac(mac.data());
}

int VideoSettings::default_bitrate() const
{
	switch(resolution)
	{
		case 360: return 2000;
		case 540: return 6000;
		case 720: return 10000;
		default: return 15000;
	}
}

ChiakiConnectVideoProfile VideoSettings::to_profile(bool ps5) const
{
	ChiakiVideoResolutionPreset preset = CHIAKI_VIDEO_RESOLUTION_PRESET_1080p;
	switch(resolution)
	{
		case 360: preset = CHIAKI_VIDEO_RESOLUTION_PRESET_360p; break;
		case 540: preset = CHIAKI_VIDEO_RESOLUTION_PRESET_540p; break;
		case 720: preset = CHIAKI_VIDEO_RESOLUTION_PRESET_720p; break;
		default: break;
	}
	ChiakiConnectVideoProfile profile{};
	chiaki_connect_video_profile_preset(&profile, preset,
		fps == 30 ? CHIAKI_VIDEO_FPS_PRESET_30 : CHIAKI_VIDEO_FPS_PRESET_60);
	if(bitrate > 0)
		profile.bitrate = (unsigned int)std::clamp(bitrate, 1000, 99999);
	// Only the PS5 can encode HEVC
	profile.codec = ps5 ? codec : CHIAKI_CODEC_H264;
	return profile;
}

namespace {

struct PadInputInfo
{
	const char *id;
	const char *name;
};

const PadInputInfo kPadInputs[(int)PadInput::Count] = {
	{"cross", "Cross"},
	{"circle", "Circle"},
	{"square", "Square"},
	{"triangle", "Triangle"},
	{"dpad_up", "D-pad up"},
	{"dpad_down", "D-pad down"},
	{"dpad_left", "D-pad left"},
	{"dpad_right", "D-pad right"},
	{"l1", "L1"},
	{"r1", "R1"},
	{"l2", "L2"},
	{"r2", "R2"},
	{"l3", "L3"},
	{"r3", "R3"},
	{"options", "Options"},
	{"create", "Create"},
	{"touchpad", "Touchpad click"},
	{"ps", "PS button"},
	{"ls_up", "Left stick up"},
	{"ls_down", "Left stick down"},
	{"ls_left", "Left stick left"},
	{"ls_right", "Left stick right"},
	{"rs_up", "Right stick up"},
	{"rs_down", "Right stick down"},
	{"rs_left", "Right stick left"},
	{"rs_right", "Right stick right"},
};

struct PadSourceInfo
{
	const char *id;
	const char *name;
	int target;
};

const PadSourceInfo kPadSources[(int)PadSource::Count] = {
	{"south", "Bottom button (Cross, A)", (int)PadInput::Cross},
	{"east", "Right button (Circle, B)", (int)PadInput::Circle},
	{"west", "Left button (Square, X)", (int)PadInput::Square},
	{"north", "Top button (Triangle, Y)", (int)PadInput::Triangle},
	{"dpad_up", "D-pad up", (int)PadInput::DpadUp},
	{"dpad_down", "D-pad down", (int)PadInput::DpadDown},
	{"dpad_left", "D-pad left", (int)PadInput::DpadLeft},
	{"dpad_right", "D-pad right", (int)PadInput::DpadRight},
	{"left_shoulder", "Left shoulder (L1, LB)", (int)PadInput::L1},
	{"right_shoulder", "Right shoulder (R1, RB)", (int)PadInput::R1},
	{"left_trigger", "Left trigger (L2, LT)", (int)PadInput::L2},
	{"right_trigger", "Right trigger (R2, RT)", (int)PadInput::R2},
	{"left_stick", "Left stick click", (int)PadInput::L3},
	{"right_stick", "Right stick click", (int)PadInput::R3},
	{"start", "Start (Options, Menu)", (int)PadInput::Options},
	{"back", "Back (Create, View)", (int)PadInput::Create},
	{"guide", "Guide (PS, Home)", (int)PadInput::PS},
	{"touchpad", "Touchpad click", (int)PadInput::Touchpad},
	{"misc", "Extra button (mute, share, capture)", kPadTargetMic},
	{"paddle_right1", "Back paddle, upper right", kPadTargetNone},
	{"paddle_left1", "Back paddle, upper left", kPadTargetNone},
	{"paddle_right2", "Back paddle, lower right", kPadTargetNone},
	{"paddle_left2", "Back paddle, lower left", kPadTargetNone},
};

template<typename T>
void get(const json &j, const char *key, T &out)
{
	auto it = j.find(key);
	if(it == j.end() || it->is_null())
		return;
	try
	{
		out = it->get<T>();
	}
	catch(const json::exception &)
	{
		// wrong type: keep the default
	}
}

template<typename E>
void get_enum(const json &j, const char *key, E &out, int max_value)
{
	int v = (int)out;
	get(j, key, v);
	if(v >= 0 && v <= max_value)
		out = (E)v;
}

json video_to_json(const VideoSettings &v)
{
	return json{{"resolution", v.resolution}, {"fps", v.fps}, {"bitrate", v.bitrate}, {"codec", (int)v.codec}};
}

void video_from_json(const json &j, VideoSettings &v)
{
	if(!j.is_object())
		return;
	int resolution = v.resolution, fps = v.fps, bitrate = v.bitrate, codec = (int)v.codec;
	get(j, "resolution", resolution);
	get(j, "fps", fps);
	get(j, "bitrate", bitrate);
	get(j, "codec", codec);
	if(resolution == 360 || resolution == 540 || resolution == 720 || resolution == 1080)
		v.resolution = resolution;
	if(fps == 30 || fps == 60)
		v.fps = fps;
	if(bitrate >= 0 && bitrate <= 99999)
		v.bitrate = bitrate;
	if(codec >= CHIAKI_CODEC_H264 && codec <= CHIAKI_CODEC_H265_HDR)
		v.codec = (ChiakiCodec)codec;
}

template<size_t N>
bool hex_to_array(const std::string &hex, std::array<uint8_t, N> &out)
{
	std::vector<uint8_t> bytes;
	if(!hex_decode(hex, bytes) || bytes.size() != N)
		return false;
	std::copy(bytes.begin(), bytes.end(), out.begin());
	return true;
}

} // namespace

const char *pad_input_name(PadInput input)
{
	int i = (int)input;
	return (i >= 0 && i < (int)PadInput::Count) ? kPadInputs[i].name : "?";
}

const char *pad_input_id(PadInput input)
{
	int i = (int)input;
	return (i >= 0 && i < (int)PadInput::Count) ? kPadInputs[i].id : "";
}

const char *pad_source_name(PadSource source)
{
	int i = (int)source;
	return i >= 0 && i < (int)PadSource::Count ? kPadSources[i].name : "";
}

const char *pad_source_id(PadSource source)
{
	int i = (int)source;
	return i >= 0 && i < (int)PadSource::Count ? kPadSources[i].id : "";
}

int default_pad_target(PadSource source)
{
	int i = (int)source;
	return i >= 0 && i < (int)PadSource::Count ? kPadSources[i].target : kPadTargetNone;
}

std::array<int, (int)PadSource::Count> Settings::resolved_pad_map() const
{
	std::array<int, (int)PadSource::Count> out{};
	for(int i = 0; i < (int)PadSource::Count; i++)
		out[i] = kPadSources[i].target;
	if(swap_cross_circle)
	{
		out[(int)PadSource::South] = (int)PadInput::Circle;
		out[(int)PadSource::East] = (int)PadInput::Cross;
	}
	for(const auto &[source, target] : pad_map)
	{
		if(source < 0 || source >= (int)PadSource::Count)
			continue;
		if(target == kPadTargetNone || target == kPadTargetMic || (target >= 0 && target < kPadInputButtonCount))
			out[source] = target;
	}
	return out;
}

std::map<int, PadInput> Settings::default_key_map()
{
	return {
		{SDL_SCANCODE_RETURN, PadInput::Cross},
		{SDL_SCANCODE_BACKSPACE, PadInput::Circle},
		{SDL_SCANCODE_BACKSLASH, PadInput::Square},
		{SDL_SCANCODE_C, PadInput::Triangle},
		{SDL_SCANCODE_UP, PadInput::DpadUp},
		{SDL_SCANCODE_DOWN, PadInput::DpadDown},
		{SDL_SCANCODE_LEFT, PadInput::DpadLeft},
		{SDL_SCANCODE_RIGHT, PadInput::DpadRight},
		{SDL_SCANCODE_2, PadInput::L1},
		{SDL_SCANCODE_3, PadInput::R1},
		{SDL_SCANCODE_1, PadInput::L2},
		{SDL_SCANCODE_4, PadInput::R2},
		{SDL_SCANCODE_5, PadInput::L3},
		{SDL_SCANCODE_6, PadInput::R3},
		{SDL_SCANCODE_O, PadInput::Options},
		{SDL_SCANCODE_F, PadInput::Create},
		{SDL_SCANCODE_T, PadInput::Touchpad},
		{SDL_SCANCODE_ESCAPE, PadInput::PS},
		{SDL_SCANCODE_W, PadInput::LeftStickUp},
		{SDL_SCANCODE_S, PadInput::LeftStickDown},
		{SDL_SCANCODE_A, PadInput::LeftStickLeft},
		{SDL_SCANCODE_D, PadInput::LeftStickRight},
		{SDL_SCANCODE_I, PadInput::RightStickUp},
		{SDL_SCANCODE_K, PadInput::RightStickDown},
		{SDL_SCANCODE_J, PadInput::RightStickLeft},
		{SDL_SCANCODE_L, PadInput::RightStickRight},
	};
}

RegisteredHost *Settings::find_registered(const uint8_t mac[6])
{
	for(auto &h : registered_hosts)
		if(memcmp(h.mac.data(), mac, 6) == 0)
			return &h;
	return nullptr;
}

RegisteredHost *Settings::find_registered_by_nickname(const std::string &nickname)
{
	for(auto &h : registered_hosts)
		if(h.nickname == nickname)
			return &h;
	return nullptr;
}

RegisteredHost *Settings::find_registered_by_duid(const std::string &duid)
{
	if(duid.empty())
		return nullptr;
	for(auto &h : registered_hosts)
		if(h.duid == duid)
			return &h;
	return nullptr;
}

void Settings::upsert_registered(const RegisteredHost &host)
{
	if(RegisteredHost *existing = find_registered(host.mac.data()))
	{
		RegisteredHost merged = host;
		// Pairing again doesn't know these, so keep what we had
		if(merged.login_pin.empty())
			merged.login_pin = existing->login_pin;
		if(merged.last_address.empty())
			merged.last_address = existing->last_address;
		if(merged.duid.empty())
			merged.duid = existing->duid;
		*existing = merged;
	}
	else
		registered_hosts.push_back(host);
}

void Settings::remove_registered(const uint8_t mac[6])
{
	std::string mac_hex = hex_encode(mac, 6);
	registered_hosts.erase(std::remove_if(registered_hosts.begin(), registered_hosts.end(),
		[&](const RegisteredHost &h) { return memcmp(h.mac.data(), mac, 6) == 0; }), registered_hosts.end());
	manual_hosts.erase(std::remove_if(manual_hosts.begin(), manual_hosts.end(),
		[&](const ManualHost &h) { return h.mac_hex == mac_hex; }), manual_hosts.end());
}

std::string Settings::to_json() const
{
	json j;
	j["version"] = 1;
	j["psn"] = {
		{"account_id", psn_account_id},
		{"online_id", psn_online_id},
		{"access_token", psn_access_token},
		{"refresh_token", psn_refresh_token},
		{"token_expiry", psn_token_expiry},
	};
	j["video"] = {
		{"local", video_to_json(video_local)},
		{"remote", video_to_json(video_remote)},
		{"hardware_decoding", hardware_decoding},
		{"vsync", vsync},
		{"fullscreen", fullscreen},
		{"aspect", (int)aspect},
		{"show_stats", show_stats},
	};
	j["audio"] = {
		{"volume", volume},
		{"start_mic_unmuted", start_mic_unmuted},
		{"out_device", audio_out_device},
		{"in_device", audio_in_device},
	};
	json keys = json::object();
	for(const auto &[scancode, input] : key_map)
		keys[std::to_string(scancode)] = pad_input_id(input);
	json pads = json::object();
	for(const auto &[source, target] : pad_map)
	{
		if(source < 0 || source >= (int)PadSource::Count)
			continue;
		pads[kPadSources[source].id] = target >= 0 && target < kPadInputButtonCount ? kPadInputs[target].id : target == kPadTargetMic ? "mic" : "none";
	}
	json layout = json::object();
	for(const auto &[group, placement] : touch_layout)
	{
		if(placement.is_default())
			continue;
		layout[group] = {{"dx", placement.dx}, {"dy", placement.dy}, {"scale", placement.scale}, {"hidden", placement.hidden}};
	}
	j["controller"] = {
		{"haptics", (int)haptics},
		{"rumble_strength", rumble_strength},
		{"adaptive_triggers", adaptive_triggers},
		{"device_motion", device_motion},
		{"mouse_mode", (int)mouse_mode},
		{"mouse_sensitivity", mouse_sensitivity},
		{"swap_cross_circle", swap_cross_circle},
		{"swap_sticks", swap_sticks},
		{"stick_deadzone", stick_deadzone},
		{"key_map", keys},
		{"pad_map", pads},
	};
	j["touch"] = {
		{"mode", (int)touch_controls},
		{"opacity", touch_opacity},
		{"scale", touch_scale},
		{"layout", layout},
	};
	j["behaviour"] = {
		{"disconnect_action", (int)disconnect_action},
		{"wake_on_connect", wake_on_connect},
		{"auto_reconnect", auto_reconnect},
		{"verbose_log", verbose_log},
		{"port_guessing", port_guessing},
		{"console_keyboard", console_keyboard},
		{"connect_on_start", connect_on_start},
	};
	j["window"] = {{"width", window_width}, {"height", window_height}};

	json hosts = json::array();
	for(const auto &h : registered_hosts)
	{
		hosts.push_back({
			{"target", (int)h.target},
			{"nickname", h.nickname},
			{"mac", hex_encode(h.mac.data(), h.mac.size())},
			{"regist_key", hex_encode((const uint8_t *)h.regist_key.data(), h.regist_key.size())},
			{"rp_key", hex_encode(h.rp_key.data(), h.rp_key.size())},
			{"rp_key_type", h.rp_key_type},
			{"login_pin", h.login_pin},
			{"last_address", h.last_address},
			{"duid", h.duid},
		});
	}
	j["registered_hosts"] = hosts;

	json manual = json::array();
	for(const auto &h : manual_hosts)
		manual.push_back({{"address", h.address}, {"mac", h.mac_hex}});
	j["manual_hosts"] = manual;
	return j.dump(2);
}

bool Settings::from_json(const std::string &text)
{
	json j = json::parse(text, nullptr, false);
	if(j.is_discarded() || !j.is_object())
		return false;

	if(auto it = j.find("psn"); it != j.end() && it->is_object())
	{
		get(*it, "account_id", psn_account_id);
		get(*it, "online_id", psn_online_id);
		get(*it, "access_token", psn_access_token);
		get(*it, "refresh_token", psn_refresh_token);
		get(*it, "token_expiry", psn_token_expiry);
	}
	if(auto it = j.find("video"); it != j.end() && it->is_object())
	{
		if(it->contains("local"))
			video_from_json((*it)["local"], video_local);
		if(it->contains("remote"))
			video_from_json((*it)["remote"], video_remote);
		get(*it, "hardware_decoding", hardware_decoding);
		get(*it, "vsync", vsync);
		get(*it, "fullscreen", fullscreen);
		get_enum(*it, "aspect", aspect, 2);
		get(*it, "show_stats", show_stats);
	}
	if(auto it = j.find("audio"); it != j.end() && it->is_object())
	{
		get(*it, "volume", volume);
		volume = std::clamp(volume, 0, 200);
		get(*it, "start_mic_unmuted", start_mic_unmuted);
		get(*it, "out_device", audio_out_device);
		get(*it, "in_device", audio_in_device);
	}
	if(auto it = j.find("controller"); it != j.end() && it->is_object())
	{
		get_enum(*it, "haptics", haptics, 2);
		get(*it, "rumble_strength", rumble_strength);
		rumble_strength = std::clamp(rumble_strength, 0, 100);
		get(*it, "adaptive_triggers", adaptive_triggers);
		get(*it, "device_motion", device_motion);
		// Older versions only knew "mouse as touchpad" on or off
		bool mouse_touchpad = true;
		get(*it, "mouse_touchpad", mouse_touchpad);
		if(!mouse_touchpad)
			mouse_mode = MouseMode::Off;
		get_enum(*it, "mouse_mode", mouse_mode, 2);
		get(*it, "mouse_sensitivity", mouse_sensitivity);
		mouse_sensitivity = std::clamp(mouse_sensitivity, 10, 400);
		get(*it, "swap_cross_circle", swap_cross_circle);
		get(*it, "stick_deadzone", stick_deadzone);
		stick_deadzone = std::clamp(stick_deadzone, 0, 50);
		if(auto keys = it->find("key_map"); keys != it->end() && keys->is_object())
		{
			std::map<int, PadInput> loaded;
			for(auto k = keys->begin(); k != keys->end(); ++k)
			{
				if(!k.value().is_string())
					continue;
				int scancode = SDL_atoi(k.key().c_str());
				if(scancode <= 0 || scancode >= SDL_SCANCODE_COUNT)
					continue;
				std::string id = k.value().get<std::string>();
				for(int i = 0; i < (int)PadInput::Count; i++)
				{
					if(id == kPadInputs[i].id)
					{
						loaded[scancode] = (PadInput)i;
						break;
					}
				}
			}
			key_map = loaded;
		}
		get(*it, "swap_sticks", swap_sticks);
		if(auto pads = it->find("pad_map"); pads != it->end() && pads->is_object())
		{
			std::map<int, int> loaded;
			for(auto k = pads->begin(); k != pads->end(); ++k)
			{
				if(!k.value().is_string())
					continue;
				int source = -1;
				for(int i = 0; i < (int)PadSource::Count; i++)
					if(k.key() == kPadSources[i].id)
						source = i;
				if(source < 0)
					continue;
				std::string id = k.value().get<std::string>();
				if(id == "none")
					loaded[source] = kPadTargetNone;
				if(id == "mic")
					loaded[source] = kPadTargetMic;
				for(int i = 0; i < kPadInputButtonCount; i++)
					if(id == kPadInputs[i].id)
						loaded[source] = i;
			}
			pad_map = loaded;
		}
	}
	if(auto it = j.find("touch"); it != j.end() && it->is_object())
	{
		get_enum(*it, "mode", touch_controls, 2);
		get(*it, "opacity", touch_opacity);
		touch_opacity = std::clamp(touch_opacity, 10, 100);
		get(*it, "scale", touch_scale);
		touch_scale = std::clamp(touch_scale, 60, 160);
		if(auto layout = it->find("layout"); layout != it->end() && layout->is_object())
		{
			std::map<std::string, TouchPlacement> loaded;
			for(auto g = layout->begin(); g != layout->end(); ++g)
			{
				if(!g.value().is_object() || g.key().empty() || g.key().size() > 32)
					continue;
				TouchPlacement placement;
				get(g.value(), "dx", placement.dx);
				get(g.value(), "dy", placement.dy);
				get(g.value(), "scale", placement.scale);
				get(g.value(), "hidden", placement.hidden);
				// Anything a damaged file could hold still has to give a usable screen
				if(!(placement.dx >= -1.0f && placement.dx <= 1.0f))
					placement.dx = 0;
				if(!(placement.dy >= -1.0f && placement.dy <= 1.0f))
					placement.dy = 0;
				if(!(placement.scale >= kTouchScaleMin && placement.scale <= kTouchScaleMax))
					placement.scale = 1.0f;
				if(!placement.is_default())
					loaded[g.key()] = placement;
			}
			touch_layout = loaded;
		}
	}
	if(auto it = j.find("behaviour"); it != j.end() && it->is_object())
	{
		get_enum(*it, "disconnect_action", disconnect_action, 2);
		get(*it, "wake_on_connect", wake_on_connect);
		get(*it, "auto_reconnect", auto_reconnect);
		get(*it, "verbose_log", verbose_log);
		get(*it, "port_guessing", port_guessing);
		get(*it, "console_keyboard", console_keyboard);
		get(*it, "connect_on_start", connect_on_start);
	}
	if(auto it = j.find("window"); it != j.end() && it->is_object())
	{
		get(*it, "width", window_width);
		get(*it, "height", window_height);
		window_width = std::clamp(window_width, 480, 16384);
		window_height = std::clamp(window_height, 270, 16384);
	}

	if(auto it = j.find("registered_hosts"); it != j.end() && it->is_array())
	{
		registered_hosts.clear();
		for(const auto &e : *it)
		{
			if(!e.is_object())
				continue;
			RegisteredHost h;
			int target = (int)h.target;
			std::string mac, regist_key, rp_key;
			get(e, "target", target);
			get(e, "nickname", h.nickname);
			get(e, "mac", mac);
			get(e, "regist_key", regist_key);
			get(e, "rp_key", rp_key);
			get(e, "rp_key_type", h.rp_key_type);
			get(e, "login_pin", h.login_pin);
			get(e, "last_address", h.last_address);
			get(e, "duid", h.duid);
			h.target = (ChiakiTarget)target;
			std::array<uint8_t, CHIAKI_SESSION_AUTH_SIZE> key_bytes{};
			if(!hex_to_array(mac, h.mac) || !hex_to_array(regist_key, key_bytes) || !hex_to_array(rp_key, h.rp_key))
			{
				LOGW("Skipping a paired console with unreadable keys in the settings file");
				continue;
			}
			memcpy(h.regist_key.data(), key_bytes.data(), key_bytes.size());
			registered_hosts.push_back(h);
		}
	}
	if(auto it = j.find("manual_hosts"); it != j.end() && it->is_array())
	{
		manual_hosts.clear();
		for(const auto &e : *it)
		{
			if(!e.is_object())
				continue;
			ManualHost h;
			get(e, "address", h.address);
			get(e, "mac", h.mac_hex);
			if(!h.address.empty())
				manual_hosts.push_back(h);
		}
	}
	return true;
}

bool Settings::load(const std::string &path)
{
	size_t size = 0;
	void *data = SDL_LoadFile(path.c_str(), &size);
	if(!data)
		return false;
	std::string text((const char *)data, size);
	SDL_free(data);
	return from_json(text);
}

bool Settings::save(const std::string &path) const
{
	// Write to a temporary file first so a crash can't leave half a settings file behind
	std::string text = to_json();
	std::string tmp = path + ".tmp";
	if(!SDL_SaveFile(tmp.c_str(), text.data(), text.size()))
	{
		LOGE("Could not write settings to %s: %s", tmp.c_str(), SDL_GetError());
		return false;
	}
	if(!SDL_RenamePath(tmp.c_str(), path.c_str()))
	{
		// Some filesystems refuse to rename over an existing file
		SDL_RemovePath(path.c_str());
		if(!SDL_RenamePath(tmp.c_str(), path.c_str()))
		{
			LOGE("Could not replace settings file %s: %s", path.c_str(), SDL_GetError());
			return false;
		}
	}
	return true;
}

} // namespace fp
