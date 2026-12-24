// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "ui.h"
#include "util.h"

#include <imgui_internal.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace fp::ui {

bool g_help_column = false;
HelpText g_help;

namespace {

const float kPi = 3.14159265358979f;

bool colored_button(const char *label, ImVec2 size, const ImVec4 &base, const ImVec4 &hover, const ImVec4 &active, const ImVec4 &text, bool edge)
{
	ImGui::PushStyleColor(ImGuiCol_Button, base);
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hover);
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, active);
	ImGui::PushStyleColor(ImGuiCol_Text, text);
	if(!edge)
		ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
	const bool pressed = ImGui::Button(label, size);
	if(!edge)
		ImGui::PopStyleVar();
	ImGui::PopStyleColor(4);
	return pressed;
}

bool look_button(const char *label, ImVec2 size, Look look)
{
	const ImVec4 none(0, 0, 0, 0);
	switch(look)
	{
		case Look::Main:
			return colored_button(label, size, col::accent, col::accent_hi, col::accent_lo, col::white, false);
		case Look::Danger:
		{
			const ImVec4 &b = col::bad;
			return colored_button(label, size, ImVec4(b.x, b.y, b.z, 0.16f), ImVec4(b.x, b.y, b.z, 0.30f), ImVec4(b.x, b.y, b.z, 0.42f), col::bad_soft, true);
		}
		case Look::Ghost:
			return colored_button(label, size, none, col::surface_hi, col::surface_top, col::text, false);
		default:
			return ImGui::Button(label, size);
	}
}

ImVec4 look_text(Look look)
{
	return look == Look::Main ? col::white : look == Look::Danger ? col::bad_soft : col::text;
}

// The part of a label that is shown
std::string shown_part(const char *label)
{
	const char *end = strstr(label, "##");
	return end ? std::string(label, end) : std::string(label);
}

ImVec2 mid(ImVec2 a, ImVec2 b)
{
	return ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
}

} // namespace

void title(const char *text)
{
	ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 1.6f);
	ImGui::TextUnformatted(text);
	ImGui::PopFont();
}

void heading(const char *text)
{
	ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 1.2f);
	ImGui::TextWrapped("%s", text);
	ImGui::PopFont();
}

void text_dim(const char *text)
{
	ImGui::PushStyleColor(ImGuiCol_Text, col::text_dim);
	ImGui::TextUnformatted(text);
	ImGui::PopStyleColor();
}

void text_dim_wrapped(const char *text)
{
	text_colored_wrapped(col::text_dim, text);
}

void text_colored_wrapped(const ImVec4 &color, const char *text)
{
	ImGui::PushStyleColor(ImGuiCol_Text, color);
	ImGui::PushTextWrapPos(0.0f);
	ImGui::TextUnformatted(text);
	ImGui::PopTextWrapPos();
	ImGui::PopStyleColor();
}

void text_ellipsis(const char *text, float max_width, const ImVec4 &color, bool bold, float size)
{
	ImGui::PushFont(bold ? g_font_bold : g_font_regular, size);
	ImVec2 pos = ImGui::GetCursorScreenPos();
	ImVec2 text_size = ImGui::CalcTextSize(text);
	ImVec2 max(pos.x + max_width, pos.y + text_size.y + dp(2));
	ImGui::PushStyleColor(ImGuiCol_Text, color);
	ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), pos, max, max.x, text, nullptr, &text_size);
	ImGui::PopStyleColor();
	ImGui::Dummy(ImVec2(text_size.x < max_width ? text_size.x : max_width, text_size.y));
	ImGui::PopFont();
}

void text_small_wrapped(const char *text)
{
	ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.86f);
	text_dim_wrapped(text);
	ImGui::PopFont();
}

// ---------------------------------------------------------------------------
// Buttons
// ---------------------------------------------------------------------------

bool primary_button(const char *label, ImVec2 size)
{
	ImGui::PushFont(g_font_bold, 0.0f);
	const bool pressed = look_button(label, size, Look::Main);
	ImGui::PopFont();
	return pressed;
}

bool button(const char *label, ImVec2 size)
{
	return look_button(label, size, Look::Quiet);
}

bool danger_button(const char *label, ImVec2 size)
{
	return look_button(label, size, Look::Danger);
}

bool ghost_button(const char *label, ImVec2 size)
{
	return look_button(label, size, Look::Ghost);
}

bool icon_text_button(const char *label, Icon icon, ImVec2 size, Look look, float text_size, const ImVec4 *icon_color)
{
	ImGui::PushID(label);
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, dp(12));
	const bool pressed = look_button("##button", size, look);
	ImGui::PopStyleVar();
	ImGui::PopID();
	const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax(), m = mid(a, b);
	const std::string words = shown_part(label);
	const bool bold = look == Look::Main;
	const float icon_size = icon == Icon::None ? 0 : dp(text_size + 2), gap = icon == Icon::None || words.empty() ? 0 : dp(9);
	const float room = b.x - a.x - dp(16) - icon_size - gap;
	const ImVec2 text = measure(words.c_str(), text_size, bold);
	const float width = std::min(text.x, room);
	const float x = m.x - (width + icon_size + gap) * 0.5f;
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const ImVec4 color = look_text(look);
	draw_icon(dl, icon, ImVec2(x + icon_size * 0.5f, m.y), icon_size, ink(icon_color ? *icon_color : color));
	draw_text_cut(dl, ImVec2(x + icon_size + gap, m.y - text.y * 0.5f), room, words.c_str(), text_size, ink(color), bold);
	return pressed;
}

