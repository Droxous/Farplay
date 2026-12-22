// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "ui.h"
#include "util.h"

#include <imgui_internal.h>

#include <SDL3/SDL.h>

#include <cmath>
#include <cstring>
#include <string>

namespace fp::ui {

namespace {

const float kPi = 3.14159265358979f;

bool colored_button(const char *label, ImVec2 size, const ImVec4 &base, const ImVec4 &hover, const ImVec4 &active, const ImVec4 &text)
{
	ImGui::PushStyleColor(ImGuiCol_Button, base);
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hover);
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, active);
	ImGui::PushStyleColor(ImGuiCol_Text, text);
	bool pressed = ImGui::Button(label, size);
	ImGui::PopStyleColor(4);
	return pressed;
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
	ImVec2 max(pos.x + max_width, pos.y + text_size.y);
	ImGui::PushStyleColor(ImGuiCol_Text, color);
	ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), pos, max, max.x, text, nullptr, &text_size);
	ImGui::PopStyleColor();
	ImGui::Dummy(ImVec2(text_size.x < max_width ? text_size.x : max_width, text_size.y));
	ImGui::PopFont();
}

bool primary_button(const char *label, ImVec2 size)
{
	return colored_button(label, size, col::accent, col::accent_hi, col::accent_lo, ImVec4(1, 1, 1, 1));
}

bool button(const char *label, ImVec2 size)
{
	return ImGui::Button(label, size);
}

bool danger_button(const char *label, ImVec2 size)
{
	ImVec4 base(col::bad.x, col::bad.y, col::bad.z, 0.18f);
	ImVec4 hover(col::bad.x, col::bad.y, col::bad.z, 0.32f);
	ImVec4 active(col::bad.x, col::bad.y, col::bad.z, 0.45f);
	return colored_button(label, size, base, hover, active, ImVec4(1.0f, 0.62f, 0.63f, 1.0f));
}

bool ghost_button(const char *label, ImVec2 size)
{
	return colored_button(label, size, ImVec4(0, 0, 0, 0), col::surface_hi, col::surface_top, col::text);
}

