// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "app.h"
#include "audio.h"
#include "log.h"
#include "ui.h"
#include "util.h"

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
	if(ImGui::BeginCombo(id, preview))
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

bool toggle_row(const char *label, const char *description, bool *value)
{
	row(label, description);
	// Switches sit at the right edge of their column
	float w = dp(46);
	ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - w));
	ImGui::PushID(label);
	bool changed = toggle("##toggle", value);
	ImGui::PopID();
	return changed;
}

bool device_combo(const char *id, std::string &value, const std::vector<std::string> &devices)
{
	bool changed = false;
	const char *preview = value.empty() ? "System default" : value.c_str();
	if(ImGui::BeginCombo(id, preview))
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

void section(const char *text)
{
	ImGui::Dummy(ImVec2(0, dp(6)));
	heading(text);
}

} // namespace

void App::draw_video_settings(const char *id, VideoSettings &video, bool &changed)
{
	ImGui::PushID(id);
	if(begin_rows("rows"))
	{
		row("Resolution", "PS5 streams up to 1080p; a PS4 that isn't a Pro up to 720p.");
		changed |= choice<int>("##res", video.resolution, {{360, "360p"}, {540, "540p"}, {720, "720p"}, {1080, "1080p"}});
		row("Frame rate");
		changed |= choice<int>("##fps", video.fps, {{30, "30 frames per second"}, {60, "60 frames per second"}});
		row("Video format", "H.265 looks better at the same bitrate (PS5 only). HDR needs an HDR game and is shown tone-mapped.");
		changed |= choice<ChiakiCodec>("##codec", video.codec, {{CHIAKI_CODEC_H264, "H.264"}, {CHIAKI_CODEC_H265, "H.265 (HEVC)"}, {CHIAKI_CODEC_H265_HDR, "H.265 with HDR"}});
		char desc[128];
		SDL_snprintf(desc, sizeof(desc), "Higher looks better but needs a faster connection. Automatic is %d Mbit/s for this resolution.",
			video.default_bitrate() / 1000);
		row("Bitrate", desc);
		int mbit = video.bitrate / 1000;
		if(ImGui::SliderInt("##bitrate", &mbit, 0, 50, mbit == 0 ? "Automatic" : "%d Mbit/s", ImGuiSliderFlags_AlwaysClamp))
		{
			video.bitrate = mbit * 1000;
			changed = true;
		}
		end_rows();
	}
	ImGui::PopID();
}

