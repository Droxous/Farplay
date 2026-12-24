// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "app.h"
#include "audio.h"
#include "log.h"
#include "screenshot.h"
#include "ui.h"
#include "util.h"

#include <imgui_internal.h>
#include <algorithm>

namespace fp {

using namespace ui;

namespace {

// Combo over a fixed list of labelled values. Returns true when the value changed.
template <typename T>
bool choice(const char *id, T &value, const std::vector<std::pair<T, const char *>> &options)
{
	const char *preview = "";
	for(const auto &o : options)
		if(o.first == value)
			preview = o.second;
	bool changed = false;
	if(begin_combo(id, preview))
	{
		for(const auto &o : options)
		{
			bool selected = o.first == value;
			if(ImGui::Selectable(o.second, selected) && !selected)
			{
				value = o.first;
				changed = true;
			}
			if(selected)
				ImGui::SetItemDefaultFocus();
		}
		ImGui::EndCombo();
	}
	return changed;
}

// The same as buttons side by side, for the few that are worth seeing all at once
template <typename T>
bool pick(const char *id, T &value, const std::vector<std::pair<int, const char *>> &options)
{
	int number = (int)value;
	if(!segments(id, &number, options, ImVec2(ImGui::CalcItemWidth(), ImGui::GetFrameHeight())))
		return false;
	value = (T)number;
	return true;
}

bool device_combo(const char *id, std::string &value, const std::vector<std::string> &devices)
{
	bool changed = false;
	const char *preview = value.empty() ? "System default" : value.c_str();
	if(begin_combo(id, preview))
	{
		if(ImGui::Selectable("System default", value.empty()) && !value.empty())
		{
			value.clear();
			changed = true;
		}
		for(const auto &d : devices)
		{
			bool selected = d == value;
			if(ImGui::Selectable(d.c_str(), selected) && !selected)
			{
				value = d;
				changed = true;
			}
		}
		ImGui::EndCombo();
	}
	return changed;
}

// A list of controller buttons to tick, shown as a drop-down. Returns true when it changed.
bool button_set(const char *id, std::set<int> &buttons)
{
	std::string preview;
	for(int b : buttons)
		preview += (preview.empty() ? "" : ", ") + std::string(pad_input_name((PadInput)b));
	if(preview.empty())
		preview = "None";
	bool changed = false;
	if(begin_combo(id, preview.c_str(), ImGuiComboFlags_HeightLarge))
	{
		for(int i = 0; i < kPadInputButtonCount; i++)
		{
			// The PS button and the menu's own buttons are better left alone
			if(i == (int)PadInput::PS || i == (int)PadInput::Options || i == (int)PadInput::Create)
				continue;
			bool on = buttons.count(i) != 0;
			if(ImGui::Selectable(pad_input_name((PadInput)i), on, ImGuiSelectableFlags_NoAutoClosePopups))
			{
				if(on)
					buttons.erase(i);
				else
					buttons.insert(i);
				changed = true;
			}
		}
		ImGui::EndCombo();
	}
	return changed;
}

// Everything that has a value for streams at home and another one for those over the internet
constexpr float kTwoWide = 410;

// Calls part(true) and part(false) for a control each, side by side
template <typename Part>
bool both(const Part &part)
{
	const float gap = dp(10), each = (ImGui::CalcItemWidth() - gap) * 0.5f;
	ImGui::SetNextItemWidth(each);
	ImGui::PushID("home");
	bool changed = part(true);
	ImGui::PopID();
	ImGui::SameLine(0, gap);
	ImGui::SetNextItemWidth(each);
	ImGui::PushID("away");
	changed |= part(false);
	ImGui::PopID();
	return changed;
}

bool bitrate_choice(Settings &settings, bool home)
{
	VideoSettings &video = home ? settings.video_local : settings.video_remote;
	LearnedBitrates &all_learned = home ? settings.learned_bitrate_local : settings.learned_bitrate_remote;
	const int learned = all_learned.of(video.resolution);
	const double automatic = video.automatic_bitrate(home, learned) / 1000.0;
	char text[80];
	const bool room = ImGui::CalcItemWidth() > dp(150);
	if(video.bitrate > 0)
		SDL_snprintf(text, sizeof(text), "%.3g", video.bitrate / 1000.0);
	else
		SDL_snprintf(text, sizeof(text), room ? "Automatic, %.3g" : "Auto, %.3g", automatic);
	bool changed = false;
	if(!begin_combo("##bitrate", text, ImGuiComboFlags_HeightLarge))
		return false;
	SDL_snprintf(text, sizeof(text), "Automatic (%.3g now)", automatic);
	if(ImGui::Selectable(text, video.bitrate <= 0) && video.bitrate > 0)
	{
		video.bitrate = 0;
		changed = true;
	}
	if(video.bitrate <= 0)
		ImGui::SetItemDefaultFocus();
	for(int mbit : {4, 6, 8, 10, 15, 20, 30, 50})
	{
		SDL_snprintf(text, sizeof(text), "%d", mbit);
		if(ImGui::Selectable(text, video.bitrate == mbit * 1000) && video.bitrate != mbit * 1000)
		{
			video.bitrate = mbit * 1000;
			changed = true;
		}
	}
	ImGui::Separator();
	int mbit = video.bitrate > 0 ? std::clamp(video.bitrate / 1000, 1, 50) : (int)(automatic + 0.5);
	SDL_snprintf(text, sizeof(text), "%d", mbit);
	ImGui::SetNextItemWidth(std::max(dp(210), ImGui::GetContentRegionAvail().x));
	if(slider("##other", &mbit, 1, 50, text))
	{
		video.bitrate = mbit * 1000;
		changed = true;
	}
	// Worth doing after a change to the network, such as a new cable or router
	if(learned > 0 && ImGui::Selectable("Forget what was learned"))
	{
		all_learned = LearnedBitrates();
		changed = true;
	}
	ImGui::EndCombo();
	return changed;
}

} // namespace

void App::draw_video_settings(bool &changed)
{
	begin_card("stream", "Stream");
	{
		// Names over the two columns
		const ImVec2 a = ImGui::GetItemRectMin();
		const float all = ImGui::GetContentRegionAvail().x, wide = std::min(dp(kTwoWide), all * (all < dp(440) ? 0.66f : 0.72f)), each = (wide - dp(10)) * 0.5f, x = a.x + all - wide;
		ImDrawList *dl = ImGui::GetWindowDrawList();
		const bool room = each > dp(150);
		for(int i = 0; i < 2; i++)
		{
			const float cx = x + (float)i * (each + dp(10));
			draw_icon(dl, i ? Icon::Globe : Icon::House, ImVec2(cx + dp(9), a.y + dp(9)), dp(15), u32(col::link));
			draw_text(dl, ImVec2(cx + dp(22), a.y + dp(1)), i ? (room ? "Away from home" : "Away") : "At home", 14, u32(col::text_dim));
		}
	}
	const int resolution_local = settings.video_local.resolution, resolution_remote = settings.video_remote.resolution;
	auto video = [this](bool home) -> VideoSettings & { return home ? settings.video_local : settings.video_remote; };
	row("Resolution", "A higher one looks sharper but needs a faster connection. PS5 streams up to 1080p; a PS4 that isn't a Pro up to 720p.", kTwoWide);
	changed |= both([&](bool home) {
		const bool picked = choice<int>("##res", video(home).resolution, {{360, "360p"}, {540, "540p"}, {720, "720p"}, {1080, "1080p"}});
		if(home && settings_focus_pending_)
		{
			settings_focus_pending_ = false;
			focus_last_item();
		}
		return picked;
	});
	row("Frame rate", "60 is smoother; 30 needs less of the connection.", kTwoWide);
	changed |= both([&](bool home) { return choice<int>("##fps", video(home).fps, {{30, "30 fps"}, {60, "60 fps"}}); });
	row("Format", "H.265 looks better at the same bitrate (PS5 only). HDR needs an HDR game and is shown tone-mapped.", kTwoWide);
	changed |= both([&](bool home) {
		return choice<ChiakiCodec>("##codec", video(home).codec, {{CHIAKI_CODEC_H264, "H.264"}, {CHIAKI_CODEC_H265, "H.265"}, {CHIAKI_CODEC_H265_HDR, "H.265, HDR"}});
	});
	row("Bitrate, Mbit/s", "Higher looks better but needs a faster connection. Automatic begins with a careful value and then follows what each stream "
		"shows the connection to carry. After a change to the network, such as a new cable or router, let it forget what it learned.", kTwoWide);
	changed |= both([&](bool home) { return bitrate_choice(settings, home); });
	row("Smoothness", "Networks, Wi-Fi above all, hold pictures up now and then and deliver two or three at once afterwards. Farplay can keep a few back to bridge that.\n\n"
		"Quickest: always the newest picture. Least delay, but it hops when the network does.\n\n"
		"Automatic: one or two kept back, only while that helps.\n\n"
		"Smoothest: up to three kept back, about 17 ms of delay each. Meant for the internet.\n\n"
		"Needs VSync. Takes effect at once.", kTwoWide);
	changed |= both([&](bool home) {
		return choice<Smoothness>("##smoothness", home ? settings.smoothness_local : settings.smoothness_remote,
			{{Smoothness::Quickest, "Quickest"}, {Smoothness::Auto, "Automatic"}, {Smoothness::Smoothest, "Smoothest"}});
	});
	row_note("Everything but the smoothness applies from the next connection.");
	end_card();
	// A resolution chosen by hand is where automatic quality starts from again
	if(settings.video_local.resolution != resolution_local)
		settings.auto_step_local = 0;
	if(settings.video_remote.resolution != resolution_remote)
		settings.auto_step_remote = 0;

	begin_card("picture", "Picture");
	row("Picture size", "Fit shows everything; Zoom fills the screen and crops; Stretch fills it and distorts.");
	changed |= pick("##aspect", settings.aspect, {{(int)AspectMode::Fit, "Fit"}, {(int)AspectMode::Zoom, "Zoom"}, {(int)AspectMode::Stretch, "Stretch"}});
	const bool on_card = demo_mode_ == "settings-direct" || (video_ && video_->sharpens_on_card());
	row("Sharpening", on_card ? "Makes a soft picture crisper, most visibly below 1080p. Done on the graphics card."
		: "Makes a soft picture crisper, most visibly below 1080p. Uses some processor time for every picture.");
	changed |= slider("##sharpen", &settings.sharpen, 0, 100, settings.sharpen == 0 ? "Off" : nullptr);
	if(on_card)
		changed |= toggle_row("Better enlarging", "When the picture is smaller than the window, such as 720p on a big screen, edges and text stay crisp and lines smooth. "
			"Work for the graphics card: turn it off if the picture gets less steady.", &settings.upscale);
	row("Glow around the picture", "Soft light from the picture where it doesn't fill the screen, instead of black bars.");
	changed |= slider("##glow", &settings.glow, 0, 100, settings.glow == 0 ? "Off" : nullptr);
	row("Statistics", "Numbers in a corner of the stream. Figures are the four that matter: frame rate, bitrate, missed pictures and ping. Everything adds the details and how evenly the last minute arrived.");
	changed |= pick("##stats", settings.stats, {{(int)StatsView::Off, "Off"}, {(int)StatsView::Figures, "Figures"}, {(int)StatsView::Full, "Everything"}});
	end_card();

	if(!is_mobile_platform())
	{
		begin_card("window", "Window");
		changed |= toggle_row("Full screen while streaming", "F11 switches at any time.", &settings.fullscreen);
		row("Size of texts and buttons", "Larger is easier to read from the sofa. It is only used as far as the window has room for it.");
		if(pick("##uisize", settings.ui_size, {{100, "Normal"}, {125, "Large"}, {150, "Largest"}}))
		{
			changed = true;
			ui_size_changed_ = true;
		}
		end_card();
	}

	static const std::vector<std::pair<BadConnection, const char *>> bad_connection{{BadConnection::Suggest, "Suggest a lower resolution"},
		{BadConnection::Lower, "Lower the resolution"}, {BadConnection::Nothing, "Do nothing"}};
	const char *now = "";
	for(const auto &o : bad_connection)
		if(o.first == settings.bad_connection)
			now = o.second;
	if(begin_folded_card("struggles", "When the connection struggles", now))
	{
		std::string detail = "After a stream that kept stuttering, the next one starts one resolution lower; after a long steady one it goes back up.";
		int local = settings.video_local.stepped_down(settings.auto_step_local).resolution;
		int remote = settings.video_remote.stepped_down(settings.auto_step_remote).resolution;
		if(settings.auto_quality && (local != settings.video_local.resolution || remote != settings.video_remote.resolution))
			detail += " Right now: " + std::to_string(local) + "p at home, " + std::to_string(remote) + "p away.";
		changed |= toggle_row("Adjust the resolution by itself", detail.c_str(), &settings.auto_quality);
		row("When it stays bad", "During a stream. Going on with a lower resolution takes a pause of a few seconds; it lasts until you are back here. "
			"Over the internet it is only ever suggested.", 260);
		changed |= choice<BadConnection>("##badconnection", settings.bad_connection, bad_connection);
		end_card();
	}

	const std::string graphics = std::string("VSync ") + (settings.vsync ? "on" : "off") + ", direct video " + (settings.direct_video && settings.hardware_decoding ? "on" : "off");
	if(begin_folded_card("graphics", "Screen and graphics", graphics.c_str()))
	{
		changed |= toggle_row("Hardware decoding", "Decodes video on the graphics chip. Turn off only if the picture is broken. Applies from the next connection.", &settings.hardware_decoding);
		std::string detail = Settings::direct_video_default() || demo_mode_ == "settings-direct" ? "" : "Experimental on this system. ";
		detail += "Decoded pictures stay on the graphics chip instead of being copied into memory and back, which saves time and power for each one. "
			"Needs hardware decoding. Farplay checks the picture and goes back to the usual way if it comes out wrong; "
			"turn it off if you still see a black, green or flickering one. ";
		detail += SDL_strcmp(SDL_GetPlatform(), "Linux") == 0 ? "Applies the next time Farplay starts." : "Applies from the next connection.";
		changed |= toggle_row("Direct video", detail.c_str(), &settings.direct_video);
		changed |= toggle_row("VSync", "Prevents tearing. Turning it off can lower the delay slightly.", &settings.vsync);
#if defined(SDL_PLATFORM_WINDOWS) || defined(SDL_PLATFORM_APPLE)
		changed |= toggle_row("HDR output", "Experimental. Shows HDR video with its full brightness on an HDR display instead of toning it down. "
			"Needs \"H.265, HDR\" as the format and HDR turned on for the display. Applies the next time Farplay starts.", &settings.hdr_output);
#endif
		end_card();
	}

	if(is_mobile_platform())
		return;
	const std::string replay = settings.replay_seconds > 0 ? "Instant replay, " + std::to_string(settings.replay_seconds) + " seconds" : std::string("Instant replay off");
	if(begin_folded_card("recording", "Recording", replay.c_str()))
	{
		row_note("Videos are saved exactly as the console sends them, so recording costs no picture quality and hardly any processor time. "
			"F10 starts and stops a recording; F9 saves the last seconds when instant replay is on.");
		row("Instant replay", "Keeps the last seconds of the stream in memory, ready to be saved after something worth keeping has happened. "
			"For this the console is asked for a complete picture every ten seconds, which can cost a little quality on a slow connection.");
		changed |= choice<int>("##replay", settings.replay_seconds, {{0, "Off"}, {15, "The last 15 seconds"}, {30, "The last 30 seconds"}, {60, "The last minute"}});
		changed |= toggle_row("Record the sound", "Applies from the next connection.", &settings.record_audio);
		// Only made when there is something to put in it, or to be looked at
		static const std::string shown_folder = video_folder(false);
		if(link_row("Open the folder", shown_folder.c_str(), Icon::Record))
		{
			const std::string folder = video_folder(true);
			std::string url = "file:///" + folder;
			// file:///C:/... on Windows, file:///home/... elsewhere
			if(!folder.empty() && folder[0] == '/')
				url = "file://" + folder;
			for(char &c : url)
				if(c == '\\')
					c = '/';
			if(folder.empty())
				toast("No folder could be made for videos");
			else if(!SDL_OpenURL(url.c_str()))
				toast("The folder couldn't be opened");
		}
		row_note("The files are Matroska videos (.mkv). VLC and mpv play them everywhere; Windows' own player needs its HEVC extension for H.265 streams.");
		end_card();
	}
}

void App::draw_sound_settings(bool &changed)
{
	begin_card("sound", "Sound");
	row("Volume", "Also in the stream menu, and with Ctrl and the arrow keys during a stream.");
	changed |= slider("##volume", &settings.volume, 0, 100, settings.volume == 0 ? "Off" : nullptr);
	changed |= toggle_row("Night mode", "Makes voices and quiet sounds louder and explosions softer, for playing late or with the volume down.", &settings.night_sound);
	row("Output device", "If it is unplugged, the sound moves to the system's default until it is back.", 280);
	changed |= device_combo("##out", settings.audio_out_device, audio_playback_device_names());
	end_card();

	begin_card("mic", "Microphone");
	row("Microphone", "Which one the console hears.", 280);
	changed |= device_combo("##in", settings.audio_in_device, audio_recording_device_names());
	changed |= toggle_row("Reduce background noise", "Takes fans, keyboards and the like out of what the microphone picks up. Turn it off for anything that isn't a voice.", &settings.mic_noise_reduction);
	changed |= toggle_row("Turn the microphone on when connecting", "Otherwise it stays muted until you turn it on in the stream menu.", &settings.start_mic_unmuted);
	end_card();
}

void App::draw_controller_settings(bool &changed)
{
	if(!settings.active_profile.empty())
	{
		std::string note = "These are the controls of the profile \"" + settings.active_profile + "\".";
		text_colored_wrapped(col::link, note.c_str());
	}
	begin_card("controller", "Controller");
	row("Vibration", "A DualSense connected by USB can play the game's full haptic feedback. Other controllers get regular rumble.");
	changed |= choice<HapticsMode>("##haptics", settings.haptics, {{HapticsMode::Auto, "Haptics when possible"}, {HapticsMode::RumbleOnly, "Rumble only"}, {HapticsMode::Off, "Off"}});
	row("Vibration strength", "For rumble. Full haptic feedback keeps the strength the game gives it.");
	changed |= slider("##rumble", &settings.rumble_strength, 0, 100, settings.rumble_strength == 0 ? "Off" : nullptr);
	changed |= toggle_row("Adaptive triggers", "Trigger resistance on a DualSense.", &settings.adaptive_triggers);
	row("Stick dead zone", "Ignores small stick movements. Raise it if a worn stick drifts.");
	changed |= slider("##deadzone", &settings.stick_deadzone, 0, 30);
	if(InputThread::supported())
		changed |= toggle_row("Send buttons at once", "Reads the controller on the side, so a press doesn't wait for the picture being drawn. Turn it off if a controller misbehaves during a stream.", &settings.fast_input);
	changed |= toggle_row("Swap the bottom and right buttons", "For controllers with a Nintendo-style layout.", &settings.swap_cross_circle);
	if(is_mobile_platform())
		changed |= toggle_row("Use this device's motion sensors", "When the controller has none of its own, or with touch controls.", &settings.device_motion);
	else
	{
		row("Mouse", "Touchpad: hold the left button and move to swipe, right-click presses it. "
			"Camera: the mouse moves the right stick, left button is R2, right button L2, middle button R3; F1 frees the pointer.");
		changed |= choice<MouseMode>("##mouse", settings.mouse_mode, {{MouseMode::Touchpad, "Touchpad"}, {MouseMode::Camera, "Camera (right stick)"}, {MouseMode::Off, "Not used"}});
		if(settings.mouse_mode == MouseMode::Camera)
		{
			row("Mouse speed", "How far the stick tilts for a given mouse movement. Also adjust the camera speed in the game itself.");
			changed |= slider("##mousespeed", &settings.mouse_sensitivity, 10, 400);
		}
	}
	end_card();

	begin_card("gyro", "Aiming with motion", is_mobile_platform()
		? "Turn this device, or a controller with motion sensors, to move the camera: fine aim with your hands, large turns with the stick."
		: "Turn a controller that has motion sensors (DualSense, DualShock 4, Switch Pro) to move the camera: fine aim with your hands, large turns with the stick.");
	row("Motion moves the camera", "The motion is added to the right stick, so it works in every game. Turn it off for games that have motion aiming of their own.");
	changed |= choice<GyroAim>("##gyro", settings.gyro_aim, {{GyroAim::Off, "Never"}, {GyroAim::WhileL2, "While L2 is held (aiming)"}, {GyroAim::Always, "Always"}});
	if(settings.gyro_aim != GyroAim::Off)
	{
		row("Motion speed", "How far the camera moves for a given turn. Also depends on the camera speed set in the game.");
		changed |= slider("##gyrospeed", &settings.gyro_sensitivity, 10, 400);
		changed |= toggle_row("Reverse left and right", nullptr, &settings.gyro_invert_x);
		changed |= toggle_row("Reverse up and down", nullptr, &settings.gyro_invert_y);
	}
	end_card();

	begin_card("assist", "Button help", "For buttons that are tiring or impossible to hold down or to press quickly. Works with controllers, the keyboard and the touch controls.");
	row("Press once to hold", "These buttons stay held after one press, until they are pressed again.");
	changed |= button_set("##hold", settings.hold_buttons);
	row("Rapid fire", "These buttons press themselves again and again while held.");
	changed |= button_set("##turbo", settings.turbo_buttons);
	if(!settings.turbo_buttons.empty())
	{
		row("Rapid fire speed", "Presses a second.");
		const std::string rate = std::to_string(settings.turbo_rate) + " / s";
		changed |= slider("##turborate", &settings.turbo_rate, 2, 20, rate.c_str());
	}
	end_card();

	const int moved = (int)settings.pad_map.size();
	const std::string buttons = moved ? std::to_string(moved) + " changed" : settings.swap_sticks ? "Sticks swapped" : "As usual";
	if(begin_folded_card("padmap", "Controller buttons", buttons.c_str()))
	{
		std::string connected;
		for(const std::string &name : gamepads_.names())
			connected += (connected.empty() ? "" : ", ") + name;
		std::string pressed;
		ChiakiControllerState pad_state = gamepads_.state();
		for(int i = 0; i < kPadInputButtonCount; i++)
		{
			PadInput input = (PadInput)i;
			bool down = input == PadInput::L2 ? pad_state.l2_state > 0x20 : input == PadInput::R2 ? pad_state.r2_state > 0x20
				: (pad_state.buttons & pad_input_button(input)) != 0;
			if(down)
				pressed += (pressed.empty() ? "" : ", ") + std::string(pad_input_name(input));
		}
		const std::string line = "Give a button of your controller another job: back paddles, a broken button, or a layout you like better. " + (connected.empty()
			? std::string("No controller is connected.") : "Connected: " + connected + ". The console sees: " + (pressed.empty() ? "nothing pressed" : pressed) + ".");
		row_note(line.c_str());
		changed |= toggle_row("Swap the sticks", "The left stick does what the right one usually does, and the other way round.", &settings.swap_sticks);
		std::vector<std::pair<int, const char *>> targets;
		targets.push_back({kPadTargetNone, "Nothing"});
		targets.push_back({kPadTargetMic, "Microphone on and off"});
		if(!is_mobile_platform())
		{
			targets.push_back({kPadTargetScreenshot, "Take a screenshot"});
			targets.push_back({kPadTargetReplay, "Save the last seconds (instant replay)"});
		}
		for(int i = 0; i < kPadInputButtonCount; i++)
			targets.push_back({i, pad_input_name((PadInput)i)});
		// What every button does when nothing was changed here
		Settings plain;
		plain.swap_cross_circle = settings.swap_cross_circle;
		auto defaults = plain.resolved_pad_map();
		auto current = settings.resolved_pad_map();
		for(int i = 0; i < (int)PadSource::Count; i++)
		{
			ImGui::PushID(i);
			row(pad_source_name((PadSource)i));
			int target = current[i];
			if(choice<int>("##target", target, targets))
			{
				if(target == defaults[i])
					settings.pad_map.erase(i);
				else
					settings.pad_map[i] = target;
				changed = true;
			}
			ImGui::PopID();
		}
		if(!settings.pad_map.empty() && link_row("Restore the usual buttons", nullptr, Icon::Refresh))
		{
			settings.pad_map.clear();
			changed = true;
		}
		end_card();
	}

	if(is_mobile_platform())
		return;
	const bool usual_keys = settings.key_map == Settings::default_key_map();
	if(begin_folded_card("keys", "Keyboard", usual_keys ? "The standard keys" : "Your own keys"))
	{
		row_note("Select a button, then press the key to use for it. Esc cancels.");
		ImDrawList *dl = ImGui::GetWindowDrawList();
		const ImVec2 start = ImGui::GetCursorScreenPos();
		const float all = ImGui::GetContentRegionAvail().x, gap = dp(28), high = dp(46), key_w = dp(128);
		const int columns = all > dp(540) ? 2 : 1, count = (int)PadInput::Count, rows = (count + columns - 1) / columns;
		const float each = (all - gap * (float)(columns - 1)) / (float)columns;
		for(int i = 0; i < count; i++)
		{
			const PadInput input = (PadInput)i;
			const ImVec2 at(start.x + (float)(i / rows) * (each + gap), start.y + (float)(i % rows) * high);
			ImGui::PushID(i);
			draw_text_cut(dl, ImVec2(at.x, at.y + dp(14)), each - key_w - dp(10), pad_input_name(input), 15.5f, u32(col::text));
			std::string key = "Not set";
			for(const auto &entry : settings.key_map)
			{
				if(entry.second == input)
				{
					const char *name = SDL_GetScancodeName((SDL_Scancode)entry.first);
					key = name && *name ? name : "Key " + std::to_string(entry.first);
					break;
				}
			}
			const bool waiting = rebinding_input_ == i;
			ImGui::SetCursorScreenPos(ImVec2(at.x + each - key_w, at.y + (high - dp(36)) * 0.5f));
			if(icon_text_button((waiting ? std::string("Press a key...###key") : key + "###key").c_str(), Icon::None, ImVec2(key_w, dp(36)), waiting ? Look::Main : Look::Quiet, 14.5f))
				rebinding_input_ = waiting ? -1 : i;
			ImGui::PopID();
		}
		ImGui::SetCursorScreenPos(ImVec2(start.x, start.y + (float)rows * high));
		if(!usual_keys && link_row("Restore the standard keys", nullptr, Icon::Refresh))
		{
			settings.key_map = Settings::default_key_map();
			rebinding_input_ = -1;
			changed = true;
		}
		ImGui::Dummy(ImVec2(0, dp(4)));
		end_card();
	}
}

void App::draw_touch_settings(bool &changed)
{
	if(!settings.active_profile.empty())
	{
		std::string note = "Opacity, size and layout belong to the profile \"" + settings.active_profile + "\".";
		text_colored_wrapped(col::link, note.c_str());
	}
	begin_card("touch", "On-screen controls", "A controller on the screen, for touch screens. Touching the picture anywhere else works the console's touchpad.");
	row("Show", "Automatic shows them when the screen is touched and hides them when a controller is used.", 260);
	changed |= pick("##mode", settings.touch_controls, {{(int)TouchControlsMode::Auto, "Automatic"}, {(int)TouchControlsMode::Always, "Always"}, {(int)TouchControlsMode::Never, "Never"}});
	row("Opacity", "How much of the picture shows through the buttons.");
	changed |= slider("##opacity", &settings.touch_opacity, 15, 100);
	row("Size", "All buttons together. Each one can be changed by itself below.");
	changed |= slider("##scale", &settings.touch_scale, 60, 150);
	const std::string arranged = settings.touch_layout.empty() ? "Move every button to where your thumbs are, make it larger or smaller, or hide it."
		: std::to_string(settings.touch_layout.size()) + (settings.touch_layout.size() == 1 ? " button was" : " buttons were") + " moved, resized or hidden.";
	if(link_row("Arrange the buttons", arranged.c_str(), Icon::Touch))
		open_touch_editor();
	end_card();
}

void App::draw_connection_settings(bool &changed)
{
	begin_card("psn", "PlayStation Network");
	const bool has_tokens = settings.psn_signed_in() && !settings.psn_refresh_token.empty();
	const std::string who = has_tokens ? (settings.psn_online_id.empty() ? "Signed in" : "Signed in as " + settings.psn_online_id)
		: settings.psn_signed_in() ? "The sign-in has expired" : "Not signed in";
	row(who.c_str(), "Needed to pair with a console and to play over the internet.", 150);
	const ImVec2 size(ImGui::CalcItemWidth(), 0);
	if(has_tokens)
	{
		if(ui::button("Sign out", size))
			show_confirm("Sign out?", "Paired consoles keep working on your home network. Playing over the internet needs you to sign in again.",
				"Sign out", [this] { psn_sign_out(); }, true);
	}
	else if(primary_button("Sign in", size))
	{
		after_psn_login_ = nullptr;
		psn_begin_sign_in();
	}
	end_card();

	begin_card("behaviour", "Connecting");
	changed |= toggle_row("Wake the console when connecting", "Without asking first when it is in rest mode.", &settings.wake_on_connect);
	changed |= toggle_row("Reconnect by itself", "When a running stream is cut off, tries to get it back without asking.", &settings.auto_reconnect);
	changed |= toggle_row("Try harder over the internet", "Tries many more ports when connecting away from home. Helps on phone hotspots and some mobile networks; connecting takes longer.", &settings.port_guessing);
	row("When closing a stream", "What happens to the console when the window is closed or the disconnect shortcut is used.", 260);
	changed |= choice<DisconnectAction>("##disconnect", settings.disconnect_action,
		{{DisconnectAction::Ask, "Ask"}, {DisconnectAction::StayOn, "Leave the console on"}, {DisconnectAction::Sleep, "Put the console in rest mode"}});
	changed |= toggle_row("Type for the console on this device", "Experimental. When the console asks for text, a text field opens here instead of the console's "
		"on-screen keyboard. Turn it off again if text entry on the console stops working. Applies from the next connection.", &settings.console_keyboard);
	end_card();
}

void App::draw_help_settings(bool &changed)
{
	begin_card("streams", "How streams went");
	if(link_row("Last stream", "Where the time went, and what stood out", Icon::Chart))
		open_stream_report();
	if(link_row("Past streams", "How smooth each one was, at home and away, to compare", Icon::Clock))
		open_history();
	changed |= toggle_row("Stream reports", "Notes how each stream went: delays, lost pictures, sound. Kept on this device; nothing in it "
		"names you, your console or your network.", &settings.stream_reports);
	end_card();

	begin_card("trouble", "When something is wrong");
	if(link_row("Log", "What the app has been doing since it started", Icon::Info))
		open_dialog(Dialog::Log);
	if(link_row("Last crash", "If Farplay ever stopped by itself: what happened, to pass on", Icon::Warning))
		open_crash_report(false);
	changed |= toggle_row("Detailed log", "Records much more about the connection. Useful when reporting a problem.", &settings.verbose_log);
	end_card();

	begin_card("app", "Farplay");
	changed |= toggle_row("Look for new versions", "Asks GitHub once a day whether there is a newer Farplay, and says so on the start screen. "
		"Nothing about you or your console is sent, and nothing is installed by itself.", &settings.update_check);
	if(link_row("About Farplay", "Version, licences and what it is made of", Icon::Help))
		open_dialog(Dialog::About);
	end_card();
}

void App::leave_settings()
{
	if(settings_dirty_)
		save_settings();
	rebinding_input_ = -1;
	g_help_column = false;
	g_help = HelpText();
	stream_menu_focus_ = true;
	home_focus_pending_ = true;
	screen_ = settings_return_;
	request_redraw();
}

void App::draw_settings()
{
	struct Tab { const char *name; Icon icon; const char *about; };
	static const Tab tabs[] = {
		{"Video", Icon::Screen, "How the picture is sent and shown."},
		{"Sound", Icon::Sound, "What you hear, and what the console hears from you."},
		{"Controller", Icon::Controller, "How controllers, the keyboard and the mouse play the console."},
		{"On-screen controls", Icon::Touch, "The controller that is drawn on touch screens."},
		{"Profiles", Icon::Layers, "Another set of controls for a game that needs different ones."},
		{"Connection", Icon::Network, "Your account, and what happens when a stream begins and ends."},
		{"Help and reports", Icon::Help, "How streams went, and what to look at when something is wrong."},
	};
	constexpr int tab_count = (int)SDL_arraysize(tabs);
	settings_tab_ = std::clamp(settings_tab_, 0, tab_count - 1);

	draw_root_begin("settings");
	draw_backdrop(ImGui::GetWindowDrawList(), col::accent, 0.07f);
	const PageShape shape = page_shape();
	const bool narrow = shape == PageShape::Narrow, low = shape == PageShape::Low;
	const float left = safe_min_.x, width = safe_max_.x - left, bar = top_bar_height(), margin = dp(narrow ? 14 : 20);
	const float nav_w = narrow ? 0 : dp(low ? 178 : 208), help_w = !narrow && width >= dp(1080) ? dp(300) : 0;
	const float content_w = std::min(width - nav_w - help_w - margin * 2 - (nav_w > 0 ? dp(18) : 0) - (help_w > 0 ? dp(24) : 0), dp(760));
	g_help_column = help_w > 0;

	// Up and down stay in the list of pages or in the page
	const ImGuiContext &g = *ImGui::GetCurrentContext();
	const bool up_down = g.NavMoveScoringItems && (g.NavMoveDir == ImGuiDir_Up || g.NavMoveDir == ImGuiDir_Down);
	// What is above the page is only next to it when nothing of the page is scrolled away
	static bool more_above = false;
	const bool stay = up_down && g.NavMoveDir == ImGuiDir_Up && more_above;
	ImGui::PushItemFlag(ImGuiItemFlags_NoNav, stay);
	bool leave = draw_top_bar("Settings", left + margin + dp(narrow ? 6 : 12), width - margin * 2);
	ImGui::PopItemFlag();
	auto go_to = [&](int tab) {
		if(tab == settings_tab_)
			return;
		settings_tab_ = tab;
		rebinding_input_ = -1; // no longer waiting for a key
		g_help = HelpText();
		settings_scroll_up_ = true;
	};
	if(dialog_ == Dialog::None && !input_was_taken_ && rebinding_input_ < 0)
	{
		const int step = (int)ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) - (int)ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false);
		if(step)
		{
			go_to((settings_tab_ + step + tab_count) % tab_count);
			settings_focus_pending_ = true;
		}
	}

	const float top = safe_min_.y + bar;
	ImGuiWindow *list = nullptr;
	ImGuiID list_id = 0;
	ImRect list_at;
	float tabs_h = 0;
	if(narrow)
	{
		// Tabs as a line to scroll where there is no room for a side bar
		tabs_h = dp(52);
		ImGui::SetCursorScreenPos(ImVec2(left, top));
		ImGui::BeginChild("tabs", ImVec2(width, tabs_h), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_HorizontalScrollbar);
		ImGui::PushItemFlag(ImGuiItemFlags_NoNav, stay);
		float x = ImGui::GetCursorScreenPos().x + margin;
		const float y = ImGui::GetCursorScreenPos().y;
		for(int i = 0; i < tab_count; i++)
		{
			const float w = measure(tabs[i].name, 14.5f, i == settings_tab_).x + dp(30);
			ImGui::SetCursorScreenPos(ImVec2(x, y + dp(4)));
			if(icon_text_button(tabs[i].name, Icon::None, ImVec2(w, dp(38)), i == settings_tab_ ? Look::Main : Look::Quiet, 14.5f))
				go_to(i);
			if(i == settings_tab_ && (settings_scroll_up_ || ImGui::IsWindowAppearing()))
				ImGui::SetScrollHereX(0.5f);
			x += w + dp(8);
		}
		ImGui::PopItemFlag();
		ImGui::SetCursorScreenPos(ImVec2(x + margin - dp(8), y));
		ImGui::Dummy(ImVec2(0, 0));
		if(ImGui::IsMouseDragging(ImGuiMouseButton_Left) && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
			ImGui::SetScrollX(ImGui::GetScrollX() - ImGui::GetIO().MouseDelta.x);
		ImGui::EndChild();
	}
	else
	{
		ImGui::SetCursorScreenPos(ImVec2(left, top));
		ImGui::BeginChild("nav", ImVec2(margin + nav_w, safe_max_.y - top), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings);
		list = ImGui::GetCurrentWindow();
		ImGui::PushItemFlag(ImGuiItemFlags_NoNav, up_down && g.NavWindow != list && g.NavWindow != list->RootWindow);
		ImDrawList *dl = ImGui::GetWindowDrawList();
		const float each = low ? std::min(dp(40), (safe_max_.y - top - dp(12)) / (float)tab_count - dp(3)) : dp(46);
		ImVec2 at = ImGui::GetCursorScreenPos();
		at.x += margin;
		at.y += dp(4);
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, dp(12));
		for(int i = 0; i < tab_count; i++)
		{
			ImGui::SetCursorScreenPos(at);
			ImGui::PushID(i);
			const bool selected = settings_tab_ == i;
			if(ImGui::InvisibleButton("tab", ImVec2(nav_w, each), ImGuiButtonFlags_EnableNav))
				go_to(i);
			if(selected)
			{
				list_id = ImGui::GetItemID();
				list_at = ImGui::WindowRectAbsToRel(list, g.LastItemData.NavRect);
			}
			ImGui::PopID();
			const ImVec2 b(at.x + nav_w, at.y + each);
			const bool lit = ImGui::IsItemHovered();
			if(selected || lit)
				dl->AddRectFilled(at, b, u32(col::surface_hi, selected ? 1.0f : 0.5f), dp(12));
			if(selected)
				dl->AddRectFilled(ImVec2(at.x, at.y + dp(11)), ImVec2(at.x + dp(3), b.y - dp(11)), u32(col::link), dp(2));
			const float m = (at.y + b.y) * 0.5f;
			draw_icon(dl, tabs[i].icon, ImVec2(at.x + dp(23), m), dp(19), u32(selected ? col::link : col::text_dim));
			const ImVec2 size = measure(tabs[i].name, 15, selected);
			draw_text(dl, ImVec2(at.x + dp(43), m - size.y * 0.5f), tabs[i].name, 15, u32(selected || lit ? col::text : col::text_dim), selected);
			at.y += each + dp(3);
		}
		ImGui::PopStyleVar();
		ImGui::PopItemFlag();
		ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + dp(6)));
		ImGui::Dummy(ImVec2(0, 0));
		touch_scroll();
		ImGui::EndChild();
	}

	// With a controller and no column for them, explanations stand below the page
	const bool strip = !g_help_column && pad_navigation_;
	std::string below = g_help.text.empty() ? tabs[settings_tab_].about : g_help.text;
	// There is no room for paragraphs
	for(size_t i; (i = below.find("\n\n")) != std::string::npos;)
		below.replace(i, 2, " ");
	const float strip_h = strip ? std::max(dp(narrow ? 118 : 68), measure(below.c_str(), 13.5f, false, content_w - dp(28)).y + dp(26)) : 0, hints_h = !low && pad_navigation_ ? dp(44) : 0;
	const float x = left + margin + (nav_w > 0 ? nav_w + dp(18) : 0), content_top = top + tabs_h;
	const float content_h = safe_max_.y - content_top - strip_h - hints_h;
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(6), dp(4)));
	ImGui::SetCursorScreenPos(ImVec2(x - dp(6), content_top));
	const bool in_list = list && g.NavWindow == list;
	ImGui::PushItemFlag(ImGuiItemFlags_NoNav, up_down && in_list);
	ImGui::BeginChild("content", ImVec2(content_w + dp(26), content_h), ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings);
	ImGui::PopStyleVar();
	if(settings_scroll_up_)
		ImGui::SetScrollY(0);
	settings_scroll_up_ = false;
	// Keep the rows readable on very wide windows
	ImGui::BeginChild("column", ImVec2(std::min(content_w, ImGui::GetContentRegionAvail().x), 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings);
	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, dp(6)));
	if(settings_focus_pending_ && settings_tab_ != 0)
	{
		settings_focus_pending_ = false;
		focus_next_row();
	}
	bool changed = false;
	switch(settings_tab_)
	{
		case 0:
			draw_video_settings(changed);
			break;
		case 1:
			draw_sound_settings(changed);
			break;
		case 2:
			draw_controller_settings(changed);
			break;
		case 3:
			draw_touch_settings(changed);
			break;
		case 4:
			draw_profile_settings();
			break;
		case 5:
			draw_connection_settings(changed);
			break;
		default:
			draw_help_settings(changed);
			break;
	}
	if(changed)
		apply_settings();
	ImGui::PopStyleVar();
	ImGui::EndChild();
	ImGui::Dummy(ImVec2(0, dp(16)));
	touch_scroll();
	// The strip below took room from the page: what is selected stays to be seen
	static float strip_was = 0;
	if(strip_h > strip_was && navigating() && !in_list && g.NavWindow->RootWindow == ImGui::GetCurrentWindow()->RootWindow && g.NavWindow != g.NavWindow->RootWindow)
		ImGui::ScrollToRectEx(ImGui::GetCurrentWindow(), ImGui::WindowRectRelToAbs(g.NavWindow, g.NavWindow->NavRectRel[ImGuiNavLayer_Main]), ImGuiScrollFlags_KeepVisibleEdgeY);
	strip_was = strip_h;
	more_above = ImGui::GetScrollY() > 0 && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
	ImGui::EndChild();
	ImGui::PopItemFlag();
	// No control at the height of the page's name: the first one
	const bool no_result = g.NavMoveScoringItems && !g.NavMoveResultLocal.ID && !g.NavMoveResultOther.ID;
	if(no_result && stay)
		settings_scroll_up_ = true; // the first line: its heading, and then what is above
	else if(no_result && in_list && g.NavMoveDir == ImGuiDir_Right)
		settings_focus_pending_ = true;
	else if(no_result && list && !in_list && g.NavMoveDir == ImGuiDir_Left && g.NavWindow && g.NavWindow != list->RootWindow && g.NavWindow->RootWindow == list->RootWindow)
	{
		ImGui::SetNavWindow(list);
		ImGui::SetNavID(list_id, ImGuiNavLayer_Main, list->NavRootFocusScopeId, list_at);
	}

	ImDrawList *dl = ImGui::GetWindowDrawList();
	if(help_w > 0)
	{
		const float hx = x + content_w + dp(44), hy = content_top + dp(16);
		if(g_help.text.empty())
		{
			draw_text(dl, ImVec2(hx, hy), tabs[settings_tab_].name, 17, u32(col::text), true);
			const std::string about = std::string(tabs[settings_tab_].about) + "\n\nPoint at a line, or move to it, to read more about it here.";
			draw_text(dl, ImVec2(hx, hy + dp(30)), about.c_str(), 14, u32(col::text_dim), false, help_w - dp(20));
		}
		else
		{
			const float h = measure(g_help.title.c_str(), 17, true, help_w - dp(20)).y;
			draw_text(dl, ImVec2(hx, hy), g_help.title.c_str(), 17, u32(col::text), true, help_w - dp(20));
			draw_text(dl, ImVec2(hx, hy + h + dp(10)), g_help.text.c_str(), 14, u32(col::text_dim), false, help_w - dp(20));
		}
	}
	else if(strip)
	{
		const ImVec2 a(x, content_top + content_h + dp(4)), b(x + content_w, a.y + strip_h - dp(10));
		dl->AddRectFilled(a, b, u32(col::surface_hi), dp(12));
		dl->PushClipRect(a, b, true);
		draw_text(dl, ImVec2(a.x + dp(14), a.y + dp(8)), below.c_str(), 13.5f, u32(col::text), false, content_w - dp(28));
		dl->PopClipRect();
	}
	draw_pad_hints(x, {{PadButton::Confirm, "Change"}, {PadButton::Cancel, "Back"}, {PadButton::Shoulders, "Other pages"}});
	draw_root_end();
	if(leave || back_pressed())
		leave_settings();
}

