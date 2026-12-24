// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "app.h"
#include "log.h"
#include "report_files.h"
#include "shortcuts.h"
#include "ui.h"
#include "util.h"
#include "version.h"

#include <algorithm>
#include <cstring>


// Made by CMake from the licence files of the project
extern "C" {
extern const unsigned char licences_txt[];
extern const size_t licences_txt_size;
}

namespace fp {

using namespace ui;

namespace {

// Two buttons at the bottom of a dialog: a quiet one on the left, the main one on the right.
// Returns 1 for the left, 2 for the right, 0 for neither.
int dialog_buttons(const char *left, const char *right, bool right_enabled = true, bool danger = false)
{
	dialog_footer();
	const float avail = ImGui::GetContentRegionAvail().x, gap = dp(10), high = dp(46);
	// Next to each other at the right, or sharing the width when there isn't much of it
	const bool share = avail < dp(420);
	auto width = [&](const char *label) {
		return share ? (left && right ? (avail - gap) * 0.5f : avail) : std::max(dp(136), measure(label, 15.5f, true).x + dp(48));
	};
	const float left_w = left ? width(left) : 0, right_w = right ? width(right) : 0;
	const ImVec2 at = ImGui::GetCursorScreenPos();
	const float x = at.x + avail - left_w - right_w - (left && right ? gap : 0);
	int result = 0;
	if(left)
	{
		ImGui::SetCursorScreenPos(ImVec2(x, at.y));
		if(icon_text_button(left, Icon::None, ImVec2(left_w, high)))
			result = 1;
	}
	if(right)
	{
		ImGui::SetCursorScreenPos(ImVec2(at.x + avail - right_w, at.y));
		ImGui::BeginDisabled(!right_enabled);
		const bool pressed = icon_text_button(right, Icon::None, ImVec2(right_w, high), danger ? Look::Danger : Look::Main);
		ImGui::EndDisabled();
		if(pressed)
			result = 2;
	}
	return result;
}

void numbered_step(int number, const char *text)
{
	char label[8];
	SDL_snprintf(label, sizeof(label), "%d", number);
	ImVec2 pos = ImGui::GetCursorScreenPos();
	float r = dp(11);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	dl->AddCircleFilled(ImVec2(pos.x + r, pos.y + r), r, u32(col::surface_top));
	ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 0.8f);
	ImVec2 ts = ImGui::CalcTextSize(label);
	dl->AddText(ImVec2(pos.x + r - ts.x * 0.5f, pos.y + r - ts.y * 0.5f), u32(col::text), label);
	ImGui::PopFont();
	ImGui::SetCursorScreenPos(ImVec2(pos.x + r * 2 + dp(10), pos.y + dp(1)));
	ImGui::PushTextWrapPos(0.0f);
	ImGui::TextUnformatted(text);
	ImGui::PopTextWrapPos();
	ImGui::Dummy(ImVec2(0, dp(1)));
}

void error_text(const std::string &text)
{
	if(text.empty())
		return;
	text_colored_wrapped(col::bad_soft, text.c_str());
}

} // namespace

// Whether a list was open above the dialog when this frame began
static bool g_list_open = false;

bool App::dialog_cancel_pressed() const
{
	if(dialog_crossed())
		return true;
	// Not while it only closes an open list
	if(dialog_just_opened_ || g_list_open)
		return false;
	if(ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_AppBack, false))
		return true;
	// Circle on a controller, unless it is needed to leave a text field
	return ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) && !ImGui::IsAnyItemActive();
}

void App::end_dialog(Dialog shown)
{
	if(dialog_ != shown)
		ImGui::CloseCurrentPopup();
	else
		dialog_just_opened_ = false;
	ui::end_dialog();
}

void App::draw_dialogs()
{
	if(dialog_ == Dialog::None && drawn_dialog_ != Dialog::None)
		close_all_popups();
	drawn_dialog_ = dialog_;
	switch(dialog_)
	{
		case Dialog::PsnLogin:
			draw_psn_login_dialog();
			break;
		case Dialog::Pair:
			draw_pair_dialog();
			break;
		case Dialog::ManualHost:
			draw_manual_host_dialog();
			break;
		case Dialog::ConsoleMenu:
			draw_console_menu_dialog();
			break;
		case Dialog::LoginPin:
			draw_login_pin_dialog();
			break;
		case Dialog::ConsoleKeyboard:
			draw_console_keyboard_dialog();
			break;
		case Dialog::ConnectionTest:
			draw_connection_test_dialog();
			break;
		case Dialog::Message:
			draw_message_dialog();
			break;
		case Dialog::Confirm:
			draw_confirm_dialog();
			break;
		case Dialog::Log:
			draw_log_dialog();
			break;
		case Dialog::About:
			draw_about_dialog();
			break;
		case Dialog::Licences:
			draw_licences_dialog();
			break;
		case Dialog::StreamReport:
			draw_stream_report_dialog(report_lines_, report_text_, report_path_);
			break;
		case Dialog::PastReport:
			draw_stream_report_dialog(past_report_lines_, past_report_text_, past_report_path_);
			break;
		case Dialog::CrashReport:
			draw_crash_report_dialog();
			break;
		case Dialog::None:
			break;
	}
	g_list_open = list_open();
}

