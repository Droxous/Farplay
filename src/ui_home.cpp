// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "app.h"
#include "ui.h"
#include "util.h"
#include "version.h"

#include <algorithm>

namespace fp {

using namespace ui;

namespace {

constexpr ImVec4 kLampOn{0.369f, 0.608f, 1.0f, 1.0f};
constexpr ImVec4 kNoLamp{0, 0, 0, 0};

// How a console is shown: its state in a word, the colour for it, and what its button does
struct ConsoleLook
{
	std::string state;
	ImVec4 color, lamp;
	const char *action;
	Icon icon;
	bool reachable;
};

ConsoleLook look_of(const ConsoleEntry &c)
{
	if(!c.registered && !c.address.empty())
		return {c.standby() ? "Rest mode, not paired yet" : c.ready() ? "On, not paired yet" : "Not paired yet", c.standby() ? col::warn : c.ready() ? col::good : col::faint,
			c.standby() ? col::warn : c.ready() ? kLampOn : kNoLamp, "Pair", Icon::Network, c.discovered};
	if(c.ready())
		return {c.host.running_app_name.empty() ? std::string("On") : "On, playing " + c.host.running_app_name, col::good, kLampOn, "Play", Icon::Play, true};
	if(c.standby())
		return {"Rest mode", col::warn, col::warn, "Wake and play", Icon::Play, true};
	if(c.remote_only())
		return {"Over the internet", col::link, kLampOn, "Play", Icon::Play, true};
	return {"Not found here", col::faint, kNoLamp, "Connect", Icon::Play, false};
}

std::string lower_first(std::string text)
{
	// "Today" and "Yesterday" in the middle of a sentence; the days of the week stay as they are
	if(text.rfind("Today", 0) == 0 || text.rfind("Yesterday", 0) == 0)
		text[0] = (char)(text[0] + ('a' - 'A'));
	return text;
}

const char *codec_name(ChiakiCodec codec)
{
	return codec == CHIAKI_CODEC_H264 ? "H.264" : codec == CHIAKI_CODEC_H265 ? "H.265" : "H.265 with HDR";
}

} // namespace

void App::draw_root_begin(const char *id, bool background)
{
	const ImGuiViewport *vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowPos(vp->Pos);
	ImGui::SetNextWindowSize(vp->Size);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
	ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
		| ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse;
	if(!background)
		flags |= ImGuiWindowFlags_NoBackground;
	ImGui::Begin(id, nullptr, flags);
	ImGui::PopStyleVar();
}

void App::draw_root_end()
{
	ImGui::End();
}

App::PageShape App::page_shape() const
{
	const float w = safe_max_.x - safe_min_.x, h = safe_max_.y - safe_min_.y;
	if(h < dp(520) && w >= dp(560))
		return PageShape::Low; // also a small phone held sideways
	return w < dp(720) ? PageShape::Narrow : PageShape::Wide;
}

float App::top_bar_height() const
{
	return dp(page_shape() == PageShape::Low ? 50 : 64);
}

bool App::draw_top_bar(const char *title_text, float x, float width)
{
	const float h = top_bar_height(), size = dp(44);
	ImGui::SetCursorScreenPos(ImVec2(x - dp(10), safe_min_.y + (h - size) * 0.5f));
	const bool pressed = icon_button("back", Icon::Back, size, "Back");
	const ImVec2 text = measure(title_text, 21, true);
	draw_text_cut(ImGui::GetWindowDrawList(), ImVec2(x + dp(40), safe_min_.y + (h - text.y) * 0.5f), width - dp(44), title_text, 21, u32(col::text), true);
	return pressed;
}

bool App::back_pressed() const
{
	// Not while it only closes an open list or ends typing
	return dialog_ == Dialog::None && !input_was_taken_ && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
}

// The row at the bottom that says what a controller's buttons do here. Returns whether it is shown.
bool App::draw_pad_hints(float x, std::initializer_list<std::pair<PadButton, const char *>> hints)
{
	if(!pad_navigation_ || page_shape() == PageShape::Low)
		return false;
	float at = x;
	for(const auto &h : hints)
		at = draw_pad_hint(ImGui::GetWindowDrawList(), ImVec2(at, safe_max_.y - dp(34)), h.first, h.second);
	return true;
}

void App::open_settings(int tab)
{
	settings_return_ = screen_ == Screen::Stream ? Screen::Stream : Screen::Home;
	if(tab >= 0)
		settings_tab_ = tab;
	screen_ = Screen::Settings;
	settings_focus_pending_ = true;
}

// The console somebody most likely wants: the last one played, or else the best there is.
// It is only chosen anew when that one is gone, so that nothing moves away under a finger.
size_t App::main_console()
{
	// The first seconds after the start are for finding out what there is
	const bool paired = std::any_of(consoles_.begin(), consoles_.end(), [](const ConsoleEntry &c) { return c.registered; });
	if(!main_key_.empty() && SDL_GetTicks() - discovery_started_ms_ > 5000)
		for(size_t i = 0; i < consoles_.size(); i++)
			if(consoles_[i].key() == main_key_ && (consoles_[i].registered || !paired))
				return i;
	auto rank = [this](const ConsoleEntry &c) {
		if(c.registered && c.has_mac && (c.discovered || c.psn) && hex_encode(c.mac.data(), c.mac.size()) == settings.last_console)
			return 0;
		const int first = c.registered ? 1 : 10;
		return first + (c.ready() ? 0 : c.standby() ? 1 : c.psn ? 2 : c.discovered ? 3 : 4);
	};
	size_t best = 0;
	for(size_t i = 1; i < consoles_.size(); i++)
		if(rank(consoles_[i]) < rank(consoles_[best]))
			best = i;
	main_key_ = consoles_[best].key();
	return best;
}

void App::draw_home_bar(float x, float right, bool plain)
{
	const bool signed_in = settings.psn_signed_in(), has_tokens = signed_in && !settings.psn_refresh_token.empty();
	const float h = top_bar_height(), size = dp(44), y = safe_min_.y + (h - size) * 0.5f;
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const float middle = safe_min_.y + h * 0.5f;
	draw_icon(dl, Icon::Play, ImVec2(x + dp(10), middle), dp(18), u32(col::link));
	const ImVec2 name = measure("Farplay", 20, true);
	draw_text(dl, ImVec2(x + dp(28), middle - name.y * 0.5f), "Farplay", 20, u32(col::text), true);
	float left = x + dp(28) + name.x + dp(16);

	float at = right - size + dp(10);
	ImGui::SetCursorScreenPos(ImVec2(at, y));
	if(icon_button("settings", Icon::Gear, size, "Settings"))
		open_settings();
	if(!plain)
	{
		at -= size + dp(4);
		ImGui::SetCursorScreenPos(ImVec2(at, y));
		if(icon_button("add", Icon::Plus, size, "Add a console by address"))
		{
			manual_ = ManualHostState();
			open_dialog(Dialog::ManualHost);
		}
		const std::string label = has_tokens ? (settings.psn_online_id.empty() ? std::string("Signed in") : settings.psn_online_id)
			: signed_in ? std::string("Sign in again") : std::string("Sign in");
		const float text_w = std::clamp(at - dp(8) - dp(50) - left, 0.0f, std::min(measure(label.c_str(), 14).x, dp(150))), w = text_w + dp(50), high = dp(36);
		at -= w + dp(8);
		ImGui::SetCursorScreenPos(ImVec2(at, middle - high * 0.5f));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, high * 0.5f);
		const bool pressed = ui::button("##account", ImVec2(w, high));
		ImGui::PopStyleVar();
		draw_icon(dl, Icon::Person, ImVec2(at + dp(20), middle), dp(16), u32(has_tokens ? col::good : col::text_dim));
		draw_text_cut(dl, ImVec2(at + dp(36), middle - dp(8.5f)), text_w + 1, label.c_str(), 14, u32(col::text));
		if(pressed && has_tokens)
			ImGui::OpenPopup("account_menu");
		else if(pressed)
		{
			after_psn_login_ = nullptr;
			psn_begin_sign_in();
		}
		ImGui::SetNextWindowPos(ImVec2(at, middle + high * 0.5f + dp(6)));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10), dp(10)));
		if(ImGui::BeginPopup("account_menu"))
		{
			text_dim("PlayStation Network");
			if(ImGui::Selectable("Refresh console list", false, 0, ImVec2(dp(220), 0)))
				psn_refresh_devices();
			if(ImGui::Selectable("Sign out"))
				psn_sign_out();
			ImGui::EndPopup();
		}
		ImGui::PopStyleVar();
	}

	const std::string newer = settings.update_check ? newer_version() : std::string();
	if(!newer.empty())
	{
		// Something to press: it opens the page to get it from
		const std::string text = "Get Farplay " + newer;
		const float w = measure(text.c_str(), 13.5f, true).x + dp(28);
		if(left + w < at - dp(8))
		{
			ImGui::SetCursorScreenPos(ImVec2(left, middle - dp(15)));
			ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, dp(15));
			if(ImGui::InvisibleButton("##update", ImVec2(w, dp(30)), ImGuiButtonFlags_EnableNav))
				open_releases_page();
			ImGui::PopStyleVar();
			const bool lit = ImGui::IsItemHovered();
			dl->AddRectFilled(ImVec2(left, middle - dp(15)), ImVec2(left + w, middle + dp(15)), u32(col::accent, lit ? 0.55f : 0.35f), dp(15));
			draw_text(dl, ImVec2(left + dp(14), middle - dp(8)), text.c_str(), 13.5f, u32(lit ? col::white : col::link), true);
		}
	}
}