void draw_icon(ImDrawList *dl, Icon icon, ImVec2 c, float size, ImU32 color)
{
	float r = size * 0.5f;
	float t = size < 20 ? 1.6f : size * 0.09f;
	if(t < 1.5f)
		t = 1.5f;
	switch(icon)
	{
		case Icon::Gear:
		{
			const int teeth = 8;
			float outer = r * 0.95f, inner = r * 0.70f;
			dl->PathClear();
			for(int i = 0; i < teeth; i++)
			{
				float a0 = (float)i / teeth * 2 * kPi;
				float step = 2 * kPi / teeth;
				float a[4] = {a0 - step * 0.16f, a0 + step * 0.16f, a0 + step * 0.34f, a0 + step * 0.66f};
				dl->PathLineTo(ImVec2(c.x + std::cos(a[0]) * outer, c.y + std::sin(a[0]) * outer));
				dl->PathLineTo(ImVec2(c.x + std::cos(a[1]) * outer, c.y + std::sin(a[1]) * outer));
				dl->PathLineTo(ImVec2(c.x + std::cos(a[2]) * inner, c.y + std::sin(a[2]) * inner));
				dl->PathLineTo(ImVec2(c.x + std::cos(a[3]) * inner, c.y + std::sin(a[3]) * inner));
			}
			dl->PathStroke(color, ImDrawFlags_Closed, t);
			dl->AddCircle(c, r * 0.30f, color, 0, t);
			break;
		}
		case Icon::Plus:
			dl->AddLine(ImVec2(c.x - r * 0.7f, c.y), ImVec2(c.x + r * 0.7f, c.y), color, t * 1.2f);
			dl->AddLine(ImVec2(c.x, c.y - r * 0.7f), ImVec2(c.x, c.y + r * 0.7f), color, t * 1.2f);
			break;
		case Icon::Back:
			dl->PathClear();
			dl->PathLineTo(ImVec2(c.x + r * 0.25f, c.y - r * 0.65f));
			dl->PathLineTo(ImVec2(c.x - r * 0.40f, c.y));
			dl->PathLineTo(ImVec2(c.x + r * 0.25f, c.y + r * 0.65f));
			dl->PathStroke(color, 0, t * 1.2f);
			break;
		case Icon::More:
			for(int i = -1; i <= 1; i++)
				dl->AddCircleFilled(ImVec2(c.x + i * r * 0.62f, c.y), r * 0.16f, color);
			break;
		case Icon::Close:
			dl->AddLine(ImVec2(c.x - r * 0.55f, c.y - r * 0.55f), ImVec2(c.x + r * 0.55f, c.y + r * 0.55f), color, t * 1.2f);
			dl->AddLine(ImVec2(c.x + r * 0.55f, c.y - r * 0.55f), ImVec2(c.x - r * 0.55f, c.y + r * 0.55f), color, t * 1.2f);
			break;
		case Icon::Controller:
		{
			ImVec2 a(c.x - r, c.y - r * 0.50f), b(c.x + r, c.y + r * 0.55f);
			dl->AddRect(a, b, color, r * 0.45f, 0, t);
			dl->AddLine(ImVec2(c.x - r * 0.62f, c.y), ImVec2(c.x - r * 0.28f, c.y), color, t);
			dl->AddLine(ImVec2(c.x - r * 0.45f, c.y - r * 0.17f), ImVec2(c.x - r * 0.45f, c.y + r * 0.17f), color, t);
			dl->AddCircleFilled(ImVec2(c.x + r * 0.36f, c.y + r * 0.10f), r * 0.09f, color);
			dl->AddCircleFilled(ImVec2(c.x + r * 0.58f, c.y - r * 0.10f), r * 0.09f, color);
			break;
		}
		case Icon::Keyboard:
		{
			ImVec2 a(c.x - r, c.y - r * 0.55f), b(c.x + r, c.y + r * 0.55f);
			dl->AddRect(a, b, color, r * 0.18f, 0, t);
			for(int row = 0; row < 2; row++)
				for(int k = 0; k < 4; k++)
					dl->AddCircleFilled(ImVec2(c.x - r * 0.6f + k * r * 0.4f, c.y - r * 0.22f + row * r * 0.26f), r * 0.07f, color);
			dl->AddLine(ImVec2(c.x - r * 0.45f, c.y + r * 0.32f), ImVec2(c.x + r * 0.45f, c.y + r * 0.32f), color, t);
			break;
		}
		case Icon::Globe:
			dl->AddCircle(c, r * 0.9f, color, 0, t);
			dl->AddEllipse(c, ImVec2(r * 0.42f, r * 0.9f), color, 0, 0, t);
			dl->AddLine(ImVec2(c.x - r * 0.9f, c.y), ImVec2(c.x + r * 0.9f, c.y), color, t);
			break;
		case Icon::Mic:
		case Icon::MicOff:
		{
			dl->AddRect(ImVec2(c.x - r * 0.28f, c.y - r * 0.9f), ImVec2(c.x + r * 0.28f, c.y + r * 0.15f), color, r * 0.28f, 0, t);
			dl->PathClear();
			dl->PathArcTo(ImVec2(c.x, c.y - r * 0.05f), r * 0.55f, 0.0f, kPi, 16);
			dl->PathStroke(color, 0, t);
			dl->AddLine(ImVec2(c.x, c.y + r * 0.5f), ImVec2(c.x, c.y + r * 0.9f), color, t);
			if(icon == Icon::MicOff)
				dl->AddLine(ImVec2(c.x - r * 0.8f, c.y - r * 0.8f), ImVec2(c.x + r * 0.8f, c.y + r * 0.8f), color, t * 1.3f);
			break;
		}
	}
}

