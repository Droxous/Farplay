// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "app.h"
#include "ui.h"
#include "util.h"

#include <algorithm>

namespace fp {

using namespace ui;

namespace {

const ImU32 kOverPicture = IM_COL32(8, 11, 16, 190);

// A few words over the picture. dot: a coloured one before them, alpha 0 for none.
// align: 0 at the left of pos, 0.5 centred on it, 1 at the right.
void pill(ImDrawList *dl, ImVec2 pos, float align, const char *text, const ImVec4 &dot, float size = 14.5f, float alpha = 1.0f, bool bold = false)
{
	const ImVec2 words = measure(text, size, bold);
	const float side = dp(14), before = dot.w > 0 ? dp(16) : 0, w = words.x + before + side * 2, h = words.y + dp(15);
	const ImVec2 a(pos.x - w * align, pos.y), b(a.x + w, a.y + h);
	dl->AddRectFilled(a, b, IM_COL32(8, 11, 16, (int)(190 * alpha)), h * 0.5f);
	if(dot.w > 0)
		dl->AddCircleFilled(ImVec2(a.x + side + dp(4), (a.y + b.y) * 0.5f), dp(4), u32(dot, alpha));
	draw_text(dl, ImVec2(a.x + side + before, a.y + (h - words.y) * 0.5f), text, size, u32(col::text, alpha), bold);
}

std::string clock_text(Uint64 seconds)
{
	char text[32];
	if(seconds >= 3600)
		SDL_snprintf(text, sizeof(text), "%d:%02d:%02d", (int)(seconds / 3600), (int)(seconds / 60 % 60), (int)(seconds % 60));
	else
		SDL_snprintf(text, sizeof(text), "%d:%02d", (int)(seconds / 60), (int)(seconds % 60));
	return text;
}

// The console, the way to it as a dotted line, and this device
void draw_way(ImDrawList *dl, ImVec2 at, float width, float height, bool ps5, bool phone, float reached, bool failed)
{
	const float console_h = ps5 ? height : height * 0.55f, console_w = console_width(console_h, ps5);
	draw_console(dl, ImVec2(at.x, at.y - console_h * 0.5f), console_h, ps5, failed ? ImVec4(0, 0, 0, 0) : col::link);
	const float device_w = phone ? height * 0.95f : height * 1.35f;
	const float x0 = at.x + console_w + dp(22), x1 = at.x + width - device_w - dp(22), stop = x0 + (x1 - x0) * reached;
	const int count = std::max((int)((x1 - x0) / dp(14)), 1);
	for(int i = 0; i <= count; i++)
	{
		const float x = x0 + (x1 - x0) * (float)i / (float)count;
		if(failed && SDL_fabsf(x - stop) < dp(12))
			continue;
		const bool done = x < stop;
		// Light travels along the part that is there
		const float wave = failed ? 0.7f : 0.45f + 0.55f * SDL_powf(0.5f + 0.5f * SDL_sinf((float)i * 0.55f - (float)SDL_fmod(ImGui::GetTime() * 5.0, 6.2831853 * 100)), 2);
		dl->AddCircleFilled(ImVec2(x, at.y), dp(done ? 2.6f : 2.0f), done ? u32(col::link, wave) : u32(col::faint, 0.6f));
	}
	if(failed)
		draw_icon(dl, Icon::Close, ImVec2(stop, at.y), dp(18), u32(col::bad));
	const ImVec2 a(at.x + width - device_w, at.y - height * (phone ? 0.25f : 0.42f)), b(at.x + width, at.y + height * (phone ? 0.25f : 0.36f));
	const ImU32 line = u32(col::text);
	dl->AddRect(a, b, line, dp(phone ? 9 : 6), dp(3));
	if(!phone)
		dl->AddLine(ImVec2(a.x - dp(8), b.y + dp(8)), ImVec2(b.x + dp(8), b.y + dp(8)), line, dp(4));
}

} // namespace

void App::draw_connect_steps(ImVec2 at, float width, float each)
{
	struct Words { const char *done, *now, *failed; };
	static const Words words[(int)ConnectStep::Count] = {
		{"The console answered", "Looking for the console", "The console didn't answer"},
		{"The console is awake", "Waking the console", "The console didn't wake up"},
		{"Signed in to PlayStation Network", "Signing in to PlayStation Network", "PlayStation Network didn't let us in"},
		{"The console answered", "Asking the console", "The console didn't answer"},
		{"Found the way to it", "Opening a path between the networks", "No path through the routers"},
		{"Connected", "Starting the stream", "The stream didn't start"},
	};
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const std::vector<ConnectStep> steps = connect_steps();
	const Uint64 now = SDL_GetTicks();
	bool past = std::find(steps.begin(), steps.end(), flow_.step) != steps.end();
	for(size_t i = 0; i < steps.size(); i++)
	{
		const ConnectStep step = steps[i];
		const bool here = step == flow_.step || (!past && i == 0 && flow_.step == ConnectStep::Count);
		const Words &w = words[(int)step];
		const char *broken = step == ConnectStep::Stream && session_connected_once_ ? "The stream broke off"
			: step == ConnectStep::Account && failure_.network ? "This network is in the way" : w.failed;
		const ImVec2 o(at.x + dp(12), at.y + dp(12) + each * (float)i);
		const bool failed = here && failure_.active, done = past && !here;
		if(i + 1 < steps.size())
			dl->AddLine(ImVec2(o.x, o.y + dp(13)), ImVec2(o.x, o.y + each - dp(13)), done ? u32(col::good, 0.5f) : u32(col::surface_hi), dp(2));
		if(done || failed)
		{
			dl->AddCircleFilled(o, dp(11), u32(done ? col::good : col::bad, 0.2f));
			draw_icon(dl, done ? Icon::Check : Icon::Close, o, dp(13), u32(done ? col::good : col::bad));
		}
		else if(here)
			draw_spinner(dl, o, dp(11));
		else
			dl->AddCircle(o, dp(10), u32(col::surface_top), 0, dp(2));
		// How long it took, or has been taking
		std::string took;
		const Uint64 ms = here && !failure_.active && flow_.step != ConnectStep::Count ? now - flow_.step_began_ms[(int)step] : flow_.step_took_ms[(int)step];
		if((done || here) && ms >= 1000)
			took = std::to_string(ms / 1000) + " s";
		const float took_w = took.empty() ? 0 : measure(took.c_str(), 13.5f).x;
		const char *text = done ? w.done : failed ? broken : here ? w.now : w.done;
		const ImVec2 size = measure(text, 15.5f, here);
		draw_text_cut(dl, ImVec2(at.x + dp(36), o.y - size.y * 0.5f), width - dp(46) - took_w, text, 15.5f, u32(done || here ? col::text : col::faint), here);
		if(!took.empty())
			draw_text(dl, ImVec2(at.x + width - took_w, o.y - dp(8)), took.c_str(), 13.5f, u32(col::faint));
		if(here)
			past = false;
	}
}

void App::draw_connecting()
{
	draw_root_begin("connecting");
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const bool failed = failure_.active;
	draw_backdrop(dl, failed ? col::bad : col::accent, failed ? 0.06f : 0.12f);
	const std::string &name = flow_.console.name;
	std::string status = flow_.status;
	if(status.empty() && session_)
		status = session_->status();
	if(status.empty())
		status = "Connecting...";
	if(flow_.attempts > 1 && flow_.phase == ConnectPhase::Starting && flow_.cancel_ms == 0)
		status += "  (attempt " + std::to_string(flow_.attempts) + ")";
	const float left = safe_min_.x, top = safe_min_.y, width = safe_max_.x - left, height = safe_max_.y - top, cx = left + width * 0.5f;
	const bool cancelling = flow_.cancel_ms != 0;

	if(!failed && height < dp(300))
	{
		// The mini window: a line and a button
		const ImVec2 words = measure(name.c_str(), 17, true);
		const float w = std::min(words.x, width - dp(24)), y = top + height * 0.5f - dp(48);
		draw_text_cut(dl, ImVec2(cx - w * 0.5f, y), width - dp(24), name.c_str(), 17, u32(col::text), true);
		const float room = width - dp(60), line = std::min(measure(status.c_str(), 13.5f).x, room), x = cx - (line + dp(24)) * 0.5f;
		draw_spinner(dl, ImVec2(x + dp(8), y + dp(39)), dp(8));
		draw_text_cut(dl, ImVec2(x + dp(24), y + dp(31)), room, status.c_str(), 13.5f, u32(col::text_dim));
		ImGui::SetCursorScreenPos(ImVec2(cx - dp(60), y + dp(58)));
		ImGui::BeginDisabled(cancelling);
		if(icon_text_button("Cancel", Icon::None, ImVec2(dp(120), dp(36)), Look::Quiet, 14.5f))
			cancel_connect();
		ImGui::EndDisabled();
		draw_root_end();
		return;
	}

	// What the stream is going to be, unless the failure has ended all that
	const bool local = !flow_.psn && is_local_address(flow_.address.empty() ? flow_.console.address : flow_.address);
	std::string about = flow_.psn ? "Over the internet" : local ? "At home" : "By its address";
	if(flow_.controller_only)
		about += ", as a controller";
	else
	{
		const VideoSettings video = stream_video(local);
		char text[80];
		SDL_snprintf(text, sizeof(text), ", %dp at %d fps, up to %.3g Mbit/s", video.resolution, video.fps, video.bitrate / 1000.0);
		about += text;
	}
	const std::vector<ConnectStep> steps = connect_steps();
	const size_t at_step = (size_t)(std::find(steps.begin(), steps.end(), flow_.step) - steps.begin());
	const float reached = at_step >= steps.size() ? 0.12f : ((float)at_step + 0.5f) / (float)steps.size();
	const std::string text = failed ? failure_.text : status;
	const char *help = failure_.help == ConnectHelp::TryHarder ? "Try harder (more ports, takes longer)" : failure_.help == ConnectHelp::PairAgain ? "Pair again"
		: failure_.help == ConnectHelp::SignIn ? "Sign in again" : nullptr;
	enum { None, Help, Again, Leave } pressed = None;
	auto first_focus = [&] {
		// The page changes without a new window: the focus has to follow
		if(connecting_focus_ != (failed ? 2 : 1))
		{
			connecting_focus_ = failed ? 2 : 1;
			if(dialog_ == Dialog::None)
				focus_last_item();
		}
	};
	auto buttons = [&](float x, float y, float w) {
		const float high = dp(48), gap = dp(10);
		if(!failed)
		{
			const float bw = std::min(w, dp(180));
			ImGui::SetCursorScreenPos(ImVec2(x + (page_shape() == PageShape::Low ? 0 : (w - bw) * 0.5f), y));
			ImGui::BeginDisabled(cancelling);
			if(icon_text_button("Cancel", Icon::None, ImVec2(bw, high)))
				pressed = Leave;
			first_focus();
			ImGui::EndDisabled();
			return;
		}
		if(help)
		{
			ImGui::SetCursorScreenPos(ImVec2(x, y));
			if(icon_text_button(help, Icon::None, ImVec2(w, high), Look::Main))
				pressed = Help;
			first_focus();
			y += high + gap;
		}
		ImGui::SetCursorScreenPos(ImVec2(x, y));
		if(icon_text_button("Try again", Icon::Refresh, ImVec2((w - gap) * 0.5f, high), help ? Look::Quiet : Look::Main))
			pressed = Again;
		first_focus();
		ImGui::SetCursorScreenPos(ImVec2(x + (w + gap) * 0.5f, y));
		if(icon_text_button("Back", Icon::None, ImVec2((w - gap) * 0.5f, high)))
			pressed = Leave;
	};
	const float buttons_h = failed && help ? dp(106) : dp(48);
	const bool phone = is_mobile_platform();

	ImGui::SetCursorScreenPos(ImVec2(left, top));
	ImGui::BeginChild("page", ImVec2(width, height), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings);
	dl = ImGui::GetWindowDrawList();
	const float start = ImGui::GetCursorScreenPos().y;
	if(page_shape() == PageShape::Low)
	{
		// A phone on its side: the way on the left, the steps on the right
		const float x = left + dp(32), half = width * 0.5f - dp(32) - dp(20), rx = cx + dp(20), rw = safe_max_.x - dp(32) - rx, each = dp(36);
		const float words = measure(failed ? text.c_str() : about.c_str(), failed ? 13.5f : 14, false, half).y;
		const float need = std::max(dp(178) + words, each * (float)steps.size() + dp(failed ? 10 : 42) + buttons_h);
		const float from = start + std::max(dp(16), (height - need) * 0.45f);
		float y = from;
		draw_text(dl, ImVec2(x, y), failed ? failure_.title.c_str() : "Connecting to", 14, u32(failed ? col::bad_soft : col::text_dim), false, half);
		y += dp(20);
		draw_text_cut(dl, ImVec2(x, y), half, name.c_str(), 26, u32(col::text), true);
		draw_way(dl, ImVec2(x, y + dp(94)), half, dp(84), flow_.console.ps5, phone, reached, failed);
		const float under = y + dp(158);
		draw_text(dl, ImVec2(x, under), failed ? text.c_str() : about.c_str(), failed ? 13.5f : 14, u32(col::text_dim), false, half);
		draw_connect_steps(ImVec2(rx, from), rw, each);
		float ry = from + each * (float)steps.size() + dp(10);
		if(!failed)
		{
			draw_text_cut(dl, ImVec2(rx, ry), rw, status.c_str(), 13.5f, u32(col::text_dim));
			ry += dp(32);
		}
		buttons(rx, ry, rw);
		ImGui::SetCursorScreenPos(ImVec2(left, std::max(under + words, ry + buttons_h) + dp(16)));
	}
	else
	{
		const float w = std::min(dp(460), width - dp(40)), x = cx - w * 0.5f, each = dp(40);
		const std::string headline = failed ? failure_.title : "Connecting to " + name;
		const ImVec2 head = measure(headline.c_str(), 24, true, w + dp(40)), words = measure(text.c_str(), 14, false, w - dp(44));
		const float card = dp(20) + each * (float)steps.size() + dp(8) + words.y + dp(18);
		const float whole = dp(140) + head.y + dp(48) + card + dp(20) + buttons_h + (failed ? 0 : dp(30));
		float y = start + std::max(dp(16), (height - whole) * 0.42f);
		draw_way(dl, ImVec2(x + dp(20), y + dp(56)), w - dp(40), dp(110), flow_.console.ps5, phone, reached, failed);
		y += dp(140);
		if(head.x > w + dp(36))
			draw_text(dl, ImVec2(x - dp(20), y), headline.c_str(), 24, u32(col::text), true, w + dp(40));
		else
			draw_text_centered(dl, ImVec2(cx, y), headline.c_str(), 24, u32(col::text), true);
		y += head.y + dp(8);
		draw_text_centered(dl, ImVec2(cx, y), failed ? (name + ", " + (flow_.psn ? "over the internet" : "on this network")).c_str() : about.c_str(), 14.5f, u32(col::text_dim));
		y += dp(40);
		draw_card(dl, ImVec2(x, y), ImVec2(x + w, y + card), col::surface, 18);
		draw_connect_steps(ImVec2(x + dp(22), y + dp(20)), w - dp(44), each);
		const float line = y + dp(20) + each * (float)steps.size();
		dl->AddLine(ImVec2(x + dp(22), line - dp(4)), ImVec2(x + w - dp(22), line - dp(4)), u32(col::border));
		draw_text(dl, ImVec2(x + dp(22), line + dp(8)), text.c_str(), 14, u32(col::text_dim), false, w - dp(44));
		y += card + dp(20);
		buttons(x, y, w);
		y += buttons_h;
		if(!failed && flow_.psn)
			draw_text_centered(dl, ImVec2(cx, y + dp(14)), "Away from home this can take up to a minute.", 13.5f, u32(col::faint));
		ImGui::SetCursorScreenPos(ImVec2(left, y + dp(failed ? 16 : 40)));
	}
	ImGui::Dummy(ImVec2(0, 0));
	touch_scroll();
	ImGui::EndChild();
	if(back_pressed())
		pressed = Leave;
	draw_root_end();

	switch(pressed)
	{
		case Leave:
			if(failed)
				dismiss_connect_failure();
			else if(!cancelling)
				cancel_connect();
			break;
		case Again:
			retry_after_failure();
			break;
		case Help:
		{
			const ConsoleEntry console = flow_.console;
			if(failure_.help == ConnectHelp::TryHarder)
				retry_after_failure(true);
			else if(failure_.help == ConnectHelp::PairAgain)
			{
				dismiss_connect_failure();
				begin_pairing(console);
			}
			else
			{
				const bool controller_only = flow_.controller_only;
				dismiss_connect_failure();
				psn_begin_sign_in();
				after_psn_login_ = [this, console, controller_only] { connect_to(console, true, controller_only); };
			}
			break;
		}
		default:
			break;
	}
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
			settings.stats = (StatsView)(((int)settings.stats + 1) % 3);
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

// The numbers over the picture: the four that matter, or everything
void App::draw_stats_overlay()
{
	const StreamSession::Stats s = stream_stats();
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const TouchControls *touch = session_ ? &session_->touch() : demo_touch_.get();
	const bool full = settings.stats == StatsView::Full;
	const float w = dp(full ? 312 : 0), bar = dp(32);
	const ImVec4 &dot = unstable_until_ms_ > SDL_GetTicks() ? col::warn : col::good;

	char text[128];
	const float line_w = draw_stream_numbers(nullptr, ImVec2(0, 0), s, 4) + dp(40);
	const float width = std::max(w, line_w);
	ImVec2 a(safe_min_.x + dp(12), safe_min_.y + dp(12));
	if(touch && touch->visible())
	{
		// The corners belong to the shoulder buttons: go below the menu button instead
		a.x = ImGui::GetIO().DisplaySize.x * 0.5f - width * 0.5f;
		a.y = safe_min_.y + dp(64);
	}
	if(!full)
	{
		dl->AddRectFilled(a, ImVec2(a.x + width, a.y + bar), kOverPicture, dp(12));
		dl->AddCircleFilled(ImVec2(a.x + dp(14), a.y + bar * 0.5f), dp(4), u32(dot));
		draw_stream_numbers(dl, ImVec2(a.x + dp(26), a.y + dp(7)), s, 4);
		return;
	}

	struct Line { const char *name; std::string value; };
	std::vector<Line> lines;
	SDL_snprintf(text, sizeof(text), "%d x %d, %s", s.width, s.height, s.decoder_name.c_str());
	lines.push_back({"Picture", text});
	SDL_snprintf(text, sizeof(text), "%.1f ms, decoding %.1f ms", s.app_ms, s.decoder.decode_ms);
	lines.push_back({"In the app", text});
	if(s.rtt_ms > 0)
		SDL_snprintf(text, sizeof(text), "ping %.0f ms at the start, %.1f %% lost", s.rtt_ms, s.packet_loss * 100.0);
	else
		SDL_snprintf(text, sizeof(text), "ping not known, %.1f %% lost", s.packet_loss * 100.0);
	lines.push_back({"Network", text});
	SDL_snprintf(text, sizeof(text), "%d ms ready", s.audio_queue_ms);
	lines.push_back({"Sound", text});
	SDL_snprintf(text, sizeof(text), "%d missed, %d left out", s.pictures_missed, (int)s.decoder.frames_dropped + s.frames_skipped);
	lines.push_back({"Pictures", text});
	const double megabytes = (double)s.decoder.bytes / (1024.0 * 1024.0);
	SDL_snprintf(text, sizeof(text), megabytes >= 1024.0 ? "%s, %.2f GB" : "%s, %.0f MB", clock_text(stream_seconds()).c_str(), megabytes >= 1024.0 ? megabytes / 1024.0 : megabytes);
	lines.push_back({"This stream", text});
	if(s.controller_battery >= 0)
		lines.push_back({"Controller", std::to_string(s.controller_battery) + " % battery"});

	// The numbers say how it is right now, the graph how the last minute was
	const float step = dp(17.5f), graph_h = dp(40), graph_room = graph_h + dp(28), body = step * (float)lines.size() + dp(12);
	// Not where it would cover most of the picture
	const bool graph = a.y + bar + body + graph_room < ImGui::GetIO().DisplaySize.y * 0.6f;
	dl->AddRectFilled(a, ImVec2(a.x + width, a.y + bar + body + (graph ? graph_room : 0)), kOverPicture, dp(12));
	dl->AddCircleFilled(ImVec2(a.x + dp(14), a.y + bar * 0.5f), dp(4), u32(dot));
	draw_stream_numbers(dl, ImVec2(a.x + dp(26), a.y + dp(7)), s, 4);
	float y = a.y + bar + dp(2);
	for(const Line &line : lines)
	{
		draw_text(dl, ImVec2(a.x + dp(12), y), line.name, 12.5f, IM_COL32(158, 170, 188, 255));
		draw_text_cut(dl, ImVec2(a.x + dp(94), y), width - dp(104), line.value.c_str(), 12.5f, IM_COL32(235, 238, 242, 255));
		y += step;
	}
	if(graph)
	{
		const std::string words = draw_arrivals(dl, ImVec2(a.x + dp(12), y + dp(6)), width - dp(24), graph_h);
		draw_text(dl, ImVec2(a.x + dp(12), y + graph_h + dp(9)), words.c_str(), 12.5f, IM_COL32(200, 208, 220, 255));
	}
}

StreamSession::Stats App::stream_stats() const
{
	if(session_)
		return session_->stats();
	StreamSession::Stats s; // of the demo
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
	return s;
}

Uint64 App::stream_seconds() const
{
	return session_ && stream_connected_ms_ ? (SDL_GetTicks() - stream_connected_ms_) / 1000 : 83 * 60 + 7;
}

// Frame rate, ping, bitrate and losses in one line. Returns its width; dl may be nullptr.
float App::draw_stream_numbers(ImDrawList *dl, ImVec2 pos, const StreamSession::Stats &s, int count) const
{
	char value[4][24];
	SDL_snprintf(value[0], sizeof(value[0]), "%.0f", s.fps);
	SDL_snprintf(value[1], sizeof(value[1]), "%.1f", s.bitrate_mbps);
	SDL_snprintf(value[2], sizeof(value[2]), "%d", s.pictures_missed);
	SDL_snprintf(value[3], sizeof(value[3]), "%.0f", s.rtt_ms);
	static const char *const units[] = {"fps", "Mbit/s", "missed", "ms ping"};
	float x = pos.x;
	for(int i = 0; i < count; i++)
	{
		if(i == 3 && s.rtt_ms <= 0)
			continue;
		const float v = measure(value[i], 15, true).x, u = measure(units[i], 12.5f).x;
		if(dl)
		{
			draw_text(dl, ImVec2(x, pos.y), value[i], 15, u32(col::text), true);
			draw_text(dl, ImVec2(x + v + dp(4), pos.y + dp(2)), units[i], 12.5f, IM_COL32(182, 192, 207, 255));
		}
		x += v + dp(4) + u + dp(14);
	}
	return x - dp(14) - pos.x;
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
	const bool touch_shown = touch && touch->visible();

	bool controller_only = session_ ? session_->controller_only() : demo_controller_only_;
	if(controller_only)
		draw_controller_only();
	else if(!video_ || !video_->has_frame())
	{
		draw_spinner(dl, ImVec2(center.x, center.y - dp(28)), dp(13));
		draw_text_centered(dl, center, "Waiting for the picture...", 16, u32(col::text_dim));
	}
	else if(session_ && session_->cant_display())
		pill(dl, ImVec2(center.x, center.y - dp(18)), 0.5f, "The console is showing something that can't be streamed", ImVec4(0, 0, 0, 0), 16);
	else if(session_ && session_->stands_still())
		pill(dl, ImVec2(center.x, center.y - dp(18)), 0.5f, "The connection stands still", col::warn, 16);

	// A recording shows for as long as it runs, wherever the other signs are
	bool recording = session_ ? session_->recording() : demo_recording_;
	if(recording && !stream_menu_open_)
	{
		const std::string text = "REC " + clock_text(session_ ? session_->recording_ms() / 1000 : 42);
		pill(dl, ImVec2(safe_max_.x - dp(12), safe_max_.y - dp(44)), 1, text.c_str(), col::bad, 13.5f, 1, true);
	}

	if(controller_only)
	{
		// Nothing about a picture to report
	}
	else if(settings.stats != StatsView::Off && !stream_menu_open_)
		draw_stats_overlay();
	else if((unstable_until_ms_ > now || demo_mode_ == "stream-unstable") && !stream_menu_open_)
	{
		// A quiet sign that stutter comes from the network, for those who don't watch the numbers
		std::string words = "Unstable connection";
		const std::string where = demo_mode_.empty() ? weak_link_label(weak_link_, link_medium_) : weak_link_label(WeakLink::ConsoleSide, LinkMedium::Wifi);
		if(!where.empty())
			words += ": " + where;
		if(touch_shown)
			pill(dl, ImVec2(center.x, safe_min_.y + dp(64)), 0.5f, words.c_str(), col::warn, 13.5f);
		else
			pill(dl, ImVec2(safe_max_.x - dp(12), safe_min_.y + dp(12)), 1, words.c_str(), col::warn, 13.5f);
	}

	if(quality_offer_ && quality_offer_until_ms_ > now && !stream_menu_open_)
	{
		// Pressed with F8, clicked or touched. A controller finds it in the menu, as every
		// one of its buttons belongs to the game.
		char first[64], second[96];
		SDL_snprintf(first, sizeof(first), "The connection can't keep up with %dp", session_ ? session_->params().video.resolution : 1080);
		SDL_snprintf(second, sizeof(second), is_mobile_platform() ? "Touch here to go on with %dp, after a short pause"
			: "F8 goes on with %dp, after a short pause. It is in the menu as well", quality_offer_);
		const ImVec2 t1 = measure(first, 15.5f, true), t2 = measure(second, 14);
		const float w = std::max(t1.x, t2.x) + dp(78), h = t1.y + t2.y + dp(28);
		const ImVec2 a(center.x - w * 0.5f, safe_max_.y - dp(36) - h), b(a.x + w, a.y + h);
		dl->AddRectFilled(a, b, IM_COL32(8, 11, 16, 215), dp(16));
		dl->AddRect(a, b, u32(col::warn, 0.5f), dp(16), dp(1));
		draw_icon(dl, Icon::Warning, ImVec2(a.x + dp(30), (a.y + b.y) * 0.5f), dp(22), u32(col::warn));
		draw_text(dl, ImVec2(a.x + dp(56), a.y + dp(12)), first, 15.5f, u32(col::text), true);
		draw_text(dl, ImVec2(a.x + dp(56), a.y + dp(16) + t1.y), second, 14, u32(col::text_dim));
		quality_offer_rect_ = SDL_FRect{a.x, a.y, w, h};
	}

	if(volume_shown_until_ms_ > now && !stream_menu_open_)
	{
		const float w = dp(210), h = dp(40);
		const ImVec2 a(center.x - w * 0.5f, safe_min_.y + dp(70));
		dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), kOverPicture, h * 0.5f);
		const float y = a.y + h * 0.5f, x0 = a.x + dp(48), x1 = a.x + w - dp(56);
		draw_icon(dl, Icon::Sound, ImVec2(a.x + dp(26), y), dp(18), u32(settings.volume > 0 ? col::text : col::text_dim));
		dl->AddRectFilled(ImVec2(x0, y - dp(2)), ImVec2(x1, y + dp(2)), IM_COL32(255, 255, 255, 50), dp(2));
		dl->AddRectFilled(ImVec2(x0, y - dp(2)), ImVec2(x0 + (x1 - x0) * (float)settings.volume / 100.0f, y + dp(2)), u32(col::link), dp(2));
		const std::string text = settings.volume > 0 ? std::to_string(settings.volume) + " %" : std::string("Off");
		draw_text(dl, ImVec2(x1 + dp(10), y - dp(8)), text.c_str(), 13.5f, u32(col::text));
	}