void App::draw_settings()
{
	draw_root_begin("settings");
	if(draw_top_bar("Settings", true))
	{
		if(settings_dirty_)
			save_settings();
		rebinding_input_ = -1;
		screen_ = settings_return_;
	}

	static const char *tabs[] = {"Video", "Audio", "Controller", "Touch controls", "General"};
	const int tab_count = 5;
	float h = top_bar_height();
	float margin = dp(20);
	ImVec2 area_pos(safe_min_.x, safe_min_.y + h + 1);
	ImVec2 area_size(safe_max_.x - safe_min_.x, safe_max_.y - area_pos.y);
	bool narrow = area_size.x < dp(720);
	float nav_w = narrow ? 0 : dp(210);

	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(margin, margin));
	if(!narrow)
	{
		ImGui::SetCursorScreenPos(area_pos);
		ImGui::BeginChild("nav", ImVec2(nav_w, area_size.y), ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings);
		for(int i = 0; i < tab_count; i++)
		{
			bool selected = settings_tab_ == i;
			ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
			ImGui::PushStyleColor(ImGuiCol_Button, selected ? col::surface_hi : ImVec4(0, 0, 0, 0));
			ImGui::PushStyleColor(ImGuiCol_Text, selected ? col::text : col::text_dim);
			if(ImGui::Button(tabs[i], ImVec2(-FLT_MIN, dp(42))))
				settings_tab_ = i;
			ImGui::PopStyleColor(2);
			ImGui::PopStyleVar();
		}
		ImGui::EndChild();
		ImGui::GetWindowDrawList()->AddLine(ImVec2(area_pos.x + nav_w, area_pos.y), ImVec2(area_pos.x + nav_w, safe_max_.y), u32(col::border));
	}

	ImGui::SetCursorScreenPos(ImVec2(area_pos.x + nav_w, area_pos.y));
	ImGui::BeginChild("content", ImVec2(area_size.x - nav_w, area_size.y), ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings);
	ImGui::PopStyleVar();

	if(narrow)
	{
		// Tabs as a row of buttons where there is no room for a side bar
		for(int i = 0; i < tab_count; i++)
		{
			if(i > 0)
				ImGui::SameLine(0, dp(6));
			bool selected = settings_tab_ == i;
			ImGui::PushStyleColor(ImGuiCol_Button, selected ? col::accent : col::surface_hi);
			if(ImGui::Button(tabs[i]))
				settings_tab_ = i;
			ImGui::PopStyleColor();
		}
		ImGui::Dummy(ImVec2(0, dp(4)));
	}

	// Keep the rows readable on very wide windows
	float content_w = std::min(ImGui::GetContentRegionAvail().x, dp(760));
	ImGui::BeginChild("column", ImVec2(content_w, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings);
	bool changed = false;

	switch(settings_tab_)
	{
		case 0: // Video
		{
			heading("At home");
			text_dim_wrapped("Used when the console is on the same network as this device.");
			draw_video_settings("local", settings.video_local, changed);
			section("Away from home");
			text_dim_wrapped("Used over the internet, where less bandwidth is usually available.");
			draw_video_settings("remote", settings.video_remote, changed);
			section("Display");
			if(begin_rows("display"))
			{
				changed |= toggle_row("Hardware decoding", "Decodes video on the graphics chip. Turn off only if the picture is broken.", &settings.hardware_decoding);
				changed |= toggle_row("VSync", "Prevents tearing. Turning it off can lower the delay slightly.", &settings.vsync);
				if(!is_mobile_platform())
					changed |= toggle_row("Full screen while streaming", "F11 switches at any time.", &settings.fullscreen);
				row("Picture size", "Fit shows everything; Zoom fills the screen and crops; Stretch fills it and distorts.");
				changed |= choice<AspectMode>("##aspect", settings.aspect, {{AspectMode::Fit, "Fit"}, {AspectMode::Zoom, "Zoom"}, {AspectMode::Stretch, "Stretch"}});
				changed |= toggle_row("Show statistics", "Bitrate, frame rate and losses in a corner of the stream.", &settings.show_stats);
				end_rows();
			}
			text_dim_wrapped("Resolution, frame rate, format, bitrate and hardware decoding apply from the next connection.");
			break;
		}
		case 1: // Audio
		{
			heading("Sound");
			if(begin_rows("audio"))
			{
				row("Volume");
				changed |= ImGui::SliderInt("##volume", &settings.volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
				row("Output device", "Applies from the next connection.");
				changed |= device_combo("##out", settings.audio_out_device, audio_playback_device_names());
				row("Microphone", "Applies the next time the microphone is turned on.");
				changed |= device_combo("##in", settings.audio_in_device, audio_recording_device_names());
				changed |= toggle_row("Turn the microphone on when connecting", "Otherwise it stays muted until you turn it on in the stream menu.", &settings.start_mic_unmuted);
				end_rows();
			}
			break;
		}
		case 2: // Controller
		{
			heading("Controller");
			if(begin_rows("controller"))
			{
				row("Vibration", "A DualSense connected by USB can play the game's full haptic feedback. Other controllers get regular rumble.");
				changed |= choice<HapticsMode>("##haptics", settings.haptics, {{HapticsMode::Auto, "Haptics when possible"}, {HapticsMode::RumbleOnly, "Rumble only"}, {HapticsMode::Off, "Off"}});
				row("Vibration strength");
				changed |= ImGui::SliderInt("##rumble", &settings.rumble_strength, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
				changed |= toggle_row("Adaptive triggers", "Trigger resistance on a DualSense.", &settings.adaptive_triggers);
				row("Stick dead zone", "Ignores small stick movements. Raise it if a worn stick drifts.");
				changed |= ImGui::SliderInt("##deadzone", &settings.stick_deadzone, 0, 30, "%d%%", ImGuiSliderFlags_AlwaysClamp);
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
						changed |= ImGui::SliderInt("##mousespeed", &settings.mouse_sensitivity, 10, 400, "%d%%", ImGuiSliderFlags_AlwaysClamp);
					}
				}
				end_rows();
			}

			section("Controller buttons");
			text_dim_wrapped("Give a button of your controller another job: back paddles, a broken button, or a layout you like better.");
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
				std::string line = connected.empty() ? "No controller is connected."
					: "Connected: " + connected + ". The console sees: " + (pressed.empty() ? "nothing pressed" : pressed) + ".";
				text_dim_wrapped(line.c_str());
			}
			if(begin_rows("padmap"))
			{
				changed |= toggle_row("Swap the sticks", "The left stick does what the right one usually does, and the other way round.", &settings.swap_sticks);
				std::vector<std::pair<int, const char *>> targets;
				targets.push_back({kPadTargetNone, "Nothing"});
				targets.push_back({kPadTargetMic, "Microphone on and off"});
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
				end_rows();
			}
			if(!settings.pad_map.empty())
			{
				ImGui::Dummy(ImVec2(0, dp(4)));
				if(ui::button("Restore the usual buttons"))
				{
					settings.pad_map.clear();
					changed = true;
				}
			}

			if(!is_mobile_platform())
			{
				section("Keyboard");
				text_dim_wrapped("Select a button, then press the key to use for it. Esc cancels.");
				ImGui::Dummy(ImVec2(0, dp(2)));
				float avail = ImGui::GetContentRegionAvail().x;
				int columns = avail > dp(560) ? 2 : 1;
				float gap = dp(12);
				float cell_w = (avail - gap * (columns - 1)) / columns;
				float key_w = dp(128);
				for(int i = 0; i < (int)PadInput::Count; i++)
				{
					PadInput input = (PadInput)i;
					if(i % columns != 0)
						ImGui::SameLine(0, gap);
					ImGui::PushID(i);
					ImGui::BeginGroup();
					ImVec2 pos = ImGui::GetCursorScreenPos();
					ImGui::AlignTextToFramePadding();
					ImGui::TextUnformatted(pad_input_name(input));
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
					bool waiting = rebinding_input_ == i;
					ImGui::SetCursorScreenPos(ImVec2(pos.x + cell_w - key_w, pos.y));
					if(waiting)
						ImGui::PushStyleColor(ImGuiCol_Button, col::accent);
					if(ImGui::Button(waiting ? "Press a key..." : key.c_str(), ImVec2(key_w, 0)))
						rebinding_input_ = waiting ? -1 : i;
					if(waiting)
						ImGui::PopStyleColor();
					ImGui::EndGroup();
					ImGui::PopID();
				}
				ImGui::Dummy(ImVec2(0, dp(4)));
				if(ui::button("Restore the default keys"))
				{
					settings.key_map = Settings::default_key_map();
					rebinding_input_ = -1;
					changed = true;
				}
			}
			break;
		}
		case 3: // Touch
		{
			heading("Touch controls");
			text_dim_wrapped("An on-screen controller for touch screens. Touching the picture anywhere else works the console's touchpad.");
			if(begin_rows("touch"))
			{
				row("Show", "Automatic shows them when the screen is touched and hides them when a controller is used.");
				changed |= choice<TouchControlsMode>("##mode", settings.touch_controls, {{TouchControlsMode::Auto, "Automatically"}, {TouchControlsMode::Always, "Always"}, {TouchControlsMode::Never, "Never"}});
				row("Opacity");
				changed |= ImGui::SliderInt("##opacity", &settings.touch_opacity, 15, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
				row("Size");
				changed |= ImGui::SliderInt("##scale", &settings.touch_scale, 60, 150, "%d%%", ImGuiSliderFlags_AlwaysClamp);
				std::string arranged = settings.touch_layout.empty() ? "Move every button to where your thumbs are, make it larger or smaller, or hide it."
					: std::to_string(settings.touch_layout.size()) + (settings.touch_layout.size() == 1 ? " button was" : " buttons were") + " moved, resized or hidden.";
				row("Layout", arranged.c_str());
				if(ui::button("Arrange the buttons", ImVec2(-FLT_MIN, 0)))
					open_touch_editor();
				end_rows();
			}
			break;
		}
		default: // General
		{
			heading("PlayStation Network");
			bool has_tokens = settings.psn_signed_in() && !settings.psn_refresh_token.empty();
			if(begin_rows("psn"))
			{
				std::string who = has_tokens ? (settings.psn_online_id.empty() ? "Signed in" : "Signed in as " + settings.psn_online_id)
					: settings.psn_signed_in() ? "The sign-in has expired" : "Not signed in";
				row(who.c_str(), "Needed to pair with a console and to play over the internet.");
				if(has_tokens)
				{
					if(ui::button("Sign out", ImVec2(-FLT_MIN, 0)))
						show_confirm("Sign out?", "Paired consoles keep working on your home network. Playing over the internet needs you to sign in again.",
							"Sign out", [this] { psn_sign_out(); });
				}
				else if(primary_button("Sign in", ImVec2(-FLT_MIN, 0)))
				{
					after_psn_login_ = nullptr;
					psn_begin_sign_in();
				}
				end_rows();
			}

			section("Connecting");
			if(begin_rows("behaviour"))
			{
				changed |= toggle_row("Wake the console when connecting", "Without asking first when it is in rest mode.", &settings.wake_on_connect);
				changed |= toggle_row("Reconnect by itself", "When a running stream is cut off, tries once to get it back without asking.", &settings.auto_reconnect);
				changed |= toggle_row("Type for the console on this device", "Experimental. When the console asks for text, a text field opens here instead of the console's "
					"on-screen keyboard. Turn it off again if text entry on the console stops working. Applies from the next connection.", &settings.console_keyboard);
				changed |= toggle_row("Try harder over the internet", "Tries many more ports when connecting away from home. Helps on phone hotspots and some mobile networks; connecting takes longer.", &settings.port_guessing);
				row("When closing a stream", "What happens to the console when the window is closed or the disconnect shortcut is used.");
				changed |= choice<DisconnectAction>("##disconnect", settings.disconnect_action,
					{{DisconnectAction::Ask, "Ask"}, {DisconnectAction::StayOn, "Leave the console on"}, {DisconnectAction::Sleep, "Put the console in rest mode"}});
				end_rows();
			}

			section("Troubleshooting");
			if(begin_rows("debug"))
			{
				changed |= toggle_row("Detailed log", "Records much more about the connection. Useful when reporting a problem.", &settings.verbose_log);
				row("Log", "What the app has been doing since it started.");
				if(ui::button("Show log", ImVec2(-FLT_MIN, 0)))
					open_dialog(Dialog::Log);
				row("About");
				if(ui::button("About Farplay", ImVec2(-FLT_MIN, 0)))
					open_dialog(Dialog::About);
				end_rows();
			}
			break;
		}
	}
	if(changed)
		apply_settings();
	ImGui::EndChild();
	ImGui::Dummy(ImVec2(0, dp(20)));
	touch_scroll();
	ImGui::EndChild();
	draw_root_end();
}

} // namespace fp