bool icon_button(const char *id, Icon icon, float size, const char *tooltip, bool filled)
{
	if(size <= 0)
		size = dp(44);
	const ImVec2 pos = ImGui::GetCursorScreenPos();
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, filled ? dp(12) : size * 0.5f);
	ImGui::PushID(id);
	const bool pressed = look_button("##icon", ImVec2(size, size), filled ? Look::Quiet : Look::Ghost);
	ImGui::PopID();
	ImGui::PopStyleVar();
	const bool hovered = ImGui::IsItemHovered();
	draw_icon(ImGui::GetWindowDrawList(), icon, ImVec2(pos.x + size * 0.5f, pos.y + size * 0.5f), filled ? dp(22) : size * 0.46f,
		ink(hovered || filled ? col::text : col::text_dim));
	if(tooltip && hovered && ImGui::GetIO().MouseSource == ImGuiMouseSource_Mouse)
		ImGui::SetTooltip("%s", tooltip);
	return pressed;
}

bool card_button(const char *id, ImVec2 size, bool *lit, const ImVec4 &fill, float round)
{
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, dp(round));
	const bool pressed = ImGui::InvisibleButton(id, size, ImGuiButtonFlags_EnableNav);
	ImGui::PopStyleVar();
	const bool over = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
	draw_card(dl, a, b, fill, round);
	if(over)
		dl->AddRectFilled(a, b, u32(col::white, held ? 0.02f : 0.045f), dp(round));
	if(lit)
		*lit = over || (ImGui::IsItemFocused() && navigating());
	return pressed;
}

bool tile_button(const char *id, Icon icon, const char *name, const char *state, ImVec2 size, TileState look)
{
	const ImVec4 &tone = look == TileState::Alarm ? col::bad : col::link;
	ImGui::PushID(id);
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, dp(12));
	const bool lit = look != TileState::Off;
	const ImVec4 fill = look == TileState::Alarm ? ImVec4(col::bad.x, col::bad.y, col::bad.z, 0.22f) : ImVec4(col::accent.x, col::accent.y, col::accent.z, 0.36f);
	ImVec4 over = fill;
	over.w += 0.14f;
	if(lit)
		ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(tone.x, tone.y, tone.z, 0.55f));
	const bool pressed = lit ? colored_button("##tile", size, fill, over, over, col::text, true) : ImGui::Button("##tile", size);
	if(lit)
		ImGui::PopStyleColor();
	ImGui::PopStyleVar();
	ImGui::PopID();
	const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
	const bool low = b.y - a.y < dp(80);
	const float x = (a.x + b.x) * 0.5f, room = b.x - a.x - dp(8);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	auto words = [&](float y, const char *text, float px, ImU32 color) {
		const float w = std::min(measure(text, px).x, room);
		draw_text_cut(dl, ImVec2(x - w * 0.5f, a.y + y), room, text, px, color);
	};
	draw_icon(dl, icon, ImVec2(x, a.y + dp(low ? 18 : 23)), dp(low ? 20 : 23), ink(lit ? tone : col::text));
	words(dp(low ? 32 : 41), name, 13.5f, ink(col::text));
	words(dp(low ? 49 : 60), state, 12, ink(look == TileState::Alarm ? col::bad_soft : lit ? col::link : col::text_dim));
	return pressed;
}

// ---------------------------------------------------------------------------
// Controls
// ---------------------------------------------------------------------------

bool toggle(const char *id, bool *value)
{
	const float h = dp(26), w = dp(kToggleWidth);
	const ImVec2 pos = ImGui::GetCursorScreenPos();
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, h * 0.5f + dp(3));
	const bool pressed = ImGui::InvisibleButton(id, ImVec2(w, h), ImGuiButtonFlags_EnableNav);
	ImGui::PopStyleVar();
	if(pressed)
		*value = !*value;
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const bool hovered = ImGui::IsItemHovered();
	dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), ink(*value ? hovered ? col::link : col::accent_hi : col::off, !*value && hovered ? 1.0f : *value ? 1.0f : 0.85f), h * 0.5f);
	const float x = *value ? pos.x + w - h * 0.5f : pos.x + h * 0.5f;
	dl->AddCircleFilled(ImVec2(x, pos.y + h * 0.5f), h * 0.5f - dp(3), ink(col::white));
	return pressed;
}

