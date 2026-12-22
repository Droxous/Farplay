// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "touch_controls.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace fp {

namespace {

constexpr float kStickGrabFactor = 1.7f; // sticks can be grabbed a bit outside their ring
constexpr float kHitSlop = 1.25f;        // buttons are easier to hit than they look

bool is_stick_or_dpad(TouchControls::Kind kind)
{
	return kind == TouchControls::Kind::Stick || kind == TouchControls::Kind::Dpad;
}

} // namespace

TouchControls::TouchControls()
{
	chiaki_controller_state_set_idle(&state_);
}

void TouchControls::set_visible(bool visible)
{
	if(visible_ == visible)
		return;
	visible_ = visible;
	reset();
}

void TouchControls::reset()
{
	fingers_.clear();
	chiaki_controller_state_set_idle(&state_);
	menu_request_ = false;
}

bool TouchControls::take_menu_request()
{
	bool r = menu_request_;
	menu_request_ = false;
	return r;
}

const std::vector<TouchControls::Group> &TouchControls::groups()
{
	static const std::vector<Group> list = {
		{"l2", "L2"}, {"l1", "L1"}, {"r2", "R2"}, {"r1", "R1"},
		{"create", "Create"}, {"menu", "Menu button"}, {"options", "Options"},
		{"l3", "L3"}, {"ps", "PS button"}, {"touchpad", "Touchpad button"}, {"r3", "R3"},
		{"dpad", "D-pad"}, {"lstick", "Left stick"}, {"face", "Face buttons"}, {"rstick", "Right stick"},
	};
	return list;
}

const char *TouchControls::group_name(const std::string &id)
{
	for(const Group &g : groups())
		if(id == g.id)
			return g.name;
	return "";
}

void TouchControls::set_placements(const std::map<std::string, TouchPlacement> &placements)
{
	placements_.clear();
	for(const auto &[id, placement] : placements)
	{
		// Only groups that exist, and nothing that would lock the user out of the menu
		if(!*group_name(id) || placement.is_default())
			continue;
		TouchPlacement p = placement;
		p.scale = SDL_clamp(p.scale, kTouchScaleMin, kTouchScaleMax);
		if(id == "menu")
			p.hidden = false;
		placements_[id] = p;
	}
	relayout();
}

void TouchControls::relayout()
{
	if(width_ > 0 && height_ > 0)
		layout(width_, height_, inset_[0], inset_[1], inset_[2], inset_[3]);
}

const char *TouchControls::group_at(float x, float y) const
{
	int index = hit_test(x, y);
	return index >= 0 ? controls_[index].group : nullptr;
}

bool TouchControls::group_bounds(const std::string &group, SDL_FRect &bounds) const
{
	bool found = false;
	float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
	for(const Control &c : controls_)
	{
		if(group != c.group)
			continue;
		float hw = c.round ? c.w : c.w / 2, hh = c.round ? c.w : c.h / 2;
		if(!found || c.x - hw < x0) x0 = c.x - hw;
		if(!found || c.y - hh < y0) y0 = c.y - hh;
		if(!found || c.x + hw > x1) x1 = c.x + hw;
		if(!found || c.y + hh > y1) y1 = c.y + hh;
		found = true;
	}
	bounds = SDL_FRect{x0, y0, x1 - x0, y1 - y0};
	return found;
}

void TouchControls::move_group(const std::string &group, float dx, float dy)
{
	auto found = base_bounds_.find(group);
	if(found == base_bounds_.end() || width_ <= 0 || height_ <= 0 || !std::isfinite(dx) || !std::isfinite(dy))
		return;
	// A copy: laying out again below makes the table anew. Moving doesn't change the size,
	// so the place it would have without an offset stays the same.
	const SDL_FRect base = found->second;
	TouchPlacement &p = placements_[group];
	// Start from where the group really is: a stored offset may reach past the screen's edge
	SDL_FRect now;
	if(group_bounds(group, now))
	{
		p.dx = (now.x - base.x) / width_;
		p.dy = (now.y - base.y) / height_;
	}
	p.dx += dx / width_;
	p.dy += dy / height_;
	relayout();
	if(group_bounds(group, now))
	{
		p.dx = (now.x - base.x) / width_;
		p.dy = (now.y - base.y) / height_;
	}
	if(p.is_default())
		placements_.erase(group);
}

