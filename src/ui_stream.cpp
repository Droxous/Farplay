// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "app.h"
#include "ui.h"
#include "util.h"

#include <algorithm>

namespace fp {

using namespace ui;

void App::draw_connecting()
{
	draw_root_begin("connecting");
	const ImGuiViewport *vp = ImGui::GetMainViewport();
	ImVec2 center(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f);
	ImDrawList *dl = ImGui::GetWindowDrawList();

	float icon_h = dp(72);
	bool ps5 = flow_.console.ps5;
	float icon_w = ps5 ? icon_h * 0.52f : icon_h * 1.15f;
	if(vp->Size.y >= dp(320)) // the mini window has no room for it
		draw_console(dl, ImVec2(center.x - icon_w * 0.5f, center.y - dp(150)), icon_h, ps5, u32(col::text, 0.9f));

	ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 1.45f);
	ImVec2 ns = ImGui::CalcTextSize(flow_.console.name.c_str());
	dl->AddText(ImVec2(center.x - ns.x * 0.5f, center.y - dp(60)), u32(col::text), flow_.console.name.c_str());
	ImGui::PopFont();

	std::string status = flow_.status;
	if(status.empty() && session_)
		status = session_->status();
	if(status.empty())
		status = "Connecting...";
	if(flow_.attempts > 1 && flow_.phase == ConnectPhase::Starting && flow_.cancel_ms == 0)
		status += "  (attempt " + std::to_string(flow_.attempts) + ")";
	ImVec2 ss = ImGui::CalcTextSize(status.c_str());
	float spin_r = dp(10);
	float total = spin_r * 2 + dp(12) + ss.x;
	ImGui::SetCursorScreenPos(ImVec2(center.x - total * 0.5f, center.y - dp(14)));
	spinner(spin_r);
	dl->AddText(ImVec2(center.x - total * 0.5f + spin_r * 2 + dp(12), center.y - dp(14) + spin_r - ss.y * 0.5f), u32(col::text_dim), status.c_str());

	if(flow_.psn)
	{
		const char *note = "Connecting over the internet can take up to a minute.";
		ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.86f);
		ImVec2 ts = ImGui::CalcTextSize(note);
		dl->AddText(ImVec2(center.x - ts.x * 0.5f, center.y + dp(22)), u32(col::text_dim, 0.8f), note);
		ImGui::PopFont();
	}

	float bw = dp(180);
	ImGui::SetCursorScreenPos(ImVec2(center.x - bw * 0.5f, center.y + dp(64)));
	ImGui::BeginDisabled(flow_.cancel_ms != 0);
	if(ui::button("Cancel", ImVec2(bw, dp(44))))
		cancel_connect();
	ImGui::EndDisabled();
	ImGui::SetItemDefaultFocus();
	if(dialog_ == Dialog::None && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) && flow_.cancel_ms == 0)
		cancel_connect();
	draw_root_end();
}