bool slider(const char *id, int *value, int min, int max, const char *shown)
{
	const float all = ImGui::CalcItemWidth(), beside = dp(60);
	const ImVec4 none(0, 0, 0, 0);
	for(ImGuiCol c : {ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive, ImGuiCol_SliderGrab, ImGuiCol_SliderGrabActive, ImGuiCol_Border})
		ImGui::PushStyleColor(c, none);
	ImGui::SetNextItemWidth(std::max(all - beside, dp(60)));
	const bool changed = ImGui::SliderInt(id, value, min, max, " ", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
	ImGui::PopStyleColor(6);
	const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
	const float y = (a.y + b.y) * 0.5f, x0 = a.x + dp(10), x1 = b.x - dp(10);
	const float x = x0 + (x1 - x0) * (float)(*value - min) / (float)std::max(max - min, 1);
	const bool lit = ImGui::IsItemHovered() || ImGui::IsItemActive();
	ImDrawList *dl = ImGui::GetWindowDrawList();
	dl->AddRectFilled(ImVec2(x0, y - dp(2.5f)), ImVec2(x1, y + dp(2.5f)), ink(col::off, 0.8f), dp(3));
	dl->AddRectFilled(ImVec2(x0, y - dp(2.5f)), ImVec2(x, y + dp(2.5f)), ink(col::link), dp(3));
	dl->AddCircleFilled(ImVec2(x, y), dp(lit ? 10 : 9), ink(col::white));
	char number[24];
	SDL_snprintf(number, sizeof(number), "%d %%", *value);
	const char *text = shown ? shown : number;
	const ImVec2 size = measure(text, 14.5f);
	draw_text(dl, ImVec2(a.x + all - size.x, y - size.y * 0.5f), text, 14.5f, ink(col::text));
	return changed;
}

bool begin_combo(const char *id, const char *preview, ImGuiComboFlags flags)
{
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const ImVec2 at = ImGui::GetCursorScreenPos();
	const float w = ImGui::CalcItemWidth(), h = ImGui::GetFrameHeight();
	// Cut to what fits beside the arrow
	std::string text = shown_part(preview);
	const float room = w - ImGui::GetStyle().FramePadding.x - dp(30);
	if(ImGui::CalcTextSize(text.c_str()).x > room)
	{
		while(!text.empty() && ImGui::CalcTextSize((text + "...").c_str()).x > room)
		{
			while(text.size() > 1 && ((unsigned char)text.back() & 0xc0) == 0x80)
				text.pop_back(); // the later bytes of one letter
			text.pop_back();
		}
		text += "...";
	}
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(8), dp(8)));
	const bool open = ImGui::BeginCombo(id, text.c_str(), flags | ImGuiComboFlags_NoArrowButton);
	ImGui::PopStyleVar();
	draw_icon(dl, Icon::Down, ImVec2(at.x + w - dp(16), at.y + h * 0.5f), dp(12), ink(col::text_dim));
	return open;
}

static bool g_focus_row = false;

bool segments(const char *id, int *value, const std::vector<std::pair<int, const char *>> &options, ImVec2 size)
{
	ImGui::PushID(id);
	const ImVec2 at = ImGui::GetCursorScreenPos();
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const float in = dp(3), each = (size.x - in * 2) / (float)std::max<size_t>(options.size(), 1);
	dl->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), ink(col::bg, 0.85f), dp(11));
	dl->AddRect(at, ImVec2(at.x + size.x, at.y + size.y), ink(col::border), dp(11));
	bool changed = false;
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, dp(8));
	for(size_t i = 0; i < options.size(); i++)
	{
		const ImVec2 a(at.x + in + each * (float)i, at.y + in), b(a.x + each, at.y + size.y - in);
		ImGui::SetCursorScreenPos(a);
		ImGui::PushID((int)i);
		const bool chosen = options[i].first == *value;
		if(ImGui::InvisibleButton("##one", ImVec2(b.x - a.x, b.y - a.y), ImGuiButtonFlags_EnableNav) && !chosen)
		{
			*value = options[i].first;
			changed = true;
		}
		if(chosen)
		{
			if(g_focus_row)
				focus_last_item();
			g_focus_row = false;
			dl->AddRectFilled(a, b, ink(col::surface_top), dp(8));
		}
		else if(ImGui::IsItemHovered())
			dl->AddRectFilled(a, b, ink(col::white, 0.05f), dp(8));
		const ImVec2 text = measure(options[i].second, 14, chosen);
		const float room = b.x - a.x - dp(4), width = std::min(text.x, room);
		draw_text_cut(dl, ImVec2((a.x + b.x - width) * 0.5f, (a.y + b.y - text.y) * 0.5f), room, options[i].second, 14, ink(chosen ? col::text : col::text_dim), chosen);
		ImGui::PopID();
	}
	ImGui::PopStyleVar();
	// As one item for whatever comes after it
	ImGui::SetCursorScreenPos(at);
	ImGui::Dummy(size);
	ImGui::PopID();
	return changed;
}

void draw_spinner(ImDrawList *dl, ImVec2 c, float radius, const ImVec4 &color)
{
	const float thickness = std::max(2.0f, radius * 0.2f), start = (float)std::fmod(ImGui::GetTime() * 5.0, 2.0 * kPi);
	dl->AddCircle(c, radius - thickness * 0.5f, u32(col::surface_top), 0, thickness);
	dl->PathClear();
	dl->PathArcTo(c, radius - thickness * 0.5f, start, start + kPi * 0.9f, 24);
	dl->PathStroke(u32(color), thickness);
}