void TouchControls::scale_group(const std::string &group, float factor)
{
	if(!*group_name(group) || !(factor > 0))
		return;
	TouchPlacement &p = placements_[group];
	p.scale = SDL_clamp(p.scale * factor, kTouchScaleMin, kTouchScaleMax);
	// Steps up and down again end exactly where they started
	if(std::fabs(p.scale - 1.0f) < 0.02f)
		p.scale = 1.0f;
	if(p.is_default())
		placements_.erase(group);
	relayout();
}

void TouchControls::set_group_hidden(const std::string &group, bool hidden)
{
	if(!*group_name(group) || group == "menu")
		return;
	TouchPlacement &p = placements_[group];
	p.hidden = hidden;
	if(p.is_default())
		placements_.erase(group);
	relayout();
}

bool TouchControls::group_hidden(const std::string &group) const
{
	auto it = placements_.find(group);
	return it != placements_.end() && it->second.hidden;
}

// The width the standard layout needs, in layout units
static const float kLayoutUnitsWide = 180.0f;

std::map<std::string, TouchPlacement> TouchControls::one_handed_placements(bool right_hand) const
{
	std::map<std::string, TouchPlacement> out;
	float w = width_ - inset_[0] - inset_[2];
	float h = height_ - inset_[1] - inset_[3];
	if(w <= 0 || h <= 0 || width_ <= 0 || height_ <= 0)
		return out;
	// A place on screen: a fraction of the width or height plus a number of layout units
	struct Spot { float ax, ox, ay, oy; };
	struct Move { const char *group; Spot from, to; };
	// Written for the right hand; the left hand gets the mirror image
	static const Move moves[] = {
		{"l2", {0, 14, 0, 8}, {1, -14, 0, 20}},
		{"l1", {0, 37, 0, 8}, {1, -37, 0, 20}},
		{"dpad", {0, 20, 1, -56}, {1, -60, 1, -56}},
		{"lstick", {0, 44, 1, -22}, {1, -74, 1, -22}},
		// The stick clicks go under their sticks...
		{"l3", {0.5f, -27, 1, -7}, {1, -74, 1, -4.5f}},
		{"r3", {0.5f, 27, 1, -7}, {1, -44, 1, -4.5f}},
		// ...and what was in their way moves to the corner the other hand holds
		{"ps", {0.5f, -9, 1, -7}, {0, 11, 1, -7}},
		{"touchpad", {0.5f, 9, 1, -7}, {0, 30, 1, -7}},
	};
	static const struct { const char *right, *left; } mirrored[] = {
		{"l2", "r2"}, {"l1", "r1"}, {"dpad", "face"}, {"lstick", "rstick"}, {"l3", "r3"}, {"r3", "l3"},
		{"ps", "ps"}, {"touchpad", "touchpad"},
	};
	for(size_t i = 0; i < sizeof(moves) / sizeof(moves[0]); i++)
	{
		const Move &m = moves[i];
		float from_x = m.from.ax * w + m.from.ox * unit_, to_x = m.to.ax * w + m.to.ox * unit_;
		float from_y = m.from.ay * h + m.from.oy * unit_, to_y = m.to.ay * h + m.to.oy * unit_;
		TouchPlacement p;
		p.dx = (to_x - from_x) / width_;
		p.dy = (to_y - from_y) / height_;
		if(!right_hand)
			p.dx = -p.dx;
		if(!p.is_default())
			out[right_hand ? mirrored[i].right : mirrored[i].left] = p;
	}
	return out;
}

void TouchControls::apply_placements()
{
	base_bounds_.clear();
	for(const Group &g : groups())
	{
		SDL_FRect box;
		if(!group_bounds(g.id, box))
			continue;
		TouchPlacement p;
		if(auto it = placements_.find(g.id); it != placements_.end())
			p = it->second;
		float cx = box.x + box.w / 2, cy = box.y + box.h / 2;
		box = SDL_FRect{cx - box.w * p.scale / 2, cy - box.h * p.scale / 2, box.w * p.scale, box.h * p.scale};
		base_bounds_[g.id] = box;
		// Wherever it was put, on whatever screen that was: it stays reachable on this one
		float ox = p.dx * width_, oy = p.dy * height_;
		ox = box.w >= width_ ? width_ / 2 - cx : SDL_clamp(ox, -box.x, width_ - box.x - box.w);
		oy = box.h >= height_ ? height_ / 2 - cy : SDL_clamp(oy, -box.y, height_ - box.y - box.h);
		for(Control &c : controls_)
		{
			if(std::strcmp(c.group, g.id) != 0)
				continue;
			c.x = cx + (c.x - cx) * p.scale + ox;
			c.y = cy + (c.y - cy) * p.scale + oy;
			c.w *= p.scale;
			c.h *= p.scale;
			c.scale = p.scale;
			c.hidden = p.hidden;
		}
	}
}

