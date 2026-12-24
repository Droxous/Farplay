// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "app.h"
#include "report_files.h"
#include "ui.h"
#include "util.h"

#include <algorithm>
#include <cmath>
#include <functional>

namespace fp {

using namespace ui;

namespace {

std::string percent(double share, bool fine = false)
{
	char text[24];
	SDL_snprintf(text, sizeof(text), fine ? "%.1f %%" : "%.0f %%", share * 100.0);
	return text;
}

// How much of the time a stream was smooth, as a bar that is full at all of it
void meter(ImDrawList *dl, ImVec2 pos, float width, float height, double share)
{
	const float round = height * 0.5f;
	dl->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), u32(col::surface_top), round);
	const float filled = std::max(height, width * (float)std::clamp(share, 0.0, 1.0));
	dl->AddRectFilled(pos, ImVec2(pos.x + filled, pos.y + height), u32(smooth_color(share)), round);
}

std::string ping_text(double ms)
{
	char text[32] = "ping not known";
	if(ms > 0)
		SDL_snprintf(text, sizeof(text), "ping %.0f ms", ms);
	return text;
}

// One place, all its streams together
void place_card(Icon icon, const char *name, const StreamAverage &a, ImVec2 at, ImVec2 size)
{
	ImDrawList *dl = ImGui::GetWindowDrawList();
	draw_card(dl, at, ImVec2(at.x + size.x, at.y + size.y));
	const float x = at.x + dp(18), room = size.x - dp(36);
	draw_icon(dl, icon, ImVec2(x + dp(8), at.y + dp(24)), dp(16), u32(col::link));
	draw_text(dl, ImVec2(x + dp(25), at.y + dp(15)), name, 14, u32(col::text_dim));
	if(!a.streams)
	{
		draw_text(dl, ImVec2(x, at.y + dp(44)), "No streams yet", 16, u32(col::text_dim));
		return;
	}
	draw_text(dl, ImVec2(x, at.y + dp(38)), (percent(a.smooth) + " smooth").c_str(), 24, u32(col::text), true);
	meter(dl, ImVec2(x, at.y + dp(75)), room, dp(6), a.smooth);
	char text[128];
	SDL_snprintf(text, sizeof(text), "%d %s, %s", (int)a.streams, a.streams == 1 ? "stream" : "streams", duration_text(a.seconds).c_str());
	draw_text_cut(dl, ImVec2(x, at.y + dp(90)), room, text, 13.5f, u32(col::text_dim));
	SDL_snprintf(text, sizeof(text), "%.0f ms in the app, %s", a.delay_ms, ping_text(a.ping_ms).c_str());
	draw_text_cut(dl, ImVec2(x, at.y + dp(108)), room, text, 13.5f, u32(col::text_dim));
}

} // namespace

StreamHistory &App::history()
{
	if(!history_loaded_)
	{
		history_loaded_ = true;
		if(demo_mode_.empty())
			history_.load(report_folder() + "history.json");
	}
	return history_;
}

void App::open_history()
{
	history();
	history_clear_asked_ = false;
	history_focus_pending_ = true;
	if(screen_ != Screen::History)
		history_return_ = screen_;
	if(dialog_ != Dialog::None)
		close_dialog();
	screen_ = Screen::History;
	request_redraw();
}

void App::remember_stream(const StreamReport &report, const StreamReport::Summary &summary)
{
	const StreamReport::Setup setup = report.setup();
	StreamRecord r;
	r.when = setup.when;
	const size_t slash = report_path_.find_last_of("/\\");
	r.file = slash == std::string::npos ? report_path_ : report_path_.substr(slash + 1);
	r.home = setup.home_network;
	r.link = link_medium_ == LinkMedium::Wifi ? "Wi-Fi" : link_medium_ == LinkMedium::Cable ? "cable" : "";
	r.seconds = (int)summary.seconds;
	r.height = setup.height;
	r.fps = setup.fps;
	r.mbit = summary.mbit_avg;
	r.smooth = 1.0 - summary.held_up_share;
	const double missing = summary.missing >= 0 ? (double)summary.missing : (double)summary.lost;
	r.lost = summary.arrived ? missing / ((double)summary.arrived + missing) : 0;
	r.delay_ms = summary.in_app.typical;
	r.ping_ms = summary.ping_avg;
	history();
	if(demo_mode_.empty())
	{
		// Another Farplay may have added one, or cleared the list, since it was read
		StreamHistory now;
		if(now.load(report_folder() + "history.json"))
			history_ = std::move(now);
	}
	if(!history_.add(r))
		return;
	if(demo_mode_.empty())
		history_.save(report_folder() + "history.json");
	if(!summary.trouble)
		toast(duration_text(r.seconds) + ", smooth " + percent(r.smooth) + " of the time");
}

void App::open_past_report(const StreamRecord &record)
{
	std::string text;
	if(!load_report(report_folder(), record.file, text))
	{
		toast("The report of this stream is gone. Farplay keeps the last 20");
		return;
	}
	past_report_when_ = record.when;
	past_report_lines_ = split_lines(text);
	past_report_text_ = text;
	past_report_path_ = report_folder() + record.file;
	open_dialog(Dialog::PastReport);
}