void spinner(float radius, const ImVec4 &color)
{
	const ImVec2 pos = ImGui::GetCursorScreenPos();
	draw_spinner(ImGui::GetWindowDrawList(), ImVec2(pos.x + radius, pos.y + radius), radius, color);
	ImGui::Dummy(ImVec2(radius * 2, radius * 2));
}

static bool g_pin_completed = false;

bool pin_keypad(bool opened)
{
	static bool shown = false;
	shown = g_prefer_onscreen_keys || (shown && !opened);
	return shown;
}

static int pin_text(ImGuiInputTextCallbackData *data)
{
	if(data->EventFlag == ImGuiInputTextFlags_CallbackCharFilter)
	{
		if(data->EventChar >= 0xFF10 && data->EventChar <= 0xFF19) // the wide digits of Asian keyboards
			data->EventChar = (ImWchar)(data->EventChar - 0xFF10 + '0');
		return data->EventChar < '0' || data->EventChar > '9';
	}
	// The boxes only show the place after the last digit, so that is where the caret stays
	if(std::abs(data->SelectionEnd - data->SelectionStart) < data->BufTextLen || !data->BufTextLen)
		data->CursorPos = data->SelectionStart = data->SelectionEnd = data->BufTextLen;
	return 0;
}

bool pin_completed()
{
	return g_pin_completed;
}

bool pin_entry(const char *id, char *buf, size_t buf_size, int digits, bool focus, float keypad_x)
{
	bool confirmed = false;
	g_pin_completed = false;
	ImGui::PushID(id);
	const ImVec2 at = ImGui::GetCursorScreenPos();
	const float avail = keypad_x > 0 ? keypad_x - at.x - dp(24) : ImGui::GetContentRegionAvail().x;
	// In two groups of four, the way the console shows it
	const float gap = dp(8), middle = digits > 4 ? dp(14) : 0;
	const float box = std::min(dp(44), (avail - gap * (float)(digits - 1) - middle) / (float)digits), high = (float)(int)(box * 1.22f);
	const float total = box * (float)digits + gap * (float)(digits - 1) + middle;
	const float left = at.x + (avail - total) * 0.5f;
	const size_t cap = std::min((size_t)digits + 1, buf_size);

	const bool keypad = pin_keypad();
	if(!keypad)
	{
		// A text field that isn't to be seen takes what is typed and pasted; the boxes show it
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(dp(4), (high - ImGui::GetFontSize()) * 0.5f));
		const ImVec4 none(0, 0, 0, 0);
		for(ImGuiCol c : {ImGuiCol_Text, ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive, ImGuiCol_Border, ImGuiCol_TextSelectedBg,
			ImGuiCol_InputTextCursor, ImGuiCol_NavCursor})
			ImGui::PushStyleColor(c, none);
		ImGui::SetCursorScreenPos(ImVec2(left, at.y));
		ImGui::SetNextItemWidth(total);
		if(focus)
			ImGui::SetKeyboardFocusHere();
		if(ImGui::InputText("##pin", buf, cap, ImGuiInputTextFlags_CallbackCharFilter | ImGuiInputTextFlags_CallbackAlways | ImGuiInputTextFlags_EnterReturnsTrue, pin_text))
			confirmed = (int)strlen(buf) == digits;
		ImGui::PopStyleColor(8);
		ImGui::PopStyleVar();
		// A pasted "1234-5678"
		size_t out = 0;
		for(size_t i = 0; buf[i]; i++)
			if(buf[i] >= '0' && buf[i] <= '9')
				buf[out++] = buf[i];
		buf[out] = 0;
	}
	const bool typing = keypad || ImGui::IsItemActive();
	size_t len = strlen(buf);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	for(int i = 0; i < digits; i++)
	{
		const ImVec2 a(left + (box + gap) * (float)i + (i >= 4 ? middle : 0), at.y), b(a.x + box, a.y + high);
		dl->AddRectFilled(a, b, ink(col::surface_hi), dp(9));
		dl->AddRect(a, b, (size_t)i == len && typing ? ink(col::link) : ink(col::border), dp(9), (size_t)i == len && typing ? dp(2) : std::max(1.0f, (float)(int)g_scale));
		if((size_t)i < len)
		{
			const char one[2] = {buf[i], 0};
			const ImVec2 size = measure(one, 22, true);
			draw_text(dl, ImVec2((a.x + b.x - size.x) * 0.5f, (a.y + b.y - size.y) * 0.5f), one, 22, ink(col::text), true);
		}
	}
	ImGui::SetCursorScreenPos(at);
	ImGui::Dummy(ImVec2(avail, high));

	if(keypad)
	{
		const ImVec2 after = ImGui::GetCursorScreenPos();
		auto type = [&](char digit) {
			if(len + 1 >= cap)
				return;
			buf[len++] = digit;
			buf[len] = 0;
			g_pin_completed = (int)len == digits;
		};
		static const char *keys[12] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "Delete", "0", ""};
		const float space = dp(8);
		const bool beside = keypad_x > 0;
		const float width = beside ? ImGui::GetWindowPos().x + ImGui::GetContentRegionMax().x - keypad_x : std::min(avail, dp(260));
		const float kw = (width - space * 2) / 3, kh = beside ? std::clamp((dialog_room() - space * 3 - dp(4)) / 4, dp(38), dp(54)) : dp(46);
		// Beside the text it uses the whole height of the dialog
		const ImVec2 corner(beside ? keypad_x : at.x + (avail - width) * 0.5f, beside ? ImGui::GetWindowPos().y - ImGui::GetScrollY() + dp(6) : after.y + dp(6));
		for(int i = 0; i < 12; i++)
		{
			if(!keys[i][0])
				continue;
			ImGui::SetCursorScreenPos(ImVec2(corner.x + (kw + space) * (float)(i % 3), corner.y + (kh + space) * (float)(i / 3)));
			const bool remove = i == 9;
			const bool pressed = remove ? ImGui::Button(keys[i], ImVec2(kw, kh)) : icon_text_button(keys[i], Icon::None, ImVec2(kw, kh), Look::Quiet, 19);
			if(focus && i == 0)
				ImGui::SetItemDefaultFocus();
			if(!pressed)
				continue;
			if(!remove)
				type(keys[i][0]);
			else if(len > 0)
				buf[--len] = 0;
		}
		// A hardware keyboard still works
		// (by its keys: without a text field there is no text)
		if(!ImGui::GetIO().WantTextInput)
		{
			for(int n = 0; n < 10; n++)
				if(ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_0 + n), false) || ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_Keypad0 + n), false))
					type((char)('0' + n));
			if((ImGui::IsKeyPressed(ImGuiKey_Backspace) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft)) && len > 0)
				buf[--len] = 0;
			if((ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) && (int)len == digits)
				confirmed = true;
		}
		ImGui::SetCursorScreenPos(beside ? after : ImVec2(after.x, corner.y + (kh + space) * 4));
		ImGui::Dummy(ImVec2(0, 0));
	}
	ImGui::PopID();
	return confirmed;
}