void App::draw_psn_login_dialog()
{
	if(!begin_dialog("Sign in to PlayStation Network", 560))
		return;
	numbered_step(1, "Open the sign-in page and sign in with your PlayStation account.");
	numbered_step(2, "You end up on an almost empty page that only says \"redirect\". Copy its address from the browser's address bar.");
	numbered_step(3, "Come back here. The address is picked up from the clipboard, or you can paste it below.");
	ImGui::Dummy(ImVec2(0, dp(2)));

	float avail = ImGui::GetContentRegionAvail().x;
	float gap = ImGui::GetStyle().ItemSpacing.x;
	float half = (avail - gap) * 0.5f;
	ImGui::BeginDisabled(psn_login_.busy);
	if(primary_button("Open sign-in page", ImVec2(half, dp(44))))
	{
		if(!SDL_OpenURL(psn_login_.url.c_str()))
		{
			SDL_SetClipboardText(psn_login_.url.c_str());
			psn_login_.error = "The browser couldn't be opened. The link is on the clipboard instead: paste it into a browser.";
		}
		psn_login_.opened_browser = true;
	}
	if(dialog_just_opened_)
		focus_last_item();
	ImGui::SameLine();
	if(ui::button("Copy link instead", ImVec2(half, dp(44))))
	{
		SDL_SetClipboardText(psn_login_.url.c_str());
		toast("Link copied");
	}

	ImGui::Dummy(ImVec2(0, dp(2)));
	text_dim("Address of the redirect page");
	float paste_w = dp(88);
	ImGui::SetNextItemWidth(avail - paste_w - gap);
	bool enter = ImGui::InputTextWithHint("##redirect", "https://remoteplay.dl.playstation.net/remoteplay/redirect?code=...",
		psn_login_.redirect, sizeof(psn_login_.redirect), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
	ImGui::SameLine();
	if(ui::button("Paste", ImVec2(paste_w, 0)))
	{
		if(char *clip = SDL_GetClipboardText())
		{
			SDL_strlcpy(psn_login_.redirect, trim(clip).c_str(), sizeof(psn_login_.redirect));
			SDL_free(clip);
			psn_login_.error.clear();
		}
	}
	ImGui::EndDisabled();

	if(psn_login_.busy)
	{
		spinner(dp(10));
		ImGui::SameLine();
		text_dim("Signing in...");
	}
	error_text(psn_login_.error);

	ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.86f);
	text_dim_wrapped("Your password is only ever typed into Sony's own website. Farplay keeps the resulting sign-in on this device and uses it "
		"to pair with your consoles and to reach them over the internet.");
	ImGui::PopFont();

	bool has_text = psn_login_.redirect[0] != 0;
	int pressed = dialog_buttons("Cancel", "Sign in", has_text && !psn_login_.busy);
	if(pressed == 2 || (enter && has_text))
		psn_finish_sign_in(psn_login_.redirect);
	else if(pressed == 1 || dialog_cancel_pressed())
	{
		after_psn_login_ = nullptr;
		close_dialog();
	}
	end_dialog(Dialog::PsnLogin);
}