void draw_console(ImDrawList *dl, ImVec2 pos, float height, bool ps5, ImU32 color)
{
	if(ps5)
	{
		// Upright console: two curved shells around a dark core
		float w = height * 0.52f;
		float cx = pos.x + w * 0.5f;
		ImU32 core = u32(col::bg);
		dl->AddRectFilled(ImVec2(cx - w * 0.5f, pos.y), ImVec2(cx - w * 0.14f, pos.y + height), color, w * 0.22f);
		dl->AddRectFilled(ImVec2(cx + w * 0.14f, pos.y), ImVec2(cx + w * 0.5f, pos.y + height), color, w * 0.22f);
		dl->AddRectFilled(ImVec2(cx - w * 0.2f, pos.y + height * 0.08f), ImVec2(cx + w * 0.2f, pos.y + height * 0.96f), core, w * 0.06f);
		dl->AddRectFilled(ImVec2(cx - w * 0.04f, pos.y + height * 0.14f), ImVec2(cx + w * 0.04f, pos.y + height * 0.9f), color, w * 0.04f);
	}
	else
	{
		// Flat console: two slabs with a gap
		float w = height * 1.15f;
		float top = pos.y + height * 0.2f;
		dl->AddRectFilled(ImVec2(pos.x + w * 0.08f, top), ImVec2(pos.x + w, top + height * 0.26f), color, height * 0.04f);
		dl->AddRectFilled(ImVec2(pos.x, top + height * 0.34f), ImVec2(pos.x + w * 0.92f, top + height * 0.6f), color, height * 0.04f);
	}
}

bool icon_button(const char *id, Icon icon, float size, const char *tooltip)
{
	if(size <= 0)
		size = dp(44);
	ImVec2 pos = ImGui::GetCursorScreenPos();
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, size * 0.5f);
	ImGui::PushID(id);
	bool pressed = ghost_button("##icon", ImVec2(size, size));
	ImGui::PopID();
	ImGui::PopStyleVar();
	bool hovered = ImGui::IsItemHovered();
	draw_icon(ImGui::GetWindowDrawList(), icon, ImVec2(pos.x + size * 0.5f, pos.y + size * 0.5f), size * 0.46f,
		u32(hovered ? col::text : col::text_dim));
	if(tooltip && hovered && ImGui::GetIO().MouseSource == ImGuiMouseSource_Mouse)
		ImGui::SetTooltip("%s", tooltip);
	return pressed;
}

bool toggle(const char *id, bool *value)
{
	float h = dp(26), w = dp(46);
	ImVec2 pos = ImGui::GetCursorScreenPos();
	bool pressed = ImGui::InvisibleButton(id, ImVec2(w, h), ImGuiButtonFlags_EnableNav);
	if(pressed)
		*value = !*value;
	ImDrawList *dl = ImGui::GetWindowDrawList();
	bool hovered = ImGui::IsItemHovered();
	ImVec4 track = *value ? (hovered ? col::accent_hi : col::accent) : (hovered ? col::border : col::surface_top);
	dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), u32(track), h * 0.5f);
	float knob_r = h * 0.5f - dp(3);
	float knob_x = *value ? pos.x + w - h * 0.5f : pos.x + h * 0.5f;
	dl->AddCircleFilled(ImVec2(knob_x, pos.y + h * 0.5f), knob_r, IM_COL32(255, 255, 255, 255));
	return pressed;
}

void badge(const char *text, const ImVec4 &color)
{
	ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 0.78f);
	ImVec2 text_size = ImGui::CalcTextSize(text);
	ImVec2 pad(dp(8), dp(3));
	ImVec2 pos = ImGui::GetCursorScreenPos();
	ImVec2 max(pos.x + text_size.x + pad.x * 2, pos.y + text_size.y + pad.y * 2);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	dl->AddRectFilled(pos, max, u32(color, 0.16f), (max.y - pos.y) * 0.5f);
	dl->AddText(ImVec2(pos.x + pad.x, pos.y + pad.y), u32(color), text);
	ImGui::Dummy(ImVec2(max.x - pos.x, max.y - pos.y));
	ImGui::PopFont();
}