void App::play_console(const ConsoleEntry &console)
{
	connect_to(console);
}

void App::open_console_details(const ConsoleEntry &console)
{
	menu_console_ = console;
	menu_login_pin_[0] = 0;
	if(console.has_mac)
		if(const RegisteredHost *reg = settings.find_registered(console.mac.data()))
			SDL_strlcpy(menu_login_pin_, reg->login_pin.c_str(), sizeof(menu_login_pin_));
	open_dialog(Dialog::ConsoleMenu);
}

// The big card: the console, how it is, and one button that says what it does
void App::draw_main_card(const ConsoleEntry &console, ImVec2 a, ImVec2 b, bool column)
{
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const ConsoleLook look = look_of(console);
	draw_card(dl, a, b, col::surface, 20);
	const float w = b.x - a.x, h = b.y - a.y;
	const float side = std::min(dp(300), w * 0.34f);
	const ImVec2 m = column ? ImVec2((a.x + b.x) * 0.5f, a.y + (h - dp(170)) * 0.5f + dp(4)) : ImVec2(a.x + side * 0.5f, (a.y + b.y) * 0.5f);
	if(look.lamp.w > 0)
	{
		dl->PushClipRect(ImVec2(a.x + 1, a.y + 1), ImVec2(b.x - 1, b.y - 1), true);
		draw_glow(dl, m, ImVec2(dp(230), dp(column ? 140 : 175)), look.lamp, 0.20f);
		dl->PopClipRect();
	}
	float high = column ? std::clamp(h - dp(196), dp(44), dp(120)) : std::min(dp(172), h - dp(56));
	if(!console.ps5)
		high *= 0.75f; // it is wide rather than tall
	draw_console(dl, ImVec2(m.x - console_width(high, console.ps5) * 0.5f, m.y - high * 0.5f), high, console.ps5, look.lamp, look.reachable ? 1.0f : 0.5f);

	const bool busy = session_ != nullptr || flow_.phase != ConnectPhase::Idle;
	const bool can_control = console.registered && (console.discovered || console.psn);
	const Look button_look = look.reachable || !console.registered ? Look::Main : Look::Quiet;
	bool play = false, control = false, more = false;
	// The same button whatever it says, so that the selection stays on it when a console is found
	const std::string action = std::string(look.action) + "###play";
	auto after_play = [&] {
		if(home_focus_pending_ && dialog_ == Dialog::None)
		{
			focus_last_item();
			home_focus_pending_ = false;
		}
		if(ImGui::IsItemFocused())
			home_focused_key_ = console.key();
	};
	ImGui::PushID("main");
	ImGui::BeginDisabled(busy);
	if(column)
	{
		const float x = a.x + dp(22), in = w - dp(44), y = b.y - dp(22) - dp(56);
		const float words = y - dp(74);
		const ImVec2 name = measure(console.name.c_str(), 24, true);
		const float name_w = std::min(name.x, in);
		draw_text_cut(dl, ImVec2(m.x - name_w * 0.5f, words), in, console.name.c_str(), 24, u32(col::text), true);
		const ImVec2 state = measure(look.state.c_str(), 15);
		const float state_w = std::min(state.x, in - dp(14)), sx = m.x - (state_w + dp(14)) * 0.5f;
		dl->AddCircleFilled(ImVec2(sx + dp(4), words + dp(43)), dp(4), u32(look.color));
		draw_text_cut(dl, ImVec2(sx + dp(14), words + dp(34)), in - dp(14), look.state.c_str(), 15, u32(col::text_dim));
		ImGui::SetCursorScreenPos(ImVec2(x, y));
		play = icon_text_button(action.c_str(), look.icon, ImVec2(in - dp(66), dp(56)), button_look, 18);
		after_play();
		ImGui::EndDisabled();
		ImGui::SetCursorScreenPos(ImVec2(x + in - dp(56), y));
		more = icon_button("more", Icon::More, dp(56), "More about this console", true);
	}
	else
	{
		const float x = a.x + side, right = b.x - dp(24), y = m.y - dp(94);
		float cx = x;
		const bool internet = console.remote_only();
		// Over the internet nobody knows whether it is on before trying
		if(internet)
			draw_chip(dl, ImVec2(cx, y), "Over the internet", col::link, Icon::Globe);
		else
			cx = draw_chip(dl, ImVec2(cx, y), console.ready() ? "On" : console.standby() ? "Rest mode" : "Not found here", look.color);
		if(!internet && console.discovered)
			draw_chip(dl, ImVec2(cx + dp(8), y), is_local_address(console.address) ? "At home" : "By its address", col::link, is_local_address(console.address) ? Icon::House : Icon::Globe);
		draw_text_cut(dl, ImVec2(x, y + dp(34)), right - x, console.name.c_str(), 34, u32(col::text), true);
		const std::string line = !console.registered && !console.address.empty() ? "Pair this device with it once. After that it is one press"
			: console.ready() ? console.host.running_app_name.empty() ? std::string("Ready to play") : "Playing " + console.host.running_app_name
			: console.standby() ? "Farplay wakes it first, which takes about 15 seconds"
			: internet ? "Through your PlayStation account. Farplay wakes it from rest mode"
			: "It isn't answering on this network";
		draw_text_cut(dl, ImVec2(x, y + dp(80)), right - x, line.c_str(), 16, u32(col::text_dim));
		const float by = y + dp(126), bh = dp(58), gap = dp(12);
		const float play_w = std::max(dp(200), measure(look.action, 19, true).x + dp(84));
		ImGui::SetCursorScreenPos(ImVec2(x, by));
		play = icon_text_button(action.c_str(), look.icon, ImVec2(play_w, bh), button_look, 19);
		after_play();
		float bx = x + play_w + gap;
		if(can_control && bx + dp(176) + gap + bh < right)
		{
			ImGui::SetCursorScreenPos(ImVec2(bx, by));
			control = icon_text_button("Controller only", Icon::Controller, ImVec2(dp(176), bh));
			if(ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort) && ImGui::GetIO().MouseSource == ImGuiMouseSource_Mouse)
				ImGui::SetTooltip("No picture and no sound here: this device is a controller\nand a keyboard for the console, which keeps showing on the TV.");
			if(ImGui::IsItemFocused())
				home_focused_key_ = console.key();
			bx += dp(176) + gap;
		}
		ImGui::EndDisabled();
		ImGui::SetCursorScreenPos(ImVec2(bx, by));
		more = icon_button("more", Icon::More, bh, "More about this console", true);
	}
	if(ImGui::IsItemFocused())
		home_focused_key_ = console.key();
	ImGui::PopID();
	if(play)
		play_console(console);
	else if(control)
		connect_to(console, console.address.empty(), true);
	else if(more)
		open_console_details(console);
}

