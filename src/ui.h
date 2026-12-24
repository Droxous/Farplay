// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <imgui.h>

#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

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
	inline constexpr ImVec4 surface{0.078f, 0.102f, 0.141f, 1.0f};
	inline constexpr ImVec4 surface_hi{0.129f, 0.165f, 0.220f, 1.0f};  // buttons and tiles
	inline constexpr ImVec4 surface_top{0.169f, 0.212f, 0.290f, 1.0f}; // under the pointer, or chosen
	inline constexpr ImVec4 border{1.0f, 1.0f, 1.0f, 0.08f};
	inline constexpr ImVec4 text{0.910f, 0.925f, 0.949f, 1.0f};
	inline constexpr ImVec4 text_dim{0.604f, 0.651f, 0.722f, 1.0f};
	inline constexpr ImVec4 faint{0.482f, 0.537f, 0.627f, 1.0f};
	inline constexpr ImVec4 white{1.0f, 1.0f, 1.0f, 1.0f};
	// The main button. White text on it is easy to read, also with the pointer on it.
	inline constexpr ImVec4 accent{0.153f, 0.400f, 0.871f, 1.0f};
	inline constexpr ImVec4 accent_hi{0.184f, 0.439f, 0.910f, 1.0f};
	inline constexpr ImVec4 accent_lo{0.122f, 0.333f, 0.745f, 1.0f};
	inline constexpr ImVec4 link{0.490f, 0.690f, 1.0f, 1.0f}; // blue text, icons and lines
	inline constexpr ImVec4 off{0.353f, 0.408f, 0.502f, 1.0f}; // a switch that is off
	inline constexpr ImVec4 good{0.235f, 0.796f, 0.498f, 1.0f};
	inline constexpr ImVec4 warn{0.961f, 0.722f, 0.294f, 1.0f};
	inline constexpr ImVec4 bad{0.941f, 0.341f, 0.357f, 1.0f};
	inline constexpr ImVec4 bad_soft{1.0f, 0.690f, 0.698f, 1.0f}; // red to be read
}

inline ImU32 u32(const ImVec4 &c, float alpha = 1.0f)
{
	return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, c.w * alpha));
}
// The same for something that can be switched off: paler then
inline ImU32 ink(const ImVec4 &c, float alpha = 1.0f)
{
	return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha));
}

// For the share of a stream that was smooth: from red to green
inline const ImVec4 &smooth_color(double share)
{
	return share > 0.9 ? col::good : share >= 0.75 ? col::link : share >= 0.5 ? col::warn : col::bad;
}

// Base style at 1x; call again whenever the scale changes
void apply_style(float scale);

// --- Text ---
void title(const char *text);    // large, bold
void heading(const char *text);  // medium, bold
void text_dim(const char *text);
void text_dim_wrapped(const char *text);
void text_small_wrapped(const char *text); // small and dim
void text_colored_wrapped(const ImVec4 &color, const char *text);
// Text cut with an ellipsis if it doesn't fit max_width
void text_ellipsis(const char *text, float max_width, const ImVec4 &color = col::text, bool bold = false, float size = 0);

// --- Drawing (positions in screen units, letter sizes in design units) ---
ImVec2 measure(const char *text, float size, bool bold = false, float wrap = 0);
void draw_text(ImDrawList *dl, ImVec2 pos, const char *text, float size, ImU32 color, bool bold = false, float wrap = 0);
void draw_text_centered(ImDrawList *dl, ImVec2 top_center, const char *text, float size, ImU32 color, bool bold = false);
// Cut with an ellipsis. Returns the width it took.
float draw_text_cut(ImDrawList *dl, ImVec2 pos, float max_width, const char *text, float size, ImU32 color, bool bold = false);
void draw_card(ImDrawList *dl, ImVec2 min, ImVec2 max, const ImVec4 &fill = col::surface, float round = 16);
// A soft round light: bright in the middle, nothing at the edge
void draw_glow(ImDrawList *dl, ImVec2 center, ImVec2 radius, const ImVec4 &color, float alpha);
// The background of the screens without a stream, with a wide light from above
void draw_backdrop(ImDrawList *dl, const ImVec4 &light = col::accent, float alpha = 0.10f);

enum class Icon
{
	None, Gear, Plus, Back, More, Close, Controller, Keyboard, Globe, Mic, MicOff,
	Play, Moon, Home, Camera, Record, Clip, Chart, Fit, FullScreen, MiniWindow, Power, House, Check, Next, Down,
	Search, Clock, Info, Screen, Sound, Touch, Layers, Network, Help, Warning, Person, Lock, Refresh, Trash
};
void draw_icon(ImDrawList *dl, Icon icon, ImVec2 center, float size, ImU32 color);
// An upright or a flat console. light: the colour of its lamp, alpha 0 for none.
void draw_console(ImDrawList *dl, ImVec2 pos, float height, bool ps5, const ImVec4 &light, float alpha = 1.0f);
float console_width(float height, bool ps5);
// A small round label with a dot or an icon. Returns its right edge.
float draw_chip(ImDrawList *dl, ImVec2 pos, const char *text, const ImVec4 &color, Icon icon = Icon::None);
// "Press this for that": one button of a controller and what it does. Returns where the next one goes.
enum class PadButton { Confirm, Cancel, Top, Options, Shoulders };
float draw_pad_hint(ImDrawList *dl, ImVec2 pos, PadButton button, const char *text);
// What the controller used last has printed on the buttons to confirm, to go back and at the
// top. Null: draw PlayStation's symbol.
extern const char *g_pad_letters[3];

