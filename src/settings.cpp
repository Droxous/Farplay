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

VideoSettings VideoSettings::internet_default()
{
	VideoSettings v;
	v.resolution = 720;
	return v;
}

bool Settings::direct_video_default()
{
#if defined(_WIN32)
	return true;
#else
	return false;
#endif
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

int VideoSettings::automatic_bitrate(bool home, int learned) const
{
	const int usual = default_bitrate();
	// Over the internet it has to fit through the upload of the connection at home
	const int start = home ? usual : usual * 4 / 5;
	if(learned <= 0)
		return start;
	return std::clamp(learned, usual / 3, home ? usual * 2 : usual * 4 / 3);
}

int next_automatic_bitrate(const VideoSettings &used, bool home, double unstable_fraction, double stream_seconds, double peak_kbps, double held_up_fraction, BitrateFall *fall)
{
	const int now = used.bitrate > 0 ? used.bitrate : used.automatic_bitrate(home, 0);
	double next = now;
	if(fall && stream_seconds >= 60)
	{
		const int unstable = (int)(unstable_fraction * 1000 + 0.5);
		if(unstable <= 50)
		{
			// It helped, or the trouble is over
			if(!fall->useless || unstable < 5)
				*fall = BitrateFall();
		}
		else if(fall->useless && unstable < 2 * fall->unstable)
			return now;
		else if(fall->useless || !fall->from)
			// Where not even that much came in, the limit may be more than the connection carries,
			// and then this says nothing about the use of less data
			*fall = peak_kbps >= now * 0.7 ? BitrateFall{now, unstable, false} : BitrateFall();
		else if(stream_seconds >= 300 && now <= fall->from * 0.6 && unstable < 300 && unstable > fall->unstable * 0.7)
		{
			fall->useless = true;
			return used.automatic_bitrate(home, std::min(fall->from, used.automatic_bitrate(home, 0)));
		}
	}
	if(stream_seconds >= 60 && unstable_fraction > 0.05)
		next = now * 0.75;
	else if(stream_seconds >= 60 && held_up_fraction > kOftenHeldUp)
		// Nothing was lost, so it isn't sure that less data helps, and it does cost quality.
		// Only what was added on top of the usual is taken back.
		next = std::max(now * 0.8, (double)std::min(now, used.automatic_bitrate(home, 0)));
	else if(stream_seconds >= 300 && unstable_fraction < 0.005 && held_up_fraction < 0.1 && peak_kbps >= now * 0.7)
		next = now * 1.2;
	else
		return now;
	return used.automatic_bitrate(home, (int)(next / 100 + 0.5) * 100);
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

VideoSettings VideoSettings::stepped_down(int steps) const
{
	static const int ladder[] = {1080, 720, 540, 360};
	const int last = 3;
	int index = 0;
	while(index < last && ladder[index] > resolution)
		index++;
	index = std::min(last, index + std::max(0, steps));
	VideoSettings out = *this;
	if(ladder[index] >= resolution)
		return out;
	out.resolution = ladder[index];
	// A bitrate chosen for the higher resolution would be wasted on the lower one
	if(bitrate > 0)
		out.bitrate = std::min(bitrate, out.default_bitrate());
	return out;
}

int next_quality_step(int step, double unstable_fraction, double stream_seconds)
{
	step = std::clamp(step, 0, kQualityStepMax);
	if(stream_seconds >= 60 && unstable_fraction > 0.05)
		return std::min(step + 1, kQualityStepMax);
	if(stream_seconds >= 300 && unstable_fraction < 0.005)
		return std::max(step - 1, 0);
	return step;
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

// Per resolution: where it began, how unstable that was, whether going down was no use
json falls_to_json(const LearnedBitrates &learned)
{
	json list = json::array();
	for(const BitrateFall &fall : learned.falls)
		list.push_back({fall.from, fall.unstable, fall.useless ? 1 : 0});
	return list;
}

void falls_from_json(const json &j, const char *name, LearnedBitrates &learned)
{
	auto list = j.find(name);
	if(list == j.end() || !list->is_array())
		return;
	for(size_t i = 0; i < learned.falls.size() && i < list->size(); i++)
	{
		const json &one = (*list)[i];
		if(!one.is_array() || one.size() != 3 || !one[0].is_number_integer() || !one[1].is_number_integer() || !one[2].is_number_integer())
			continue;
		learned.falls[i].from = (int)std::clamp<int64_t>(one[0].get<int64_t>(), 0, 99999);
		learned.falls[i].unstable = (int)std::clamp<int64_t>(one[1].get<int64_t>(), 0, 1000);
		learned.falls[i].useless = one[2].get<int64_t>() == 1;
	}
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

const char *pad_target_id(int target)
{
	if(target >= 0 && target < kPadInputButtonCount)
		return kPadInputs[target].id;
	switch(target)
	{
		case kPadTargetMic: return "mic";
		case kPadTargetReplay: return "replay";
		case kPadTargetScreenshot: return "screenshot";
		default: return "none";
	}
}

bool pad_target_from_id(const std::string &id, int &target)
{
	static const struct { const char *id; int target; } special[] = {
		{"none", kPadTargetNone}, {"mic", kPadTargetMic}, {"replay", kPadTargetReplay}, {"screenshot", kPadTargetScreenshot},
	};
	for(const auto &s : special)
	{
		if(id == s.id)
		{
			target = s.target;
			return true;
		}
	}
	for(int i = 0; i < kPadInputButtonCount; i++)
	{
		if(id == kPadInputs[i].id)
		{
			target = i;
			return true;
		}
	}
	return false;
}

json buttons_to_json(const std::set<int> &buttons)
{
	json out = json::array();
	for(int b : buttons)
		if(b >= 0 && b < kPadInputButtonCount)
			out.push_back(kPadInputs[b].id);
	return out;
}

void buttons_from_json(const json &j, const char *key, std::set<int> &buttons)
{
	auto it = j.find(key);
	if(it == j.end() || !it->is_array())
		return;
	std::set<int> loaded;
	for(const auto &e : *it)
	{
		if(!e.is_string())
			continue;
		std::string id = e.get<std::string>();
		for(int i = 0; i < kPadInputButtonCount; i++)
			if(id == kPadInputs[i].id)
				loaded.insert(i);
	}
	buttons = loaded;
}

// The part of a control set kept under "controller"
void controller_to_json(json &j, const ControlSet &c)
{
	json keys = json::object();
	for(const auto &[scancode, input] : c.key_map)
		keys[std::to_string(scancode)] = pad_input_id(input);
	json pads = json::object();
	for(const auto &[source, target] : c.pad_map)
	{
		if(source < 0 || source >= (int)PadSource::Count)
			continue;
		pads[kPadSources[source].id] = pad_target_id(target);
	}
	j["mouse_mode"] = (int)c.mouse_mode;
	j["mouse_sensitivity"] = c.mouse_sensitivity;
	j["swap_cross_circle"] = c.swap_cross_circle;
	j["swap_sticks"] = c.swap_sticks;
	j["stick_deadzone"] = c.stick_deadzone;
	j["key_map"] = keys;
	j["pad_map"] = pads;
	j["gyro_aim"] = (int)c.gyro_aim;
	j["gyro_sensitivity"] = c.gyro_sensitivity;
	j["gyro_invert_x"] = c.gyro_invert_x;
	j["gyro_invert_y"] = c.gyro_invert_y;
	j["hold_buttons"] = buttons_to_json(c.hold_buttons);
	j["turbo_buttons"] = buttons_to_json(c.turbo_buttons);
	j["turbo_rate"] = c.turbo_rate;
}

void controller_from_json(const json &j, ControlSet &c)
{
	if(!j.is_object())
		return;
	// Older versions only knew "mouse as touchpad" on or off
	bool mouse_touchpad = true;
	get(j, "mouse_touchpad", mouse_touchpad);
	if(!mouse_touchpad)
		c.mouse_mode = MouseMode::Off;
	get_enum(j, "mouse_mode", c.mouse_mode, 2);
	get(j, "mouse_sensitivity", c.mouse_sensitivity);
	c.mouse_sensitivity = std::clamp(c.mouse_sensitivity, 10, 400);
	get(j, "swap_cross_circle", c.swap_cross_circle);
	get(j, "swap_sticks", c.swap_sticks);
	get(j, "stick_deadzone", c.stick_deadzone);
	c.stick_deadzone = std::clamp(c.stick_deadzone, 0, 50);
	if(auto keys = j.find("key_map"); keys != j.end() && keys->is_object())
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
		c.key_map = loaded;
	}
	if(auto pads = j.find("pad_map"); pads != j.end() && pads->is_object())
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
			int target = 0;
			if(source >= 0 && pad_target_from_id(k.value().get<std::string>(), target))
				loaded[source] = target;
		}
		c.pad_map = loaded;
	}
	get_enum(j, "gyro_aim", c.gyro_aim, 2);
	get(j, "gyro_sensitivity", c.gyro_sensitivity);
	c.gyro_sensitivity = std::clamp(c.gyro_sensitivity, 10, 400);
	get(j, "gyro_invert_x", c.gyro_invert_x);
	get(j, "gyro_invert_y", c.gyro_invert_y);
	buttons_from_json(j, "hold_buttons", c.hold_buttons);
	buttons_from_json(j, "turbo_buttons", c.turbo_buttons);
	get(j, "turbo_rate", c.turbo_rate);
	c.turbo_rate = std::clamp(c.turbo_rate, 2, 20);
}

// The part of a control set kept under "touch"
void touch_to_json(json &j, const ControlSet &c)
{
	json layout = json::object();
	for(const auto &[group, placement] : c.touch_layout)
	{
		if(placement.is_default())
			continue;
		layout[group] = {{"dx", placement.dx}, {"dy", placement.dy}, {"scale", placement.scale}, {"hidden", placement.hidden}};
	}
	j["opacity"] = c.touch_opacity;
	j["scale"] = c.touch_scale;
	j["layout"] = layout;
}

void touch_from_json(const json &j, ControlSet &c)
{
	if(!j.is_object())
		return;
	get(j, "opacity", c.touch_opacity);
	c.touch_opacity = std::clamp(c.touch_opacity, 10, 100);
	get(j, "scale", c.touch_scale);
	c.touch_scale = std::clamp(c.touch_scale, 60, 160);
	if(auto layout = j.find("layout"); layout != j.end() && layout->is_object())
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
		c.touch_layout = loaded;
	}
}