void spinner(float radius, const ImVec4 &color)
{
	ImVec2 pos = ImGui::GetCursorScreenPos();
	ImVec2 c(pos.x + radius, pos.y + radius);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	float thickness = radius * 0.22f;
	dl->AddCircle(c, radius - thickness, u32(col::surface_top), 0, thickness);
	float start = (float)(ImGui::GetTime() * 5.0);
	dl->PathClear();
	dl->PathArcTo(c, radius - thickness, start, start + kPi * 0.9f, 24);
	dl->PathStroke(u32(color), 0, thickness);
	ImGui::Dummy(ImVec2(radius * 2, radius * 2));
}

bool pin_entry(const char *id, char *buf, size_t buf_size, int digits, bool focus)
{
	bool confirmed = false;
	size_t len = strlen(buf);
	ImGui::PushID(id);
	if(!g_prefer_onscreen_keys)
	{
		ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 1.5f);
		ImGui::SetNextItemWidth(-FLT_MIN);
		if(focus)
			ImGui::SetKeyboardFocusHere();
		size_t cap = (size_t)digits + 1 < buf_size ? (size_t)digits + 1 : buf_size;
		if(ImGui::InputText("##pin", buf, cap, ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsNoBlank))
			confirmed = (int)strlen(buf) == digits;
		ImGui::PopFont();
		// A pasted "1234 5678" or "1234-5678" would otherwise be cut short
		size_t out = 0;
		for(size_t i = 0; buf[i]; i++)
			if(buf[i] >= '0' && buf[i] <= '9')
				buf[out++] = buf[i];
		buf[out] = 0;
	}
	else
	{
		// The digits entered so far
		float box = dp(34), gap = dp(6);
		float total = digits * box + (digits - 1) * gap;
		float avail = ImGui::GetContentRegionAvail().x;
		if(total > avail)
		{
			box = (avail - (digits - 1) * gap) / digits;
			total = avail;
		}
		ImVec2 pos = ImGui::GetCursorScreenPos();
		pos.x += (avail - total) * 0.5f;
		ImDrawList *dl = ImGui::GetWindowDrawList();
		ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 1.3f);
		for(int i = 0; i < digits; i++)
		{
			ImVec2 a(pos.x + i * (box + gap), pos.y);
			ImVec2 b(a.x + box, a.y + box * 1.25f);
			bool current = (size_t)i == len;
			dl->AddRectFilled(a, b, u32(col::surface_hi), dp(7));
			if(current)
				dl->AddRect(a, b, u32(col::accent), dp(7), 0, dp(2));
			if((size_t)i < len)
			{
				char ch[2] = {buf[i], 0};
				ImVec2 ts = ImGui::CalcTextSize(ch);
				dl->AddText(ImVec2(a.x + (box - ts.x) * 0.5f, a.y + (box * 1.25f - ts.y) * 0.5f), u32(col::text), ch);
			}
		}
		ImGui::PopFont();
		ImGui::Dummy(ImVec2(avail, box * 1.25f + dp(8)));

		// Keypad
		static const char *keys[12] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "Del", "0", "OK"};
		float kw = dp(72), kh = dp(46);
		float grid = kw * 3 + ImGui::GetStyle().ItemSpacing.x * 2;
		if(grid > avail)
		{
			kw = (avail - ImGui::GetStyle().ItemSpacing.x * 2) / 3;
			grid = avail;
		}
		float left = ImGui::GetCursorPosX() + (avail - grid) * 0.5f;
		for(int i = 0; i < 12; i++)
		{
			if(i % 3 == 0)
				ImGui::SetCursorPosX(left);
			else
				ImGui::SameLine();
			bool is_ok = i == 11, is_del = i == 9;
			bool complete = (int)len == digits;
			bool pressed;
			if(is_ok)
			{
				ImGui::BeginDisabled(!complete);
				pressed = primary_button(keys[i], ImVec2(kw, kh));
				ImGui::EndDisabled();
			}
			else
				pressed = button(keys[i], ImVec2(kw, kh));
			if(focus && i == 0)
				ImGui::SetItemDefaultFocus();
			if(!pressed)
				continue;
			if(is_ok)
				confirmed = complete;
			else if(is_del)
			{
				if(len > 0)
					buf[--len] = 0;
			}
			else if((int)len < digits && len + 1 < buf_size)
			{
				buf[len++] = keys[i][0];
				buf[len] = 0;
			}
		}
		// A hardware keyboard still works
		// (by its keys: without a text field there is no text)
		for(int n = 0; n < 10; n++)
		{
			if((ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_0 + n), false) || ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_Keypad0 + n), false))
				&& (int)len < digits && len + 1 < buf_size)
			{
				buf[len++] = (char)('0' + n);
				buf[len] = 0;
			}
		}
		if(ImGui::IsKeyPressed(ImGuiKey_Backspace) && len > 0)
			buf[--len] = 0;
		if((ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) && (int)len == digits)
			confirmed = true;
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