void App::draw_pair_dialog()
{
	std::string title_text = "Pair with " + pair_.console.name;
	// The popup's identity must not change with the name
	title_text += "###pair";
	// On a phone the keypad goes beside the words, or one would hide the other
	const bool beside = pin_keypad(dialog_just_opened_) && page_shape() == PageShape::Low;
	if(!begin_dialog(title_text.c_str(), beside ? 780 : 540))
		return;

	const bool have_account = settings.psn_signed_in();
	const bool first = dialog_just_opened_;
	const float keypad_x = beside ? ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x * 0.62f : 0;
	if(beside)
		ImGui::BeginChild("words", ImVec2(keypad_x - ImGui::GetCursorScreenPos().x - dp(24), 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings);
	if(!have_account)
	{
		text_dim_wrapped("Pairing needs the ID of the PlayStation Network account that is signed in on the console. Signing in fills it in.");
		if(primary_button("Sign in to PlayStation Network", ImVec2(-FLT_MIN, dp(44))))
		{
			ConsoleEntry console = pair_.console;
			after_psn_login_ = [this, console] { begin_pairing(console); };
			psn_begin_sign_in();
		}
		if(first)
			focus_last_item();
		text_dim("Or type the account ID (base64)");
		ImGui::SetNextItemWidth(-FLT_MIN);
		ImGui::InputTextWithHint("##account", "e.g. AbCdEfGhIjk=", pair_.account_id, sizeof(pair_.account_id), ImGuiInputTextFlags_CharsNoBlank);
		ImGui::Separator();
	}

	if(beside && !pair_.error.empty())
		error_text(pair_.error); // further down it would be out of sight
	else if(pair_.console.ps5)
		text_dim_wrapped("On the PS5, open Settings > System > Remote Play > Link Device and enter the 8 digits shown there.");
	else
		text_dim_wrapped("On the PS4, open Settings > Remote Play Connection Settings > Add Device and enter the 8 digits shown there.");
	ImGui::Dummy(ImVec2(0, dp(4)));
	if(beside)
		ImGui::EndChild();

	ImGui::BeginDisabled(pair_.busy);
	bool confirmed = pin_entry("pin", pair_.pin, sizeof(pair_.pin), 8, first && have_account, keypad_x);
	ImGui::EndDisabled();
	const bool typed = pin_completed();

	if(beside)
		ImGui::BeginChild("more", ImVec2(keypad_x - ImGui::GetCursorScreenPos().x - dp(24), 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings);
	ImGui::Dummy(ImVec2(0, dp(2)));
	text_small_wrapped("Only if your user on the console has a login passcode: its 4 digits");
	ImGui::SetNextItemWidth(dp(140));
	ImGui::BeginDisabled(pair_.busy);
	ImGui::InputTextWithHint("##loginpin", "None", pair_.login_pin, 5, ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_Password);
	ImGui::EndDisabled();

	if(pair_.busy)
	{
		spinner(dp(10));
		ImGui::SameLine();
		text_dim("Pairing...");
	}
	if(!beside)
		error_text(pair_.error);
	if(beside)
		ImGui::EndChild();

	const bool complete = strlen(pair_.pin) == 8 && (have_account || pair_.account_id[0]);
	const int pressed = dialog_buttons("Cancel", "Pair", complete && !pair_.busy);
	if(typed && complete && navigating())
		focus_last_item(); // the next thing to press
	if(pressed == 2 || (confirmed && complete && !pair_.busy))
		start_pairing();
	else if(pressed == 1 || dialog_cancel_pressed())
	{
		if(registration_ && pair_.busy)
			registration_->cancel();
		pair_.busy = false;
		close_dialog();
	}
	end_dialog(Dialog::Pair);
}

void App::draw_manual_host_dialog()
{
	if(!begin_dialog("Add a console by address", 500))
		return;
	text_dim_wrapped("For a console that isn't found by itself: on another part of your network, behind a VPN, or reached through forwarded ports.");
	ImGui::SetNextItemWidth(-FLT_MIN);
	if(dialog_just_opened_)
		ImGui::SetKeyboardFocusHere();
	bool enter = ImGui::InputTextWithHint("##address", "IP address or host name", manual_.address, sizeof(manual_.address),
		ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsNoBlank);

	if(!settings.registered_hosts.empty())
	{
		ImGui::Dummy(ImVec2(0, dp(2)));
		text_dim("Which console is it?");
		const char *preview = manual_.registered_index >= 0 && manual_.registered_index < (int)settings.registered_hosts.size()
			? settings.registered_hosts[manual_.registered_index].nickname.c_str() : "Find out automatically";
		ImGui::SetNextItemWidth(-FLT_MIN);
		if(begin_combo("##which", preview))
		{
			if(ImGui::Selectable("Find out automatically", manual_.registered_index < 0))
				manual_.registered_index = -1;
			for(int i = 0; i < (int)settings.registered_hosts.size(); i++)
			{
				ImGui::PushID(i);
				if(ImGui::Selectable(settings.registered_hosts[i].nickname.c_str(), manual_.registered_index == i))
					manual_.registered_index = i;
				ImGui::PopID();
			}
			ImGui::EndCombo();
		}
		ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.86f);
		text_dim_wrapped("Only needed when the console can't answer at that address before a connection is made, as with some port forwards.");
		ImGui::PopFont();
	}
	error_text(manual_.error);

	std::string address = trim(manual_.address);
	int pressed = dialog_buttons("Cancel", "Add", !address.empty());
	if((pressed == 2 || enter) && !address.empty())
	{
		bool exists = std::any_of(settings.manual_hosts.begin(), settings.manual_hosts.end(),
			[&](const ManualHost &m) { return to_lower(m.address) == to_lower(address); });
		if(exists)
			manual_.error = "That address is already in the list.";
		else
		{
			ManualHost m;
			m.address = address;
			if(manual_.registered_index >= 0 && manual_.registered_index < (int)settings.registered_hosts.size())
			{
				const auto &mac = settings.registered_hosts[manual_.registered_index].mac;
				m.mac_hex = hex_encode(mac.data(), mac.size());
			}
			settings.manual_hosts.push_back(m);
			save_settings();
			update_discovery_hosts();
			consoles_dirty_ = true;
			close_dialog();
			toast("Added " + address);
		}
	}
	else if(pressed == 1 || dialog_cancel_pressed())
		close_dialog();
	end_dialog(Dialog::ManualHost);
}

void App::draw_console_menu_dialog()
{
	// Follow the console as its state changes while the dialog is open
	if(ConsoleEntry *current = find_console(menu_console_.key()))
		menu_console_ = *current;
	const ConsoleEntry console = menu_console_;
	const bool internet = console.psn && !console.duid.empty(), here = !console.address.empty();
	// Whether there is anything to do with it. A paired one that isn't found may have nothing.
	const bool some = here || (console.registered && (internet || console.standby() || shortcuts_supported()));
	const bool two = some && page_shape() == PageShape::Low; // side by side, so that they stay on one screen
	std::string title_text = console.name + "###console";
	if(!begin_dialog(title_text.c_str(), two ? 780 : 520))
		return;
	RegisteredHost *reg = console.has_mac ? settings.find_registered(console.mac.data()) : nullptr;

	// What it is and how it is, in two lines
	const ImVec4 &color = console.ready() ? col::good : console.standby() ? col::warn : console.remote_only() ? col::link : col::faint;
	std::string state = console.ready() ? "On" : console.standby() ? "Rest mode" : console.remote_only() ? "Reachable over the internet" : "Not found on this network";
	if(console.ready() && !console.host.running_app_name.empty())
		state = "On, playing " + console.host.running_app_name;
	if(!console.registered && !console.address.empty())
		state += ", not paired yet";
	std::string about = console.ps5 ? "PlayStation 5" : "PlayStation 4";
	if(console.discovered && console.host.system_version.size() >= 4)
	{
		// "12000004" -> 12.00
		const std::string &v = console.host.system_version;
		std::string major = v.substr(0, 2), minor = v.substr(2, 2);
		if(major[0] == '0')
			major.erase(0, 1);
		about += ", software " + major + "." + minor;
	}
	if(!console.address.empty())
		about += ", " + (console.discovered ? console.host.addr : console.manual_address);
	if(console.has_mac)
		about += ", " + format_mac(console.mac.data());
	const ImVec2 at = ImGui::GetCursorScreenPos();
	const float room = ImGui::GetContentRegionAvail().x;
	ImDrawList *dl = ImGui::GetWindowDrawList();
	dl->AddCircleFilled(ImVec2(at.x + dp(5), at.y + dp(9)), dp(4), u32(color));
	draw_text_cut(dl, ImVec2(at.x + dp(17), at.y), room - dp(17), state.c_str(), 15, u32(col::text));
	const ImVec2 about_size = measure(about.c_str(), 13.5f, false, room);
	draw_text(dl, ImVec2(at.x, at.y + dp(23)), about.c_str(), 13.5f, u32(col::text_dim), false, room);
	ImGui::Dummy(ImVec2(room, dp(30) + about_size.y));
#if defined(SDL_PLATFORM_IOS)
	if(console.remote_only())
		text_small_wrapped("At home, and still not found on the network? Farplay has to be allowed to use it: Settings > Privacy & Security > Local Network.");
#endif

	const bool busy = session_ != nullptr || flow_.phase != ConnectPhase::Idle;
	if(two)
	{
		ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(dp(5), 0));
		ImGui::BeginTable("columns", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_NoPadOuterX);
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
	}
	if(some)
		begin_card("actions");
	ImGui::BeginDisabled(busy);
	if(internet && here && link_row("Connect over the internet", "The way it goes when you are away from home", Icon::Globe))
	{
		close_dialog();
		connect_to(console, true);
	}
	if(console.registered && (here || internet) && link_row("Controller only", "The game stays on the TV, this device is a controller for it", Icon::Controller))
	{
		close_dialog();
		connect_to(console, !here, true);
	}
	ImGui::EndDisabled();
	if(console.registered && console.standby() && link_row("Wake it up", "Without connecting to it", Icon::Power))
	{
		wake_console(console);
		toast("Wake-up signal sent");
	}
	if(here && link_row("Test the connection", "How quickly and evenly it answers", Icon::Chart))
		begin_connection_test(console);
	if(console.registered && shortcuts_supported() && link_row("Make desktop shortcuts", "To play or to wake it with one click", Icon::Screen))
		make_shortcuts(console);
	if(!console.registered && here)
		row_note("Pair this device with it once. After that it is one press.");
	if(some)
		end_card();
	if(two)
		ImGui::TableNextColumn();
	begin_card("options");
	if(reg)
	{
		bool on_start = !settings.connect_on_start.empty() && to_lower(settings.connect_on_start) == to_lower(console.name);
		if(toggle_row("Connect when Farplay starts", nullptr, &on_start))
		{
			settings.connect_on_start = on_start ? console.name : std::string();
			mark_settings_dirty();
		}
		row("Login passcode", "The one of your user on the console. It is entered for you when the console asks.", 110);
		if(ImGui::InputTextWithHint("##loginpin", "Not set", menu_login_pin_, 5, ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_Password))
		{
			reg->login_pin = menu_login_pin_;
			mark_settings_dirty();
		}
	}
	if(here && console.registered && link_row("Pair again", nullptr, Icon::Network))
		begin_pairing(console);
	if(console.manual && link_row("Remove this address", nullptr, Icon::Trash))
	{
		std::string address = console.manual_address;
		settings.manual_hosts.erase(std::remove_if(settings.manual_hosts.begin(), settings.manual_hosts.end(),
			[&](const ManualHost &m) { return m.address == address; }), settings.manual_hosts.end());
		save_settings();
		update_discovery_hosts();
		consoles_dirty_ = true;
		close_dialog();
	}
	if(console.registered && link_row("Forget this console", nullptr, Icon::Trash, col::bad_soft))
	{
		std::array<uint8_t, 6> mac = console.mac;
		std::string name = console.name;
		show_confirm("Forget " + name + "?", "This device will have to be paired with the console again before it can connect.", "Forget", [this, mac, name] {
			settings.remove_registered(mac.data());
			if(to_lower(settings.connect_on_start) == to_lower(name))
				settings.connect_on_start.clear();
			std::string mac_hex = hex_encode(mac.data(), mac.size());
			if(settings.last_console == mac_hex)
				settings.last_console.clear();
			for(auto &m : settings.manual_hosts)
				if(m.mac_hex == mac_hex)
					m.mac_hex.clear();
			save_settings();
			if(settings_on_disk_ == settings.to_json() && demo_mode_.empty())
				Settings::forget_copies(settings_path_);
			update_discovery_hosts();
			consoles_dirty_ = true;
		}, true);
	}
	if(!console.registered && !console.manual)
		row_note(here ? "More to choose from once it is paired." : "It is known from your PlayStation account.");
	end_card();
	if(two)
	{
		ImGui::EndTable();
		ImGui::PopStyleVar();
	}

	const bool pair = !console.registered && here;
	const bool can_play = !busy && (pair || here || internet);
	const int pressed = dialog_buttons("Close", pair ? "Pair" : console.standby() ? "Wake and play" : "Play", can_play);
	if(dialog_just_opened_)
		focus_last_item();
	if(dialog_ != Dialog::ConsoleMenu)
	{
		// One of the rows has already led somewhere else
	}
	else if(pressed == 2)
	{
		close_dialog();
		if(pair)
			begin_pairing(console);
		else
			connect_to(console);
	}
	else if(pressed == 1 || dialog_cancel_pressed())
		close_dialog();
	end_dialog(Dialog::ConsoleMenu);
}