// A console that isn't the main one: a row whose button is as quiet as it is unlikely
void App::draw_console_row(const ConsoleEntry &console, ImVec2 a, ImVec2 size)
{
	const ConsoleLook look = look_of(console);
	ImGui::PushID(console.key().c_str());
	ImGui::SetCursorScreenPos(a);
	ImGui::SetNextItemAllowOverlap();
	bool details = card_button("row", size);
	if(ImGui::IsItemFocused())
		home_focused_key_ = console.key();
	if(ImGui::IsItemClicked(ImGuiMouseButton_Right))
		details = true;
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const float m = a.y + size.y * 0.5f, high = dp(40);
	const float place = dp(44); // the same for every kind, so that the names line up
	draw_console(dl, ImVec2(a.x + dp(12) + (place - console_width(high, console.ps5)) * 0.5f, m - high * 0.5f), high, console.ps5, look.lamp, look.reachable ? 1.0f : 0.5f);
	const float bw = measure(look.action, 14.5f).x + dp(32), x = a.x + dp(12) + place + dp(10);
	const float room = a.x + size.x - dp(14) - bw - dp(10) - x;
	draw_text_cut(dl, ImVec2(x, m - dp(21)), room, console.name.c_str(), 15.5f, u32(col::text), true);
	dl->AddCircleFilled(ImVec2(x + dp(4), m + dp(11)), dp(4), u32(look.color));
	draw_text_cut(dl, ImVec2(x + dp(14), m + dp(3)), room - dp(14), look.state.c_str(), 13.5f, u32(col::text_dim));
	ImGui::SetCursorScreenPos(ImVec2(a.x + size.x - dp(14) - bw, m - dp(18)));
	ImGui::BeginDisabled(session_ != nullptr || flow_.phase != ConnectPhase::Idle);
	const bool go = icon_text_button((std::string(look.action) + "###play").c_str(), Icon::None, ImVec2(bw, dp(36)), Look::Quiet, 14.5f);
	ImGui::EndDisabled();
	if(ImGui::IsItemFocused())
		home_focused_key_ = console.key();
	ImGui::PopID();
	if(go)
		play_console(console);
	else if(details)
		open_console_details(console);
}