void TouchControls::layout(float width, float height, float inset_left, float inset_top, float inset_right, float inset_bottom)
{
	width_ = width;
	height_ = height;
	inset_[0] = inset_left;
	inset_[1] = inset_top;
	inset_[2] = inset_right;
	inset_[3] = inset_bottom;
	controls_.clear();
	float w = width - inset_left - inset_right;
	float h = height - inset_top - inset_bottom;
	if(w <= 0 || h <= 0)
		return;
	// One unit is a hundredth of the shorter side, so the layout fits any screen. The rows along the top and
	// bottom need 180 units side by side, which a tablet's squarer screen doesn't have: smaller units there.
	float u = (w < h ? w : h) / 100.0f;
	if(u > w / kLayoutUnitsWide)
		u = w / kLayoutUnitsWide;
	u *= scale_;
	unit_ = u;

	auto round_button = [&](uint32_t button, float x, float y, float r, const char *label) {
		Control c;
		c.group = "face";
		c.kind = Kind::Button;
		c.button = button;
		c.x = x;
		c.y = y;
		c.w = r;
		c.label = label;
		controls_.push_back(c);
	};
	auto rect_button = [&](Kind kind, uint32_t button, float x, float y, float bw, float bh, const char *label, const char *group) {
		Control c;
		c.group = group;
		c.kind = kind;
		c.button = button;
		c.x = x;
		c.y = y;
		c.w = bw;
		c.h = bh;
		c.round = false;
		c.label = label;
		controls_.push_back(c);
	};

	// Shoulder buttons along the top corners
	rect_button(Kind::Trigger, CHIAKI_CONTROLLER_ANALOG_BUTTON_L2, 14 * u, 8 * u, 20 * u, 10 * u, "L2", "l2");
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_L1, 37 * u, 8 * u, 20 * u, 10 * u, "L1", "l1");
	rect_button(Kind::Trigger, CHIAKI_CONTROLLER_ANALOG_BUTTON_R2, w - 14 * u, 8 * u, 20 * u, 10 * u, "R2", "r2");
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_R1, w - 37 * u, 8 * u, 20 * u, 10 * u, "R1", "r1");

	// Top centre: Create, app menu, Options
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_SHARE, w / 2 - 20 * u, 6 * u, 15 * u, 7 * u, "Create", "create");
	rect_button(Kind::Menu, 0, w / 2, 6 * u, 15 * u, 7 * u, "Menu", "menu");
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_OPTIONS, w / 2 + 20 * u, 6 * u, 15 * u, 7 * u, "Options", "options");

	// Bottom centre: L3, PS, touchpad click, R3
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_L3, w / 2 - 27 * u, h - 7 * u, 12 * u, 8 * u, "L3", "l3");
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_PS, w / 2 - 9 * u, h - 7 * u, 12 * u, 8 * u, "PS", "ps");
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_TOUCHPAD, w / 2 + 9 * u, h - 7 * u, 18 * u, 8 * u, "Touchpad", "touchpad");
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_R3, w / 2 + 27 * u, h - 7 * u, 12 * u, 8 * u, "R3", "r3");

	// Left hand: D-pad above, stick below and further in
	{
		Control c;
		c.kind = Kind::Dpad;
		c.group = "dpad";
		c.x = 20 * u;
		c.y = h - 56 * u;
		c.w = 15 * u;
		controls_.push_back(c);
	}
	{
		Control c;
		c.kind = Kind::Stick;
		c.group = "lstick";
		c.x = 44 * u;
		c.y = h - 22 * u;
		c.w = 13 * u;
		controls_.push_back(c);
	}

	// Right hand: face buttons above, stick below and further in
	float fx = w - 20 * u, fy = h - 56 * u, fo = 10.5f * u, fr = 6.5f * u;
	round_button(CHIAKI_CONTROLLER_BUTTON_PYRAMID, fx, fy - fo, fr, "triangle");
	round_button(CHIAKI_CONTROLLER_BUTTON_MOON, fx + fo, fy, fr, "circle");
	round_button(CHIAKI_CONTROLLER_BUTTON_CROSS, fx, fy + fo, fr, "cross");
	round_button(CHIAKI_CONTROLLER_BUTTON_BOX, fx - fo, fy, fr, "square");
	{
		Control c;
		c.kind = Kind::Stick;
		c.group = "rstick";
		c.right_stick = true;
		c.x = w - 44 * u;
		c.y = h - 22 * u;
		c.w = 13 * u;
		controls_.push_back(c);
	}

	// Everything above was placed inside the safe area; move it to where that is on screen
	for(Control &c : controls_)
	{
		c.x += inset_left;
		c.y += inset_top;
	}
	apply_placements();
}