bool begin_rows(const char *id)
{
	ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(dp(4), dp(10)));
	if(!ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_NoSavedSettings))
	{
		ImGui::PopStyleVar();
		return false;
	}
	ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthStretch, 0.58f);
	ImGui::TableSetupColumn("control", ImGuiTableColumnFlags_WidthStretch, 0.42f);
	return true;
}

void end_rows()
{
	ImGui::EndTable();
	ImGui::PopStyleVar();
}

void row(const char *label, const char *description)
{
	ImGui::TableNextRow();
	ImGui::TableNextColumn();
	ImGui::AlignTextToFramePadding();
	ImGui::PushTextWrapPos(0.0f);
	ImGui::TextUnformatted(label);
	ImGui::PopTextWrapPos();
	if(description && *description)
	{
		ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.86f);
		text_dim_wrapped(description);
		ImGui::PopFont();
	}
	ImGui::TableNextColumn();
	ImGui::SetNextItemWidth(-FLT_MIN);
}

bool begin_dialog(const char *title_text, float width, bool *open)
{
	const ImGuiViewport *vp = ImGui::GetMainViewport();
	float margin = dp(12);
	float w = dp(width);
	if(w > vp->WorkSize.x - margin * 2)
		w = vp->WorkSize.x - margin * 2;
	// On phones the keyboard covers the lower half of the screen
	bool top = is_mobile_platform();
	ImVec2 pos(vp->WorkPos.x + vp->WorkSize.x * 0.5f, top ? vp->WorkPos.y + margin : vp->WorkPos.y + vp->WorkSize.y * 0.5f);
	ImGui::SetNextWindowPos(pos, ImGuiCond_Always, ImVec2(0.5f, top ? 0.0f : 0.5f));
	ImGui::SetNextWindowSizeConstraints(ImVec2(w, 0), ImVec2(w, vp->WorkSize.y - margin * 2));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(24), dp(22)));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(16));
	ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, dp(16));
	if(!ImGui::IsPopupOpen(title_text))
		ImGui::OpenPopup(title_text);
	bool visible = ImGui::BeginPopupModal(title_text, open,
		ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
		ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
	ImGui::PopStyleVar(3);
	if(visible)
	{
		// Anything after "##" only identifies the dialog
		const char *end = strstr(title_text, "##");
		std::string shown = end ? std::string(title_text, end) : std::string(title_text);
		ImGui::PushTextWrapPos(0.0f);
		heading(shown.c_str());
		ImGui::PopTextWrapPos();
		ImGui::Dummy(ImVec2(0, dp(2)));
	}
	return visible;
}

void end_dialog()
{
	touch_scroll();
	ImGui::EndPopup();
}

void close_all_popups()
{
	ImGui::ClosePopupToLevel(0, true);
}

} // namespace fp::ui