// What the next stream will look like. The whole card leads to where that is set.
void App::draw_next_card(ImVec2 a, ImVec2 size, bool home)
{
	ImGui::SetCursorScreenPos(a);
	bool lit = false;
	if(card_button("next", size, &lit))
		open_settings(0);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const VideoSettings &chosen = home ? settings.video_local : settings.video_remote;
	const VideoSettings video = stream_video(home);
	const float x = a.x + dp(18), y = a.y + dp(13), room = size.x - dp(36);
	draw_text(dl, ImVec2(x, y), "Next stream", 13.5f, u32(col::text_dim));
	draw_icon(dl, Icon::Next, ImVec2(a.x + size.x - dp(22), y + dp(9)), dp(13), u32(lit ? col::text : col::faint));
	char text[96];
	SDL_snprintf(text, sizeof(text), "%dp, %d fps", video.resolution, video.fps);
	draw_text_cut(dl, ImVec2(x, y + dp(20)), room, text, 20, u32(col::text), true);
	SDL_snprintf(text, sizeof(text), chosen.bitrate > 0 ? "%s, %.3g Mbit/s" : "%s, automatic bitrate: %.3g Mbit/s", codec_name(video.codec), video.bitrate / 1000.0);
	draw_text_cut(dl, ImVec2(x, y + dp(48)), room, text, 13.5f, u32(col::text_dim));
	if(size.y > dp(112))
	{
		draw_icon(dl, home ? Icon::House : Icon::Globe, ImVec2(x + dp(7), y + dp(84)), dp(14), u32(col::link));
		draw_text(dl, ImVec2(x + dp(22), y + dp(75)), home ? "At home" : "Away from home", 13.5f, u32(col::link));
	}
}