void App::draw_profile_settings()
{
	std::string wanted = settings.active_profile;
	bool picked = false;
	begin_card("profiles", "Profiles", "A profile is another set of controls, for a game that needs different ones: controller buttons, keyboard keys, the mouse, "
		"the touch layout, motion aiming and button help. Picture and sound settings are the same for every profile.");
	row("Controls in use", "What you change under Controller and On-screen controls goes to these.");
	if(begin_combo("##active", settings.active_profile.empty() ? "Standard" : settings.active_profile.c_str()))
	{
		if(ImGui::Selectable("Standard", settings.active_profile.empty()))
		{
			wanted.clear();
			picked = true;
		}
		for(const GameProfile &profile : settings.profiles)
		{
			if(ImGui::Selectable(profile.name.c_str(), profile.name == settings.active_profile))
			{
				wanted = profile.name;
				picked = true;
			}
		}
		ImGui::EndCombo();
	}
	if(toggle_row("Switch by itself", "On your home network the console says which game is running. A profile made for that game is then used while it runs, "
		"and the standard controls otherwise. Over the internet, pick the profile in the stream menu.", &settings.auto_profiles))
		mark_settings_dirty();
	end_card();

	std::string remove;
	if(!settings.profiles.empty())
	{
		begin_card("list", "Your profiles");
		for(size_t i = 0; i < settings.profiles.size(); i++)
		{
			GameProfile &profile = settings.profiles[i];
			ImGui::PushID((int)i);
			const std::string game = profile.title_id.empty() ? std::string("Not tied to a game: used when you pick it.")
				: "For " + (profile.title_name.empty() ? profile.title_id : profile.title_name) + ". It is used by itself while that game runs on a console at home.";
			row(profile.name.c_str(), game.c_str(), 200);
			const float gap = dp(8), half = (ImGui::CalcItemWidth() - gap) / 2;
			const bool in_use = profile.name == settings.active_profile;
			ImGui::BeginDisabled(in_use);
			if(ui::button(in_use ? "In use" : "Use", ImVec2(half, 0)))
			{
				wanted = profile.name;
				picked = true;
			}
			ImGui::EndDisabled();
			ImGui::SameLine(0, gap);
			if(ui::button("Delete", ImVec2(half, 0)))
				remove = profile.name;
			// A game that is running now can be given to a profile that has none, and taken away again
			if(profile.title_id.empty() && !running_title_id_.empty() && !settings.find_profile_for_title(running_title_id_))
			{
				const std::string label = "Use " + profile.name + " for " + (running_title_name_.empty() ? running_title_id_ : running_title_name_);
				if(link_row(label.c_str(), "The game that is running now", Icon::Layers))
				{
					profile.title_id = running_title_id_;
					profile.title_name = running_title_name_;
					mark_settings_dirty();
				}
			}
			else if(!profile.title_id.empty())
			{
				const std::string label = "No longer tie " + profile.name + " to the game";
				if(link_row(label.c_str(), profile.title_name.empty() ? profile.title_id.c_str() : profile.title_name.c_str(), Icon::Close))
				{
					profile.title_id.clear();
					profile.title_name.clear();
					mark_settings_dirty();
				}
			}
			ImGui::PopID();
		}
		end_card();
	}

	const bool game_known = !running_title_id_.empty() && !settings.find_profile_for_title(running_title_id_);
	const std::string game_name = running_title_name_.empty() ? running_title_id_ : running_title_name_;
	begin_card("new", "New profile", game_known
		? ("The console is running " + game_name + ". A new profile starts as a copy of the controls in use now.").c_str()
		: "Starts as a copy of the controls in use now. Make it while the game is running on a console at home and it can be tied to that game.");
	ImGui::Dummy(ImVec2(0, dp(2)));
	const float button_w = dp(120), gap = dp(10);
	ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - button_w - gap);
	bool enter = ImGui::InputTextWithHint("##newprofile", game_known ? game_name.c_str() : "Name, for example the game's", new_profile_name_, sizeof(new_profile_name_),
		ImGuiInputTextFlags_EnterReturnsTrue);
	ImGui::SameLine(0, gap);
	std::string name = trim(new_profile_name_);
	if(name.empty() && game_known)
		name = game_name;
	bool taken = !name.empty() && settings.find_profile(name) != nullptr;
	ImGui::BeginDisabled(name.empty() || taken);
	bool create = primary_button("Create", ImVec2(button_w, 0));
	ImGui::EndDisabled();
	if(taken)
		text_colored_wrapped(col::warn, "There is already a profile with this name.");
	if(game_known)
		toggle_row(("Use it whenever " + game_name + " runs").c_str(), nullptr, &new_profile_for_game_);
	else
		ImGui::Dummy(ImVec2(0, dp(2)));
	end_card();

	if((create || enter) && !name.empty() && !taken)
	{
		bool tie = game_known && new_profile_for_game_;
		if(settings.add_profile(name, tie ? running_title_id_ : std::string(), tie ? running_title_name_ : std::string()))
		{
			new_profile_name_[0] = 0;
			apply_settings();
			toast("Profile \"" + name + "\" made and in use. Change its controls under Controller and On-screen controls.");
		}
	}
	if(!remove.empty())
	{
		show_confirm("Delete \"" + remove + "\"?", "The profile's controls are gone for good. The standard controls stay as they are.", "Delete", [this, remove] {
			settings.remove_profile(remove);
			apply_settings();
		}, true);
	}
	else if(picked)
		use_profile(wanted, false);
}

} // namespace fp