bool App::stream_handle_hotkey(const SDL_Event &event)
{
	// Ctrl, Alt and the like introduce shortcuts, except where one of them is a button of
	// the game itself (crouching, often): then it is that, and nothing but that
	SDL_Keymod shortcut_mods = SDL_KMOD_NONE;
	if(event.type == SDL_EVENT_KEY_DOWN)
	{
		shortcut_mods = event.key.mod;
		static const struct { SDL_Scancode key; SDL_Keymod mod; } modifiers[] = {
			{SDL_SCANCODE_LCTRL, SDL_KMOD_LCTRL}, {SDL_SCANCODE_RCTRL, SDL_KMOD_RCTRL},
			{SDL_SCANCODE_LALT, SDL_KMOD_LALT}, {SDL_SCANCODE_RALT, SDL_KMOD_RALT},
			{SDL_SCANCODE_LGUI, SDL_KMOD_LGUI}, {SDL_SCANCODE_RGUI, SDL_KMOD_RGUI},
		};
		for(const auto &m : modifiers)
			if(settings.key_map.count((int)m.key))
				shortcut_mods &= (SDL_Keymod)~m.mod;
	}
	if(event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat)
	{
		SDL_Scancode sc = event.key.scancode;
		bool ctrl = (shortcut_mods & SDL_KMOD_CTRL) != 0;
		bool alt = (shortcut_mods & SDL_KMOD_ALT) != 0;
		if(sc == SDL_SCANCODE_F1 || sc == SDL_SCANCODE_AC_BACK || sc == SDL_SCANCODE_MENU || (ctrl && sc == SDL_SCANCODE_M))
		{
			toggle_stream_menu();
			return true;
		}
		if(sc == SDL_SCANCODE_F11 || (alt && sc == SDL_SCANCODE_RETURN))
		{
			set_fullscreen(!(SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN));
			return true;
		}
		// Unless the game has that key
		if(sc == SDL_SCANCODE_F7 && !is_mobile_platform() && !settings.key_map.count((int)sc))
		{
			set_mini(!mini_);
			return true;
		}
		if(ctrl && sc == SDL_SCANCODE_S)
		{
			settings.show_stats = !settings.show_stats;
			mark_settings_dirty();
			return true;
		}
		if(ctrl && sc == SDL_SCANCODE_Q)
		{
			request_disconnect();
			return true;
		}
		// Phones and tablets have nowhere the user could reach to put a file
		if((sc == SDL_SCANCODE_F12 || (ctrl && sc == SDL_SCANCODE_P)) && !is_mobile_platform())
		{
			save_stream_screenshot();
			return true;
		}
		if(sc == SDL_SCANCODE_F9 && !is_mobile_platform())
		{
			save_replay();
			return true;
		}
		if(sc == SDL_SCANCODE_F10 && !is_mobile_platform())
		{
			toggle_recording();
			return true;
		}
	}
	if(event.type == SDL_EVENT_KEY_DOWN && (shortcut_mods & SDL_KMOD_CTRL)
		&& (event.key.scancode == SDL_SCANCODE_UP || event.key.scancode == SDL_SCANCODE_DOWN))
	{
		// Holding the key keeps going
		int volume = SDL_clamp(settings.volume + (event.key.scancode == SDL_SCANCODE_UP ? 5 : -5), 0, 100);
		if(volume != settings.volume)
		{
			settings.volume = volume;
			apply_settings();
		}
		volume_shown_until_ms_ = SDL_GetTicks() + 1500;
		return true;
	}
	// Keys held with Ctrl or Alt are shortcuts, not buttons
	if(event.type == SDL_EVENT_KEY_DOWN && (shortcut_mods & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)))
		return true;
	if(quality_offer_until_ms_ > SDL_GetTicks() && quality_offer_)
	{
		bool taken = event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_F8;
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		if(event.type == SDL_EVENT_FINGER_DOWN)
		{
			const SDL_FPoint at{event.tfinger.x * size.x, event.tfinger.y * size.y};
			taken = SDL_PointInRectFloat(&at, &quality_offer_rect_);
		}
		else if(event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.which != SDL_TOUCH_MOUSEID && !mouse_captured_ && event.button.button == SDL_BUTTON_LEFT)
		{
			const SDL_FPoint at{event.button.x, event.button.y};
			taken = SDL_PointInRectFloat(&at, &quality_offer_rect_);
		}
		if(taken)
		{
			lower_stream_resolution();
			return true;
		}
	}
	if(event.type == SDL_EVENT_FINGER_DOWN)
	{
		// Three fingers at once open the menu, for when the touch controls are turned off.
		// Those on a button or stick play the game and don't count.
		const TouchControls *controls = session_ ? &session_->touch() : nullptr;
		int down = 0, count = 0;
		if(SDL_Finger **fingers = SDL_GetTouchFingers(event.tfinger.touchID, &down))
		{
			for(int i = 0; i < down; i++)
				count += !(controls && controls->occupied_by(fingers[i]->id, fingers[i]->x, fingers[i]->y));
			SDL_free(fingers);
		}
		if(count >= 3)
		{
			if(!stream_menu_open_)
				toggle_stream_menu();
			return true;
		}
	}
	return false;
}

