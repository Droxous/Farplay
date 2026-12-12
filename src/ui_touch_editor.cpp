// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// Arranging the on-screen controller: drag a control to move it, resize or hide it.
#include "app.h"
#include "ui.h"

#include <algorithm>

namespace fp {

using namespace ui;

void App::open_touch_editor()
{
	editor_touch_ = std::make_unique<TouchControls>();
	editor_touch_->set_visible(true);
	editor_touch_->set_editing(true);
	editor_touch_->set_placements(settings.touch_layout);
	editor_group_.clear();
	editor_dragging_ = false;
	editor_moved_ = false;
	editor_bar_min_ = editor_bar_max_ = ImVec2(0, 0);
	screen_ = Screen::TouchEditor;
}

void App::close_touch_editor()
{
	editor_touch_.reset();
	editor_dragging_ = false;
	if(settings_dirty_)
		save_settings();
	screen_ = Screen::Settings;
}

void App::touch_editor_changed()
{
	if(!editor_touch_)
		return;
	settings.touch_layout = editor_touch_->placements();
	apply_settings();
}

void App::draw_touch_editor()
{
	if(!editor_touch_)
	{
		screen_ = Screen::Settings;
		return;
	}
	draw_root_begin("touch_editor", false);
	ImGuiIO &io = ImGui::GetIO();
	ImDrawList *dl = ImGui::GetWindowDrawList();
	TouchControls &touch = *editor_touch_;

	// Over the game's picture when there is one, so the result can be judged
	bool over_video = session_ && video_ && video_->has_frame();
	dl->AddRectFilled(ImVec2(0, 0), io.DisplaySize, over_video ? IM_COL32(0, 0, 0, 120) : u32(col::bg));

	touch.set_scale((float)settings.touch_scale / 100.0f);
	touch.layout(io.DisplaySize.x, io.DisplaySize.y, safe_min_.x, safe_min_.y,
		io.DisplaySize.x - safe_max_.x, io.DisplaySize.y - safe_max_.y);

	// A control lying on the bar below is picked up rather than the bar pressed, so nothing
	// can get stuck underneath it
	ImVec2 mouse = io.MousePos;
	bool mouse_valid = ImGui::IsMousePosValid(&mouse);
	if(dialog_ == Dialog::None && mouse_valid && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
	{
		bool on_bar = mouse.x >= editor_bar_min_.x && mouse.x <= editor_bar_max_.x
			&& mouse.y >= editor_bar_min_.y && mouse.y <= editor_bar_max_.y;
		if(const char *group = touch.group_at(mouse.x, mouse.y))
		{
			editor_group_ = group;
			editor_dragging_ = true;
			editor_last_ = mouse;
		}
		else if(!on_bar)
			editor_group_.clear();
	}
	if(editor_dragging_)
	{
		if(ImGui::IsMouseDown(ImGuiMouseButton_Left) && !mouse_valid)
		{
			// The pointer left the window: wait for it to come back
		}
		else if(ImGui::IsMouseDown(ImGuiMouseButton_Left))
		{
			float dx = mouse.x - editor_last_.x, dy = mouse.y - editor_last_.y;
			if(dx != 0 || dy != 0)
			{
				touch.move_group(editor_group_, dx, dy);
				editor_moved_ = true;
			}
			editor_last_ = mouse;
		}
		else
		{
			editor_dragging_ = false;
			if(editor_moved_)
				touch_editor_changed();
			editor_moved_ = false;
		}
	}

	touch.draw(dl);
	SDL_FRect box;
	bool selected = !editor_group_.empty() && touch.group_bounds(editor_group_, box);
	if(selected)
	{
		float grow = dp(6);
		dl->AddRect(ImVec2(box.x - grow, box.y - grow), ImVec2(box.x + box.w + grow, box.y + box.h + grow),
			u32(col::accent_hi), dp(10), 0, dp(2));
	}

	// Out of the way while something is being dragged, so it can be put anywhere
	if(editor_dragging_)
	{
		draw_root_end();
		return;
	}

	float bar_w = std::min(dp(440), safe_max_.x - safe_min_.x - dp(24));
	ImVec2 centre((safe_min_.x + safe_max_.x) * 0.5f, (safe_min_.y + safe_max_.y) * 0.5f);
	ImGui::SetNextWindowPos(centre, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
	ImGui::SetNextWindowSize(ImVec2(bar_w, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(18), dp(16)));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(14));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
	ImGui::PushStyleColor(ImGuiCol_WindowBg, col::surface);
	bool open = ImGui::Begin("touch_editor_bar", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
		| ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
	ImGui::PopStyleColor();
	ImGui::PopStyleVar(3);
	if(open)
	{
		bool hidden = selected && touch.group_hidden(editor_group_);
		heading(selected ? TouchControls::group_name(editor_group_) : "Arrange the buttons");
		text_dim_wrapped(!selected ? "Touch a button and drag it to where you want it. Then make it larger or smaller, or hide it."
			: hidden ? "Hidden: it won't be shown while playing."
			: "Drag it to where you want it.");
		ImGui::Dummy(ImVec2(0, dp(4)));

		float gap = ImGui::GetStyle().ItemSpacing.x;
		float third = (ImGui::GetContentRegionAvail().x - gap * 2) / 3;
		bool changed = false;
		ImGui::BeginDisabled(!selected);
		if(ui::button("Smaller", ImVec2(third, dp(44))))
		{
			touch.scale_group(editor_group_, 1.0f / 1.1f);
			changed = true;
		}
		ImGui::SameLine();
		if(ui::button("Larger", ImVec2(third, dp(44))))
		{
			touch.scale_group(editor_group_, 1.1f);
			changed = true;
		}
		ImGui::SameLine();
		// Without the menu button there would be no obvious way back here
		ImGui::BeginDisabled(editor_group_ == "menu");
		if(ui::button(hidden ? "Show" : "Hide", ImVec2(third, dp(44))))
		{
			touch.set_group_hidden(editor_group_, !hidden);
			changed = true;
		}
		ImGui::EndDisabled();
		ImGui::EndDisabled();

		float half = (ImGui::GetContentRegionAvail().x - gap) / 2;
		// Everything within reach of one hand, as a starting point to adjust
		if(ui::button("For the left hand", ImVec2(half, dp(44))))
		{
			touch.set_placements(touch.one_handed_placements(false));
			editor_group_.clear();
			changed = true;
		}
		ImGui::SameLine();
		if(ui::button("For the right hand", ImVec2(half, dp(44))))
		{
			touch.set_placements(touch.one_handed_placements(true));
			editor_group_.clear();
			changed = true;
		}
		ImGui::BeginDisabled(touch.placements().empty());
		if(ui::button("Reset everything", ImVec2(half, dp(44))))
		{
			touch.set_placements({});
			changed = true;
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		bool done = primary_button("Done", ImVec2(half, dp(44)));

		editor_bar_min_ = ImGui::GetWindowPos();
		ImVec2 size = ImGui::GetWindowSize();
		editor_bar_max_ = ImVec2(editor_bar_min_.x + size.x, editor_bar_min_.y + size.y);
		if(changed)
			touch_editor_changed();
		ImGui::End();
		draw_root_end();
		if(done)
			close_touch_editor();
		return;
	}
	ImGui::End();
	draw_root_end();
}

} // namespace fp
