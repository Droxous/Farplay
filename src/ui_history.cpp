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
	dl->AddRectFilled(pos, ImVec2(pos.x + filled, pos.y + height), u32(col::accent), round);
}

void tile(const char *name, const StreamAverage &a, ImVec2 size)
{
	ImDrawList *dl = ImGui::GetWindowDrawList();
	const ImVec2 at = ImGui::GetCursorScreenPos(), end(at.x + size.x, at.y + size.y);
	dl->AddRectFilled(at, end, u32(col::surface_hi), dp(12));
	dl->PushClipRect(at, end, true);
	const float x = at.x + dp(16), room = size.x - dp(32);
	float y = at.y + dp(12);
	auto line = [&](const std::string &text, float scale, const ImVec4 &color, bool bold) {
		ImGui::PushFont(bold ? g_font_bold : nullptr, ImGui::GetStyle().FontSizeBase * scale);
		dl->AddText(ImVec2(x, y), u32(color), text.c_str());
		y += ImGui::GetTextLineHeight();
		ImGui::PopFont();
	};
	line(name, 0.9f, col::text_dim, false);
	if(!a.streams)
	{
		y += dp(6);
		line("No streams yet", 1.0f, col::text_dim, false);
	}
	else
	{
		line(percent(a.smooth) + " smooth", 1.5f, col::text, true);
		y += dp(6);
		meter(dl, ImVec2(x, y), room, dp(6), a.smooth);
		y += dp(14);
		char text[128];
		SDL_snprintf(text, sizeof(text), "%d %s, %s", (int)a.streams, a.streams == 1 ? "stream" : "streams", duration_text(a.seconds).c_str());
		line(text, 0.82f, col::text_dim, false);
		SDL_snprintf(text, sizeof(text), "%.0f ms in the app, ping %.0f ms", a.delay_ms, a.ping_ms);
		line(text, 0.82f, col::text_dim, false);
	}
	dl->PopClipRect();
	ImGui::Dummy(size);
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
	open_dialog(Dialog::History);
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
	if(!history().add(r))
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

void App::draw_history_dialog()
{
	if(!begin_dialog("Past streams", 760))
		return;
	const std::vector<StreamRecord> &records = history_.records();
	const StreamRecord *chosen = nullptr;
	if(records.empty())
		text_dim_wrapped("Nothing here yet. From now on every stream of more than a minute is listed, on this device only.");
	else
	{
		text_dim_wrapped("Smooth is the share of seconds in which no picture was noticeably held up on its way.");
		const float gap = ImGui::GetStyle().ItemSpacing.x;
		const ImVec2 size((ImGui::GetContentRegionAvail().x - gap) * 0.5f, dp(118));
		tile("At home", history_.average(true), size);
		ImGui::SameLine();
		tile("Away from home", history_.average(false), size);
		const std::string verdict = history_.verdict();
		if(!verdict.empty())
			text_colored_wrapped(col::text, verdict.c_str());

		const float height = std::min(dp(360), ImGui::GetMainViewport()->WorkSize.y - dp(390));
		ImGui::BeginChild("streams", ImVec2(-FLT_MIN, std::max(height, dp(110))), ImGuiChildFlags_None);
		ImDrawList *dl = ImGui::GetWindowDrawList();
		const float width = ImGui::GetContentRegionAvail().x;
		const bool wide = width >= dp(520);
		const float small = ImGui::GetStyle().FontSizeBase * 0.82f;
		const float meter_w = wide ? dp(150) : dp(70), row_h = dp(58);
		ImGuiListClipper clipper;
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
		clipper.Begin((int)records.size(), row_h);
		while(clipper.Step())
			for(int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
			{
				const StreamRecord &r = records[records.size() - 1 - (size_t)i];
				ImGui::PushID(i);
				const ImVec2 at = ImGui::GetCursorScreenPos();
				if(ImGui::InvisibleButton("row", ImVec2(width, row_h)))
					chosen = &r;
				if(ImGui::IsItemHovered() || ImGui::IsItemFocused())
					dl->AddRectFilled(at, ImVec2(at.x + width, at.y + row_h), u32(col::surface_hi), dp(8));
				if(i > 0)
					dl->AddLine(at, ImVec2(at.x + width, at.y), u32(col::border, 0.6f));
				const float x = at.x + dp(10), right = at.x + width - dp(10);
				const float first = at.y + dp(9), second = first + ImGui::GetTextLineHeight() + dp(4);
				const std::string smooth = percent(r.smooth);
				const float number_w = ImGui::CalcTextSize("100 %").x;
				dl->AddText(ImVec2(right - ImGui::CalcTextSize(smooth.c_str()).x, first), u32(col::text), smooth.c_str());
				meter(dl, ImVec2(right - number_w - dp(10) - meter_w, first + ImGui::GetTextLineHeight() * 0.5f - dp(3)), meter_w, dp(6), r.smooth);
				const std::string name = r.when + (r.home ? "  At home" : "  Away");
				dl->PushClipRect(at, ImVec2(right - number_w - dp(20) - meter_w, at.y + row_h), true);
				dl->AddText(ImVec2(x, first), u32(col::text), name.c_str());
				dl->PopClipRect();
				ImGui::PushFont(nullptr, small);
				char about[160], numbers[96];
				SDL_snprintf(about, sizeof(about), "%s, %dp at %d, %.1f Mbit/s%s%s", duration_text(r.seconds).c_str(), r.height, r.fps, r.mbit,
					r.link.empty() ? "" : ", ", r.link.c_str());
				SDL_snprintf(numbers, sizeof(numbers), "%s lost, %.0f ms in the app, ping %.0f ms", percent(r.lost, true).c_str(), r.delay_ms, r.ping_ms);
				const float numbers_w = wide ? ImGui::CalcTextSize(numbers).x : 0;
				dl->PushClipRect(at, ImVec2(right - numbers_w - (wide ? dp(12) : 0), at.y + row_h), true);
				dl->AddText(ImVec2(x, second), u32(col::text_dim), about);
				dl->PopClipRect();
				if(wide)
					dl->AddText(ImVec2(right - numbers_w, second), u32(col::text_dim), numbers);
				ImGui::PopFont();
				ImGui::PopID();
			}
		ImGui::PopStyleVar();
		touch_scroll();
		ImGui::EndChild();
		ImGui::PushFont(nullptr, small);
		text_dim_wrapped("Choose a stream to see its report. This list stays on this device.");
		ImGui::PopFont();
	}
	ImGui::Dummy(ImVec2(0, dp(6)));
	const float gap = ImGui::GetStyle().ItemSpacing.x, all = ImGui::GetContentRegionAvail().x;
	const float w = records.empty() ? all : (all - gap) * 0.5f;
	const bool close = ui::button("Close", ImVec2(w, dp(44)));
	if(dialog_just_opened_)
		ImGui::SetItemDefaultFocus();
	bool clear = false;
	if(!records.empty())
	{
		ImGui::SameLine();
		clear = history_clear_asked_ ? danger_button("Really clear it?###clear", ImVec2(w, dp(44))) : ui::button("Clear the list###clear", ImVec2(w, dp(44)));
	}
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
	else if(close || dialog_cancel_pressed())
		close_dialog();
	end_dialog(Dialog::History);
}

// How evenly the last minute arrived: the longest wait for a picture in every quarter of a second
void App::draw_arrivals(ImDrawList *dl, ImVec2 pos, float width, float height)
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
	dl->AddText(ImVec2(pos.x, bottom + dp(3)), IM_COL32(235, 238, 242, 255), words.c_str());
}

} // namespace fp