void App::draw_stats_overlay()
{
	StreamSession::Stats s;
	if(session_)
		s = session_->stats();
	else
	{
		// Demo values
		s.bitrate_mbps = 14.8;
		s.fps = 59.9;
		s.width = 1920;
		s.height = 1080;
		s.decoder_name = "H.265, hardware (demo)";
		s.rtt_ms = 3.4;
		s.audio_queue_ms = 42;
		s.decoder.decode_ms = 2.1;
		s.app_ms = 6.4;
		s.decoder.bytes = 1536ull * 1024 * 1024;
		s.controller_battery = 80;
	}
	char text[512];
	double megabytes = (double)s.decoder.bytes / (1024.0 * 1024.0);
	char data[48];
	if(megabytes >= 1024.0)
		SDL_snprintf(data, sizeof(data), "%.2f GB", megabytes / 1024.0);
	else
		SDL_snprintf(data, sizeof(data), "%.0f MB", megabytes);
	char battery[48] = "";
	if(s.controller_battery >= 0)
		SDL_snprintf(battery, sizeof(battery), "  controller %d%%", s.controller_battery);
	// How long the stream has been running
	Uint64 seconds = session_ && stream_connected_ms_ ? (SDL_GetTicks() - stream_connected_ms_) / 1000 : 83 * 60 + 7;
	char time[32];
	if(seconds >= 3600)
		SDL_snprintf(time, sizeof(time), "%d:%02d:%02d", (int)(seconds / 3600), (int)(seconds / 60 % 60), (int)(seconds % 60));
	else
		SDL_snprintf(time, sizeof(time), "%d:%02d", (int)(seconds / 60), (int)(seconds % 60));
	SDL_snprintf(text, sizeof(text),
		"%dx%d  %.0f fps  %s\n%.1f Mbit/s  loss %.1f%%\nping %.0f ms  audio %d ms\ndecoding %.1f ms  in the app %.1f ms\nlost frames %d  dropped %d\nvideo data %s%s\n%s",
		s.width, s.height, s.fps, time, s.bitrate_mbps, s.packet_loss * 100.0, s.rtt_ms, s.audio_queue_ms,
		s.decoder.decode_ms, s.app_ms,
		s.frames_lost, (int)s.decoder.frames_dropped + s.frames_skipped, data, battery, s.decoder_name.c_str());
	ImDrawList *dl = ImGui::GetWindowDrawList();
	ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.8f);
	ImVec2 ts = ImGui::CalcTextSize(text);
	ImVec2 pos(safe_min_.x + dp(12), safe_min_.y + dp(12));
	ImVec2 pad(dp(10), dp(8));
	// The numbers say how it is right now, the graph below them how the last minute was
	const float graph_h = dp(40), graph_room = dp(8) + graph_h + dp(3) + ImGui::GetTextLineHeight();
	ts.x = std::max(ts.x, (float)(int)dp(1) * 240);
	const TouchControls *touch = session_ ? &session_->touch() : demo_touch_.get();
	if(touch && touch->visible())
	{
		// The corners belong to the shoulder buttons: go below the menu button instead
		pos.x = ImGui::GetIO().DisplaySize.x * 0.5f - ts.x * 0.5f - pad.x;
		pos.y = safe_min_.y + dp(64);
	}
	// Not where it would cover most of the picture
	const bool graph = pos.y + ts.y + pad.y * 2 + graph_room < ImGui::GetIO().DisplaySize.y * 0.6f;
	const float h = ts.y + pad.y * 2 + (graph ? graph_room : 0);
	dl->AddRectFilled(pos, ImVec2(pos.x + ts.x + pad.x * 2, pos.y + h), IM_COL32(0, 0, 0, 170), dp(8));
	dl->AddText(ImVec2(pos.x + pad.x, pos.y + pad.y), IM_COL32(235, 238, 242, 255), text);
	if(graph)
		draw_arrivals(dl, ImVec2(pos.x + pad.x, pos.y + pad.y + ts.y + dp(8)), ts.x, graph_h);
	ImGui::PopFont();
}