int TouchControls::hit_test(float x, float y) const
{
	int best = -1;
	float best_distance = 0;
	for(size_t i = 0; i < controls_.size(); i++)
	{
		const Control &c = controls_[i];
		if(c.hidden && !editing_)
			continue;
		float dx = x - c.x, dy = y - c.y;
		bool inside;
		if(c.round)
		{
			float r = c.w * (c.kind == Kind::Stick ? kStickGrabFactor : kHitSlop);
			inside = dx * dx + dy * dy <= r * r;
		}
		else
			inside = std::fabs(dx) <= c.w / 2 * kHitSlop && std::fabs(dy) <= c.h / 2 * kHitSlop;
		if(!inside)
			continue;
		float distance = dx * dx + dy * dy;
		if(best < 0 || distance < best_distance)
		{
			best = (int)i;
			best_distance = distance;
		}
	}
	return best;
}

void TouchControls::rebuild_state()
{
	// Touchpad touches live in state_ across rebuilds; everything else is derived from the fingers
	state_.buttons = 0;
	state_.l2_state = state_.r2_state = 0;
	state_.left_x = state_.left_y = state_.right_x = state_.right_y = 0;
	for(const auto &[id, finger] : fingers_)
	{
		if(finger.control < 0 || finger.control >= (int)controls_.size())
			continue;
		const Control &c = controls_[finger.control];
		switch(c.kind)
		{
			case Kind::Button:
				state_.buttons |= c.button;
				break;
			case Kind::Trigger:
				if(c.button == CHIAKI_CONTROLLER_ANALOG_BUTTON_L2)
					state_.l2_state = 0xff;
				else
					state_.r2_state = 0xff;
				break;
			case Kind::Dpad:
			{
				float dx = finger.x - c.x, dy = finger.y - c.y;
				float dead = c.w * 0.25f;
				if(dx * dx + dy * dy < dead * dead)
					break;
				// Eight directions: diagonals press two buttons
				float angle = std::atan2(dy, dx);
				const float pi = 3.14159265f;
				int sector = (int)std::floor((angle + pi / 8) / (pi / 4));
				sector = ((sector % 8) + 8) % 8; // 0 = right, going clockwise on screen
				static const uint32_t sectors[8] = {
					CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT,
					CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT | CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN,
					CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN,
					CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN | CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT,
					CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT,
					CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT | CHIAKI_CONTROLLER_BUTTON_DPAD_UP,
					CHIAKI_CONTROLLER_BUTTON_DPAD_UP,
					CHIAKI_CONTROLLER_BUTTON_DPAD_UP | CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT,
				};
				state_.buttons |= sectors[sector];
				break;
			}
			case Kind::Stick:
			{
				float dx = (finger.x - c.x) / c.w, dy = (finger.y - c.y) / c.w;
				float magnitude = std::sqrt(dx * dx + dy * dy);
				if(magnitude > 1.0f)
				{
					dx /= magnitude;
					dy /= magnitude;
				}
				int16_t sx = (int16_t)(dx * 32767.0f), sy = (int16_t)(dy * 32767.0f);
				if(c.right_stick)
				{
					state_.right_x = sx;
					state_.right_y = sy;
				}
				else
				{
					state_.left_x = sx;
					state_.left_y = sy;
				}
				break;
			}
			case Kind::Menu:
				break;
		}
	}
}

bool TouchControls::occupied_by(SDL_FingerID id, float x, float y) const
{
	if(!visible_)
		return false;
	// A thumb on a stick wanders off it and still holds it
	auto known = fingers_.find(id);
	return known != fingers_.end() ? known->second.control >= 0 : hit_test(x * width_, y * height_) >= 0;
}