void touch_scroll()
{
	ImGuiIO &io = ImGui::GetIO();
	if(io.MouseSource != ImGuiMouseSource_TouchScreen)
		return;
	ImGuiWindow *window = ImGui::GetCurrentWindow();
	ImGuiStorage *storage = ImGui::GetStateStorage();
	ImGuiID key = window->GetID("##touch_scroll");
	bool dragging = storage->GetBool(key, false);
	if(!ImGui::IsMouseDown(ImGuiMouseButton_Left))
	{
		if(dragging)
			storage->SetBool(key, false);
		return;
	}
	if(!dragging)
	{
		if(!ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
			return;
		ImVec2 delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, dp(10));
		if(std::fabs(delta.y) <= std::fabs(delta.x) * 1.5f || delta.y == 0)
			return;
		dragging = true;
		storage->SetBool(key, true);
		// Whatever was under the finger is not being pressed after all
		ImGui::ClearActiveID();
	}
	if(dragging && window->ScrollMax.y > 0)
		ImGui::SetScrollY(window, window->Scroll.y - io.MouseDelta.y);
}

// ---------------------------------------------------------------------------
// Cards with rows
// ---------------------------------------------------------------------------

namespace {

// The row being made. There is only ever one card at a time.
struct Row
{
	int count = 0;       // in this card so far
	bool open = false;   // its control may still come
	bool whole = false;  // its item is as high as the row itself
	float left = 0, right = 0, top = 0, bottom = 0;
	std::string label, description;
};
Row g_row;

float row_height()
{
	return dp(ImGui::GetMainViewport()->WorkSize.y < dp(520) ? 46 : 50);
}

// Whether the pointer or the focus is on this part of the current window
bool looked_at(float top, float bottom)
{
	ImGuiContext &g = *ImGui::GetCurrentContext();
	ImGuiWindow *window = ImGui::GetCurrentWindow();
	if(navigating())
	{
		if(g.NavWindow == nullptr || g.NavId == 0 || g.NavWindow->RootWindowForNav != window->RootWindowForNav || g.NavWindow != window)
			return false;
		const ImRect at = ImGui::WindowRectRelToAbs(window, window->NavRectRel[ImGuiNavLayer_Main]);
		const float y = (at.Min.y + at.Max.y) * 0.5f;
		return y >= top && y < bottom;
	}
	return ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && g.IO.MousePos.y >= top && g.IO.MousePos.y < bottom;
}

void finish_row()
{
	if(!g_row.open)
		return;
	g_row.open = false;
	if(g_focus_row && ImGui::GetItemID())
	{
		focus_last_item();
		g_focus_row = false;
	}
	const float bottom = g_row.whole ? g_row.bottom : std::max(g_row.bottom, ImGui::GetItemRectMax().y + dp(8));
	if(!g_row.description.empty() && looked_at(g_row.top, bottom))
	{
		g_help.title = shown_part(g_row.label.c_str());
		g_help.text = g_row.description;
	}
	ImGui::SetCursorScreenPos(ImVec2(g_row.left, bottom));
	ImGui::Dummy(ImVec2(0, 0));
	ImGui::SetCursorScreenPos(ImVec2(g_row.left, bottom));
	g_row.count++;
}

void start_row(const char *label, const char *description)
{
	finish_row();
	const ImVec2 at = ImGui::GetCursorScreenPos();
	g_row.open = true;
	g_row.whole = false;
	g_row.left = at.x;
	g_row.right = at.x + ImGui::GetContentRegionAvail().x;
	g_row.top = at.y;
	g_row.bottom = at.y + row_height();
	g_row.label = label;
	g_row.description = description ? description : "";
	if(g_row.count > 0)
		ImGui::GetWindowDrawList()->AddLine(at, ImVec2(g_row.right, at.y), u32(col::border, 0.8f));
}

} // namespace

