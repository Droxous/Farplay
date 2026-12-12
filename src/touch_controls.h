// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <chiaki/controller.h>

#include <SDL3/SDL.h>

#include <map>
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

		// Positions the controls for a window of the given size (in the units touches are reported in),
		// keeping clear of the given margins (notch, rounded corners, home indicator)
		void layout(float width, float height, float inset_left = 0, float inset_top = 0,
			float inset_right = 0, float inset_bottom = 0);
		// Handles SDL finger events. video_rect is where the picture is, for touchpad touches.
		// Returns true if the controller state changed.
		bool handle_event(const SDL_Event &event, const SDL_FRect &video_rect);
		const ChiakiControllerState &state() const { return state_; }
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

		std::vector<Control> controls_;
		std::map<SDL_FingerID, Finger> fingers_;
		ChiakiControllerState state_;
		float width_ = 0, height_ = 0;
		float unit_ = 1.0f;
		float scale_ = 1.0f;
		float opacity_ = 0.55f;
		bool ps5_touchpad_ = true;
		bool visible_ = false;
		bool menu_request_ = false;
};

} // namespace fp