void App::close_history()
{
	screen_ = history_return_;
	home_focus_pending_ = true;
	request_redraw();
}

void App::draw_history()
{
	draw_root_begin("history");
	draw_backdrop(ImGui::GetWindowDrawList());
	const std::vector<StreamRecord> &records = history_.records();
	const PageShape shape = page_shape();
	const float left = safe_min_.x, width = safe_max_.x - left, bar = top_bar_height();
	const float w = std::min(width - dp(shape == PageShape::Wide ? 80 : 36), dp(860)), x = left + (width - w) * 0.5f;
	bool leave = draw_top_bar("Past streams", x, w - dp(140));
	bool clear = false;
	if(!records.empty())
	{
		const float bw = dp(history_clear_asked_ ? 150 : 130);
		ImGui::SetCursorScreenPos(ImVec2(x + w - bw, safe_min_.y + (bar - dp(38)) * 0.5f));
		clear = icon_text_button(history_clear_asked_ ? "Really clear it?###clear" : "Clear the list###clear", Icon::None, ImVec2(bw, dp(38)), history_clear_asked_ ? Look::Danger : Look::Ghost, 14.5f);
	}
	const float foot = pad_navigation_ && shape != PageShape::Low ? dp(48) : 0;
	ImGui::SetCursorScreenPos(ImVec2(left, safe_min_.y + bar));
	ImGui::BeginChild("body", ImVec2(width, safe_max_.y - safe_min_.y - bar - foot), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoSavedSettings);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	float y = ImGui::GetCursorScreenPos().y + dp(2);
	const StreamRecord *chosen = nullptr;
	if(records.empty())
	{
		const float cx = x + w * 0.5f, cy = y + (safe_max_.y - safe_min_.y - bar) * 0.3f;
		draw_icon(dl, Icon::Clock, ImVec2(cx, cy), dp(44), u32(col::faint));
		draw_text_centered(dl, ImVec2(cx, cy + dp(38)), "Nothing here yet", 20, u32(col::text), true);
		const char *words = "From now on every stream of more than a minute is listed, on this device only.";
		const float room = std::min(w, dp(420));
		draw_text(dl, ImVec2(cx - std::min(measure(words, 15).x, room) * 0.5f, cy + dp(70)), words, 15, u32(col::text_dim), false, room);
	}
	else
	{
		const float gap = dp(12), each = (w - gap) * 0.5f, high = dp(136);
		place_card(Icon::House, "At home", history_.average(true), ImVec2(x, y), ImVec2(each, high));
		place_card(Icon::Globe, "Away from home", history_.average(false), ImVec2(x + each + gap, y), ImVec2(each, high));
		y += high + dp(12);
		std::string words = history_.verdict();
		if(!words.empty())
			words += " ";
		words += "Smooth is the share of seconds in which no picture was noticeably held up on its way.";
		draw_text(dl, ImVec2(x + dp(2), y), words.c_str(), 14, u32(col::text_dim), false, w - dp(4));
		y += measure(words.c_str(), 14, false, w - dp(4)).y + dp(12);

		const std::string now = local_time_text();
		const float row_h = dp(66), step = row_h + dp(8);
		const bool wide = w >= dp(560);
		const float meter_w = wide ? dp(150) : dp(70);
		ImGui::SetCursorScreenPos(ImVec2(x, y));
		ImGuiListClipper clipper;
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
		clipper.Begin((int)records.size(), step);
		while(clipper.Step())
			for(int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
			{
				const StreamRecord &r = records[records.size() - 1 - (size_t)i];
				ImGui::PushID(i);
				const ImVec2 at(x, ImGui::GetCursorScreenPos().y);
				ImGui::SetCursorScreenPos(at);
				bool lit = false;
				if(card_button("row", ImVec2(w, row_h), &lit, col::surface, 14))
					chosen = &r;
				if(i == 0 && history_focus_pending_ && dialog_ == Dialog::None)
				{
					focus_last_item();
					history_focus_pending_ = false;
				}
				const float m = at.y + row_h * 0.5f, right = at.x + w - dp(16);
				draw_icon(dl, r.home ? Icon::House : Icon::Globe, ImVec2(at.x + dp(28), m), dp(19), u32(col::link));
				draw_icon(dl, Icon::Next, ImVec2(right - dp(4), m), dp(12), u32(lit ? col::text : col::faint));
				const float edge = right - dp(20), number_w = measure("100 %", 15.5f, true).x;
				const std::string smooth = percent(r.smooth);
				draw_text(dl, ImVec2(edge - measure(smooth.c_str(), 15.5f, true).x, m - dp(21)), smooth.c_str(), 15.5f, u32(col::text), true);
				meter(dl, ImVec2(edge - number_w - dp(12) - meter_w, m - dp(15)), meter_w, dp(6), r.smooth);
				const float tx = at.x + dp(54);
				draw_text_cut(dl, ImVec2(tx, m - dp(21)), edge - number_w - dp(24) - meter_w - tx, friendly_date(r.when, now).c_str(), 15.5f, u32(col::text), true);
				char about[160], numbers[96];
				SDL_snprintf(about, sizeof(about), "%s, %dp at %d fps, %.1f Mbit/s%s%s", duration_text(r.seconds).c_str(), r.height, r.fps, r.mbit,
					r.link.empty() ? "" : r.link == "cable" ? ", by " : ", ", r.link.c_str());
				SDL_snprintf(numbers, sizeof(numbers), "%s lost, %.0f ms in the app, %s", percent(r.lost, true).c_str(), r.delay_ms, ping_text(r.ping_ms).c_str());
				const float numbers_w = wide ? measure(numbers, 13.5f).x : 0;
				draw_text_cut(dl, ImVec2(tx, m + dp(4)), edge - numbers_w - (wide ? dp(16) : 0) - tx, about, 13.5f, u32(col::text_dim));
				if(wide)
					draw_text(dl, ImVec2(edge - numbers_w, m + dp(4)), numbers, 13.5f, u32(col::text_dim));
				ImGui::SetCursorScreenPos(ImVec2(x, at.y));
				ImGui::Dummy(ImVec2(w, step));
				ImGui::PopID();
			}
		ImGui::PopStyleVar();
		const float end = ImGui::GetCursorScreenPos().y;
		draw_text(dl, ImVec2(x + dp(2), end + dp(4)), "Choose a stream to see its report. This list stays on this device.", 13.5f, u32(col::faint));
		ImGui::SetCursorScreenPos(ImVec2(x, end + dp(36)));
		ImGui::Dummy(ImVec2(0, 0));
	}
	touch_scroll();
	ImGui::EndChild();
	draw_pad_hints(x, {{PadButton::Confirm, "Report"}, {PadButton::Cancel, "Back"}});
	draw_root_end();
	if(back_pressed())
		leave = true;
	if(chosen)
		open_past_report(StreamRecord(*chosen));
	else if(clear && !history_clear_asked_)
		history_clear_asked_ = true;
	else if(clear)
	{
		history_.clear();
		history_clear_asked_ = false;
		if(demo_mode_.empty())
			history_.save(report_folder() + "history.json");
	}
	else if(leave)
		close_history();
}

// How evenly the last minute arrived: the longest wait for a picture in every quarter of a second
std::string App::draw_arrivals(ImDrawList *dl, ImVec2 pos, float width, float height)
{
	constexpr float kTop = 120, kHeldUp = 60; // ms
	constexpr size_t kMinute = 240;
	std::vector<StreamReport::Moment> moments;
	int fps = 60;
	if(session_)
	{
		moments = session_->report().recent(kMinute, SDL_GetTicksNS());
		fps = std::max(session_->report().setup().fps, 1);
	}
	else
	{
		uint32_t seed = 11;
		for(size_t i = 0; i < kMinute; i++)
		{
			seed = seed * 1664525u + 1013904223u;
			const float chance = (float)(seed >> 8) / 16777216.0f;
			moments.push_back({i % 97 > 90 ? 40 + chance * 70 : 17 + chance * 9, i % 97 == 95 ? 2u : 0u});
		}
	}
	const float uneven = std::max(25.0f, 1600.0f / (float)fps), held_up = std::max(kHeldUp, 2500.0f / (float)fps);
	int times = 0, missing = 0;
	size_t last_held = kMinute * 2; // less than a second apart they are one
	const float bottom = pos.y + height, bar = width / (float)kMinute;
	for(size_t i = 0; i < moments.size(); i++)
	{
		const StreamReport::Moment &m = moments[i];
		missing += (int)m.missing;
		const bool held = m.gap_ms > held_up;
		times += held && (last_held > kMinute || i - last_held > 4);
		if(held)
			last_held = i;
		if(m.gap_ms <= 0)
			continue;
		const float x = pos.x + bar * (float)i, h = std::max(1.0f, height * std::min(m.gap_ms / kTop, 1.0f));
		const ImU32 color = held ? u32(col::bad) : m.gap_ms > uneven ? u32(col::warn) : u32(col::text_dim, 0.75f);
		dl->AddRectFilled(ImVec2(x, bottom - h), ImVec2(x + bar, bottom), color);
	}
	const float line = bottom - height * held_up / kTop;
	dl->AddLine(ImVec2(pos.x, line), ImVec2(pos.x + width, line), u32(col::text_dim, 0.35f));
	std::string words = "Last minute: ";
	if(!times && !missing)
		words += "steady";
	else
	{
		if(times)
			words += "held up " + std::to_string(times) + (times == 1 ? " time" : " times");
		if(missing)
			words += (times ? ", " : "") + std::to_string(missing) + (missing == 1 ? " picture lost" : " pictures lost");
	}
	return words;
}

} // namespace fp