// How the last stream went, and the ones before it as bars
void App::draw_past_card(ImVec2 a, ImVec2 size)
{
	const std::vector<StreamRecord> &records = history_.records();
	if(records.empty())
	{
		// Before the first stream: what will be here
		ImDrawList *dl = ImGui::GetWindowDrawList();
		dl->AddRect(a, ImVec2(a.x + size.x, a.y + size.y), u32(col::border), dp(16));
		draw_text(dl, ImVec2(a.x + dp(18), a.y + dp(13)), "Last stream", 13.5f, u32(col::text_dim));
		draw_text(dl, ImVec2(a.x + dp(18), a.y + dp(35)), "None yet. How smooth each one was will be shown here.", 14.5f, u32(col::text_dim), false, size.x - dp(36));
		return;
	}
	ImGui::SetCursorScreenPos(a);
	bool lit = false;
	if(card_button("past", size, &lit))
		open_history();
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const StreamRecord &last = records.back();
	const int count = (int)std::min<size_t>(records.size(), 10);
	const float bar = dp(9), gap = dp(5), bars = records.size() > 1 ? (bar + gap) * (float)count + dp(14) : 0;
	const float x = a.x + dp(18), y = a.y + dp(13), right = a.x + size.x - dp(18), room = right - x - bars;
	const std::string when = "Last stream, " + lower_first(friendly_date(last.when, local_time_text()));
	draw_text_cut(dl, ImVec2(x, y), right - x - dp(18), when.c_str(), 13.5f, u32(col::text_dim));
	draw_icon(dl, Icon::Next, ImVec2(a.x + size.x - dp(22), y + dp(9)), dp(13), u32(lit ? col::text : col::faint));
	char text[96];
	SDL_snprintf(text, sizeof(text), "%.0f %% smooth", last.smooth * 100.0);
	draw_text_cut(dl, ImVec2(x, y + dp(20)), room, text, 20, u32(col::text), true);
	std::string about = duration_text(last.seconds) + (last.home ? " at home" : " away from home");
	if(!last.link.empty())
		about += last.link == "cable" ? ", by cable" : ", " + last.link;
	draw_text_cut(dl, ImVec2(x, y + dp(48)), room, about.c_str(), 13.5f, u32(col::text_dim));
	if(!bars)
		return;
	const float bottom = a.y + size.y - dp(16), top = std::max(a.y + dp(38), bottom - dp(70));
	for(int i = 0; i < count; i++)
	{
		const StreamRecord &r = records[records.size() - (size_t)(count - i)];
		const float bx = right - (float)(count - i) * (bar + gap) + gap;
		const float high = std::max(dp(4), (bottom - top) * std::clamp(((float)r.smooth - 0.4f) / 0.6f, 0.0f, 1.0f));
		dl->AddRectFilled(ImVec2(bx, bottom - high), ImVec2(bx + bar, bottom), u32(smooth_color(r.smooth), i == count - 1 ? 1.0f : 0.55f), dp(3));
	}
}