json controls_to_json(const ControlSet &c)
{
	json controller = json::object(), touch = json::object();
	controller_to_json(controller, c);
	touch_to_json(touch, c);
	return json{{"controller", controller}, {"touch", touch}};
}

ControlSet controls_from_json(const json &j)
{
	ControlSet c;
	c.key_map = Settings::default_key_map();
	if(!j.is_object())
		return c;
	if(auto it = j.find("controller"); it != j.end())
		controller_from_json(*it, c);
	if(auto it = j.find("touch"); it != j.end())
		touch_from_json(*it, c);
	return c;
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

bool pad_target_valid(int target)
{
	return target >= kPadTargetLowest && target < kPadInputButtonCount;
}

static bool placements_equal(const TouchPlacement &a, const TouchPlacement &b)
{
	return a.dx == b.dx && a.dy == b.dy && a.scale == b.scale && a.hidden == b.hidden;
}

bool ControlSet::operator==(const ControlSet &o) const
{
	if(touch_layout.size() != o.touch_layout.size())
		return false;
	for(const auto &[group, placement] : touch_layout)
	{
		auto it = o.touch_layout.find(group);
		if(it == o.touch_layout.end() || !placements_equal(placement, it->second))
			return false;
	}
	return pad_map == o.pad_map && swap_cross_circle == o.swap_cross_circle && swap_sticks == o.swap_sticks
		&& stick_deadzone == o.stick_deadzone && key_map == o.key_map && mouse_mode == o.mouse_mode
		&& mouse_sensitivity == o.mouse_sensitivity && touch_opacity == o.touch_opacity && touch_scale == o.touch_scale
		&& gyro_aim == o.gyro_aim && gyro_sensitivity == o.gyro_sensitivity && gyro_invert_x == o.gyro_invert_x
		&& gyro_invert_y == o.gyro_invert_y && hold_buttons == o.hold_buttons && turbo_buttons == o.turbo_buttons
		&& turbo_rate == o.turbo_rate;
}

ControlSet Settings::controls() const
{
	ControlSet c;
	c.pad_map = pad_map;
	c.swap_cross_circle = swap_cross_circle;
	c.swap_sticks = swap_sticks;
	c.stick_deadzone = stick_deadzone;
	c.key_map = key_map;
	c.mouse_mode = mouse_mode;
	c.mouse_sensitivity = mouse_sensitivity;
	c.touch_layout = touch_layout;
	c.touch_opacity = touch_opacity;
	c.touch_scale = touch_scale;
	c.gyro_aim = gyro_aim;
	c.gyro_sensitivity = gyro_sensitivity;
	c.gyro_invert_x = gyro_invert_x;
	c.gyro_invert_y = gyro_invert_y;
	c.hold_buttons = hold_buttons;
	c.turbo_buttons = turbo_buttons;
	c.turbo_rate = turbo_rate;
	return c;
}

void Settings::set_controls(const ControlSet &c)
{
	pad_map = c.pad_map;
	swap_cross_circle = c.swap_cross_circle;
	swap_sticks = c.swap_sticks;
	stick_deadzone = c.stick_deadzone;
	key_map = c.key_map;
	mouse_mode = c.mouse_mode;
	mouse_sensitivity = c.mouse_sensitivity;
	touch_layout = c.touch_layout;
	touch_opacity = c.touch_opacity;
	touch_scale = c.touch_scale;
	gyro_aim = c.gyro_aim;
	gyro_sensitivity = c.gyro_sensitivity;
	gyro_invert_x = c.gyro_invert_x;
	gyro_invert_y = c.gyro_invert_y;
	hold_buttons = c.hold_buttons;
	turbo_buttons = c.turbo_buttons;
	turbo_rate = c.turbo_rate;
}

GameProfile *Settings::find_profile(const std::string &name)
{
	if(name.empty())
		return nullptr;
	std::string wanted = to_lower(name);
	for(auto &p : profiles)
		if(to_lower(p.name) == wanted)
			return &p;
	return nullptr;
}

const GameProfile *Settings::find_profile_for_title(const std::string &title_id) const
{
	if(title_id.empty())
		return nullptr;
	for(const auto &p : profiles)
		if(p.title_id == title_id)
			return &p;
	return nullptr;
}

bool Settings::activate_profile(const std::string &name)
{
	GameProfile *incoming = find_profile(name);
	if(!name.empty() && !incoming)
		return false;
	std::string incoming_name = incoming ? incoming->name : std::string();
	if(incoming_name == active_profile)
		return true;
	ControlSet current = controls();
	ControlSet next = incoming ? incoming->controls : standard_controls;
	if(active_profile.empty())
		standard_controls = current;
	else if(GameProfile *outgoing = find_profile(active_profile))
		outgoing->controls = current;
	set_controls(next);
	active_profile = incoming_name;
	return true;
}

bool Settings::add_profile(const std::string &name, const std::string &title_id, const std::string &title_name)
{
	std::string clean = trim(name);
	if(clean.empty() || clean.size() > 64 || find_profile(clean))
		return false;
	ControlSet current = controls();
	if(active_profile.empty())
		standard_controls = current;
	else if(GameProfile *outgoing = find_profile(active_profile))
		outgoing->controls = current;
	GameProfile profile;
	profile.name = clean;
	profile.title_id = title_id;
	profile.title_name = title_name;
	profile.controls = current;
	profiles.push_back(profile);
	active_profile = clean;
	return true;
}

void Settings::remove_profile(const std::string &name)
{
	GameProfile *profile = find_profile(name);
	if(!profile)
		return;
	std::string exact = profile->name;
	if(exact == active_profile)
		activate_profile(std::string());
	profiles.erase(std::remove_if(profiles.begin(), profiles.end(),
		[&](const GameProfile &p) { return p.name == exact; }), profiles.end());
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
		if(pad_target_valid(target))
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

// 2: streams over the internet start at 720p and 8 Mbit/s
constexpr int kSettingsVersion = 2;

std::string Settings::to_json() const
{
	json j;
	j["version"] = kSettingsVersion;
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
		{"direct_video", direct_video},
		{"direct_video_choice", 2},
		{"vsync", vsync},
		{"fullscreen", fullscreen},
		{"smoothness_home", (int)smoothness_local},
		{"smoothness_away", (int)smoothness_remote},
		{"aspect", (int)aspect},
		{"show_stats", stats != StatsView::Off},
		{"statistics", (int)stats},
		{"sharpen", sharpen},
		{"glow", glow},
		{"upscale", upscale},
		{"hdr_output", hdr_output},
		{"auto_quality", auto_quality},
		{"bad_connection", (int)bad_connection},
		{"auto_step_local", auto_step_local},
		{"auto_step_remote", auto_step_remote},
		{"learned_bitrate_local", learned_bitrate_local.kbps},
		{"learned_bitrate_remote", learned_bitrate_remote.kbps},
		{"bitrate_fall_local", falls_to_json(learned_bitrate_local)},
		{"bitrate_fall_remote", falls_to_json(learned_bitrate_remote)},
	};
	j["audio"] = {
		{"volume", volume},
		{"night_sound", night_sound},
		{"start_mic_unmuted", start_mic_unmuted},
		{"mic_noise_reduction", mic_noise_reduction},
		{"fast_input", fast_input},
		{"out_device", audio_out_device},
		{"in_device", audio_in_device},
	};
	ControlSet in_use = controls();
	json controller = {
		{"haptics", (int)haptics},
		{"rumble_strength", rumble_strength},
		{"adaptive_triggers", adaptive_triggers},
		{"device_motion", device_motion},
	};
	controller_to_json(controller, in_use);
	j["controller"] = controller;
	json touch = {{"mode", (int)touch_controls}};
	touch_to_json(touch, in_use);
	j["touch"] = touch;
	j["recording"] = {
		{"replay_seconds", replay_seconds},
		{"audio", record_audio},
	};
	json profile_list = json::array();
	for(const auto &p : profiles)
	{
		json entry = controls_to_json(p.name == active_profile ? in_use : p.controls);
		entry["name"] = p.name;
		entry["title_id"] = p.title_id;
		entry["title_name"] = p.title_name;
		profile_list.push_back(entry);
	}
	json profile_section = {
		{"active", active_profile},
		{"auto", auto_profiles},
		{"list", profile_list},
	};
	if(!active_profile.empty())
		profile_section["standard"] = controls_to_json(standard_controls);
	j["profiles"] = profile_section;
	j["behaviour"] = {
		{"disconnect_action", (int)disconnect_action},
		{"wake_on_connect", wake_on_connect},
		{"auto_reconnect", auto_reconnect},
		{"verbose_log", verbose_log},
		{"stream_reports", stream_reports},
		{"update_check", update_check},
		{"update_checked", update_checked},
		{"update_version", update_version},
		{"port_guessing", port_guessing},
		{"console_keyboard", console_keyboard},
		{"connect_on_start", connect_on_start},
		{"last_console", last_console},
		{"interface_size", ui_size},
	};
	j["window"] = {{"width", window_width}, {"height", window_height}};
	if(mini_width > 0)
		j["mini_window"] = {{"width", mini_width}, {"x", mini_x}, {"y", mini_y}};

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
	// A console's name comes from the network and may not be proper text; that must not
	// keep everything else from being saved
	return j.dump(2, ' ', false, json::error_handler_t::replace);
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
		// Up to version 1 a stream over the internet started like one at home, at 1080p
		// and 15 Mbit/s. Where that was never changed, it becomes what it starts with now.
		int version = 1;
		get(j, "version", version);
		if(version < 2 && video_remote == VideoSettings())
			video_remote = VideoSettings::internet_default();
		// Later it was 720p with 8 Mbit/s as if that had been chosen. The same is what
		// automatic starts with now, and that learns from there.
		if(!it->contains("learned_bitrate_remote"))
		{
			VideoSettings untouched = VideoSettings::internet_default();
			untouched.bitrate = 8000;
			if(video_remote == untouched)
				video_remote.bitrate = 0;
		}
		for(auto &[name, learned] : {std::pair<const char *, LearnedBitrates *>{"learned_bitrate_local", &learned_bitrate_local},
			{"learned_bitrate_remote", &learned_bitrate_remote}})
		{
			auto list = it->find(name);
			if(list == it->end() || !list->is_array())
				continue;
			for(size_t i = 0; i < learned->kbps.size() && i < list->size(); i++)
				if((*list)[i].is_number_integer())
					learned->kbps[i] = (int)std::clamp<int64_t>((*list)[i].get<int64_t>(), 0, 99999);
			// Files from before don't say where it began. Where there still is trouble, the usual
			// is tried once more to find out whether less data was of any use.
			const bool home = learned == &learned_bitrate_local;
			for(int resolution : {360, 540, 720, 1080})
			{
				VideoSettings v;
				v.resolution = resolution;
				const int start = v.automatic_bitrate(home, 0), now = learned->of(resolution);
				if(now > 0 && now < start && !it->contains(home ? "bitrate_fall_local" : "bitrate_fall_remote"))
					learned->fall(resolution) = BitrateFall{start, 0, false};
			}
		}
		falls_from_json(*it, "bitrate_fall_local", learned_bitrate_local);
		falls_from_json(*it, "bitrate_fall_remote", learned_bitrate_remote);
		get(*it, "hardware_decoding", hardware_decoding);
		// It used to be off unless switched on, and the file doesn't tell whether that was a
		// choice. So everybody starts from the default once more.
		int choice = 0;
		get(*it, "direct_video_choice", choice);
		if(choice >= 2)
			get(*it, "direct_video", direct_video);
		else
		{
			bool before = false;
			get(*it, "direct_video", before);
			direct_video = before || direct_video_default();
		}
		get(*it, "vsync", vsync);
		get(*it, "fullscreen", fullscreen);
		// There was one setting for both at first. "Smoothest" was made for the internet.
		get_enum(*it, "smoothness", smoothness_remote, 2);
		if(smoothness_remote == Smoothness::Quickest)
			smoothness_local = smoothness_remote;
		get_enum(*it, "smoothness_home", smoothness_local, 2);
		get_enum(*it, "smoothness_away", smoothness_remote, 2);
		get_enum(*it, "aspect", aspect, 2);
		// It was only on or off at first, and on was everything
		bool shown = stats != StatsView::Off;
		get(*it, "show_stats", shown);
		stats = shown ? StatsView::Full : StatsView::Off;
		get_enum(*it, "statistics", stats, 2);
		get(*it, "sharpen", sharpen);
		get(*it, "glow", glow);
		glow = std::clamp(glow, 0, 100);
		get(*it, "upscale", upscale);
		sharpen = std::clamp(sharpen, 0, 100);
		get(*it, "hdr_output", hdr_output);
		get(*it, "auto_quality", auto_quality);
		get_enum(*it, "bad_connection", bad_connection, 2);
		get(*it, "auto_step_local", auto_step_local);
		get(*it, "auto_step_remote", auto_step_remote);
		auto_step_local = std::clamp(auto_step_local, 0, kQualityStepMax);
		auto_step_remote = std::clamp(auto_step_remote, 0, kQualityStepMax);
	}
	if(auto it = j.find("recording"); it != j.end() && it->is_object())
	{
		get(*it, "replay_seconds", replay_seconds);
		if(replay_seconds != 15 && replay_seconds != 30 && replay_seconds != 60)
			replay_seconds = 0;
		get(*it, "audio", record_audio);
	}
	if(auto it = j.find("audio"); it != j.end() && it->is_object())
	{
		get(*it, "volume", volume);
		get(*it, "night_sound", night_sound);
		volume = std::clamp(volume, 0, 200);
		get(*it, "start_mic_unmuted", start_mic_unmuted);
		get(*it, "mic_noise_reduction", mic_noise_reduction);
		get(*it, "fast_input", fast_input);
		get(*it, "out_device", audio_out_device);
		get(*it, "in_device", audio_in_device);
	}
	const json *in_use_controller = nullptr, *in_use_touch = nullptr;
	if(auto it = j.find("controller"); it != j.end() && it->is_object())
	{
		get_enum(*it, "haptics", haptics, 2);
		get(*it, "rumble_strength", rumble_strength);
		rumble_strength = std::clamp(rumble_strength, 0, 100);
		get(*it, "adaptive_triggers", adaptive_triggers);
		get(*it, "device_motion", device_motion);
		in_use_controller = &*it;
	}
	if(auto it = j.find("touch"); it != j.end() && it->is_object())
	{
		get_enum(*it, "mode", touch_controls, 2);
		in_use_touch = &*it;
	}
	{
		ControlSet in_use = controls();
		if(in_use_controller)
			controller_from_json(*in_use_controller, in_use);
		if(in_use_touch)
			touch_from_json(*in_use_touch, in_use);
		set_controls(in_use);
	}
	if(auto it = j.find("profiles"); it != j.end() && it->is_object())
	{
		get(*it, "auto", auto_profiles);
		profiles.clear();
		active_profile.clear();
		if(auto list = it->find("list"); list != it->end() && list->is_array())
		{
			for(const auto &e : *list)
			{
				if(!e.is_object())
					continue;
				GameProfile profile;
				get(e, "name", profile.name);
				get(e, "title_id", profile.title_id);
				get(e, "title_name", profile.title_name);
				profile.name = trim(profile.name);
				if(profile.name.empty() || profile.name.size() > 64 || find_profile(profile.name))
					continue;
				profile.controls = controls_from_json(e);
				profiles.push_back(profile);
			}
		}
		std::string active;
		get(*it, "active", active);
		if(GameProfile *profile = find_profile(active))
		{
			// The controls in use are the profile's, and the newer copy of them
			active_profile = profile->name;
			profile->controls = controls();
			standard_controls = controls_from_json(it->contains("standard") ? (*it)["standard"] : json());
		}
	}
	if(auto it = j.find("behaviour"); it != j.end() && it->is_object())
	{
		get_enum(*it, "disconnect_action", disconnect_action, 2);
		get(*it, "wake_on_connect", wake_on_connect);
		get(*it, "auto_reconnect", auto_reconnect);
		get(*it, "verbose_log", verbose_log);
		get(*it, "stream_reports", stream_reports);
		get(*it, "update_check", update_check);
		get(*it, "update_checked", update_checked);
		get(*it, "update_version", update_version);
		get(*it, "port_guessing", port_guessing);
		get(*it, "console_keyboard", console_keyboard);
		get(*it, "connect_on_start", connect_on_start);
		get(*it, "last_console", last_console);
		get(*it, "interface_size", ui_size);
		ui_size = std::clamp(ui_size, 100, 150);
	}
	if(auto it = j.find("window"); it != j.end() && it->is_object())
	{
		get(*it, "width", window_width);
		get(*it, "height", window_height);
		window_width = std::clamp(window_width, 480, 16384);
		window_height = std::clamp(window_height, 270, 16384);
	}
	if(auto it = j.find("mini_window"); it != j.end() && it->is_object())
	{
		get(*it, "width", mini_width);
		get(*it, "x", mini_x);
		get(*it, "y", mini_y);
		mini_width = std::clamp(mini_width, 0, 16384);
		mini_x = std::clamp(mini_x, -65536, 65536);
		mini_y = std::clamp(mini_y, -65536, 65536);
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

// Writes a whole file and makes sure it got there: a full disk is often only noticed when
// the last of the data is handed over
static bool write_whole_file(const std::string &path, const std::string &text)
{
	SDL_IOStream *file = SDL_IOFromFile(path.c_str(), "wb");
	if(!file)
		return false;
	bool ok = SDL_WriteIO(file, text.data(), text.size()) == text.size();
	ok = SDL_FlushIO(file) && ok;
	ok = SDL_CloseIO(file) && ok;
	SDL_PathInfo info;
	return ok && SDL_GetPathInfo(path.c_str(), &info) && info.size == text.size();
}

// Puts a file in the place of another one. The old one is never given up before the new one is there.
static bool replace_file(const std::string &from, const std::string &to)
{
	// On Windows a virus scanner or a backup may be holding the file for a moment
	for(int attempt = 0; attempt < 5; attempt++)
	{
		if(attempt > 0)
			SDL_Delay(20);
		if(SDL_RenamePath(from.c_str(), to.c_str()))
			return true;
	}
	// Some filesystems refuse to rename over an existing file
	std::string old = to + ".old";
	SDL_RemovePath(old.c_str());
	if(!SDL_RenamePath(to.c_str(), old.c_str()))
		return false;
	if(SDL_RenamePath(from.c_str(), to.c_str()))
	{
		SDL_RemovePath(old.c_str());
		return true;
	}
	SDL_RenamePath(old.c_str(), to.c_str());
	return false;
}

bool Settings::save(const std::string &path) const
{
	// Write to a temporary file first so a crash can't leave half a settings file behind
	std::string tmp = path + ".tmp";
	if(!write_whole_file(tmp, to_json()))
	{
		LOGE("Could not write settings to %s: %s", tmp.c_str(), SDL_GetError());
		SDL_RemovePath(tmp.c_str());
		return false;
	}
	if(!replace_file(tmp, path))
	{
		LOGE("Could not replace settings file %s: %s", path.c_str(), SDL_GetError());
		return false;
	}
	return true;
}

void Settings::forget_copies(const std::string &path)
{
	size_t size = 0;
	void *data = SDL_LoadFile(path.c_str(), &size);
	if(!data)
		return; // the copy may be the only good one
	if(!write_whole_file(path + ".bak", std::string((const char *)data, size)))
		SDL_RemovePath((path + ".bak").c_str());
	SDL_free(data);
	SDL_RemovePath((path + ".damaged").c_str());
}

bool Settings::take_over(const Settings &before, const Settings &theirs, bool plain)
{
	bool changed = false;
	auto same = [](const RegisteredHost &a, const RegisteredHost &b) {
		return a.regist_key == b.regist_key && a.rp_key == b.rp_key && a.target == b.target;
	};
	auto in = [](const Settings &s, const RegisteredHost &host) -> const RegisteredHost * {
		for(const auto &h : s.registered_hosts)
			if(h.mac == host.mac)
				return &h;
		return nullptr;
	};
	for(const RegisteredHost &host : theirs.registered_hosts)
	{
		const RegisteredHost *was = in(before, host), *here = in(*this, host);
		if(was && here && host.login_pin != was->login_pin && here->login_pin == was->login_pin)
		{
			find_registered(host.mac.data())->login_pin = host.login_pin;
			changed = true;
		}
		if(was && same(*was, host))
			continue; // nothing new. If it is gone here, it was forgotten on purpose.
		if(here && (!was || !same(*was, *here)))
			continue; // paired here as well
		upsert_registered(host);
		changed = true;
	}
	for(const RegisteredHost &was : before.registered_hosts)
	{
		// Forgotten there
		const RegisteredHost *here = in(*this, was);
		if(!here || !same(was, *here) || in(theirs, was))
			continue;
		const std::string mac = hex_encode(was.mac.data(), was.mac.size());
		remove_registered(was.mac.data());
		if(last_console == mac)
			last_console.clear();
		if(connect_on_start == before.connect_on_start && theirs.connect_on_start.empty())
			connect_on_start.clear();
		changed = true;
	}

	// Addresses and profiles that were added or removed there
	auto come_and_go = [&changed](auto &mine, const auto &old, const auto &other, auto key, const std::string &in_use) {
		auto has = [&key](const auto &list, const auto &item) {
			return std::any_of(list.begin(), list.end(), [&](const auto &i) { return key(i) == key(item); });
		};
		const size_t size = mine.size();
		mine.erase(std::remove_if(mine.begin(), mine.end(), [&](const auto &i) { return key(i) != in_use && has(old, i) && !has(other, i); }), mine.end());
		changed = changed || mine.size() != size;
		for(const auto &item : other)
			if(!has(old, item) && !has(mine, item))
			{
				mine.push_back(item);
				changed = true;
			}
	};
	come_and_go(manual_hosts, before.manual_hosts, theirs.manual_hosts, [](const ManualHost &h) { return h.address; }, std::string());
	come_and_go(profiles, before.profiles, theirs.profiles, [](const GameProfile &p) { return p.name; }, active_profile);

	// By the account and not by its passes: those are renewed every hour or so without anybody
	// asking for it, and that mustn't bring back an account that was signed out elsewhere
	auto passes = [](const Settings &s) { return s.psn_access_token + "\n" + s.psn_refresh_token; };
	const bool same_here = account() == before.account(), same_there = theirs.account() == before.account();
	if(same_here && (!same_there || (passes(theirs) != passes(before) && passes(*this) == passes(before))))
	{
		psn_account_id = theirs.psn_account_id;
		psn_online_id = theirs.psn_online_id;
		psn_access_token = theirs.psn_access_token;
		psn_refresh_token = theirs.psn_refresh_token;
		psn_token_expiry = theirs.psn_token_expiry;
		changed = true;
	}
	if(!plain)
		return changed;

	const json old = json::parse(before.to_json(), nullptr, false), other = json::parse(theirs.to_json(), nullptr, false);
	const json mine = json::parse(to_json(), nullptr, false);
	json news = {{"version", kSettingsVersion}};
	bool any = false;
	for(const char *section : {"video", "audio", "recording", "behaviour"})
	{
		if(!mine.contains(section) || !old.contains(section) || !other.contains(section))
			continue;
		json merged = mine[section];
		for(const auto &[name, value] : other[section].items())
			if(old[section].contains(name) && merged.contains(name) && value != old[section][name] && merged[name] == old[section][name])
			{
				merged[name] = value;
				any = true;
			}
		news[section] = merged;
	}
	return (any && from_json(news.dump())) || changed;
}

Settings::LoadResult Settings::load_or_recover(const std::string &path)
{
	const std::string backup = path + ".bak";
	SDL_PathInfo info;
	const bool there = SDL_GetPathInfo(path.c_str(), &info);
	if(there)
	{
		size_t size = 0;
		void *data = nullptr;
		for(int attempt = 0; attempt < 10 && !data; attempt++)
		{
			if(attempt > 0)
				SDL_Delay(50);
			data = SDL_LoadFile(path.c_str(), &size);
		}
		if(!data)
		{
			LOGE("The settings file %s can't be read: %s", path.c_str(), SDL_GetError());
			load(backup);
			return LoadResult::Locked;
		}
		std::string text((const char *)data, size);
		SDL_free(data);
		if(from_json(text))
		{
			if(!write_whole_file(backup, text))
				LOGW("Could not keep a copy of the settings: %s", SDL_GetError());
			return LoadResult::Loaded;
		}
		LOGE("The settings file is damaged. It is kept as %s.damaged", path.c_str());
		replace_file(path, path + ".damaged");
	}
	// A save that was written but didn't get to its place is the newest there is. Without a
	// settings file and without that, it is simply the first start (or a fresh one on purpose).
	if(load(path + ".tmp"))
		return LoadResult::Recovered;
	if(!there)
		return LoadResult::Missing;
	if(load(backup))
	{
		LOGW("The settings from the last start are used instead");
		return LoadResult::Recovered;
	}
	return LoadResult::Damaged;
}

} // namespace fp