// --- Buttons ---
bool primary_button(const char *label, ImVec2 size = ImVec2(0, 0));
bool button(const char *label, ImVec2 size = ImVec2(0, 0));
bool danger_button(const char *label, ImVec2 size = ImVec2(0, 0));
// No background until hovered
bool ghost_button(const char *label, ImVec2 size = ImVec2(0, 0));
enum class Look { Quiet, Main, Danger, Ghost };
// With an icon before the words. icon_color: another colour than the words have.
bool icon_text_button(const char *label, Icon icon, ImVec2 size, Look look = Look::Quiet, float text_size = 15.5f, const ImVec4 *icon_color = nullptr);
// Square button showing a drawn icon
bool icon_button(const char *id, Icon icon, float size = 0, const char *tooltip = nullptr, bool filled = false);
// Icon, name and state above each other
enum class TileState { Off, On, Alarm };
bool tile_button(const char *id, Icon icon, const char *name, const char *state, ImVec2 size, TileState look = TileState::Off);
// A card that is one button as a whole; draw its contents over it afterwards. lit: under the
// pointer or in focus.
bool card_button(const char *id, ImVec2 size, bool *lit = nullptr, const ImVec4 &fill = col::surface, float round = 16);

// --- Controls ---
// On/off switch. Returns true when flipped.
bool toggle(const char *id, bool *value);
constexpr float kToggleWidth = 46;
// A slider with its value beside it (shown, or the number and a percent sign)
bool slider(const char *id, int *value, int min, int max, const char *shown = nullptr);
// A drop-down list in the look of the other controls; end with ImGui::EndCombo()
bool begin_combo(const char *id, const char *preview, ImGuiComboFlags flags = 0);
// A few choices side by side. Returns true when another one was picked.
bool segments(const char *id, int *value, const std::vector<std::pair<int, const char *>> &options, ImVec2 size);
// Busy indicator; needs continuous redraws while visible
void spinner(float radius, const ImVec4 &color = col::link);
void draw_spinner(ImDrawList *dl, ImVec2 center, float radius, const ImVec4 &color = col::link);
// Number entry: a box for every digit, with a keypad below (or beside, when keypad_x is
// given) unless there is a keyboard. Returns true when Enter confirmed a complete entry.
bool pin_entry(const char *id, char *buf, size_t buf_size, int digits, bool focus, float keypad_x = 0);
// ...and whether its last digit was just entered on the keypad
bool pin_completed();
// Whether the code is entered with a keypad on the screen. That stays for as long as the dialog
// does, or what is typed on a keyboard in between would go nowhere. opened: it is a new dialog.
bool pin_keypad(bool opened = false);
// Drag anywhere in the current window to scroll it (touch screens)
void touch_scroll();

// --- Cards with rows: a name (and explanation) on the left, a control on the right ---
void begin_card(const char *id, const char *title = nullptr, const char *note = nullptr);
void end_card();
// A card that opens and closes. Returns whether it is open; call end_card() only then.
bool begin_folded_card(const char *id, const char *title, const char *state);
// Starts a row. The control that follows is width design units wide, at the right edge.
// The explanation goes to the help column, or below the name when that is touched.
void row(const char *label, const char *description = nullptr, float width = 230);
bool toggle_row(const char *label, const char *description, bool *value);
// A row that leads somewhere else, or does something. Returns true when pressed.
bool link_row(const char *label, const char *description, Icon icon = Icon::None, const ImVec4 &color = col::text, const char *state = nullptr);
// A line of text between the rows
void row_note(const char *text);
// Rows in narrow and wide places
extern bool g_help_column;   // there is one: explanations go there
struct HelpText { std::string title, text; };
extern HelpText g_help;      // what it shows: the row under the pointer or in focus

// --- Dialogs ---
// Centered modal: a heading, a middle that scrolls when it has to, and a fixed row of
// buttons. Returns true while open; call end_dialog() then.
bool begin_dialog(const char *title, float width);
// The cross in the corner was pressed
bool dialog_crossed();
// How high the middle can get without having to scroll
float dialog_room();
// Ends the middle; what follows stays at the bottom
void dialog_footer();
void end_dialog();
// Closes whatever popups are still open, for dialogs dismissed from outside
void close_all_popups();

// --- State ---
// A controller or the keyboard is steering, and the pointer isn't
bool navigating();
// Something above the screen has the input: a list that is open, a text field, a slider
bool input_taken();
// Only a list that is open
bool list_open();
// Once per frame. Alt and Square belong to menus this app doesn't have: left to themselves
// they take the selection away, and so would switching between "windows" with Ctrl+Tab.
void keep_selection();
// Moves the controller's focus to the item just made
void focus_last_item();
// ...or to the control of the next row
void focus_next_row();

} // namespace fp::ui