void App::draw_home()
{
	draw_root_begin("home");
	if(ImGui::IsWindowAppearing())
		home_focus_pending_ = true;
	ImDrawList *dl = ImGui::GetWindowDrawList();
	draw_backdrop(dl);
	home_focused_key_.clear();
	history();
	const bool typing = input_was_taken_ || dialog_ != Dialog::None;
	if(!typing && ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false))
		open_settings();
	if(consoles_.empty() != home_was_empty_)
	{
		home_was_empty_ = consoles_.empty();
		home_focus_pending_ = true; // what was selected is gone
	}
	if(consoles_.empty())
	{
		draw_first_start();
		draw_root_end();
		return;
	}

	// Cards open dialogs and start connections, which can change the list while it is drawn
	std::vector<ConsoleEntry> list = consoles_;
	const std::string main_key = list[main_console()].key();
	// Those that can be played come first, otherwise the order stays
	std::stable_partition(list.begin(), list.end(), [](const ConsoleEntry &c) { return c.registered || c.remote_only(); });
	const size_t main = (size_t)(std::find_if(list.begin(), list.end(), [&](const ConsoleEntry &c) { return c.key() == main_key; }) - list.begin());
	const PageShape shape = page_shape();
	const float left = safe_min_.x, top = safe_min_.y, width = safe_max_.x - left, height = safe_max_.y - top;
	const ConsoleEntry &first = list[main];
	const bool home = !first.remote_only() && (first.address.empty() || is_local_address(first.address));
	const bool past = !history_.records().empty();
	const size_t others = list.size() - 1;

	if(shape == PageShape::Low)
	{
		// A phone: the main console on the left, everything else beside it
		const float margin = dp(20), gap = dp(12), bar = top_bar_height();
		draw_home_bar(left + margin, safe_max_.x - margin, false);
		const float y = top + bar + dp(4), bottom = safe_max_.y - dp(16), right = safe_max_.x - margin;
		const float split = left + margin + (right - left - margin) * 0.47f;
		draw_main_card(first, ImVec2(left + margin, y), ImVec2(split, bottom), true);
		const float x = split + gap;
		ImGui::SetCursorScreenPos(ImVec2(x - dp(6), y - dp(6)));
		ImGui::BeginChild("others", ImVec2(right - x + dp(12), bottom - y + dp(12)), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
		ImVec2 at = ImGui::GetCursorScreenPos();
		at.x += dp(6);
		at.y += dp(6);
		const float w = right - x;
		for(size_t i = 0; i < list.size(); i++)
			if(i != main)
			{
				draw_console_row(list[i], at, ImVec2(w, dp(64)));
				at.y += dp(64) + dp(10);
			}
		const float rest = bottom - y - (float)others * dp(74);
		const float each = others ? std::clamp(rest, dp(82), dp(96)) : past ? (rest - gap) * 0.5f : rest;
		if(others < 2 || !past)
		{
			draw_next_card(at, ImVec2(w, std::min(each, dp(150))), home);
			at.y += std::min(each, dp(150)) + dp(10);
		}
		if(past)
			draw_past_card(at, ImVec2(w, std::min(each, dp(150))));
		ImGui::Dummy(ImVec2(0, dp(6)));
		touch_scroll();
		ImGui::EndChild();
	}
	else
	{
		const bool narrow = shape == PageShape::Narrow;
		const float w = std::min(width - dp(narrow ? 32 : 80), dp(1000)), side = (width - w) * 0.5f, gap = dp(16);
		const float bar = top_bar_height(), foot = narrow ? 0 : dp(48);
		draw_home_bar(left + side, left + side + w, false);
		ImGui::SetCursorScreenPos(ImVec2(left, top + bar));
		ImGui::BeginChild("body", ImVec2(width, height - bar - foot), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings);
		ImVec2 at = ImGui::GetCursorScreenPos();
		const float x = at.x + side;
		const float big = dp(narrow ? 300 : 272), row_h = dp(narrow ? 68 : 76), info = dp(narrow ? 100 : 124);
		const int columns = narrow ? 1 : others == 1 ? 1 : (int)std::clamp<size_t>(others, 1, w > dp(900) ? 3 : 2);
		const int rows = (int)((others + (size_t)columns - 1) / (size_t)columns);
		const float list_h = others ? (narrow ? 0 : dp(28)) + (float)rows * (row_h + dp(10)) + dp(8) : 0;
		std::string note;
		if(!settings.psn_signed_in())
			note = "Sign in to PlayStation Network to pair consoles, and to play when you are away from home.";
		else if(!psn_devices_error_.empty() && !settings.psn_refresh_token.empty())
			note = "Your account couldn't be checked for consoles just now. Farplay keeps trying; playing over the internet may not be possible until then.";
		const float note_h = note.empty() ? 0 : dp(34) + (narrow ? dp(18) : 0);
		const float content = big + gap + list_h + info + (narrow && past ? info + dp(10) : 0) + note_h;
		float y = at.y + dp(narrow ? 0 : 6) + (narrow ? 0 : std::max(0.0f, (height - bar - foot - dp(10) - content) * 0.4f));
		draw_main_card(first, ImVec2(x, y), ImVec2(x + w, y + big), narrow);
		y += big + gap;
		if(others)
		{
			if(!narrow)
			{
				draw_text(dl = ImGui::GetWindowDrawList(), ImVec2(x + dp(2), y), others == 1 ? "Your other console" : "Other consoles", 15, u32(col::text_dim), true);
				y += dp(28);
			}
			// One alone doesn't have to be as wide as the big card
			const float each = columns == 1 && !narrow ? (w - gap) * 0.5f : (w - gap * (float)(columns - 1)) / (float)columns;
			size_t n = 0;
			for(size_t i = 0; i < list.size(); i++)
				if(i != main)
				{
					draw_console_row(list[i], ImVec2(x + (float)(n % (size_t)columns) * (each + gap), y + (float)(n / (size_t)columns) * (row_h + dp(10))), ImVec2(each, row_h));
					n++;
				}
			y += (float)rows * (row_h + dp(10)) + dp(8);
		}
		const float half = narrow ? w : (w - gap) * 0.5f;
		draw_next_card(ImVec2(x, y), ImVec2(half, info), home);
		if(past && narrow)
			y += info + dp(10);
		if(past || !narrow)
			draw_past_card(ImVec2(narrow ? x : x + half + gap, y), ImVec2(half, info));
		y += info;
		if(!note.empty())
		{
			ImGui::SetCursorScreenPos(ImVec2(x + dp(2), y + dp(12)));
			ImGui::PushTextWrapPos(side + w);
			ImGui::PushFont(nullptr, 13.5f);
			ImGui::TextColored(col::text_dim, "%s", note.c_str());
			ImGui::PopFont();
			ImGui::PopTextWrapPos();
		}
		ImGui::Dummy(ImVec2(0, dp(10)));
		touch_scroll();
		ImGui::EndChild();

		if(!narrow)
		{
			dl = ImGui::GetWindowDrawList();
			const float fy = safe_max_.y - dp(34), fx = left + side;
			const std::vector<std::string> names = gamepads_.names();
			std::string pad = names.empty() ? std::string() : names[0];
			if(names.size() > 1)
				pad += " and " + std::to_string(names.size() - 1) + " more";
			if(!names.empty() && gamepads_.battery_percent() >= 0)
				pad += ", " + std::to_string(gamepads_.battery_percent()) + " %";
			if(!draw_pad_hints(fx, {{PadButton::Confirm, "Select"}, {PadButton::Top, "About this console"}, {PadButton::Options, "Settings"}}) && names.empty())
			{
				draw_icon(dl, is_mobile_platform() ? Icon::Controller : Icon::Keyboard, ImVec2(fx + dp(9), fy + dp(10)), dp(18), u32(col::faint));
				draw_text(dl, ImVec2(fx + dp(27), fy + dp(2)), is_mobile_platform() ? "Touch controls will be shown. A controller can be connected at any time"
					: "Keyboard and mouse. A controller can be connected at any time", 13.5f, u32(col::text_dim));
			}
			const std::string shown = pad.empty() ? std::string("Farplay ") + app_version() : pad;
			const float sw = measure(shown.c_str(), 13.5f).x, sx = left + side + w - sw;
			draw_text(dl, ImVec2(sx, fy + dp(2)), shown.c_str(), 13.5f, u32(pad.empty() ? col::faint : col::text_dim));
			if(!pad.empty())
				draw_icon(dl, Icon::Controller, ImVec2(sx - dp(16), fy + dp(10)), dp(18), u32(col::good));
		}
	}

	if(!typing && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false))
	{
		const ConsoleEntry *focused = home_focused_key_.empty() ? nullptr : find_console(home_focused_key_);
		open_console_details(focused ? ConsoleEntry(*focused) : first);
	}
	draw_root_end();
}