void begin_card(const char *id, const char *title_text, const char *note)
{
	ImGui::PushStyleColor(ImGuiCol_ChildBg, col::surface);
	ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, dp(16));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(16), title_text ? dp(12) : dp(5)));
	ImGui::BeginChild(id, ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened,
		ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
	ImGui::PopStyleVar(2);
	ImGui::PopStyleColor();
	g_row = Row();
	if(title_text)
	{
		ImGui::PushFont(g_font_bold, 15);
		ImGui::TextUnformatted(title_text);
		ImGui::PopFont();
	}
	if(note)
	{
		ImGui::SetCursorPosY(ImGui::GetCursorPosY() - dp(4));
		text_small_wrapped(note);
	}
}

void end_card()
{
	finish_row();
	ImGui::Dummy(ImVec2(0, 0)); // the card ends where the last row does
	ImGui::EndChild();
	ImGui::Dummy(ImVec2(0, dp(2)));
}

bool begin_folded_card(const char *id, const char *title_text, const char *state)
{
	const ImGuiID key = ImGui::GetID(id);
	ImGuiStorage *storage = ImGui::GetStateStorage();
	bool open = storage->GetBool(key, false);
	begin_card(id);
	const ImVec2 at = ImGui::GetCursorScreenPos();
	const float w = ImGui::GetContentRegionAvail().x, h = row_height();
	if(ImGui::InvisibleButton("##fold", ImVec2(w, h), ImGuiButtonFlags_EnableNav))
	{
		open = !open;
		storage->SetBool(key, open);
	}
	const bool lit = ImGui::IsItemHovered();
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const float y = at.y + h * 0.5f;
	draw_icon(dl, open ? Icon::Down : Icon::Next, ImVec2(at.x + w - dp(7), y), dp(13), u32(lit ? col::text : col::text_dim));
	const ImVec2 name = measure(title_text, 15.5f);
	draw_text(dl, ImVec2(at.x, y - name.y * 0.5f), title_text, 15.5f, u32(col::text));
	if(!open)
	{
		const ImVec2 s = measure(state, 14);
		const float room = w - name.x - dp(44), width = std::min(s.x, room);
		if(room > dp(60))
			draw_text_cut(dl, ImVec2(at.x + w - dp(24) - width, y - s.y * 0.5f), room, state, 14, u32(col::text_dim));
	}
	ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + h));
	g_row.count = 1;
	if(!open)
		end_card();
	return open;
}

void row(const char *label, const char *description, float width)
{
	start_row(label, description);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const float all = g_row.right - g_row.left, high = g_row.bottom - g_row.top;
	const float control = std::min(dp(width), all * (width > 300 ? (all < dp(440) ? 0.66f : 0.72f) : 0.56f));
	const bool folds = !g_help_column && description && *description;
	const float room = all - control - dp(14) - (folds ? dp(20) : 0);
	const ImVec2 size = measure(label, 15.5f, false, room);
	g_row.bottom = std::max(g_row.bottom, g_row.top + size.y + dp(18));
	const float y = g_row.top + (g_row.bottom - g_row.top - size.y) * 0.5f;
	draw_text(dl, ImVec2(g_row.left, y), label, 15.5f, ink(col::text), false, room);
	if(folds)
	{
		// A touch on the name opens the explanation. Not something to steer to: with a
		// controller it is shown below the page as soon as the row has the focus.
		const ImGuiID key = ImGui::GetID(label);
		ImGuiStorage *storage = ImGui::GetStateStorage();
		bool open = storage->GetBool(key, false);
		ImGui::PushID(label);
		ImGui::SetCursorScreenPos(ImVec2(g_row.left, g_row.top));
		if(ImGui::InvisibleButton("##why", ImVec2(room + dp(20), g_row.bottom - g_row.top)))
		{
			open = !open;
			storage->SetBool(key, open);
		}
		draw_icon(dl, open ? Icon::Down : Icon::Next, ImVec2(g_row.left + size.x + dp(13), g_row.top + (g_row.bottom - g_row.top) * 0.5f), dp(10),
			u32(ImGui::IsItemHovered() ? col::text : col::faint));
		ImGui::PopID();
		if(open)
		{
			const ImVec2 words = measure(description, 13.5f, false, all);
			draw_text(dl, ImVec2(g_row.left, g_row.bottom - dp(4)), description, 13.5f, u32(col::text_dim), false, all);
			g_row.bottom += words.y + dp(8);
		}
	}
	(void)high;
	const float first = std::max(row_height(), size.y + dp(18)); // the part the name is in
	ImGui::SetCursorScreenPos(ImVec2(g_row.right - control, g_row.top + (first - ImGui::GetFrameHeight()) * 0.5f));
	ImGui::SetNextItemWidth(control);
}