void App::draw_login_pin_dialog()
{
	const bool beside = pin_keypad(dialog_just_opened_) && page_shape() == PageShape::Low;
	if(!begin_dialog("Enter the console's login passcode", beside ? 700 : 440))
		return;
	const float keypad_x = beside ? ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x * 0.58f : 0;
	if(login_pin_.incorrect)
		error_text("That passcode wasn't right. Try again.");
	else
		text_dim_wrapped("Your user on the console is protected by a passcode.");
	ImGui::Dummy(ImVec2(0, dp(4)));
	bool confirmed = pin_entry("loginpin", login_pin_.pin, sizeof(login_pin_.pin), 4, dialog_just_opened_, keypad_x);
	const bool typed = pin_completed();
	ImGui::Dummy(ImVec2(0, dp(6)));
	toggle("remember", &login_pin_.remember);
	ImGui::SameLine();
	ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(3));
	ImGui::TextUnformatted("Remember on this device");

	bool complete = strlen(login_pin_.pin) == 4;
	int pressed = dialog_buttons("Disconnect", "Continue", complete);
	if(typed && complete && navigating())
		focus_last_item();
	if((pressed == 2 || confirmed) && complete)
	{
		if(session_)
			session_->set_login_pin(login_pin_.pin);
		if(login_pin_.remember)
		{
			RegisteredHost *reg = flow_.console.has_mac ? settings.find_registered(flow_.console.mac.data()) : nullptr;
			if(!reg && !flow_.console.duid.empty())
				reg = settings.find_registered_by_duid(flow_.console.duid);
			if(reg)
			{
				reg->login_pin = login_pin_.pin;
				mark_settings_dirty();
			}
		}
		close_dialog();
	}
	else if(pressed == 1 || dialog_cancel_pressed())
	{
		close_dialog();
		flow_cancelled_ = true;
		if(session_)
			session_->stop();
	}
	end_dialog(Dialog::LoginPin);
}

