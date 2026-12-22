// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "app.h"
#include "ui.h"
#include "util.h"
#include "version.h"

#include <algorithm>

namespace fp {

using namespace ui;

float App::top_bar_height() const
{
	return dp(68);
}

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

bool App::draw_top_bar(const char *title_text, bool back)
{
	float h = top_bar_height();
	float margin = dp(20);
	float button = dp(44);
	bool pressed = false;
	float text_x = safe_min_.x + margin;
	if(back)
	{
		ImGui::SetCursorScreenPos(ImVec2(safe_min_.x + margin - dp(8), safe_min_.y + (h - button) * 0.5f));
		pressed = icon_button("back", Icon::Back, button, "Back");
		text_x += button;
	}
	ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 1.45f);
	float text_h = ImGui::GetFontSize();
	ImGui::GetWindowDrawList()->AddText(ImVec2(text_x, safe_min_.y + (h - text_h) * 0.5f), u32(col::text), title_text);
	ImGui::PopFont();
	ImGui::GetWindowDrawList()->AddLine(ImVec2(0, safe_min_.y + h), ImVec2(ImGui::GetIO().DisplaySize.x, safe_min_.y + h), u32(col::border));
	return pressed;
}

void App::draw_home()
{
	draw_root_begin("home");
	draw_top_bar("Farplay", false);

	float h = top_bar_height();
	float margin = dp(20);
	float button = dp(44);
	bool signed_in = settings.psn_signed_in();
	bool has_tokens = signed_in && !settings.psn_refresh_token.empty();

	// Right side of the bar: account, add, settings
	{
		float x = safe_max_.x - margin - button;
		float y = safe_min_.y + (h - button) * 0.5f;
		ImGui::SetCursorScreenPos(ImVec2(x, y));
		if(icon_button("settings", Icon::Gear, button, "Settings"))
		{
			settings_return_ = Screen::Home;
			screen_ = Screen::Settings;
		}
		x -= button + dp(6);
		ImGui::SetCursorScreenPos(ImVec2(x, y));
		if(icon_button("add", Icon::Plus, button, "Add a console by address"))
		{
			manual_ = ManualHostState();
			open_dialog(Dialog::ManualHost);
		}

		std::string label = has_tokens ? (settings.psn_online_id.empty() ? std::string("Signed in") : settings.psn_online_id)
			: signed_in ? std::string("Sign in again") : std::string("Sign in");
		float max_label = dp(180);
		ImVec2 ts = ImGui::CalcTextSize(label.c_str());
		float chip_w = std::min(ts.x, max_label) + dp(46);
		x -= chip_w + dp(10);
		ImGui::SetCursorScreenPos(ImVec2(x, y + dp(3)));
		ImVec2 chip_pos = ImGui::GetCursorScreenPos();
		float chip_h = button - dp(6);
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, chip_h * 0.5f);
		bool pressed = ui::button("##account", ImVec2(chip_w, chip_h));
		ImGui::PopStyleVar();
		ImDrawList *dl = ImGui::GetWindowDrawList();
		dl->AddCircleFilled(ImVec2(chip_pos.x + dp(18), chip_pos.y + chip_h * 0.5f), dp(5), u32(has_tokens ? col::good : col::text_dim));
		ImGui::PushClipRect(chip_pos, ImVec2(chip_pos.x + chip_w - dp(12), chip_pos.y + chip_h), true);
		dl->AddText(ImVec2(chip_pos.x + dp(32), chip_pos.y + (chip_h - ts.y) * 0.5f), u32(col::text), label.c_str());
		ImGui::PopClipRect();
		if(pressed)
		{
			if(has_tokens)
				ImGui::OpenPopup("account_menu");
			else
			{
				after_psn_login_ = nullptr;
				psn_begin_sign_in();
			}
		}
		ImGui::SetNextWindowPos(ImVec2(chip_pos.x, chip_pos.y + chip_h + dp(6)));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(8), dp(8)));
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

	// Body
	float footer_h = dp(40);
	ImVec2 body_pos(safe_min_.x, safe_min_.y + h + 1);
	ImVec2 body_size(safe_max_.x - safe_min_.x, safe_max_.y - body_pos.y - footer_h);
	ImGui::SetCursorScreenPos(body_pos);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(margin, margin));
	ImGui::BeginChild("body", body_size, ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings);
	ImGui::PopStyleVar();

	if(consoles_.empty())
	{
		float avail_w = ImGui::GetContentRegionAvail().x;
		float block_w = std::min(avail_w, dp(560));
		float top = std::max(dp(10), (ImGui::GetContentRegionAvail().y - dp(300)) * 0.4f);
		ImGui::Dummy(ImVec2(0, top));
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail_w - dp(44)) * 0.5f);
		spinner(dp(22));
		ImGui::Dummy(ImVec2(0, dp(6)));
		const char *looking = "Looking for consoles on your network...";
		ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 1.2f);
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail_w - ImGui::CalcTextSize(looking).x) * 0.5f);
		ImGui::TextUnformatted(looking);
		ImGui::PopFont();
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail_w - block_w) * 0.5f);
		ImGui::BeginChild("empty_help", ImVec2(block_w, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened);
		text_dim_wrapped("Turn your PS5 or PS4 on, or leave it in rest mode, and connect it to the same network as this device. "
			"On the console, Remote Play must be enabled under Settings > System > Remote Play.");
#if defined(SDL_PLATFORM_IOS)
		text_dim_wrapped("If you were asked whether Farplay may find devices on your local network, it needs a yes "
			"(Settings > Privacy & Security > Local Network).");
#endif
		ImGui::Dummy(ImVec2(0, dp(6)));
		float gap_x = ImGui::GetStyle().ItemSpacing.x;
		float bw = (block_w - gap_x * 2) / 3;
		bool scanning = discovery_ && discovery_->scanning();
		ImGui::BeginDisabled(scanning);
		if(ui::button(scanning ? "Searching..." : "Search again", ImVec2(bw, dp(42))))
			scan_network();
		ImGui::EndDisabled();
		ImGui::SameLine();
		if(ui::button("Add by address", ImVec2(bw, dp(42))))
		{
			manual_ = ManualHostState();
			open_dialog(Dialog::ManualHost);
		}
		ImGui::SameLine();
		if(has_tokens)
		{
			ImGui::BeginDisabled(psn_devices_loading_);
			if(ui::button("Check my account", ImVec2(bw, dp(42))))
				psn_refresh_devices();
			ImGui::EndDisabled();
		}
		else if(primary_button("Sign in", ImVec2(bw, dp(42))))
		{
			after_psn_login_ = nullptr;
			psn_begin_sign_in();
		}
		ImGui::EndChild();
	}
	else
	{
		heading("Consoles");
		ImGui::Dummy(ImVec2(0, dp(2)));
		float avail_w = ImGui::GetContentRegionAvail().x;
		float gap = dp(16);
		float min_card = dp(300);
		int columns = std::max(1, (int)((avail_w + gap) / (min_card + gap)));
		columns = std::min(columns, std::max(1, (int)consoles_.size()));
		float card_w = (avail_w - gap * (columns - 1)) / columns;
		card_w = std::min(card_w, dp(460));
		// Cards open dialogs and start connections, which can change the list while it is drawn
		std::vector<ConsoleEntry> list = consoles_;
		for(size_t i = 0; i < list.size(); i++)
		{
			if(i % columns != 0)
				ImGui::SameLine(0, gap);
			draw_console_card(list[i], card_w);
			if(i == 0 && home_focus_pending_)
				home_focus_pending_ = false;
		}
		if(!signed_in)
		{
			ImGui::Dummy(ImVec2(0, dp(8)));
			text_dim_wrapped("Sign in to PlayStation Network to pair consoles and to play when you are away from home.");
		}
		else if(!psn_devices_error_.empty() && has_tokens)
		{
			ImGui::Dummy(ImVec2(0, dp(8)));
			text_dim_wrapped("The consoles of your account couldn't be checked, so playing over the internet may be unavailable right now.");
		}
	}
	touch_scroll();
	ImGui::EndChild();

	// Footer: what input is available
	{
		ImDrawList *dl = ImGui::GetWindowDrawList();
		float y = safe_max_.y - footer_h;
		dl->AddLine(ImVec2(0, y), ImVec2(ImGui::GetIO().DisplaySize.x, y), u32(col::border));
		std::vector<std::string> names = gamepads_.names();
		std::string text;
		Icon icon = Icon::Controller;
		if(!names.empty())
		{
			text = names[0];
			if(names.size() > 1)
				text += " and " + std::to_string(names.size() - 1) + " more";
		}
		else if(is_mobile_platform())
			text = "No controller connected - touch controls will be shown";
		else
		{
			text = "No controller connected - keyboard and mouse can be used";
			icon = Icon::Keyboard;
		}
		ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.86f);
		float text_h = ImGui::GetFontSize();
		draw_icon(dl, icon, ImVec2(safe_min_.x + margin + dp(10), y + footer_h * 0.5f), dp(18), u32(names.empty() ? col::text_dim : col::good));
		const float text_x = safe_min_.x + margin + dp(28);
		dl->AddText(ImVec2(text_x, y + (footer_h - text_h) * 0.5f), u32(col::text_dim), text.c_str());
		const std::string newer = settings.update_check ? newer_version() : std::string();
		const std::string version_text = newer.empty() ? std::string("Farplay ") + app_version() : "Get Farplay " + newer;
		const char *version = version_text.c_str();
		ImVec2 vs = ImGui::CalcTextSize(version);
		// Only where there is room for both
		if(text_x + ImGui::CalcTextSize(text.c_str()).x + dp(16) < safe_max_.x - margin - vs.x)
		{
			const ImVec2 at(safe_max_.x - margin - vs.x, y + (footer_h - text_h) * 0.5f);
			if(newer.empty())
				dl->AddText(at, u32(col::text_dim, 0.7f), version);
			else
			{
				// Something to press: it opens the page to get it from
				ImGui::SetCursorScreenPos(ImVec2(at.x - dp(8), y));
				if(ImGui::InvisibleButton("##update", ImVec2(vs.x + dp(16), footer_h)))
					open_releases_page();
				const bool lit = ImGui::IsItemHovered() || ImGui::IsItemFocused();
				dl->AddText(at, u32(lit ? col::text : col::accent), version);
			}
		}
		ImGui::PopFont();
	}
	draw_root_end();
}