bool toggle_row(const char *label, const char *description, bool *value)
{
	row(label, description, kToggleWidth);
	ImGui::SetCursorScreenPos(ImVec2(g_row.right - dp(kToggleWidth), ImGui::GetCursorScreenPos().y + (ImGui::GetFrameHeight() - dp(26)) * 0.5f));
	ImGui::PushID(label);
	const bool changed = toggle("##toggle", value);
	ImGui::PopID();
	return changed;
}

bool link_row(const char *label, const char *description, Icon icon, const ImVec4 &color, const char *state)
{
	start_row(label, nullptr);
	g_row.whole = true;
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const float inset = icon == Icon::None ? 0 : dp(32), out = dp(8);
	const float state_w = state ? std::min(measure(state, 14).x, (g_row.right - g_row.left) * 0.4f) + dp(12) : 0;
	const float room = g_row.right - g_row.left - inset - dp(24) - state_w;
	const std::string name_text = shown_part(label);
	const ImVec2 name = measure(name_text.c_str(), 15.5f);
	const bool two = description && *description;
	const ImVec2 words = two ? measure(description, 13.5f, false, room) : ImVec2(0, 0);
	const float content = name.y + (two ? words.y + dp(2) : 0);
	g_row.bottom = std::max(g_row.bottom, g_row.top + content + dp(18));
	const float high = g_row.bottom - g_row.top;
	ImGui::PushID(label);
	ImGui::SetCursorScreenPos(ImVec2(g_row.left - out, g_row.top + dp(1)));
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, dp(11));
	const bool pressed = ImGui::InvisibleButton("##row", ImVec2(g_row.right - g_row.left + out * 2, high - dp(2)), ImGuiButtonFlags_EnableNav);
	ImGui::PopStyleVar();
	ImGui::PopID();
	const bool lit = ImGui::IsItemHovered();
	if(lit)
		dl->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), u32(col::white, 0.05f), dp(11));
	const float y = g_row.top + (high - content) * 0.5f, m = g_row.top + high * 0.5f;
	if(icon != Icon::None)
		draw_icon(dl, icon, ImVec2(g_row.left + dp(10), m), dp(18), ink(color.x == col::text.x && color.y == col::text.y ? col::text_dim : color));
	draw_text_cut(dl, ImVec2(g_row.left + inset, y), room, name_text.c_str(), 15.5f, ink(color));
	if(two)
		draw_text(dl, ImVec2(g_row.left + inset, y + name.y + dp(2)), description, 13.5f, ink(col::text_dim), false, room);
	draw_icon(dl, Icon::Next, ImVec2(g_row.right - dp(6), m), dp(12), ink(lit ? col::text : col::faint));
	if(state)
		draw_text_cut(dl, ImVec2(g_row.right - dp(20) - state_w + dp(12), m - measure(state, 14).y * 0.5f), state_w, state, 14, ink(col::text_dim));
	return pressed;
}

void row_note(const char *text)
{
	finish_row();
	const ImVec2 at = ImGui::GetCursorScreenPos();
	const float all = ImGui::GetContentRegionAvail().x;
	const ImVec2 size = measure(text, 13.5f, false, all);
	if(g_row.count > 0)
		ImGui::GetWindowDrawList()->AddLine(at, ImVec2(at.x + all, at.y), u32(col::border, 0.8f));
	draw_text(ImGui::GetWindowDrawList(), ImVec2(at.x, at.y + dp(9)), text, 13.5f, u32(col::text_dim), false, all);
	ImGui::Dummy(ImVec2(all, size.y + dp(18)));
	ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + size.y + dp(18)));
	g_row.count++;
}

// ---------------------------------------------------------------------------
// Dialogs
// ---------------------------------------------------------------------------

namespace {

struct DialogFrame
{
	float width = 0, room = 0;
	bool footer = false, crossed = false;
};
DialogFrame g_dialog;

} // namespace

