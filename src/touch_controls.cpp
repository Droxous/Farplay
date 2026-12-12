// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "touch_controls.h"

#include <imgui.h>

#include <cmath>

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

void TouchControls::layout(float width, float height, float inset_left, float inset_top, float inset_right, float inset_bottom)
{
	width_ = width;
	height_ = height;
	controls_.clear();
	float w = width - inset_left - inset_right;
	float h = height - inset_top - inset_bottom;
	if(w <= 0 || h <= 0)
		return;
	// One unit is a hundredth of the shorter side, so the layout fits any screen
	float u = (w < h ? w : h) / 100.0f * scale_;
	unit_ = u;

	auto round_button = [&](uint32_t button, float x, float y, float r, const char *label) {
		Control c;
		c.kind = Kind::Button;
		c.button = button;
		c.x = x;
		c.y = y;
		c.w = r;
		c.label = label;
		controls_.push_back(c);
	};
	auto rect_button = [&](Kind kind, uint32_t button, float x, float y, float bw, float bh, const char *label) {
		Control c;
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
	rect_button(Kind::Trigger, CHIAKI_CONTROLLER_ANALOG_BUTTON_L2, 14 * u, 8 * u, 20 * u, 10 * u, "L2");
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_L1, 37 * u, 8 * u, 20 * u, 10 * u, "L1");
	rect_button(Kind::Trigger, CHIAKI_CONTROLLER_ANALOG_BUTTON_R2, w - 14 * u, 8 * u, 20 * u, 10 * u, "R2");
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_R1, w - 37 * u, 8 * u, 20 * u, 10 * u, "R1");

	// Top centre: Create, app menu, Options
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_SHARE, w / 2 - 20 * u, 6 * u, 15 * u, 7 * u, "Create");
	rect_button(Kind::Menu, 0, w / 2, 6 * u, 15 * u, 7 * u, "Menu");
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_OPTIONS, w / 2 + 20 * u, 6 * u, 15 * u, 7 * u, "Options");

	// Bottom centre: L3, PS, touchpad click, R3
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_L3, w / 2 - 27 * u, h - 7 * u, 12 * u, 8 * u, "L3");
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_PS, w / 2 - 9 * u, h - 7 * u, 12 * u, 8 * u, "PS");
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_TOUCHPAD, w / 2 + 9 * u, h - 7 * u, 18 * u, 8 * u, "Touchpad");
	rect_button(Kind::Button, CHIAKI_CONTROLLER_BUTTON_R3, w / 2 + 27 * u, h - 7 * u, 12 * u, 8 * u, "R3");

	// Left hand: D-pad above, stick below and further in
	{
		Control c;
		c.kind = Kind::Dpad;
		c.x = 20 * u;
		c.y = h - 56 * u;
		c.w = 15 * u;
		controls_.push_back(c);
	}
	{
		Control c;
		c.kind = Kind::Stick;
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
}

int TouchControls::hit_test(float x, float y) const
{
	int best = -1;
	float best_distance = 0;
	for(size_t i = 0; i < controls_.size(); i++)
	{
		const Control &c = controls_[i];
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
	float a = opacity_;
	ImU32 fill = ImGui::GetColorU32(ImVec4(0.06f, 0.07f, 0.10f, 0.45f * a));
	ImU32 fill_active = ImGui::GetColorU32(ImVec4(0.25f, 0.55f, 1.0f, 0.75f * a));
	ImU32 line = ImGui::GetColorU32(ImVec4(1, 1, 1, 0.85f * a));
	ImU32 text = ImGui::GetColorU32(ImVec4(1, 1, 1, 0.95f * a));
	float u = unit_;
	float thickness = u * 0.45f < 1.5f ? 1.5f : u * 0.45f;
	ImFont *font = ImGui::GetFont();
	float font_size = 3.6f * u;

	for(size_t i = 0; i < controls_.size(); i++)
	{
		const Control &c = controls_[i];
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