void App::draw_console_keyboard_dialog()
{
	if(!begin_dialog("Type for the console", 520))
		return;
	text_dim_wrapped("What you type here goes into the text field on the console.");
	if(dialog_just_opened_)
		ImGui::SetKeyboardFocusHere();
	ImGui::SetNextItemWidth(-FLT_MIN);
	bool enter = ImGui::InputText("##consoletext", console_keyboard_.text, sizeof(console_keyboard_.text), ImGuiInputTextFlags_EnterReturnsTrue);
	// The console follows along as the text changes
	if(console_keyboard_.sent != console_keyboard_.text)
	{
		console_keyboard_.sent = console_keyboard_.text;
		if(session_)
			session_->keyboard_set_text(console_keyboard_.sent);
	}
	int pressed = dialog_buttons("Cancel", "Done");
	if(pressed == 2 || enter)
	{
		if(session_)
			session_->keyboard_finish(true);
		close_dialog();
	}
	else if(pressed == 1 || dialog_cancel_pressed())
	{
		if(session_)
			session_->keyboard_finish(false);
		close_dialog();
	}
	end_dialog(Dialog::ConsoleKeyboard);
}

void App::draw_connection_test_dialog()
{
	std::string title_text = "Connection to " + test_.console.name + "###connectiontest";
	if(!begin_dialog(title_text.c_str(), 500))
		return;
	const ProbeResult &r = test_.result;
	bool done = r.finished || !test_.probe;
	if(!done)
	{
		spinner(dp(10));
		ImGui::SameLine();
		char progress[64];
		SDL_snprintf(progress, sizeof(progress), "Asking the console, %d of 25...", std::min(r.sent, 25));
		text_dim(progress);
	}
	else
	{
		ConnectionGrade grade = grade_connection(r);
		const char *verdict = "";
		ImVec4 color = col::text;
		switch(grade)
		{
			case ConnectionGrade::Excellent: verdict = "Excellent"; color = col::good; break;
			case ConnectionGrade::Good: verdict = "Good"; color = col::good; break;
			case ConnectionGrade::Fair: verdict = "Fair"; color = col::warn; break;
			case ConnectionGrade::Poor: verdict = "Poor"; color = col::bad; break;
			default: verdict = "No answer"; color = col::bad; break;
		}
		ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 1.3f);
		ImGui::TextColored(color, "%s", verdict);
		ImGui::PopFont();
		if(grade == ConnectionGrade::None)
			text_dim_wrapped("The console didn't answer at all. It may be off, or this network keeps devices apart (guest networks often do).");
		else
		{
			char line[160];
			if(ImGui::BeginTable("numbers", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoSavedSettings))
			{
				ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthFixed);
				ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch);
				auto number = [](const char *label, const char *value) {
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					text_dim(label);
					ImGui::TableNextColumn();
					ImGui::TextWrapped("%s", value);
				};
				SDL_snprintf(line, sizeof(line), "%d of %d", r.answered, r.sent);
				number("Answers", line);
				SDL_snprintf(line, sizeof(line), "%.0f ms on average, %.0f ms at worst", r.average_ms, r.worst_ms);
				number("Delay", line);
				SDL_snprintf(line, sizeof(line), "%.1f ms from one answer to the next", r.jitter_ms);
				number("Unevenness", line);
				if(test_.router.sent > 0)
				{
					SDL_snprintf(line, sizeof(line), "%d of %d, %.0f ms on average, %.0f ms at worst", test_.router.answered, test_.router.sent,
						test_.router.average_ms, test_.router.worst_ms);
					number("Your router", line);
				}
				if(test_.medium != LinkMedium::Unknown)
					number("This device", test_.medium == LinkMedium::Wifi ? "connected by Wi-Fi" : "connected by cable");
				ImGui::EndTable();
			}
			ImGui::Dummy(ImVec2(0, dp(2)));
			const char *advice = grade == ConnectionGrade::Excellent ? "This connection should carry the highest quality."
				: grade == ConnectionGrade::Good ? "This connection should carry 1080p. If the picture stutters, lower the bitrate first."
				: grade == ConnectionGrade::Fair ? "Answers come late or unevenly. 720p will be steadier than 1080p; a network cable or the 5 GHz Wi-Fi band helps most."
				: "Answers get lost or come very late. Expect stutter at any quality; a network cable for the console is the real fix.";
			text_dim_wrapped(advice);
			// Which side the trouble is on. In rest mode the console is slow by itself.
			const bool bad = grade == ConnectionGrade::Fair || grade == ConnectionGrade::Poor;
			if(bad && test_.router.sent >= 10 && !test_.console.standby() && is_local_address(test_.console.address))
			{
				const ConnectionGrade router = grade_connection(test_.router);
				const bool router_bad = router == ConnectionGrade::None || router == ConnectionGrade::Poor || router == ConnectionGrade::Fair;
				ImGui::TextWrapped("%s", router_bad
					? "Your router answers this device just as badly, so the weak part is on this side: this device's own connection to the router."
					: "Your router answers this device well, so the weak part is on the other side: between the router and the console.");
			}
			ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.86f);
			text_dim_wrapped(test_.console.standby()
				? "Measured while the console is in rest mode, when it answers more slowly than when it is on. This shows how quickly and reliably the console answers, not how much data the connection carries."
				: "This shows how quickly and reliably the console answers, not how much data the connection carries.");
			ImGui::PopFont();
		}
	}

	bool local = is_local_address(test_.console.address);
	VideoSettings &video = local ? settings.video_local : settings.video_remote;
	int suggested = done ? suggested_resolution(grade_connection(r)) : 0;
	bool offer = done && r.answered > 0 && suggested < video.resolution;
	char apply_label[64];
	SDL_snprintf(apply_label, sizeof(apply_label), "Use %dp", suggested);
	int pressed = dialog_buttons(done ? "Test again" : nullptr, offer ? apply_label : "Close");
	if(pressed == 1)
		begin_connection_test(test_.console);
	else if(pressed == 2 && offer)
	{
		video.resolution = suggested;
		(local ? settings.auto_step_local : settings.auto_step_remote) = 0;
		mark_settings_dirty();
		toast(std::string(local ? "At home" : "Away from home") + ", streams now use " + std::to_string(suggested) + "p");
		test_.probe.reset();
		test_.router_probe.reset();
		close_dialog();
	}
	else if(pressed == 2 || dialog_cancel_pressed())
	{
		test_.probe.reset();
		test_.router_probe.reset();
		if(dialog_ == Dialog::ConnectionTest)
			close_dialog();
	}
	end_dialog(Dialog::ConnectionTest);
}

