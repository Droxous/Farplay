// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <imgui.h>

#include <cstddef>
#include <string>

// Look and feel shared by all screens.
namespace fp::ui {

// Multiplier from design units to ImGui units on the current display
extern float g_scale;
extern ImFont *g_font_regular;
extern ImFont *g_font_bold;
// The last input came from a controller or a touch screen rather than a keyboard
extern bool g_prefer_onscreen_keys;

inline float dp(float v) { return (float)(int)(v * g_scale + 0.5f); }

namespace col {
	inline constexpr ImVec4 bg{0.043f, 0.055f, 0.078f, 1.0f};
	inline constexpr ImVec4 surface{0.082f, 0.102f, 0.137f, 1.0f};
	inline constexpr ImVec4 surface_hi{0.114f, 0.141f, 0.188f, 1.0f};
	inline constexpr ImVec4 surface_top{0.153f, 0.188f, 0.247f, 1.0f};
	inline constexpr ImVec4 border{0.165f, 0.200f, 0.259f, 1.0f};
	inline constexpr ImVec4 text{0.910f, 0.925f, 0.949f, 1.0f};
	inline constexpr ImVec4 text_dim{0.549f, 0.592f, 0.659f, 1.0f};
	inline constexpr ImVec4 accent{0.184f, 0.482f, 0.965f, 1.0f};
	inline constexpr ImVec4 accent_hi{0.290f, 0.561f, 1.0f, 1.0f};
	inline constexpr ImVec4 accent_lo{0.122f, 0.400f, 0.847f, 1.0f};
	inline constexpr ImVec4 good{0.235f, 0.796f, 0.498f, 1.0f};
	inline constexpr ImVec4 warn{0.961f, 0.722f, 0.294f, 1.0f};
	inline constexpr ImVec4 bad{0.941f, 0.341f, 0.357f, 1.0f};
}

inline ImU32 u32(const ImVec4 &c, float alpha = 1.0f)
{
	return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, c.w * alpha));
}

// Base style at 1x; call again whenever the scale changes
void apply_style(float scale);

// --- Text ---
void title(const char *text);    // large, bold
void heading(const char *text);  // medium, bold
void text_dim(const char *text);
void text_dim_wrapped(const char *text);
void text_colored_wrapped(const ImVec4 &color, const char *text);
// Text cut with an ellipsis if it doesn't fit max_width
void text_ellipsis(const char *text, float max_width, const ImVec4 &color = col::text, bool bold = false, float size = 0);

// --- Buttons ---
bool primary_button(const char *label, ImVec2 size = ImVec2(0, 0));
bool button(const char *label, ImVec2 size = ImVec2(0, 0));
bool danger_button(const char *label, ImVec2 size = ImVec2(0, 0));
// No background until hovered
bool ghost_button(const char *label, ImVec2 size = ImVec2(0, 0));

enum class Icon { Gear, Plus, Back, More, Close, Controller, Keyboard, Globe, Mic, MicOff };
// Square button showing a drawn icon
bool icon_button(const char *id, Icon icon, float size = 0, const char *tooltip = nullptr);
void draw_icon(ImDrawList *dl, Icon icon, ImVec2 center, float size, ImU32 color);
void draw_console(ImDrawList *dl, ImVec2 pos, float height, bool ps5, ImU32 color);

// --- Controls ---
// On/off switch. Returns true when flipped.
bool toggle(const char *id, bool *value);
// Small rounded label, e.g. a console's state
void badge(const char *text, const ImVec4 &color);
// Busy indicator; needs continuous redraws while visible
void spinner(float radius, const ImVec4 &color = col::accent);
// Number entry for PINs: a text field with a keyboard, an on-screen keypad otherwise.
// Returns true when the user confirmed a complete entry.
bool pin_entry(const char *id, char *buf, size_t buf_size, int digits, bool focus);
// Drag anywhere in the current window to scroll it (touch screens)
void touch_scroll();

// --- Settings rows: label (and explanation) on the left, control on the right ---
bool begin_rows(const char *id);
void end_rows();
void row(const char *label, const char *description = nullptr);

// --- Dialogs ---
// Centered modal. Returns true while open; call end_dialog() then.
bool begin_dialog(const char *title, float width, bool *open = nullptr);
void end_dialog();
// Closes whatever popups are still open, for dialogs dismissed from outside
void close_all_popups();

} // namespace fp::ui