bool TouchControls::handle_event(const SDL_Event &event, const SDL_FRect &video_rect)
{
	if(!visible_)
		return false;
	if(event.type != SDL_EVENT_FINGER_DOWN && event.type != SDL_EVENT_FINGER_MOTION
		&& event.type != SDL_EVENT_FINGER_UP && event.type != SDL_EVENT_FINGER_CANCELED)
		return false;

	float x = event.tfinger.x * width_;
	float y = event.tfinger.y * height_;
	SDL_FingerID id = event.tfinger.fingerID;
	float max_x = ps5_touchpad_ ? 1919.0f : 1920.0f;
	float max_y = ps5_touchpad_ ? 1079.0f : 942.0f;
	auto touchpad_pos = [&](uint16_t &tx, uint16_t &ty) {
		float nx = video_rect.w > 0 ? (x - video_rect.x) / video_rect.w : 0;
		float ny = video_rect.h > 0 ? (y - video_rect.y) / video_rect.h : 0;
		tx = (uint16_t)(SDL_clamp(nx, 0.0f, 1.0f) * max_x);
		ty = (uint16_t)(SDL_clamp(ny, 0.0f, 1.0f) * max_y);
	};

	if(event.type == SDL_EVENT_FINGER_DOWN)
	{
		Finger finger;
		finger.x = x;
		finger.y = y;
		finger.control = hit_test(x, y);
		if(finger.control >= 0 && is_stick_or_dpad(controls_[finger.control].kind))
		{
			// A stick or the D-pad follows one finger only
			for(const auto &[other_id, other] : fingers_)
				if(other.control == finger.control)
					return false;
		}
		if(finger.control >= 0 && controls_[finger.control].kind == Kind::Menu)
			menu_request_ = true;
		if(finger.control < 0)
		{
			uint16_t tx, ty;
			touchpad_pos(tx, ty);
			finger.touch_id = chiaki_controller_state_start_touch(&state_, tx, ty);
		}
		fingers_[id] = finger;
		rebuild_state();
		return true;
	}

	auto it = fingers_.find(id);
	if(it == fingers_.end())
		return false;
	Finger &finger = it->second;

	if(event.type == SDL_EVENT_FINGER_MOTION)
	{
		finger.x = x;
		finger.y = y;
		if(finger.control < 0)
		{
			if(finger.touch_id < 0)
				return false;
			uint16_t tx, ty;
			touchpad_pos(tx, ty);
			chiaki_controller_state_set_touch_pos(&state_, (uint8_t)finger.touch_id, tx, ty);
			return true;
		}
		Kind kind = controls_[finger.control].kind;
		if(kind == Kind::Button || kind == Kind::Trigger)
		{
			// Sliding from one button onto a neighbour presses the neighbour
			int now = hit_test(x, y);
			if(now >= 0 && now != finger.control
				&& (controls_[now].kind == Kind::Button || controls_[now].kind == Kind::Trigger))
				finger.control = now;
		}
		rebuild_state();
		return true;
	}

	// Up or cancelled
	if(finger.control < 0 && finger.touch_id >= 0)
		chiaki_controller_state_stop_touch(&state_, (uint8_t)finger.touch_id);
	fingers_.erase(it);
	rebuild_state();
	return true;
}