void App::draw_message_dialog()
{
	std::string title_text = message_title_ + "###message";
	if(!begin_dialog(title_text.c_str(), 480))
		return;
	ImGui::PushTextWrapPos(0.0f);
	ImGui::TextUnformatted(message_text_.c_str());
	ImGui::PopTextWrapPos();
	const bool ok = dialog_buttons(nullptr, "OK") == 2;
	if(dialog_just_opened_)
		focus_last_item();
	if(ok || dialog_cancel_pressed() || (!dialog_just_opened_ && ImGui::IsKeyPressed(ImGuiKey_Enter, false)))
		close_dialog();
	end_dialog(Dialog::Message);
}

void App::draw_confirm_dialog()
{
	std::string title_text = message_title_ + "###confirm";
	if(!begin_dialog(title_text.c_str(), 480))
		return;
	ImGui::PushTextWrapPos(0.0f);
	ImGui::TextUnformatted(message_text_.c_str());
	ImGui::PopTextWrapPos();
	int pressed = dialog_buttons("Cancel", confirm_ok_label_.c_str(), true, confirm_danger_);
	if(dialog_just_opened_)
		focus_last_item();
	if(pressed == 2)
	{
		close_dialog();
		auto action = std::move(confirm_action_);
		confirm_action_ = nullptr;
		if(action)
			action();
	}
	else if(pressed == 1 || dialog_cancel_pressed())
	{
		confirm_action_ = nullptr;
		close_dialog();
	}
	end_dialog(Dialog::Confirm);
}