void App::draw_stream()
{
	draw_root_begin("stream", false);
	ImGuiIO &io = ImGui::GetIO();
	ImDrawList *dl = ImGui::GetWindowDrawList();
	Uint64 now = SDL_GetTicks();
	ImVec2 center(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);

	TouchControls *touch = session_ ? &session_->touch() : demo_touch_.get();
	if(touch)
	{
		if(!session_)
		{
			touch->set_opacity((float)settings.touch_opacity / 100.0f);
			touch->set_scale((float)settings.touch_scale / 100.0f);
			touch->set_placements(settings.touch_layout);
		}
		touch->layout(io.DisplaySize.x, io.DisplaySize.y, safe_min_.x, safe_min_.y,
			io.DisplaySize.x - safe_max_.x, io.DisplaySize.y - safe_max_.y);
		if(touch->visible() && !stream_menu_open_)
			touch->draw(dl);
	}

	bool controller_only = session_ ? session_->controller_only() : demo_controller_only_;
	if(controller_only)
		draw_controller_only();
	else if(!video_ || !video_->has_frame())
	{
		const char *text = "Waiting for the picture...";
		ImVec2 ts = ImGui::CalcTextSize(text);
		ImGui::SetCursorScreenPos(ImVec2(center.x - dp(12), center.y - dp(40)));
		spinner(dp(12));
		dl->AddText(ImVec2(center.x - ts.x * 0.5f, center.y), u32(col::text_dim), text);
	}
	else if(session_ && session_->cant_display())
	{
		const char *text = "The console is showing something that can't be streamed";
		ImVec2 ts = ImGui::CalcTextSize(text);
		ImVec2 pad(dp(16), dp(10));
		ImVec2 a(center.x - ts.x * 0.5f - pad.x, center.y - ts.y * 0.5f - pad.y);
		ImVec2 b(center.x + ts.x * 0.5f + pad.x, center.y + ts.y * 0.5f + pad.y);
		dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 190), dp(10));
		dl->AddText(ImVec2(a.x + pad.x, a.y + pad.y), u32(col::text), text);
	}

	// A recording shows for as long as it runs, wherever the other signs are
	bool recording = session_ ? session_->recording() : demo_recording_;
	if(recording && !stream_menu_open_)
	{
		Uint64 seconds = session_ ? session_->recording_ms() / 1000 : 42;
		char text[32];
		SDL_snprintf(text, sizeof(text), "REC %d:%02d", (int)(seconds / 60), (int)(seconds % 60));
		ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 0.85f);
		ImVec2 ts = ImGui::CalcTextSize(text);
		ImVec2 pad(dp(12), dp(7));
		float dot = dp(9);
		float w = dot + dp(8) + ts.x + pad.x * 2;
		ImVec2 a(safe_max_.x - dp(12) - w, safe_max_.y - dp(12) - ts.y - pad.y * 2);
		ImVec2 b(a.x + w, a.y + ts.y + pad.y * 2);
		dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 170), (b.y - a.y) * 0.5f);
		dl->AddCircleFilled(ImVec2(a.x + pad.x + dot * 0.5f, (a.y + b.y) * 0.5f), dot * 0.5f, IM_COL32(235, 70, 70, 255));
		dl->AddText(ImVec2(a.x + pad.x + dot + dp(8), a.y + pad.y), IM_COL32(235, 238, 242, 255), text);
		ImGui::PopFont();
	}

	if(controller_only)
	{
		// Nothing about a picture to report
	}
	else if(settings.show_stats)
		draw_stats_overlay();
	else if((unstable_until_ms_ > now || demo_mode_ == "stream-unstable") && !stream_menu_open_)
	{
		// A quiet sign that stutter comes from the network, for those who don't watch the numbers
		std::string words = "Unstable connection";
		const std::string where = demo_mode_.empty() ? weak_link_label(weak_link_, link_medium_) : weak_link_label(WeakLink::ConsoleSide, LinkMedium::Wifi);
		if(!where.empty())
			words += ": " + where;
		const char *text = words.c_str();
		ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.85f);
		ImVec2 ts = ImGui::CalcTextSize(text);
		ImVec2 pad(dp(12), dp(7));
		float dot = dp(8);
		float w = dot + dp(8) + ts.x + pad.x * 2;
		ImVec2 a(safe_max_.x - dp(12) - w, safe_min_.y + dp(12));
		if(touch && touch->visible())
			a = ImVec2(center.x - w * 0.5f, safe_min_.y + dp(64));
		ImVec2 b(a.x + w, a.y + ts.y + pad.y * 2);
		dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 170), (b.y - a.y) * 0.5f);
		dl->AddCircleFilled(ImVec2(a.x + pad.x + dot * 0.5f, (a.y + b.y) * 0.5f), dot * 0.5f, IM_COL32(245, 180, 60, 255));
		dl->AddText(ImVec2(a.x + pad.x + dot + dp(8), a.y + pad.y), IM_COL32(235, 238, 242, 255), text);
		ImGui::PopFont();
	}

	if(quality_offer_ && quality_offer_until_ms_ > now && !stream_menu_open_)
	{
		// Pressed with F8, clicked or touched. A controller finds it in the menu, as every
		// one of its buttons belongs to the game.
		char first[64], second[96];
		SDL_snprintf(first, sizeof(first), "The connection can't keep up with %dp", session_ ? session_->params().video.resolution : 1080);
		SDL_snprintf(second, sizeof(second), is_mobile_platform() ? "Touch here to go on with %dp, after a short pause"
			: "F8 goes on with %dp, after a short pause. It is in the menu as well", quality_offer_);
		ImVec2 t1 = ImGui::CalcTextSize(first), t2 = ImGui::CalcTextSize(second);
		ImVec2 pad(dp(18), dp(11));
		float w = std::max(t1.x, t2.x) + pad.x * 2, h = t1.y + t2.y + dp(4) + pad.y * 2;
		ImVec2 a(center.x - w * 0.5f, safe_max_.y - dp(36) - h);
		dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), IM_COL32(0, 0, 0, 200), dp(14));
		dl->AddRect(a, ImVec2(a.x + w, a.y + h), IM_COL32(245, 180, 60, 150), dp(14));
		dl->AddText(ImVec2(center.x - t1.x * 0.5f, a.y + pad.y), u32(col::text), first);
		dl->AddText(ImVec2(center.x - t2.x * 0.5f, a.y + pad.y + t1.y + dp(4)), u32(col::text_dim), second);
		quality_offer_rect_ = SDL_FRect{a.x, a.y, w, h};
	}

	if(volume_shown_until_ms_ > now && !stream_menu_open_)
	{
		char text[32];
		if(settings.volume > 0)
			SDL_snprintf(text, sizeof(text), "Volume %d%%", settings.volume);
		else
			SDL_strlcpy(text, "Sound off", sizeof(text));
		ImVec2 ts = ImGui::CalcTextSize(text);
		ImVec2 pad(dp(16), dp(9));
		ImVec2 a(center.x - ts.x * 0.5f - pad.x, safe_min_.y + dp(70));
		ImVec2 b(center.x + ts.x * 0.5f + pad.x, a.y + ts.y + pad.y * 2);
		dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 170), (b.y - a.y) * 0.5f);
		dl->AddText(ImVec2(a.x + pad.x, a.y + pad.y), IM_COL32(235, 238, 242, 255), text);
	}

	if(stream_hint_until_ms_ > now && !stream_menu_open_ && quality_offer_until_ms_ <= now)
	{
		const char *text = controller_only && !is_mobile_platform() ? "This device is the controller. F1 opens the menu"
			: is_mobile_platform() ? "Menu: the button at the top, or touch the picture with three fingers"
			: settings.mouse_mode == MouseMode::Camera ? "The mouse moves the camera. F1 opens the menu and frees the pointer"
			: "Menu: F1, or L1 + R1 + L3 + R3 on the controller";
		float alpha = std::min(1.0f, (float)(stream_hint_until_ms_ - now) / 600.0f);
		ImVec2 ts = ImGui::CalcTextSize(text);
		ImVec2 pad(dp(16), dp(9));
		float y = safe_max_.y - dp(40) - ts.y - pad.y * 2;
		ImVec2 a(center.x - ts.x * 0.5f - pad.x, y);
		ImVec2 b(center.x + ts.x * 0.5f + pad.x, y + ts.y + pad.y * 2);
		dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, (int)(170 * alpha)), (b.y - a.y) * 0.5f);
		dl->AddText(ImVec2(a.x + pad.x, a.y + pad.y), u32(col::text, alpha), text);
	}

	if(stream_menu_open_)
		draw_stream_menu();
	else if(session_ && (mouse_captured_ || now - last_mouse_activity_ms_ > 2500) && dialog_ == Dialog::None)
		ImGui::SetMouseCursor(ImGuiMouseCursor_None);
	draw_root_end();
}