	if(stream_hint_until_ms_ > now && !stream_menu_open_ && quality_offer_until_ms_ <= now)
	{
		const char *text = controller_only && !is_mobile_platform() ? "This device is the controller. F1 opens the menu"
			: is_mobile_platform() ? "Menu: the button at the top, or touch the picture with three fingers"
			: settings.mouse_mode == MouseMode::Camera ? "The mouse moves the camera. F1 opens the menu and frees the pointer"
			: "Menu: F1, or L1 + R1 + L3 + R3 on the controller";
		const float alpha = std::min(1.0f, (float)(stream_hint_until_ms_ - now) / 600.0f);
		pill(dl, ImVec2(center.x, safe_max_.y - dp(76)), 0.5f, text, ImVec4(0, 0, 0, 0), 15, alpha);
	}

	if(stream_menu_open_)
		draw_stream_menu();
	else if(session_ && (mouse_captured_ || now - last_mouse_activity_ms_ > 2500) && dialog_ == Dialog::None)
		ImGui::SetMouseCursor(ImGuiMouseCursor_None);
	if(!stream_menu_open_)
		menu_resolution_ = 0;
	draw_root_end();
}

// The stream screen of a session without picture: this device is the console's controller
void App::draw_controller_only()
{
	ImGuiIO &io = ImGui::GetIO();
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const TouchControls *touch = session_ ? &session_->touch() : demo_touch_.get();
	const bool touch_shown = touch && touch->visible();
	const std::string &name = session_ ? session_->params().nickname : flow_.console.name;
	const std::string title_text = "Controller for " + (name.empty() ? std::string("the console") : name);
	const float alpha = touch_shown ? 0.75f : 1.0f, cx = io.DisplaySize.x * 0.5f;
	float y = io.DisplaySize.y * (touch_shown ? 0.30f : 0.40f);
	if(!touch_shown)
		draw_icon(dl, Icon::Controller, ImVec2(cx, y - dp(40)), dp(56), u32(col::link));
	draw_text_centered(dl, ImVec2(cx, y), title_text.c_str(), touch_shown ? 20 : 24, u32(col::text, alpha), true);
	y += dp(touch_shown ? 30 : 40);
	draw_text_centered(dl, ImVec2(cx, y), "The picture and the sound stay on the TV.", 15.5f, u32(col::text_dim, alpha));
	if(!touch_shown)
		draw_text_centered(dl, ImVec2(cx, y + dp(24)), is_mobile_platform() ? "Touch the screen for the buttons."
			: "Use the keyboard or a controller connected to this device. F1 opens the menu.", 15.5f, u32(col::text_dim, alpha));
}