void App::draw_log_dialog()
{
	if(!begin_dialog("Log", 900))
		return;
	std::vector<std::string> lines = log_tail(500);
	const float height = std::min(dp(460), dialog_room() - dp(38));
	ImGui::PushStyleColor(ImGuiCol_ChildBg, col::bg);
	ImGui::BeginChild("lines", ImVec2(-FLT_MIN, std::max(height, dp(120))), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
	ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.8f);
	ImGuiListClipper clipper;
	clipper.Begin((int)lines.size());
	while(clipper.Step())
		for(int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
			ImGui::TextUnformatted(lines[i].c_str());
	ImGui::PopFont();
	if(dialog_just_opened_)
		ImGui::SetScrollHereY(1.0f);
	touch_scroll();
	ImGui::EndChild();
	ImGui::PopStyleColor();
	std::string path = log_file_path();
	if(!path.empty())
	{
		ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.86f);
		text_dim_wrapped(("Also written to " + path).c_str());
		ImGui::PopFont();
	}
	int pressed = dialog_buttons("Close", "Copy to clipboard");
	if(pressed == 2)
	{
		std::string all;
		for(const auto &l : lines)
			all += l + "\n";
		SDL_SetClipboardText(all.c_str());
		toast("Log copied");
	}
	else if(pressed == 1 || dialog_cancel_pressed())
		close_dialog();
	end_dialog(Dialog::Log);
}