bool begin_dialog(const char *title_text, float width)
{
	const ImGuiViewport *vp = ImGui::GetMainViewport();
	const float margin = dp(12), w = std::min(dp(width), vp->WorkSize.x - margin * 2);
	const bool low = vp->WorkSize.y < dp(520);
	const float head = dp(low ? 48 : 58), foot = dp(low ? 64 : 78);
	// On phones the keyboard covers the lower half of the screen
	const bool top = is_mobile_platform();
	const ImVec2 pos(vp->WorkPos.x + vp->WorkSize.x * 0.5f, top ? vp->WorkPos.y + margin : vp->WorkPos.y + vp->WorkSize.y * 0.5f);
	ImGui::SetNextWindowPos(pos, ImGuiCond_Always, ImVec2(0.5f, top ? 0.0f : 0.5f));
	ImGui::SetNextWindowSizeConstraints(ImVec2(w, 0), ImVec2(w, vp->WorkSize.y - margin * 2));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(20));
	ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, dp(20));
	if(!ImGui::IsPopupOpen(title_text))
		ImGui::OpenPopup(title_text);
	const bool visible = ImGui::BeginPopupModal(title_text, nullptr,
		ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
		ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
	ImGui::PopStyleVar(3);
	if(!visible)
		return false;
	g_dialog = DialogFrame();
	g_dialog.width = w;
	g_dialog.room = vp->WorkSize.y - margin * 2 - head - foot;
	const ImVec2 at = ImGui::GetWindowPos();
	const float side = dp(24), cross = dp(40);
	const std::string shown = shown_part(title_text);
	draw_text_cut(ImGui::GetWindowDrawList(), ImVec2(at.x + side, at.y + head * 0.5f - dp(low ? 9 : 7)), w - side * 2 - cross, shown.c_str(), low ? 17 : 19, u32(col::text), true);

	// The body comes first, so that a controller starts in it and not at the cross
	ImGui::SetCursorPos(ImVec2(0, head));
	ImGui::SetNextWindowSizeConstraints(ImVec2(w, 0), ImVec2(w, std::max(g_dialog.room, dp(80))));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(side, dp(6)));
	ImGui::BeginChild("##body", ImVec2(w, 0), ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings);
	ImGui::PopStyleVar();
	if(ImGui::IsWindowAppearing())
		ImGui::SetScrollY(0);
	return true;
}

bool dialog_crossed()
{
	return g_dialog.crossed;
}

float dialog_room()
{
	return g_dialog.room - dp(12);
}

void dialog_footer()
{
	if(g_dialog.footer)
		return;
	g_dialog.footer = true;
	touch_scroll();
	ImGui::EndChild();
	const bool low = ImGui::GetMainViewport()->WorkSize.y < dp(520);
	const float y = ImGui::GetItemRectMax().y - ImGui::GetWindowPos().y;
	const float side = dp(24), head = dp(low ? 48 : 58), cross = dp(40);
	ImGui::SetCursorPos(ImVec2(g_dialog.width - side + dp(10) - cross, (head - cross) * 0.5f + dp(low ? 0 : 3)));
	g_dialog.crossed = icon_button("##cross", Icon::Close, cross, "Close");
	ImGui::SetCursorPos(ImVec2(0, y));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(side, dp(low ? 8 : 12)));
	ImGui::BeginChild("##foot", ImVec2(g_dialog.width, 0), ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened,
		ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
	ImGui::PopStyleVar();
}

void end_dialog()
{
	dialog_footer();
	ImGui::Dummy(ImVec2(0, dp(1)));
	ImGui::EndChild();
	ImGui::EndPopup();
}

void close_all_popups()
{
	ImGui::ClosePopupToLevel(0, true);
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

bool navigating()
{
	const ImGuiContext &g = *ImGui::GetCurrentContext();
	return g.NavCursorVisible && g.NavId != 0;
}

bool input_taken()
{
	const ImGuiContext &g = *ImGui::GetCurrentContext();
	return g.ActiveId != 0 || list_open();
}

bool list_open()
{
	const ImGuiContext &g = *ImGui::GetCurrentContext();
	for(const ImGuiPopupData &popup : g.OpenPopupStack)
		if(popup.Window && !(popup.Window->Flags & ImGuiWindowFlags_Modal))
			return true;
	return false;
}

void keep_selection()
{
	ImGuiContext &g = *ImGui::GetCurrentContext();
	g.ConfigNavWindowingKeyNext = g.ConfigNavWindowingKeyPrev = 0;
	g.ConfigNavWindowingWithGamepad = false;
	const ImGuiID owner = ImHashStr("##keep_selection");
	for(ImGuiKey key : {ImGuiKey_LeftAlt, ImGuiKey_RightAlt, ImGuiKey_GamepadFaceLeft})
		ImGui::SetKeyOwner(key, owner);
}

void focus_last_item()
{
	ImGuiContext &g = *ImGui::GetCurrentContext();
	ImGuiWindow *window = ImGui::GetCurrentWindow();
	const ImGuiID id = ImGui::GetItemID();
	if(!id)
		return;
	if(g.NavWindow != window)
		ImGui::SetNavWindow(window);
	// Instead of the first item of a window that has just opened
	g.NavInitRequest = false;
	g.NavInitResult.ID = 0;
	ImGui::SetNavID(id, ImGuiNavLayer_Main, g.CurrentFocusScopeId, ImGui::WindowRectAbsToRel(window, g.LastItemData.NavRect));
	// With a mouse or a finger the page stays as it is
	if(g.NavCursorVisible)
		ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY); // only as far as needed
}

void focus_next_row()
{
	g_focus_row = true;
}

} // namespace fp::ui
