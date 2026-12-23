// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "app.h"
#include "audio.h"
#include "log.h"
#include "screenshot.h"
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

// A list of controller buttons to tick, shown as a drop-down. Returns true when it changed.
bool button_set(const char *id, std::set<int> &buttons)
{
	std::string preview;
	for(int b : buttons)
		preview += (preview.empty() ? "" : ", ") + std::string(pad_input_name((PadInput)b));
	if(preview.empty())
		preview = "None";
	bool changed = false;
	if(ImGui::BeginCombo(id, preview.c_str(), ImGuiComboFlags_HeightLarge))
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
		const bool home = &video == &settings.video_local;
		LearnedBitrates &all_learned = home ? settings.learned_bitrate_local : settings.learned_bitrate_remote;
		const int learned = all_learned.of(video.resolution);
		const int automatic = video.automatic_bitrate(home, learned);
		char desc[256];
		SDL_snprintf(desc, sizeof(desc), learned > 0
			? "Higher looks better but needs a faster connection. Automatic is %.3g Mbit/s right now, which is what earlier streams showed this connection to carry."
			: "Higher looks better but needs a faster connection. Automatic starts at %.3g Mbit/s and then follows what each stream shows the connection to carry.",
			automatic / 1000.0);
		row("Bitrate", desc);
		int mbit = video.bitrate / 1000;
		if(ImGui::SliderInt("##bitrate", &mbit, 0, 50, mbit == 0 ? "Automatic" : "%d Mbit/s", ImGuiSliderFlags_AlwaysClamp))
		{
			video.bitrate = mbit * 1000;
			changed = true;
		}
		if(video.bitrate == 0 && learned > 0)
		{
			row("Learned bitrate", "Worth doing after a change to the network, such as a new cable or router.");
			if(ui::button("Start over", ImVec2(ImGui::GetContentRegionAvail().x, 0)))
			{
				all_learned = LearnedBitrates();
				changed = true;
			}
		}
		row("Smoothness", home ? "What to do when the network delivers pictures unevenly. Automatic keeps one or two back while that evens out the movement; "
				"Quickest always shows the newest one. Needs VSync."
			: "Smoothest keeps up to three pictures back, for the evenest movement over the internet. Each one is about 17 ms of delay. Needs VSync.");
		changed |= choice<Smoothness>("##smoothness", home ? settings.smoothness_local : settings.smoothness_remote,
			{{Smoothness::Quickest, "Quickest"}, {Smoothness::Auto, "Automatic"}, {Smoothness::Smoothest, "Smoothest"}});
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

	static const char *tabs[] = {"Video", "Audio", "Controller", "Touch controls", "Profiles", "General"};
	const int tab_count = 6;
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
			{
				settings_tab_ = i;
				rebinding_input_ = -1; // no longer waiting for a key
			}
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
			{
				// On to the next line where the window is too small for all of them
				ImGui::SameLine(0, dp(6));
				if(ImGui::GetContentRegionAvail().x < ImGui::CalcTextSize(tabs[i]).x + ImGui::GetStyle().FramePadding.x * 2)
					ImGui::NewLine();
			}
			bool selected = settings_tab_ == i;
			ImGui::PushStyleColor(ImGuiCol_Button, selected ? col::accent : col::surface_hi);
			if(ImGui::Button(tabs[i]))
			{
				settings_tab_ = i;
				rebinding_input_ = -1; // no longer waiting for a key
			}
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
			int resolution_local = settings.video_local.resolution, resolution_remote = settings.video_remote.resolution;
			draw_video_settings("local", settings.video_local, changed);
			section("Away from home");
			text_dim_wrapped("Used over the internet, where less bandwidth is usually available.");
			draw_video_settings("remote", settings.video_remote, changed);
			// A resolution chosen by hand is where automatic quality starts from again
			if(settings.video_local.resolution != resolution_local)
				settings.auto_step_local = 0;
			if(settings.video_remote.resolution != resolution_remote)
				settings.auto_step_remote = 0;
			section("Display");
			if(begin_rows("display"))
			{
				changed |= toggle_row("Hardware decoding", "Decodes video on the graphics chip. Turn off only if the picture is broken.", &settings.hardware_decoding);
				{
					std::string detail = Settings::direct_video_default() || demo_mode_ == "settings-direct" ? "" : "Experimental on this system. ";
					detail += "Decoded pictures stay on the graphics chip instead of being copied into memory and back, which saves time and power for each one. "
						"Needs hardware decoding. Farplay checks the picture and goes back to the usual way if it comes out wrong; "
						"turn it off if you still see a black, green or flickering one. ";
					detail += SDL_strcmp(SDL_GetPlatform(), "Linux") == 0 ? "Applies the next time Farplay starts." : "Applies from the next connection.";
					changed |= toggle_row("Direct video", detail.c_str(), &settings.direct_video);
				}
				changed |= toggle_row("VSync", "Prevents tearing. Turning it off can lower the delay slightly.", &settings.vsync);
				if(!is_mobile_platform())
					changed |= toggle_row("Full screen while streaming", "F11 switches at any time.", &settings.fullscreen);
				row("Picture size", "Fit shows everything; Zoom fills the screen and crops; Stretch fills it and distorts.");
				changed |= choice<AspectMode>("##aspect", settings.aspect, {{AspectMode::Fit, "Fit"}, {AspectMode::Zoom, "Zoom"}, {AspectMode::Stretch, "Stretch"}});
				row("Glow around the picture", "Soft light from the picture where it doesn't fill the screen, instead of black bars.");
				changed |= ImGui::SliderInt("##glow", &settings.glow, 0, 100, settings.glow == 0 ? "Off" : "%d%%", ImGuiSliderFlags_AlwaysClamp);
				changed |= toggle_row("Show statistics", "Bitrate, frame rate and losses in a corner of the stream, and how evenly the last minute arrived.", &settings.show_stats);
				const bool on_card = demo_mode_ == "settings-direct" || (video_ && video_->sharpens_on_card());
				row("Sharpening", on_card ? "Makes a soft picture crisper, most visibly below 1080p. Done on the graphics card."
					: "Makes a soft picture crisper, most visibly below 1080p. Uses some processor time for every picture.");
				changed |= ImGui::SliderInt("##sharpen", &settings.sharpen, 0, 100, settings.sharpen == 0 ? "Off" : "%d%%", ImGuiSliderFlags_AlwaysClamp);
				if(on_card)
					changed |= toggle_row("Better enlarging", "When the picture is smaller than the window, such as 720p on a big screen, edges and text stay crisp and lines smooth. "
						"Work for the graphics card: turn it off if the picture gets less steady.", &settings.upscale);
				{
					std::string detail = "After a stream that kept stuttering, the next one starts one resolution lower; after a long steady one it goes back up.";
					int local = settings.video_local.stepped_down(settings.auto_step_local).resolution;
					int remote = settings.video_remote.stepped_down(settings.auto_step_remote).resolution;
					if(settings.auto_quality && (local != settings.video_local.resolution || remote != settings.video_remote.resolution))
						detail += " Right now: " + std::to_string(local) + "p at home, " + std::to_string(remote) + "p away.";
					changed |= toggle_row("Adjust the resolution by itself", detail.c_str(), &settings.auto_quality);
				}
				row("When the connection stays bad", "During a stream. Going on with a lower resolution takes a pause of a few seconds; it lasts until you are back here. "
					"Over the internet it is only ever suggested.");
				changed |= choice<BadConnection>("##badconnection", settings.bad_connection,
					{{BadConnection::Suggest, "Suggest a lower resolution"}, {BadConnection::Lower, "Lower the resolution"}, {BadConnection::Nothing, "Do nothing"}});
#if defined(SDL_PLATFORM_WINDOWS) || defined(SDL_PLATFORM_APPLE)
				changed |= toggle_row("HDR output", "Experimental. Shows HDR video with its full brightness on an HDR display instead of toning it down. "
					"Needs \"H.265 with HDR\" as the video format and HDR turned on for the display. Applies the next time Farplay starts.", &settings.hdr_output);
#endif
				end_rows();
			}
			text_dim_wrapped("Resolution, frame rate, format, bitrate and hardware decoding apply from the next connection.");
			if(!is_mobile_platform())
			{
				section("Recording");
				text_dim_wrapped("Videos are saved exactly as the console sends them, so recording costs no picture quality and hardly any processor time. "
					"F10 starts and stops a recording; F9 saves the last seconds when instant replay is on.");
				if(begin_rows("recording"))
				{
					row("Instant replay", "Keeps the last seconds of the stream in memory, ready to be saved after something worth keeping has happened. "
						"For this the console is asked for a complete picture every ten seconds, which can cost a little quality on a slow connection.");
					changed |= choice<int>("##replay", settings.replay_seconds, {{0, "Off"}, {15, "The last 15 seconds"}, {30, "The last 30 seconds"}, {60, "The last minute"}});
					changed |= toggle_row("Record the sound", "Applies from the next connection.", &settings.record_audio);
					// Only made when there is something to put in it, or to be looked at
					static const std::string shown_folder = video_folder(false);
					row("Saved to", shown_folder.c_str());
					if(ui::button("Open the folder", ImVec2(-FLT_MIN, 0)))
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
					end_rows();
				}
				text_dim_wrapped("The files are Matroska videos (.mkv). VLC and mpv play them everywhere; Windows' own player needs its HEVC extension for H.265 streams.");
			}
			break;
		}
		case 1: // Audio
		{
			heading("Sound");
			if(begin_rows("audio"))
			{
				row("Volume");
				changed |= ImGui::SliderInt("##volume", &settings.volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
				changed |= toggle_row("Night mode", "Makes voices and quiet sounds louder and explosions softer, for playing late or with the volume down.", &settings.night_sound);
				row("Output device", "If it is unplugged, the sound moves to the system's default until it is back.");
				changed |= device_combo("##out", settings.audio_out_device, audio_playback_device_names());
				row("Microphone", "Applies the next time the microphone is turned on.");
				changed |= device_combo("##in", settings.audio_in_device, audio_recording_device_names());
				changed |= toggle_row("Reduce background noise", "Takes fans, keyboards and the like out of what the microphone picks up. Turn it off for anything that isn't a voice.", &settings.mic_noise_reduction);
				changed |= toggle_row("Turn the microphone on when connecting", "Otherwise it stays muted until you turn it on in the stream menu.", &settings.start_mic_unmuted);
				end_rows();
			}
			break;
		}
		case 2: // Controller
		{
			if(!settings.active_profile.empty())
			{
				std::string note = "These are the controls of the profile \"" + settings.active_profile + "\".";
				text_colored_wrapped(col::accent_hi, note.c_str());
				ImGui::Dummy(ImVec2(0, dp(2)));
			}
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
						changed |= ImGui::SliderInt("##mousespeed", &settings.mouse_sensitivity, 10, 400, "%d%%", ImGuiSliderFlags_AlwaysClamp);
					}
				}
				end_rows();
			}

			section("Aiming with motion");
			text_dim_wrapped(is_mobile_platform()
				? "Turn this device, or a controller with motion sensors, to move the camera: fine aim with your hands, large turns with the stick."
				: "Turn a controller that has motion sensors (DualSense, DualShock 4, Switch Pro) to move the camera: fine aim with your hands, large turns with the stick.");
			if(begin_rows("gyro"))
			{
				row("Motion moves the camera", "The motion is added to the right stick, so it works in every game. Turn it off for games that have motion aiming of their own.");
				changed |= choice<GyroAim>("##gyro", settings.gyro_aim, {{GyroAim::Off, "Never"}, {GyroAim::WhileL2, "While L2 is held (aiming)"}, {GyroAim::Always, "Always"}});
				if(settings.gyro_aim != GyroAim::Off)
				{
					row("Motion speed", "How far the camera moves for a given turn. Also depends on the camera speed set in the game.");
					changed |= ImGui::SliderInt("##gyrospeed", &settings.gyro_sensitivity, 10, 400, "%d%%", ImGuiSliderFlags_AlwaysClamp);
					changed |= toggle_row("Reverse left and right", nullptr, &settings.gyro_invert_x);
					changed |= toggle_row("Reverse up and down", nullptr, &settings.gyro_invert_y);
				}
				end_rows();
			}

			section("Button help");
			text_dim_wrapped("For buttons that are tiring or impossible to hold down or to press quickly. Works with controllers, the keyboard and the touch controls.");
			if(begin_rows("assist"))
			{
				row("Press once to hold", "These buttons stay held after one press, until they are pressed again.");
				changed |= button_set("##hold", settings.hold_buttons);
				row("Rapid fire", "These buttons press themselves again and again while held.");
				changed |= button_set("##turbo", settings.turbo_buttons);
				if(!settings.turbo_buttons.empty())
				{
					row("Rapid fire speed");
					changed |= ImGui::SliderInt("##turborate", &settings.turbo_rate, 2, 20, "%d presses a second", ImGuiSliderFlags_AlwaysClamp);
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
			if(!settings.active_profile.empty())
			{
				std::string note = "Opacity, size and layout belong to the profile \"" + settings.active_profile + "\".";
				text_colored_wrapped(col::accent_hi, note.c_str());
				ImGui::Dummy(ImVec2(0, dp(2)));
			}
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
		case 4: // Profiles
			draw_profile_settings();
			break;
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
				changed |= toggle_row("Stream reports", "Notes how each stream went: delays, lost pictures, sound. Kept on this device; nothing in it "
					"names you, your console or your network.", &settings.stream_reports);
				row("Last stream", "Where the time went, and what stood out.");
				if(ui::button("Show report", ImVec2(-FLT_MIN, 0)))
					open_stream_report();
				row("Past streams", "How smooth each one was, at home and away, to compare: with a cable and without, say.");
				if(ui::button("Show the list", ImVec2(-FLT_MIN, 0)))
					open_history();
				row("Last crash", "If Farplay ever stopped by itself: what happened, to pass on. Kept on this device only.");
				if(ui::button("Show crash report", ImVec2(-FLT_MIN, 0)))
					open_crash_report(false);
				row("Log", "What the app has been doing since it started.");
				if(ui::button("Show log", ImVec2(-FLT_MIN, 0)))
					open_dialog(Dialog::Log);
				changed |= toggle_row("Look for new versions", "Asks GitHub once a day whether there is a newer Farplay, and says so on the start screen. "
					"Nothing about you or your console is sent, and nothing is installed by itself.", &settings.update_check);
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

void App::draw_profile_settings()
{
	heading("Profiles");
	text_dim_wrapped("A profile is another set of controls, for a game that needs different ones: controller buttons, keyboard keys, the mouse, "
		"the touch layout, motion aiming and button help. Picture and sound settings are the same for every profile.");

	std::string wanted = settings.active_profile;
	bool picked = false;
	bool auto_changed = false;
	if(begin_rows("profiles"))
	{
		row("Controls in use", "What you change under Controller and Touch controls goes to these.");
		if(ImGui::BeginCombo("##active", settings.active_profile.empty() ? "Standard" : settings.active_profile.c_str()))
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
		row("Switch by itself", "On your home network the console says which game is running. A profile made for that game is then used while it runs, "
			"and the standard controls otherwise. Over the internet, pick the profile in the stream menu.");
		float w = dp(46);
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - w));
		auto_changed = toggle("##auto", &settings.auto_profiles);
		end_rows();
	}
	if(auto_changed)
		mark_settings_dirty();

	std::string remove;
	if(!settings.profiles.empty())
	{
		ImGui::Dummy(ImVec2(0, dp(6)));
		heading("Your profiles");
		if(begin_rows("list"))
		{
			for(size_t i = 0; i < settings.profiles.size(); i++)
			{
				GameProfile &profile = settings.profiles[i];
				ImGui::PushID((int)i);
				std::string game = profile.title_id.empty() ? "Not tied to a game: used when you pick it."
					: "For " + (profile.title_name.empty() ? profile.title_id : profile.title_name) + ".";
				row(profile.name.c_str(), game.c_str());
				float gap = ImGui::GetStyle().ItemSpacing.x;
				float third = (ImGui::GetContentRegionAvail().x - gap) / 2;
				bool in_use = profile.name == settings.active_profile;
				ImGui::BeginDisabled(in_use);
				if(ui::button(in_use ? "In use" : "Use", ImVec2(third, 0)))
				{
					wanted = profile.name;
					picked = true;
				}
				ImGui::EndDisabled();
				ImGui::SameLine();
				if(ui::button("Delete", ImVec2(third, 0)))
					remove = profile.name;
				// A game that is running now can be given to a profile that has none, and taken away again
				if(profile.title_id.empty() && !running_title_id_.empty() && !settings.find_profile_for_title(running_title_id_))
				{
					std::string label = "Use for " + (running_title_name_.empty() ? running_title_id_ : running_title_name_);
					if(ui::button(label.c_str(), ImVec2(-FLT_MIN, 0)))
					{
						profile.title_id = running_title_id_;
						profile.title_name = running_title_name_;
						mark_settings_dirty();
					}
				}
				else if(!profile.title_id.empty())
				{
					if(ui::button("No longer tie it to the game", ImVec2(-FLT_MIN, 0)))
					{
						profile.title_id.clear();
						profile.title_name.clear();
						mark_settings_dirty();
					}
				}
				ImGui::PopID();
			}
			end_rows();
		}
	}

	ImGui::Dummy(ImVec2(0, dp(6)));
	heading("New profile");
	bool game_known = !running_title_id_.empty() && !settings.find_profile_for_title(running_title_id_);
	std::string game_name = running_title_name_.empty() ? running_title_id_ : running_title_name_;
	text_dim_wrapped(game_known
		? ("The console is running " + game_name + ". A new profile starts as a copy of the controls in use now.").c_str()
		: "Starts as a copy of the controls in use now. Make it while the game is running on a console at home and it can be tied to that game.");
	ImGui::Dummy(ImVec2(0, dp(2)));
	float button_w = dp(120);
	ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - button_w - ImGui::GetStyle().ItemSpacing.x);
	bool enter = ImGui::InputTextWithHint("##newprofile", game_known ? game_name.c_str() : "Name, for example the game's", new_profile_name_, sizeof(new_profile_name_),
		ImGuiInputTextFlags_EnterReturnsTrue);
	ImGui::SameLine();
	std::string name = trim(new_profile_name_);
	if(name.empty() && game_known)
		name = game_name;
	bool taken = !name.empty() && settings.find_profile(name) != nullptr;
	ImGui::BeginDisabled(name.empty() || taken);
	bool create = primary_button("Create", ImVec2(button_w, 0));
	ImGui::EndDisabled();
	if(game_known)
	{
		toggle("##forgame", &new_profile_for_game_);
		ImGui::SameLine();
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(("Use it whenever " + game_name + " runs").c_str());
	}
	if(taken)
		text_colored_wrapped(col::warn, "There is already a profile with this name.");

	if((create || enter) && !name.empty() && !taken)
	{
		bool tie = game_known && new_profile_for_game_;
		if(settings.add_profile(name, tie ? running_title_id_ : std::string(), tie ? running_title_name_ : std::string()))
		{
			new_profile_name_[0] = 0;
			apply_settings();
			toast("Profile \"" + name + "\" made and in use. Change its controls under Controller and Touch controls.");
		}
	}
	if(!remove.empty())
	{
		show_confirm("Delete \"" + remove + "\"?", "The profile's controls are gone for good. The standard controls stay as they are.", "Delete", [this, remove] {
			settings.remove_profile(remove);
			apply_settings();
		});
	}
	else if(picked)
		use_profile(wanted, false);
}

} // namespace fp