// A sheet at the bottom, so that most of the picture can still be seen
void App::draw_stream_menu()
{
	ImGuiIO &io = ImGui::GetIO();
	const float left = safe_min_.x, width = safe_max_.x - left, height = safe_max_.y - safe_min_.y;
	const float w = std::min(width - dp(24), dp(1040));
	const bool low = height < dp(520);
	// A small phone held sideways has room beside each other, but not for the whole last row
	const bool tight = low && w >= dp(530) && w < dp(700), narrow = w < dp(700) && !tight;
	const bool controller_only = session_ ? session_->controller_only() : demo_controller_only_, desktop = !is_mobile_platform();
	const bool recording = session_ ? session_->recording() : demo_recording_;
	const bool fullscreen = window_ && (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN);

	struct Tile { const char *id; Icon icon; const char *name; std::string state; TileState look; bool usable; };
	std::vector<Tile> tiles;
	auto add = [&](const char *id, Icon icon, const char *name, const std::string &state, TileState look = TileState::Off, bool usable = true) {
		tiles.push_back({id, icon, name, state, look, usable});
	};
	if(!controller_only)
	{
		const bool on = session_ && !session_->mic_muted(), allowed = !session_ || session_->mic_allowed();
		add("mic", on ? Icon::Mic : Icon::MicOff, "Microphone", !allowed ? "Not allowed" : on ? "On" : "Off", on ? TileState::On : TileState::Off, allowed);
	}
	add("home", Icon::Home, "Home screen", "of the console");
	// Phones and tablets have their own screenshot button, and nowhere the user could
	// reach to put a file
	if(desktop && !controller_only)
	{
		add("shot", Icon::Camera, "Screenshot", "F12");
		add("record", Icon::Record, recording ? "Stop" : "Record", recording ? clock_text(session_ ? session_->recording_ms() / 1000 : 42) : "F10", recording ? TileState::Alarm : TileState::Off);
		if(settings.replay_seconds > 0)
			add("replay", Icon::Clip, "Save the last", settings.replay_seconds % 60 ? std::to_string(settings.replay_seconds) + " seconds" : std::to_string(settings.replay_seconds / 60) + " min");
	}
	if(!controller_only)
	{
		add("stats", Icon::Chart, "Statistics", settings.stats == StatsView::Off ? "Off" : settings.stats == StatsView::Figures ? "Figures" : "Everything",
			settings.stats == StatsView::Off ? TileState::Off : TileState::On);
		add("aspect", Icon::Fit, "Picture", settings.aspect == AspectMode::Fit ? "Fit" : settings.aspect == AspectMode::Zoom ? "Zoom" : "Stretch");
	}
	if(desktop)
	{
		add("full", Icon::FullScreen, "Full screen", fullscreen ? "On" : "Off", fullscreen ? TileState::On : TileState::Off);
		if(!controller_only)
			add("mini", Icon::MiniWindow, "Mini window", "F7");
	}
	if(!settings.profiles.empty())
		add("profile", Icon::Layers, "Controls", settings.active_profile.empty() ? "Standard" : settings.active_profile);
	const TouchControls *touch = session_ ? &session_->touch() : demo_touch_.get();
	if(touch && touch->visible())
		add("buttons", Icon::Touch, "Buttons", "Arrange");
	add("settings", Icon::Gear, "Settings", "All of them");

	const float pad = dp(low ? 14 : 20), gap = dp(8), inner = w - pad * 2, least = dp(narrow ? 82 : 88);
	const int n = (int)tiles.size();
	int columns = n;
	while(columns > 1 && (inner - gap * (float)(columns - 1)) / (float)columns < least)
		columns--;
	const int rows = (n + columns - 1) / columns;
	if(rows > 1)
		columns = (n + rows - 1) / rows; // rows of about the same length
	const float tile_w = std::min((inner - gap * (float)(columns - 1)) / (float)columns, dp(190)), tile_h = dp(low ? 70 : 84);
	const float head = dp(low ? 38 : narrow ? 54 : 48), offer = quality_offer_ ? dp(narrow ? 100 : 60) : 0, bh = dp(low ? 46 : 52);
	const float b1 = dp(low ? 158 : 190), d1 = dp(low ? 118 : 148), d2 = dp(low ? 146 : 184);
	const float beside = inner - b1 - d1 - d2 - gap - dp(16) * 2;
	const bool two = tight || (!narrow && !controller_only && beside < dp(330));
	const float foot = two && !controller_only ? bh * 2 + gap : narrow ? (controller_only ? bh * 2 + gap : bh * 3 + gap * 2) : bh;
	const float h = pad * 2 + head + offer + (float)rows * (tile_h + gap) + dp(4) + foot, shown = std::min(h, height - dp(24));
	const float x = left + (width - w) * 0.5f, y = safe_max_.y - dp(12) - shown;

	ImDrawList *behind = ImGui::GetWindowDrawList();
	const ImU32 dark = IM_COL32(0, 0, 0, 140), none = IM_COL32(0, 0, 0, 0);
	const float from = std::max(y - dp(120), 0.0f), to = std::max(y + dp(60), 0.0f);
	behind->AddRectFilledMultiColor(ImVec2(0, from), ImVec2(io.DisplaySize.x, to), none, none, dark, dark);
	behind->AddRectFilled(ImVec2(0, to), io.DisplaySize, dark);

	ImGui::SetNextWindowPos(ImVec2(x, y));
	ImGui::SetNextWindowSize(ImVec2(w, shown));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(20));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(col::surface.x, col::surface.y, col::surface.z, 0.975f));
	const bool open = ImGui::Begin("stream_menu", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
	ImGui::PopStyleColor();
	ImGui::PopStyleVar(3);
	if(!open)
	{
		ImGui::End();
		return;
	}
	const bool appearing = ImGui::IsWindowAppearing();
	const Uint64 now = SDL_GetTicks();
	if(appearing)
	{
		ImGui::SetWindowFocus();
		ImGui::SetScrollY(0);
		stream_menu_since_ms_ = now;
		menu_resolution_ = 0;
	}
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	const float ix = origin.x + pad, right = ix + inner;
	float iy = origin.y + pad;

	const std::string name = session_ ? session_->params().nickname : flow_.console.name;
	const std::string where = std::string(stream_is_local_ ? "At home, " : "Over the internet, ") + clock_text(stream_seconds());
	float numbers_x = right;
	if(!controller_only)
	{
		const StreamSession::Stats s = stream_stats();
		if(!narrow)
		{
			const float gw = dp(140), gh = dp(26);
			draw_arrivals(dl, ImVec2(right - gw, iy - dp(1)), gw, gh);
			numbers_x -= gw + dp(20);
		}
		const int count = narrow ? 2 : 4;
		numbers_x -= draw_stream_numbers(nullptr, ImVec2(0, 0), s, count);
		draw_stream_numbers(dl, ImVec2(numbers_x, iy + dp(3)), s, count);
		numbers_x -= dp(20);
	}
	const char *console_name = name.empty() ? "Stream" : name.c_str();
	const float name_w = draw_text_cut(dl, ImVec2(ix, iy), numbers_x - ix, console_name, 18, u32(col::text), true);
	if(narrow && !low)
		draw_text(dl, ImVec2(ix, iy + dp(25)), where.c_str(), 13.5f, u32(col::text_dim));
	else if(ix + name_w + dp(14) + measure(where.c_str(), 13.5f).x < numbers_x)
		draw_text(dl, ImVec2(ix + name_w + dp(14), iy + dp(4)), where.c_str(), 13.5f, u32(col::text_dim));
	iy += head;

	if(quality_offer_)
	{
		const float high = offer - gap;
		char text[80];
		dl->AddRectFilled(ImVec2(ix, iy), ImVec2(right, iy + high), u32(col::warn, 0.12f), dp(12));
		dl->AddRect(ImVec2(ix, iy), ImVec2(right, iy + high), u32(col::warn, 0.35f), dp(12), dp(1));
		draw_icon(dl, Icon::Warning, ImVec2(ix + dp(24), iy + dp(26)), dp(20), u32(col::warn));
		SDL_snprintf(text, sizeof(text), "The connection can't keep up with %dp", session_ ? session_->params().video.resolution : 1080);
		const float bw = dp(172), room = narrow ? inner - dp(56) : inner - bw - dp(70);
		draw_text_cut(dl, ImVec2(ix + dp(46), iy + dp(9)), room, text, 15, u32(col::text), true);
		draw_text_cut(dl, ImVec2(ix + dp(46), iy + dp(28)), room, "A lower resolution needs less of it. The stream starts again for that", 13, u32(col::text_dim));
		ImGui::SetCursorScreenPos(narrow ? ImVec2(ix + dp(46), iy + high - dp(42)) : ImVec2(right - bw - dp(8), iy + dp(8)));
		SDL_snprintf(text, sizeof(text), "Go on with %dp", quality_offer_);
		if(icon_text_button(text, Icon::None, ImVec2(bw, narrow ? dp(34) : high - dp(16)), Look::Quiet, 14.5f) && session_)
			lower_stream_resolution();
		iy += offer;
	}

	std::string pressed;
	bool open_profiles = false;
	for(int i = 0; i < n; i++)
	{
		const Tile &t = tiles[(size_t)i];
		const ImVec2 a(ix + (float)(i % columns) * (tile_w + gap), iy + (float)(i / columns) * (tile_h + gap));
		ImGui::SetCursorScreenPos(a);
		ImGui::BeginDisabled(!t.usable);
		if(tile_button(t.id, t.icon, t.name, t.state.c_str(), ImVec2(tile_w, tile_h), t.look))
			pressed = t.id;
		ImGui::EndDisabled();
		if(!strcmp(t.id, "profile"))
		{
			open_profiles = pressed == "profile";
			if(open_profiles)
				ImGui::OpenPopup("profiles");
			ImGui::SetNextWindowPos(ImVec2(a.x, a.y - dp(6)), ImGuiCond_Always, ImVec2(0, 1));
			std::string wanted = settings.active_profile;
			bool picked = false;
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10), dp(10)));
			if(ImGui::BeginPopup("profiles"))
			{
				if(ImGui::Selectable("Standard", settings.active_profile.empty(), 0, ImVec2(dp(200), 0)))
				{
					wanted.clear();
					picked = true;
				}
				for(const GameProfile &profile : settings.profiles)
				{
					if(ImGui::Selectable(profile.name.c_str(), profile.name == settings.active_profile, 0, ImVec2(dp(200), 0)))
					{
						wanted = profile.name;
						picked = true;
					}
				}
				ImGui::EndPopup();
			}
			ImGui::PopStyleVar();
			if(picked)
				use_profile(wanted, false);
		}
	}
	iy += (float)rows * (tile_h + gap) + dp(4);

	bool back = false, disconnect = false, rest = false;
	const int in_use = session_ ? session_->params().video.resolution : settings.video_local.resolution;
	auto back_button = [&](float bw) {
		ImGui::SetCursorScreenPos(ImVec2(ix, iy));
		back = icon_text_button("Back to the game", Icon::None, ImVec2(bw, bh), Look::Main);
		if(appearing || stream_menu_focus_)
			focus_last_item();
		stream_menu_focus_ = false;
	};
	auto picture_and_sound = [&](float px, float py, float pw) {
		if(!menu_resolution_)
		{
			const float seg = std::min(dp(230), pw * 0.56f);
			int wanted = in_use;
			ImGui::SetCursorScreenPos(ImVec2(px, py));
			if(segments("resolution", &wanted, {{360, "360"}, {540, "540"}, {720, "720"}, {1080, "1080"}}, ImVec2(seg, bh)))
			{
				menu_resolution_ = wanted;
				menu_resolution_focus_ = true;
			}
			const float vx = px + seg + dp(14);
			draw_icon(dl, Icon::Sound, ImVec2(vx + dp(10), py + bh * 0.5f), dp(20), u32(col::text_dim));
			ImGui::SetCursorScreenPos(ImVec2(vx + dp(24), py + (bh - ImGui::GetFrameHeight()) * 0.5f));
			ImGui::SetNextItemWidth(pw - seg - dp(38));
			if(slider("##volume", &settings.volume, 0, 100))
				apply_settings();
			return;
		}
		// The stream starts again for another one: not by a slip of the finger
		char text[48];
		SDL_snprintf(text, sizeof(text), "Start again with %dp", menu_resolution_);
		const float first = (pw - gap) * 0.62f;
		ImGui::SetCursorScreenPos(ImVec2(px, py));
		const bool yes = icon_text_button(text, Icon::Refresh, ImVec2(first, bh), Look::Quiet, 14.5f);
		if(menu_resolution_focus_)
			focus_last_item();
		menu_resolution_focus_ = false;
		SDL_snprintf(text, sizeof(text), "Keep %dp", in_use);
		ImGui::SetCursorScreenPos(ImVec2(px + first + gap, py));
		const bool no = icon_text_button(text, Icon::None, ImVec2(pw - gap - first, bh), Look::Ghost, 14.5f);
		if(yes)
		{
			const int wanted = menu_resolution_;
			menu_resolution_ = 0;
			if(session_)
				set_stream_resolution(wanted);
		}
		else if(no)
		{
			menu_resolution_ = 0;
			stream_menu_focus_ = true;
		}
	};
	auto endings = [&](float px, float py, float d1, float d2, bool icons) {
		ImGui::SetCursorScreenPos(ImVec2(px, py));
		disconnect = icon_text_button("Disconnect", icons ? Icon::Power : Icon::None, ImVec2(d1, bh), Look::Quiet, 14.5f);
		ImGui::SetCursorScreenPos(ImVec2(px + d1 + gap, py));
		rest = icon_text_button("Put in rest mode", icons ? Icon::Moon : Icon::None, ImVec2(d2, bh), Look::Quiet, 14.5f, &col::warn);
	};
	if(narrow)
	{
		back_button(inner);
		float ny = iy + bh + gap;
		if(!controller_only)
		{
			picture_and_sound(ix, ny, inner);
			ny += bh + gap;
		}
		const float each = (inner - gap) * 0.5f;
		endings(ix, ny, each, each, true);
	}
	else if(two)
	{
		back_button(inner - d1 - d2 - gap * 2);
		endings(right - d1 - d2 - gap, iy, d1, d2, !low);
		if(!controller_only)
			picture_and_sound(ix, iy + bh + gap, inner);
	}
	else
	{
		back_button(b1);
		const float px = ix + b1 + dp(16), pw = beside;
		if(!controller_only)
			picture_and_sound(px, iy, pw);
		endings(right - d1 - d2 - gap, iy, d1, d2, !low);
	}
	ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + h - dp(1)));
	ImGui::Dummy(ImVec2(0, 0));

	// A click or a touch beside it closes it, but not the one that opened it
	const bool popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
	if(!popup && !input_was_taken_ && dialog_ == Dialog::None && now - stream_menu_since_ms_ > 250 && ImGui::IsMouseClicked(ImGuiMouseButton_Left)
		&& !ImGui::IsMouseHoveringRect(ImVec2(x, y), ImVec2(x + w, y + shown), false))
		back = true;
	if(back_pressed() && !appearing)
		back = true;
	touch_scroll();
	ImGui::End();

	if(back)
		stream_menu_open_ = false;
	else if(disconnect && session_)
	{
		flow_cancelled_ = true;
		session_->stop();
		stream_menu_open_ = false;
	}
	else if(rest && session_)
	{
		flow_cancelled_ = true;
		session_->sleep_and_stop();
		stream_menu_open_ = false;
	}
	else if(pressed == "mic" && session_)
		toggle_microphone(false);
	else if(pressed == "home" && session_)
	{
		session_->go_home();
		stream_menu_open_ = false;
	}
	else if(pressed == "shot" && session_)
	{
		save_stream_screenshot();
		stream_menu_open_ = false;
	}
	else if(pressed == "record" && session_)
	{
		toggle_recording();
		stream_menu_open_ = false;
	}
	else if(pressed == "replay" && session_)
	{
		save_replay();
		stream_menu_open_ = false;
	}
	else if(pressed == "stats")
	{
		settings.stats = (StatsView)(((int)settings.stats + 1) % 3);
		mark_settings_dirty();
	}
	else if(pressed == "aspect")
	{
		settings.aspect = (AspectMode)(((int)settings.aspect + 1) % 3);
		mark_settings_dirty();
	}
	else if(pressed == "full")
		set_fullscreen(!fullscreen);
	else if(pressed == "mini" && session_)
		set_mini(true);
	else if(pressed == "buttons")
		open_touch_editor();
	else if(pressed == "settings")
		open_settings();
}

} // namespace fp