// Nothing found and nothing paired: what there is to do, in order
void App::draw_first_start()
{
	const PageShape shape = page_shape();
	const bool narrow = shape == PageShape::Narrow, low = shape == PageShape::Low;
	const bool has_tokens = settings.psn_signed_in() && !settings.psn_refresh_token.empty();
	const float left = safe_min_.x, width = safe_max_.x - left, height = safe_max_.y - safe_min_.y;
	const float w = std::min(width - dp(narrow ? 32 : low ? 40 : 80), dp(1000)), x = left + (width - w) * 0.5f, gap = dp(low ? 12 : 18);
	draw_home_bar(x, x + w, true);
	ImGui::SetCursorScreenPos(ImVec2(left, safe_min_.y + top_bar_height()));
	ImGui::BeginChild("first", ImVec2(width, height - top_bar_height()), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const float start = ImGui::GetCursorScreenPos().y;
	const float card_h = dp(narrow ? 178 : low ? 232 : 296);
	float y = start + dp(narrow ? 4 : 0);
	const char *title_text = "Play your console from here", *sub = "Three things, once. After that it is one press.";
	if(narrow || low)
	{
		draw_text(dl, ImVec2(x, y), title_text, low ? 20 : 24, u32(col::text), true);
		const ImVec2 t = measure(title_text, low ? 20 : 24, true);
		if(low)
			draw_text(dl, ImVec2(x + t.x + dp(14), y + dp(5)), sub, 14, u32(col::text_dim));
		else
			draw_text(dl, ImVec2(x, y + dp(32)), sub, 14.5f, u32(col::text_dim));
		y += dp(low ? 36 : 64);
	}
	else
	{
		y += std::max(0.0f, (height - top_bar_height() - card_h - dp(150)) * 0.4f);
		draw_text_centered(dl, ImVec2(x + w * 0.5f, y), title_text, 34, u32(col::text), true);
		draw_text_centered(dl, ImVec2(x + w * 0.5f, y + dp(48)), sub, 16, u32(col::text_dim));
		y += dp(100);
	}

	const Uint64 looking_ms = SDL_GetTicks() - discovery_started_ms_;
	const bool long_wait = looking_ms > 30 * 1000 && demo_mode_.empty();
	std::string find = long_wait ? "Nothing yet. What usually helps: the console is on, both use the same network, and it isn't a guest network."
		: "Looking on this network. The console has to be on or in rest mode.";
#if defined(SDL_PLATFORM_IOS)
	find += " Farplay needs your permission for the local network (Settings > Privacy & Security > Local Network).";
#endif
	const std::string who = settings.psn_online_id.empty() ? "You are signed in." : "Signed in as " + settings.psn_online_id + ".";
	const bool unasked = has_tokens && !psn_devices_error_.empty();
	const std::string signed_in = who + (unasked ? " Your consoles couldn't be looked up, though. Check the internet connection; Farplay keeps trying."
		: psn_listed_ && psn_devices_.empty() ? " No PS5 of this account has Remote Play enabled yet." : " A PS5 of this account shows up here by itself.");
	struct Step { Icon icon; const char *name; std::string text; const char *action; bool now, done; };
	const Step steps[3] = {
		{Icon::Person, "Sign in", has_tokens ? signed_in : "With the PlayStation account you use on the console. A PS5 of your account with Remote Play enabled then shows up by itself, also away from home.",
			!has_tokens ? "Sign in" : psn_devices_loading_ ? "Checking..." : "Check again", !has_tokens, has_tokens && !unasked},
		{Icon::Screen, "Allow it on the console", first_start_ps4_ ? "PS4: Settings > Remote Play Connection Settings > Enable Remote Play. To wake it from here: Power Save Settings > Set Features Available in Rest Mode."
			: "PS5: Settings > System > Remote Play > Enable Remote Play. To wake it from here: Power Saving > Features Available in Rest Mode.",
			first_start_ps4_ ? "Show it for PS5" : "Show it for PS4", false, false},
		{Icon::Search, "Find it", find, "Add by address", has_tokens, false}};
	const float each = narrow ? w : (w - gap * 2) / 3;
	const bool searching = discovery_ && discovery_->scanning();
	for(int i = 0; i < 3; i++)
	{
		const Step &s = steps[i];
		const ImVec2 a(narrow ? x : x + (float)i * (each + gap), narrow ? y + (float)i * (card_h + dp(12)) : y), b(a.x + each, a.y + card_h);
		draw_card(dl, a, b, col::surface, 18);
		if(s.now)
			dl->AddRect(a, b, u32(col::link, 0.8f), dp(18), dp(1.5f));
		const float in = a.x + dp(20), ty = a.y + dp(18), size = dp(low || narrow ? 36 : 44);
		const ImVec2 c(in + size * 0.5f, ty + size * 0.5f);
		dl->AddCircleFilled(c, size * 0.5f, s.done ? u32(col::good, 0.18f) : u32(s.now ? col::accent : col::surface_hi));
		draw_icon(dl, s.done ? Icon::Check : s.icon, c, size * 0.46f, u32(s.done ? col::good : s.now ? col::white : col::text_dim));
		if(i == 2)
		{
			const float turn = (float)SDL_fmod(ImGui::GetTime() * 4.0, 6.2831853);
			dl->PathClear();
			dl->PathArcTo(c, size * 0.5f + dp(2), turn, turn + 1.9f, 20);
			dl->PathStroke(u32(col::link), dp(2));
		}
		const bool beside = narrow || low;
		draw_text_cut(dl, ImVec2(beside ? in + size + dp(12) : in, beside ? c.y - dp(11) : ty + size + dp(14)), each - dp(40) - (beside ? size + dp(12) : 0), s.name, 18, u32(col::text), true);
		draw_text(dl, ImVec2(in, beside ? ty + size + dp(10) : ty + size + dp(44)), s.text.c_str(), beside ? 13.5f : 14.5f, u32(col::text_dim), false, each - dp(40));
		const float bh = dp(low ? 40 : 44), by = b.y - dp(16) - bh, bw = narrow ? std::min(dp(190), (each - dp(50)) * 0.5f) : each - dp(40);
		ImGui::SetCursorScreenPos(ImVec2(in, by));
		ImGui::PushID(i);
		ImGui::BeginDisabled(i == 0 && has_tokens && psn_devices_loading_);
		const bool pressed = icon_text_button((std::string(s.action) + "###do").c_str(), Icon::None, ImVec2(bw, bh), s.now && i == 0 ? Look::Main : Look::Quiet, 15);
		ImGui::EndDisabled();
		if(home_focus_pending_ && dialog_ == Dialog::None && s.now)
		{
			focus_last_item();
			home_focus_pending_ = false;
		}
		if(i == 2 && narrow)
		{
			ImGui::SameLine(0, dp(10));
			ImGui::BeginDisabled(searching);
			if(icon_text_button(searching ? "Searching...###search" : "Search again###search", Icon::None, ImVec2(bw, bh), Look::Quiet, 15))
				scan_network();
			ImGui::EndDisabled();
		}
		ImGui::PopID();
		if(!pressed)
			continue;
		if(i == 0 && has_tokens)
			psn_refresh_devices();
		else if(i == 0)
		{
			after_psn_login_ = nullptr;
			psn_begin_sign_in();
		}
		else if(i == 1)
			first_start_ps4_ = !first_start_ps4_;
		else
		{
			manual_ = ManualHostState();
			open_dialog(Dialog::ManualHost);
		}
	}
	if(!narrow)
	{
		const float by = y + card_h + dp(low ? -22 : 22);
		const char *note = searching ? "Searching the whole network..." : "This page goes away as soon as a console is found.";
		if(!low)
			draw_text_centered(dl, ImVec2(x + w * 0.5f, by), note, 14, u32(col::faint));
		ImGui::SetCursorScreenPos(ImVec2(x + w * 0.5f - dp(80), by + dp(26)));
		ImGui::BeginDisabled(searching);
		if(icon_text_button("Search again", Icon::Refresh, ImVec2(dp(160), dp(38)), Look::Ghost, 14.5f))
			scan_network();
		ImGui::EndDisabled();
	}
	ImGui::Dummy(ImVec2(0, dp(14)));
	touch_scroll();
	ImGui::EndChild();
}

} // namespace fp