// The stream screen of a session without picture: this device is the console's controller
void App::draw_controller_only()
{
	ImGuiIO &io = ImGui::GetIO();
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const TouchControls *touch = session_ ? &session_->touch() : demo_touch_.get();
	bool touch_shown = touch && touch->visible();
	const std::string &name = session_ ? session_->params().nickname : flow_.console.name;
	std::string title_text = "Controller for " + (name.empty() ? std::string("the console") : name);
	const char *lines[2] = {"The picture and the sound stay on the TV.", nullptr};
	if(!touch_shown)
		lines[1] = is_mobile_platform() ? "Touch the screen for the buttons." : "Use the keyboard or a controller connected to this device. F1 opens the menu.";
	ImVec2 centre(io.DisplaySize.x * 0.5f, io.DisplaySize.y * (touch_shown ? 0.34f : 0.45f));
	if(!touch_shown)
		draw_icon(dl, Icon::Controller, ImVec2(centre.x, centre.y - dp(54)), dp(48), u32(col::text_dim));
	ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 1.25f);
	ImVec2 ts = ImGui::CalcTextSize(title_text.c_str());
	dl->AddText(ImVec2(centre.x - ts.x * 0.5f, centre.y - ts.y), u32(col::text, touch_shown ? 0.75f : 1.0f), title_text.c_str());
	ImGui::PopFont();
	float y = centre.y + dp(8);
	for(const char *line : lines)
	{
		if(!line)
			continue;
		ImVec2 ls = ImGui::CalcTextSize(line);
		dl->AddText(ImVec2(centre.x - ls.x * 0.5f, y), u32(col::text_dim, touch_shown ? 0.75f : 1.0f), line);
		y += ls.y + dp(4);
	}
}