void App::draw_console_card(const ConsoleEntry &console, float width)
{
	float pad = dp(18);
	float height = dp(184);
	ImGui::PushID(console.key().c_str());
	ImGui::PushStyleColor(ImGuiCol_ChildBg, col::surface);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
	ImGui::BeginChild("card", ImVec2(width, height), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened,
		ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings);
	ImGui::PopStyleVar();
	ImGui::PopStyleColor();

	ImDrawList *dl = ImGui::GetWindowDrawList();
	ImVec2 origin = ImGui::GetCursorScreenPos();
	float inner_w = width - pad * 2;

	// Picture and name
	float icon_h = dp(46);
	float icon_w = console.ps5 ? icon_h * 0.52f : icon_h * 1.15f;
	bool reachable = console.discovered || console.psn;
	draw_console(dl, origin, icon_h, console.ps5, u32(reachable ? col::text : col::text_dim, reachable ? 0.92f : 0.6f));
	float text_x = icon_w + dp(14);
	ImGui::SetCursorScreenPos(ImVec2(origin.x + text_x, origin.y + dp(1)));
	text_ellipsis(console.name.c_str(), inner_w - text_x, col::text, true, ImGui::GetStyle().FontSizeBase * 1.15f);
	std::string sub = console.ps5 ? "PlayStation 5" : "PlayStation 4";
	if(console.discovered)
		sub += "  ·  " + console.host.addr;
	else if(console.manual)
		sub += "  ·  " + console.manual_address;
	ImGui::SetCursorScreenPos(ImVec2(origin.x + text_x, origin.y + dp(25)));
	text_ellipsis(sub.c_str(), inner_w - text_x, col::text_dim, false, ImGui::GetStyle().FontSizeBase * 0.86f);

	// State
	ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + icon_h + dp(14)));
	if(console.ready())
		badge("ON", col::good);
	else if(console.standby())
		badge("REST MODE", col::warn);
	else if(console.remote_only())
		badge("OVER THE INTERNET", col::accent_hi);
	else
		badge("NOT FOUND", col::text_dim);
	std::string note;
	if(!console.registered && !console.remote_only())
		note = "Not paired yet";
	else if(console.ready() && !console.host.running_app_name.empty())
		note = "Playing " + console.host.running_app_name;
	else if(console.discovered && console.psn)
		note = "Also reachable over the internet";
	if(!note.empty())
	{
		ImGui::SameLine(0, dp(10));
		float x = ImGui::GetCursorScreenPos().x;
		ImGui::SetCursorScreenPos(ImVec2(x, ImGui::GetCursorScreenPos().y + dp(2)));
		text_ellipsis(note.c_str(), origin.x + inner_w - x, col::text_dim, false, ImGui::GetStyle().FontSizeBase * 0.86f);
	}

	// Actions
	float button_h = dp(42);
	float more_w = button_h;
	ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + height - pad * 2 - button_h));
	const char *label = "Connect";
	bool primary = true;
	if(!console.registered && !console.address.empty())
		label = "Pair";
	else if(console.standby())
		label = "Wake up and connect";
	else if(console.remote_only())
		label = "Connect";
	else if(!console.discovered)
		primary = false;
	ImVec2 size(inner_w - more_w - dp(8), button_h);
	bool busy = session_ != nullptr || flow_.phase != ConnectPhase::Idle;
	ImGui::BeginDisabled(busy);
	bool go = primary ? primary_button(label, size) : ui::button(label, size);
	ImGui::EndDisabled();
	if(home_focus_pending_ && dialog_ == Dialog::None)
		ImGui::SetItemDefaultFocus();
	if(go)
		connect_to(console);
	ImGui::SameLine(0, dp(8));
	ImGui::PushStyleColor(ImGuiCol_Button, col::surface_hi);
	if(icon_button("more", Icon::More, more_w, "More"))
	{
		menu_console_ = console;
		menu_login_pin_[0] = 0;
		if(console.has_mac)
			if(const RegisteredHost *reg = settings.find_registered(console.mac.data()))
				SDL_strlcpy(menu_login_pin_, reg->login_pin.c_str(), sizeof(menu_login_pin_));
		open_dialog(Dialog::ConsoleMenu);
	}
	ImGui::PopStyleColor();

	ImGui::EndChild();
	ImGui::PopID();
}

} // namespace fp
