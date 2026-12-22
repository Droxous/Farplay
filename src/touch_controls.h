// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "settings.h"

#include <chiaki/controller.h>

#include <SDL3/SDL.h>

#include <map>
#include <string>
#include <vector>

struct ImDrawList;

namespace fp {

// On-screen controller for touch screens. Touches that land outside every
// control act on the console's touchpad instead.
class TouchControls
{
	public:
		TouchControls();

		void set_scale(float scale) { scale_ = scale; }
		void set_opacity(float opacity) { opacity_ = opacity; }
		void set_ps5_touchpad(bool ps5) { ps5_touchpad_ = ps5; }
		void set_visible(bool visible);
		bool visible() const { return visible_; }

		// --- Arranging the controls ---
		// Controls are moved, resized and hidden in groups: every control is a group of its
		// own, except the four face buttons, which stay together.
		struct Group
		{
			const char *id;
			const char *name;
		};
		static const std::vector<Group> &groups();
		static const char *group_name(const std::string &id);
		void set_placements(const std::map<std::string, TouchPlacement> &placements);
		const std::map<std::string, TouchPlacement> &placements() const { return placements_; }
		// While editing, hidden controls are shown faintly and can be picked up
		void set_editing(bool editing) { editing_ = editing; }
		// Group of the control at a point, or nullptr
		const char *group_at(float x, float y) const;
		// Where a group is on screen after the last layout(); false if there is no such group
		bool group_bounds(const std::string &group, SDL_FRect &bounds) const;
		// Moves a group by a distance on screen, as far as the screen's edges allow
		void move_group(const std::string &group, float dx, float dy);
		void scale_group(const std::string &group, float factor);
		// The menu button can't be hidden
		void set_group_hidden(const std::string &group, bool hidden);
		bool group_hidden(const std::string &group) const;
		// An arrangement for playing with one hand: sticks, D-pad, face buttons and shoulder
		// buttons all on one side of the screen. Needs a layout() before it.
		std::map<std::string, TouchPlacement> one_handed_placements(bool right_hand) const;

		// Positions the controls for a window of the given size (in the units touches are reported in),
		// keeping clear of the given margins (notch, rounded corners, home indicator)
		void layout(float width, float height, float inset_left = 0, float inset_top = 0,
			float inset_right = 0, float inset_bottom = 0);
		// Handles SDL finger events. video_rect is where the picture is, for touchpad touches.
		// Returns true if the controller state changed.
		bool handle_event(const SDL_Event &event, const SDL_FRect &video_rect);
		const ChiakiControllerState &state() const { return state_; }
		// Whether a finger holds a control, or would if it has just come down there. The place
		// is a share of the window, as in SDL's events.
		bool occupied_by(SDL_FingerID id, float x, float y) const;
		// True once after the menu button was tapped
		bool take_menu_request();
		void reset();
		void draw(ImDrawList *draw_list) const;

		// --- exposed for tests ---
		enum class Kind { Button, Trigger, Dpad, Stick, Menu };
		struct Control
		{
			Kind kind = Kind::Button;
			uint32_t button = 0; // ChiakiControllerButton, or the analog button for triggers
			bool right_stick = false;
			float x = 0, y = 0;  // centre
			float w = 0, h = 0;  // size for rectangles; w is the radius for round ones
			bool round = true;
			const char *label = "";
			const char *group = "";
			float scale = 1.0f;  // of its group, for line widths and text
			bool hidden = false;
		};
		const std::vector<Control> &controls() const { return controls_; }
		// Index of the control at a point, or -1
		int hit_test(float x, float y) const;

	private:
		struct Finger
		{
			int control = -1;      // control it holds, or -1 when it is on the touchpad
			int8_t touch_id = -1;  // touchpad touch id
			float x = 0, y = 0;
		};

		void rebuild_state();
		void apply_placements();
		void relayout();

		std::vector<Control> controls_;
		std::map<SDL_FingerID, Finger> fingers_;
		ChiakiControllerState state_;
		std::map<std::string, TouchPlacement> placements_;
		// Each group's place before it was moved (but after resizing), for keeping it on screen
		std::map<std::string, SDL_FRect> base_bounds_;
		bool editing_ = false;
		float inset_[4]{};
		float width_ = 0, height_ = 0;
		float unit_ = 1.0f;
		float scale_ = 1.0f;
		float opacity_ = 0.55f;
		bool ps5_touchpad_ = true;
		bool visible_ = false;
		bool menu_request_ = false;
};

} // namespace fp