void App::draw_stream_menu()
{
	ImGuiIO &io = ImGui::GetIO();
	ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 150));

	float w = std::min(dp(380), safe_max_.x - safe_min_.x - dp(24));
	ImVec2 center((safe_min_.x + safe_max_.x) * 0.5f, (safe_min_.y + safe_max_.y) * 0.5f);
	ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
	ImGui::SetNextWindowSizeConstraints(ImVec2(w, 0), ImVec2(w, safe_max_.y - safe_min_.y - dp(24)));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(20), dp(20)));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(16));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
	ImGui::PushStyleColor(ImGuiCol_WindowBg, col::surface);
	bool open = ImGui::Begin("stream_menu", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
	ImGui::PopStyleColor();
	ImGui::PopStyleVar(3);
	if(open)
	{
		if(ImGui::IsWindowAppearing())
			ImGui::SetWindowFocus();
		const std::string &name = session_ ? session_->params().nickname : flow_.console.name;
		heading(name.empty() ? "Stream" : name.c_str());
		ImGui::Dummy(ImVec2(0, dp(2)));
		ImVec2 wide(-FLT_MIN, dp(44));

		if(primary_button("Back to the game", wide))
			stream_menu_open_ = false;
		if(ImGui::IsWindowAppearing())
			ImGui::SetItemDefaultFocus();
		if(quality_offer_)
		{
			char label[64];
			SDL_snprintf(label, sizeof(label), "Go on with %dp", quality_offer_);
			if(ui::button(label, wide) && session_)
				lower_stream_resolution();
			ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.86f);
			text_dim_wrapped("The connection keeps struggling. A lower resolution needs less of it. The stream starts again for that.");
			ImGui::PopFont();
		}

		bool controller_only = session_ ? session_->controller_only() : demo_controller_only_;
		bool desktop = !is_mobile_platform();
		float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
		ImVec2 half_size(half, dp(44));

		if(!controller_only)
		{
			ImGui::BeginDisabled(session_ && !session_->mic_allowed());
			if(ui::button(!session_ || session_->mic_muted() ? "Turn the microphone on" : "Mute the microphone", wide) && session_)
				toggle_microphone(false);
			ImGui::EndDisabled();
		}
		if(ui::button("PlayStation home screen", wide) && session_)
		{
			session_->go_home();
			stream_menu_open_ = false;
		}
		// Phones and tablets have their own screenshot button, and nowhere the user could
		// reach to put a file
		if(desktop && !controller_only)
		{
			if(ui::button("Take a screenshot", half_size) && session_)
			{
				save_stream_screenshot();
				stream_menu_open_ = false;
			}
			ImGui::SameLine();
			bool recording = session_ ? session_->recording() : demo_recording_;
			if(ui::button(recording ? "Stop recording" : "Record", half_size) && session_)
			{
				toggle_recording();
				stream_menu_open_ = false;
			}
			if(settings.replay_seconds > 0)
			{
				char label[64];
				SDL_snprintf(label, sizeof(label), "Save the last %d seconds", settings.replay_seconds);
				if(ui::button(label, wide) && session_)
				{
					save_replay();
					stream_menu_open_ = false;
				}
			}
		}

		if(!controller_only)
		{
			if(ui::button(settings.show_stats ? "Hide statistics" : "Show statistics", half_size))
			{
				settings.show_stats = !settings.show_stats;
				mark_settings_dirty();
			}
			ImGui::SameLine();
			const char *aspect = settings.aspect == AspectMode::Fit ? "Picture: fit" : settings.aspect == AspectMode::Zoom ? "Picture: zoom" : "Picture: stretch";
			if(ui::button(aspect, half_size))
			{
				settings.aspect = (AspectMode)(((int)settings.aspect + 1) % 3);
				mark_settings_dirty();
			}
		}
		if(desktop)
		{
			bool fullscreen = window_ && (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN);
			if(ui::button(fullscreen ? "Leave full screen" : "Full screen", half_size))
				set_fullscreen(!fullscreen);
			ImGui::SameLine();
			if(!controller_only)
			{
				if(ui::button("Mini window", half_size) && session_)
					set_mini(true);
			}
		}
		if(ui::button("Settings", ImVec2(desktop && controller_only ? half : -FLT_MIN, dp(44))))
		{
			settings_return_ = Screen::Stream;
			screen_ = Screen::Settings;
		}

		// Things chosen from a list: the resolution (the stream starts again for it) and the controls
		float label_w = dp(110);
		if(!controller_only)
		{
			int in_use = session_ ? session_->params().video.resolution : settings.video_local.resolution;
			char preview[32];
			SDL_snprintf(preview, sizeof(preview), "%dp", in_use);
			ImGui::AlignTextToFramePadding();
			text_dim("Resolution");
			ImGui::SameLine(label_w);
			ImGui::SetNextItemWidth(-FLT_MIN);
			if(ImGui::BeginCombo("##resolution", preview))
			{
				for(int resolution : {1080, 720, 540, 360})
				{
					char item[48];
					SDL_snprintf(item, sizeof(item), resolution == in_use ? "%dp" : "%dp (starts the stream again)", resolution);
					if(ImGui::Selectable(item, resolution == in_use) && resolution != in_use && session_)
						set_stream_resolution(resolution);
				}
				ImGui::EndCombo();
			}
		}
		if(!settings.profiles.empty())
		{
			ImGui::AlignTextToFramePadding();
			text_dim("Controls");
			ImGui::SameLine(label_w);
			ImGui::SetNextItemWidth(-FLT_MIN);
			std::string wanted = settings.active_profile;
			bool picked = false;
			if(ImGui::BeginCombo("##profile", settings.active_profile.empty() ? "Standard" : settings.active_profile.c_str()))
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
			if(picked)
				use_profile(wanted, false);
		}

		ImGui::Separator();
		if(ui::button("Disconnect", wide) && session_)
		{
			flow_cancelled_ = true;
			session_->stop();
			stream_menu_open_ = false;
		}
		if(danger_button("Disconnect and put the console in rest mode", wide) && session_)
		{
			flow_cancelled_ = true;
			session_->sleep_console();
			session_->stop();
			stream_menu_open_ = false;
		}
		if(ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) && !ImGui::IsWindowAppearing())
			stream_menu_open_ = false;
		touch_scroll();
	}
	ImGui::End();
}

} // namespace fp