void TouchControls::draw(ImDrawList *dl) const
{
	if(!visible_ || !dl)
		return;
	ImFont *font = ImGui::GetFont();

	for(size_t i = 0; i < controls_.size(); i++)
	{
		const Control &c = controls_[i];
		if(c.hidden && !editing_)
			continue;
		// While arranging, everything is clearly visible and what is hidden is faint
		float a = editing_ ? (c.hidden ? 0.28f : 0.9f) : opacity_;
		ImU32 fill = ImGui::GetColorU32(ImVec4(0.06f, 0.07f, 0.10f, 0.45f * a));
		ImU32 fill_active = ImGui::GetColorU32(ImVec4(0.25f, 0.55f, 1.0f, 0.75f * a));
		ImU32 line = ImGui::GetColorU32(ImVec4(1, 1, 1, 0.85f * a));
		ImU32 text = ImGui::GetColorU32(ImVec4(1, 1, 1, 0.95f * a));
		float u = unit_ * c.scale;
		float thickness = u * 0.45f < 1.5f ? 1.5f : u * 0.45f;
		float font_size = 3.6f * u;
		const Finger *held = nullptr;
		for(const auto &[id, finger] : fingers_)
			if(finger.control == (int)i)
				held = &finger;
		ImVec2 centre(c.x, c.y);

		switch(c.kind)
		{
			case Kind::Stick:
			{
				dl->AddCircleFilled(centre, c.w, fill, 48);
				dl->AddCircle(centre, c.w, line, 48, thickness);
				ImVec2 knob = centre;
				if(held)
				{
					float dx = held->x - c.x, dy = held->y - c.y;
					float magnitude = std::sqrt(dx * dx + dy * dy);
					if(magnitude > c.w)
					{
						dx *= c.w / magnitude;
						dy *= c.w / magnitude;
					}
					knob = ImVec2(c.x + dx, c.y + dy);
				}
				dl->AddCircleFilled(knob, c.w * 0.5f, held ? fill_active : line, 32);
				break;
			}
			case Kind::Dpad:
			{
				float arm = c.w, half = c.w * 0.33f;
				struct Dir { uint32_t button; float dx, dy; };
				static const Dir dirs[4] = {
					{CHIAKI_CONTROLLER_BUTTON_DPAD_UP, 0, -1},
					{CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN, 0, 1},
					{CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT, -1, 0},
					{CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT, 1, 0},
				};
				for(const Dir &d : dirs)
				{
					ImVec2 p0, p1;
					if(d.dx == 0)
					{
						p0 = ImVec2(c.x - half, d.dy < 0 ? c.y - arm : c.y + half);
						p1 = ImVec2(c.x + half, d.dy < 0 ? c.y - half : c.y + arm);
					}
					else
					{
						p0 = ImVec2(d.dx < 0 ? c.x - arm : c.x + half, c.y - half);
						p1 = ImVec2(d.dx < 0 ? c.x - half : c.x + arm, c.y + half);
					}
					bool active = held && (state_.buttons & d.button);
					dl->AddRectFilled(p0, p1, active ? fill_active : fill, u);
					dl->AddRect(p0, p1, line, u, 0, thickness);
					// Arrow head
					ImVec2 tip(c.x + d.dx * arm * 0.82f, c.y + d.dy * arm * 0.82f);
					ImVec2 base(c.x + d.dx * arm * 0.58f, c.y + d.dy * arm * 0.58f);
					ImVec2 side(d.dy * half * 0.45f, d.dx * half * 0.45f);
					dl->AddTriangleFilled(tip, ImVec2(base.x + side.x, base.y + side.y), ImVec2(base.x - side.x, base.y - side.y), text);
				}
				break;
			}
			default:
			{
				bool active = held != nullptr;
				if(c.round)
				{
					dl->AddCircleFilled(centre, c.w, active ? fill_active : fill, 40);
					dl->AddCircle(centre, c.w, line, 40, thickness);
					// PlayStation face symbols, drawn rather than typed
					float s = c.w * 0.45f;
					float t = thickness * 1.2f;
					switch(c.button)
					{
						case CHIAKI_CONTROLLER_BUTTON_CROSS:
							dl->AddLine(ImVec2(c.x - s, c.y - s), ImVec2(c.x + s, c.y + s), ImGui::GetColorU32(ImVec4(0.55f, 0.70f, 1.0f, a)), t);
							dl->AddLine(ImVec2(c.x - s, c.y + s), ImVec2(c.x + s, c.y - s), ImGui::GetColorU32(ImVec4(0.55f, 0.70f, 1.0f, a)), t);
							break;
						case CHIAKI_CONTROLLER_BUTTON_MOON:
							dl->AddCircle(centre, s * 1.1f, ImGui::GetColorU32(ImVec4(1.0f, 0.45f, 0.45f, a)), 32, t);
							break;
						case CHIAKI_CONTROLLER_BUTTON_BOX:
							dl->AddRect(ImVec2(c.x - s, c.y - s), ImVec2(c.x + s, c.y + s), ImGui::GetColorU32(ImVec4(1.0f, 0.55f, 0.85f, a)), 0, 0, t);
							break;
						case CHIAKI_CONTROLLER_BUTTON_PYRAMID:
							dl->AddTriangle(ImVec2(c.x, c.y - s * 1.15f), ImVec2(c.x + s * 1.15f, c.y + s * 0.85f), ImVec2(c.x - s * 1.15f, c.y + s * 0.85f),
								ImGui::GetColorU32(ImVec4(0.40f, 0.90f, 0.70f, a)), t);
							break;
						default:
							break;
					}
				}
				else
				{
					ImVec2 p0(c.x - c.w / 2, c.y - c.h / 2), p1(c.x + c.w / 2, c.y + c.h / 2);
					dl->AddRectFilled(p0, p1, active ? fill_active : fill, c.h / 2);
					dl->AddRect(p0, p1, line, c.h / 2, 0, thickness);
					ImVec2 size = font->CalcTextSizeA(font_size, 10000.0f, 0.0f, c.label);
					dl->AddText(font, font_size, ImVec2(c.x - size.x / 2, c.y - size.y / 2), text, c.label);
				}
				break;
			}
		}
	}
}

} // namespace fp