void App::draw_stream_report_dialog(const std::vector<std::string> &report_lines, const std::string &report_text, const std::string &report_path)
{
	const bool past = dialog_ == Dialog::PastReport;
	if(!begin_dialog(past ? (friendly_date(past_report_when_, local_time_text()) + "###past").c_str() : "Last stream", 980))
		return;
	const float height = std::min(dp(480), dialog_room() - dp(38));
	ImGui::PushStyleColor(ImGuiCol_ChildBg, col::bg);
	ImGui::BeginChild("lines", ImVec2(-FLT_MIN, std::max(height, dp(120))), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
	// The first part is sentences, to be read; the rest is a table
	size_t table = report_lines.size();
	for(size_t i = 0; i < report_lines.size(); i++)
		if(report_lines[i].rfind("Times in milliseconds", 0) == 0)
		{
			table = i;
			break;
		}
	for(size_t i = 1; i < table; i++) // the first line repeats the dialog's title
	{
		const std::string &line = report_lines[i];
		if(line.empty())
			ImGui::Dummy(ImVec2(0, dp(4)));
		else if(line.rfind("- ", 0) == 0)
		{
			ImGui::Bullet(); // stays on the line
			ImGui::TextWrapped("%s", line.c_str() + 2);
		}
		else if(line == "What it says")
			ImGui::TextUnformatted("What it says");
		else
			text_dim_wrapped(line.c_str());
	}
	ImGui::PushFont(font_mono_, ImGui::GetStyle().FontSizeBase * 0.8f);
	ImGuiListClipper clipper;
	clipper.Begin((int)(report_lines.size() - table));
	while(clipper.Step())
		for(int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
			ImGui::TextUnformatted(report_lines[table + (size_t)i].c_str());
	ImGui::PopFont();
	touch_scroll();
	ImGui::EndChild();
	ImGui::PopStyleColor();
	if(!report_path.empty())
	{
		ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.86f);
		text_dim_wrapped(("Saved as " + report_path).c_str());
		ImGui::PopFont();
	}
	int pressed = dialog_buttons(past ? "Back" : "Close", "Copy to clipboard");
	if(pressed == 2)
	{
		// The whole of a long stream is in the file; this is the part worth passing on
		SDL_SetClipboardText(shorten_report(report_text, 300).c_str());
		toast("Report copied");
	}
	else if(pressed == 1 || dialog_cancel_pressed())
	{
		close_dialog(); // the list of streams is below it
	}
	end_dialog(past ? Dialog::PastReport : Dialog::StreamReport);
}

void App::draw_crash_report_dialog()
{
	if(!begin_dialog(crash_fresh_ ? "Farplay stopped unexpectedly last time###crash" : "Last crash###crash", 900))
		return;
	text_dim_wrapped("This is what it noted down. It says where in the app things went wrong and what the app was doing, "
		"without your account, your console or your network. It stays on this device unless you pass it on.");
	const float height = std::min(dp(400), dialog_room() - dp(90));
	ImGui::PushStyleColor(ImGuiCol_ChildBg, col::bg);
	ImGui::BeginChild("lines", ImVec2(-FLT_MIN, std::max(height, dp(100))), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
	ImGui::PushFont(font_mono_, ImGui::GetStyle().FontSizeBase * 0.8f);
	for(const std::string &line : crash_lines_)
		ImGui::TextUnformatted(line.c_str());
	ImGui::PopFont();
	touch_scroll();
	ImGui::EndChild();
	ImGui::PopStyleColor();
	if(!crash_path_.empty())
	{
		ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.86f);
		text_dim_wrapped(("Saved as " + crash_path_).c_str());
		ImGui::PopFont();
	}
	int pressed = dialog_buttons("Close", "Copy to clipboard");
	if(dialog_just_opened_)
		focus_last_item();
	if(pressed == 2)
	{
		SDL_SetClipboardText(crash_text_.c_str());
		toast("Crash report copied");
	}
	else if(pressed == 1 || dialog_cancel_pressed())
		close_dialog();
	end_dialog(Dialog::CrashReport);
}

void App::draw_about_dialog()
{
	if(!begin_dialog("About Farplay", 520))
		return;
	ImGui::Text("Farplay %s", app_version_text());
	const std::string newer = newer_version();
	if(!newer.empty())
	{
		if(primary_button(("Get Farplay " + newer).c_str(), ImVec2(-FLT_MIN, dp(40))))
			open_releases_page();
	}
	else
	{
		ImGui::BeginDisabled(update_busy_);
		if(ui::button("Look for a new version", ImVec2(-FLT_MIN, dp(40))))
			start_update_check(true);
		ImGui::EndDisabled();
		if(!update_answer_.empty())
			text_dim_wrapped(update_answer_.c_str());
	}
	text_dim_wrapped("A free Remote Play client for PlayStation 5 and PlayStation 4.");
	ImGui::Dummy(ImVec2(0, dp(2)));
	text_dim_wrapped("Farplay is free software under the GNU Affero General Public License, version 3. Its source code is available to you; "
		"see the project page.");
	text_dim_wrapped("The streaming protocol is implemented by chiaki-ng (AGPL-3.0). Farplay also builds on SDL, Dear ImGui, FFmpeg, Opus, RNNoise, "
		"OpenSSL, curl, nanopb, json-c, miniupnpc and the Inter typeface. The button below shows their licences.");
	text_dim_wrapped("This project is not affiliated with or endorsed by Sony Interactive Entertainment. \"PlayStation\", \"PS5\", \"PS4\" and "
		"\"DualSense\" are trademarks of Sony Interactive Entertainment Inc.");
	int pressed = dialog_buttons("Close", "Licences");
	if(pressed == 2)
		open_dialog(Dialog::Licences);
	else if(pressed == 1 || dialog_cancel_pressed())
		close_dialog();
	end_dialog(Dialog::About);
}

void App::draw_licences_dialog()
{
	if(!begin_dialog("Licences", 900))
		return;
	const float height = std::min(dp(480), dialog_room());
	ImGui::PushStyleColor(ImGuiCol_ChildBg, col::bg);
	ImGui::BeginChild("text", ImVec2(-FLT_MIN, std::max(height, dp(120))), ImGuiChildFlags_Borders);
	ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.86f);
	ImGui::PushTextWrapPos(0.0f);
	const char *text = (const char *)licences_txt;
	ImGui::TextUnformatted(text, text + licences_txt_size);
	ImGui::PopTextWrapPos();
	ImGui::PopFont();
	touch_scroll();
	ImGui::EndChild();
	ImGui::PopStyleColor();
	if(dialog_buttons("Close", nullptr) == 1 || dialog_cancel_pressed())
		close_dialog();
	end_dialog(Dialog::Licences);
}

void App::draw_toasts()
{
	if(toasts_.empty())
		return;
	ImDrawList *dl = ImGui::GetForegroundDrawList();
	// At the top while something at the bottom is being used
	const bool above = dialog_ != Dialog::None || stream_menu_open_ || screen_ == Screen::Settings || screen_ == Screen::TouchEditor;
	float y = above ? safe_min_.y + dp(14) : safe_max_.y - dp(64);
	ImGui::PushFont(g_font_regular, 0.0f);
	for(auto it = toasts_.rbegin(); it != toasts_.rend(); ++it)
	{
		ImVec2 pad(dp(18), dp(11));
		const float wrap = std::max(dp(120), std::min(dp(640), safe_max_.x - safe_min_.x - dp(24)) - pad.x * 2);
		ImVec2 ts = ImGui::CalcTextSize(it->text.c_str(), nullptr, false, wrap);
		float w = ts.x + pad.x * 2, h = ts.y + pad.y * 2;
		float x = (safe_min_.x + safe_max_.x - w) * 0.5f;
		const ImVec2 a(x, above ? y : y - h), b(x + w, a.y + h);
		const float round = std::min(h * 0.5f, dp(20));
		dl->AddRectFilled(a, b, u32(col::surface_top, 0.97f), round);
		dl->AddRect(a, b, u32(col::white, 0.12f), round);
		dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(a.x + pad.x, a.y + pad.y), u32(col::text), it->text.c_str(), nullptr, wrap);
		y += above ? h + dp(8) : -(h + dp(8));
	}
	ImGui::PopFont();
}

} // namespace fp
