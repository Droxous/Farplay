// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// Everything that is only drawn: text, cards, light, icons, consoles.
#include "ui.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace fp::ui {

namespace {

const float kPi = 3.14159265358979f;

} // namespace

const char *g_pad_letters[3] = {};

ImVec2 measure(const char *text, float size, bool bold, float wrap)
{
	return (bold ? g_font_bold : g_font_regular)->CalcTextSizeA(size * g_scale, FLT_MAX, wrap, text);
}

void draw_text(ImDrawList *dl, ImVec2 pos, const char *text, float size, ImU32 color, bool bold, float wrap)
{
	dl->AddText(bold ? g_font_bold : g_font_regular, size * g_scale, ImVec2(std::floor(pos.x), std::floor(pos.y)), color, text, nullptr, wrap);
}

void draw_text_centered(ImDrawList *dl, ImVec2 top_center, const char *text, float size, ImU32 color, bool bold)
{
	draw_text(dl, ImVec2(top_center.x - measure(text, size, bold).x * 0.5f, top_center.y), text, size, color, bold);
}

float draw_text_cut(ImDrawList *dl, ImVec2 pos, float max_width, const char *text, float size, ImU32 color, bool bold)
{
	const ImVec2 full = measure(text, size, bold);
	if(max_width <= 0)
		return 0;
	if(full.x <= max_width)
	{
		draw_text(dl, pos, text, size, color, bold);
		return full.x;
	}
	ImGui::PushFont(bold ? g_font_bold : g_font_regular, size);
	ImGui::PushStyleColor(ImGuiCol_Text, color);
	const ImVec2 at(std::floor(pos.x), std::floor(pos.y));
	ImGui::RenderTextEllipsis(dl, at, ImVec2(at.x + max_width, at.y + full.y + dp(2)), at.x + max_width, text, nullptr, &full);
	ImGui::PopStyleColor();
	ImGui::PopFont();
	return max_width;
}

void draw_card(ImDrawList *dl, ImVec2 min, ImVec2 max, const ImVec4 &fill, float round)
{
	dl->AddRectFilled(min, max, u32(fill), dp(round));
	dl->AddRect(min, max, u32(col::border), dp(round), std::max(1.0f, (float)(int)g_scale));
}

void draw_glow(ImDrawList *dl, ImVec2 p, ImVec2 r, const ImVec4 &color, float alpha)
{
	// Rings of triangles, each paler than the one inside it
	constexpr int kRings = 8, kSides = 48;
	const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
	auto fall = [](float t) { const float q = 1 - t; return q * q * (3 - 2 * q); };
	for(int k = 0; k < kRings; k++)
	{
		const float t0 = (float)k / kRings, t1 = (float)(k + 1) / kRings;
		const ImU32 c0 = u32(color, alpha * fall(t0)), c1 = u32(color, alpha * fall(t1));
		dl->PrimReserve(kSides * 6, kSides * 4);
		for(int i = 0; i < kSides; i++)
		{
			const float a0 = 2 * kPi * (float)i / kSides, a1 = 2 * kPi * (float)(i + 1) / kSides;
			const ImVec2 corners[4] = {
				ImVec2(p.x + std::cos(a0) * r.x * t0, p.y + std::sin(a0) * r.y * t0), ImVec2(p.x + std::cos(a1) * r.x * t0, p.y + std::sin(a1) * r.y * t0),
				ImVec2(p.x + std::cos(a1) * r.x * t1, p.y + std::sin(a1) * r.y * t1), ImVec2(p.x + std::cos(a0) * r.x * t1, p.y + std::sin(a0) * r.y * t1)};
			const ImDrawIdx first = (ImDrawIdx)dl->_VtxCurrentIdx;
			for(int j : {0, 1, 2, 0, 2, 3})
				dl->PrimWriteIdx((ImDrawIdx)(first + j));
			for(int j = 0; j < 4; j++)
				dl->PrimWriteVtx(corners[j], uv, j < 2 ? c0 : c1);
		}
	}
}

void draw_backdrop(ImDrawList *dl, const ImVec4 &light, float alpha)
{
	const ImGuiViewport *vp = ImGui::GetMainViewport();
	draw_glow(dl, ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y - vp->Size.y * 0.15f), ImVec2(vp->Size.x * 0.75f, vp->Size.y * 0.75f), light, alpha);
}

void draw_icon(ImDrawList *dl, Icon icon, ImVec2 c, float size, ImU32 color)
{
	const float r = size * 0.5f, t = std::max(1.5f, size * 0.085f);
	auto at = [&](float x, float y) { return ImVec2(c.x + x * r, c.y + y * r); };
	auto line = [&](float x0, float y0, float x1, float y1, float k = 1) { dl->AddLine(at(x0, y0), at(x1, y1), color, t * k); };
	auto rect = [&](float x0, float y0, float x1, float y1, float round) { dl->AddRect(at(x0, y0), at(x1, y1), color, round * r, t); };
	auto full = [&](float x0, float y0, float x1, float y1, float round) { dl->AddRectFilled(at(x0, y0), at(x1, y1), color, round * r); };
	auto ring = [&](float x, float y, float q) { dl->AddCircle(at(x, y), q * r, color, 0, t); };
	auto dot = [&](float x, float y, float q) { dl->AddCircleFilled(at(x, y), q * r, color); };
	auto path = [&](std::initializer_list<ImVec2> points, bool closed = false) {
		dl->PathClear();
		for(const ImVec2 &p : points)
			dl->PathLineTo(at(p.x, p.y));
		dl->PathStroke(color, t, closed ? ImDrawFlags_Closed : 0);
	};
	auto arc = [&](float x, float y, float q, float a0, float a1) {
		dl->PathClear();
		dl->PathArcTo(at(x, y), q * r, a0, a1, 20);
		dl->PathStroke(color, t);
	};
	switch(icon)
	{
		case Icon::None:
			break;
		case Icon::Gear:
		{
			constexpr int kTeeth = 8;
			const float outer = r * 0.95f, inner = r * 0.70f, step = 2 * kPi / kTeeth;
			dl->PathClear();
			for(int i = 0; i < kTeeth; i++)
			{
				const float a = (float)i * step;
				dl->PathLineTo(ImVec2(c.x + std::cos(a - step * 0.16f) * outer, c.y + std::sin(a - step * 0.16f) * outer));
				dl->PathLineTo(ImVec2(c.x + std::cos(a + step * 0.16f) * outer, c.y + std::sin(a + step * 0.16f) * outer));
				dl->PathLineTo(ImVec2(c.x + std::cos(a + step * 0.34f) * inner, c.y + std::sin(a + step * 0.34f) * inner));
				dl->PathLineTo(ImVec2(c.x + std::cos(a + step * 0.66f) * inner, c.y + std::sin(a + step * 0.66f) * inner));
			}
			dl->PathStroke(color, t, ImDrawFlags_Closed);
			ring(0, 0, 0.30f);
			break;
		}
		case Icon::Plus: line(-0.7f, 0, 0.7f, 0, 1.2f); line(0, -0.7f, 0, 0.7f, 1.2f); break;
		case Icon::Back: path({{0.25f, -0.65f}, {-0.40f, 0}, {0.25f, 0.65f}}); break;
		case Icon::Next: path({{-0.25f, -0.6f}, {0.35f, 0}, {-0.25f, 0.6f}}); break;
		case Icon::Down: path({{-0.55f, -0.25f}, {0, 0.3f}, {0.55f, -0.25f}}); break;
		case Icon::More: for(int i = -1; i <= 1; i++) dot((float)i * 0.62f, 0, 0.16f); break;
		case Icon::Close: line(-0.55f, -0.55f, 0.55f, 0.55f, 1.2f); line(0.55f, -0.55f, -0.55f, 0.55f, 1.2f); break;
		case Icon::Check: path({{-0.65f, 0.05f}, {-0.18f, 0.52f}, {0.7f, -0.48f}}); break;
		case Icon::Controller:
			rect(-1, -0.50f, 1, 0.55f, 0.45f);
			line(-0.62f, 0, -0.28f, 0); line(-0.45f, -0.17f, -0.45f, 0.17f);
			dot(0.36f, 0.10f, 0.09f); dot(0.58f, -0.10f, 0.09f);
			break;
		case Icon::Keyboard:
			rect(-1, -0.55f, 1, 0.55f, 0.18f);
			for(int y = 0; y < 2; y++)
				for(int x = 0; x < 4; x++)
					dot(-0.6f + (float)x * 0.4f, -0.22f + (float)y * 0.26f, 0.07f);
			line(-0.45f, 0.32f, 0.45f, 0.32f);
			break;
		case Icon::Globe:
			ring(0, 0, 0.9f);
			dl->AddEllipse(c, ImVec2(r * 0.42f, r * 0.9f), color, 0, 0, t);
			line(-0.9f, 0, 0.9f, 0);
			break;
		case Icon::Mic:
		case Icon::MicOff:
			rect(-0.28f, -0.9f, 0.28f, 0.15f, 0.28f);
			arc(0, -0.05f, 0.55f, 0, kPi);
			line(0, 0.5f, 0, 0.9f);
			if(icon == Icon::MicOff)
				line(-0.8f, -0.8f, 0.8f, 0.8f, 1.2f);
			break;
		case Icon::Play: dl->AddTriangleFilled(at(-0.45f, -0.7f), at(0.75f, 0), at(-0.45f, 0.7f), color); break;
		case Icon::Moon: arc(0, 0, 0.8f, 0.35f, 4.9f); arc(0.42f, -0.36f, 0.72f, 0.95f, 3.95f); break;
		case Icon::Home:
		case Icon::House:
			path({{-0.85f, -0.02f}, {0, -0.8f}, {0.85f, -0.02f}});
			path({{-0.6f, -0.2f}, {-0.6f, 0.8f}, {0.6f, 0.8f}, {0.6f, -0.2f}});
			if(icon == Icon::House)
				line(0, 0.8f, 0, 0.3f, 2.2f);
			break;
		case Icon::Camera: rect(-0.9f, -0.5f, 0.9f, 0.7f, 0.2f); ring(0, 0.1f, 0.33f); line(-0.35f, -0.68f, 0.35f, -0.68f, 1.4f); break;
		case Icon::Record: ring(0, 0, 0.85f); dot(0, 0, 0.42f); break;
		case Icon::Clip:
			arc(0, 0, 0.8f, -kPi * 0.5f, kPi * 1.2f);
			path({{-0.05f, -0.45f}, {-0.05f, 0.08f}, {0.34f, 0.28f}});
			path({{-0.95f, 0.15f}, {-0.66f, 0.5f}, {-0.32f, 0.2f}});
			break;
		case Icon::Chart:
			line(-0.75f, 0.75f, -0.75f, 0.05f, 2); line(-0.25f, 0.75f, -0.25f, -0.45f, 2);
			line(0.25f, 0.75f, 0.25f, -0.1f, 2); line(0.75f, 0.75f, 0.75f, -0.8f, 2);
			break;
		case Icon::Fit: rect(-0.95f, -0.65f, 0.95f, 0.65f, 0.15f); full(-0.55f, -0.38f, 0.55f, 0.38f, 0.05f); break;
		case Icon::FullScreen:
			for(float x : {-1.0f, 1.0f})
				for(float y : {-1.0f, 1.0f})
					path({{x * 0.35f, y * 0.8f}, {x * 0.85f, y * 0.8f}, {x * 0.85f, y * 0.3f}});
			break;
		case Icon::MiniWindow: rect(-0.95f, -0.7f, 0.95f, 0.7f, 0.15f); full(0.05f, 0.05f, 0.7f, 0.45f, 0.05f); break;
		case Icon::Power: arc(0, 0.08f, 0.75f, -kPi * 0.5f + 0.55f, kPi * 1.5f - 0.55f); line(0, -0.92f, 0, -0.05f, 1.2f); break;
		case Icon::Search: ring(-0.15f, -0.15f, 0.6f); line(0.3f, 0.3f, 0.85f, 0.85f, 1.3f); break;
		case Icon::Clock: ring(0, 0, 0.85f); path({{0, -0.5f}, {0, 0.05f}, {0.36f, 0.25f}}); break;
		case Icon::Info: ring(0, 0, 0.85f); line(0, -0.02f, 0, 0.45f, 1.2f); dot(0, -0.4f, 0.12f); break;
		case Icon::Help:
			ring(0, 0, 0.85f);
			arc(0, -0.2f, 0.28f, -kPi, kPi * 0.35f);
			line(0.03f, 0.02f, 0.03f, 0.18f);
			dot(0.03f, 0.45f, 0.11f);
			break;
		case Icon::Screen: rect(-0.95f, -0.7f, 0.95f, 0.45f, 0.15f); line(-0.4f, 0.8f, 0.4f, 0.8f); break;
		case Icon::Sound:
			path({{-0.85f, -0.28f}, {-0.45f, -0.28f}, {0.02f, -0.7f}, {0.02f, 0.7f}, {-0.45f, 0.28f}, {-0.85f, 0.28f}}, true);
			arc(0.12f, 0, 0.4f, -0.9f, 0.9f);
			arc(0.12f, 0, 0.75f, -0.9f, 0.9f);
			break;
		case Icon::Touch: ring(-0.05f, -0.3f, 0.5f); line(-0.05f, -0.3f, -0.05f, 0.5f, 2.6f); path({{-0.05f, 0.3f}, {0.6f, 0.45f}, {0.55f, 0.9f}}); break;
		case Icon::Layers:
			path({{0, -0.8f}, {0.85f, -0.35f}, {0, 0.1f}, {-0.85f, -0.35f}}, true);
			path({{-0.85f, 0.05f}, {0, 0.5f}, {0.85f, 0.05f}});
			path({{-0.85f, 0.42f}, {0, 0.87f}, {0.85f, 0.42f}});
			break;
		case Icon::Network:
			dot(-0.65f, 0.55f, 0.2f); dot(0.65f, 0.55f, 0.2f); dot(0, -0.6f, 0.2f);
			line(-0.65f, 0.55f, 0, -0.6f); line(0.65f, 0.55f, 0, -0.6f); line(-0.65f, 0.55f, 0.65f, 0.55f);
			break;
		case Icon::Warning: path({{0, -0.8f}, {0.9f, 0.75f}, {-0.9f, 0.75f}}, true); line(0, -0.2f, 0, 0.25f, 1.2f); dot(0, 0.5f, 0.1f); break;
		case Icon::Person: ring(0, -0.4f, 0.38f); arc(0, 0.95f, 0.75f, -kPi + 0.25f, -0.25f); break;
		case Icon::Lock: rect(-0.65f, -0.1f, 0.65f, 0.85f, 0.15f); arc(0, -0.15f, 0.42f, -kPi, 0); dot(0, 0.35f, 0.14f); break;
		case Icon::Refresh: arc(0, 0, 0.75f, -kPi * 0.25f, kPi * 1.35f); path({{0.05f, -0.62f}, {0.58f, -0.5f}, {0.66f, -1.0f}}); break;
		case Icon::Trash:
			line(-0.75f, -0.55f, 0.75f, -0.55f); line(-0.25f, -0.82f, 0.25f, -0.82f);
			path({{-0.55f, -0.5f}, {-0.45f, 0.85f}, {0.45f, 0.85f}, {0.55f, -0.5f}});
			break;
	}
}

float console_width(float height, bool ps5)
{
	return ps5 ? height * 0.40f : height * 1.1f;
}

void draw_console(ImDrawList *dl, ImVec2 p, float h, bool ps5, const ImVec4 &light, float a)
{
	const ImVec4 shell_light{0.867f, 0.886f, 0.922f, 1}, shell_flat{0.788f, 0.816f, 0.863f, 1}, core{0.169f, 0.204f, 0.267f, 1};
	const float w = console_width(h, ps5);
	if(ps5)
	{
		// Two light slabs around a dark middle, a lamp along each of them
		const float m = p.x + w / 2, lamp = std::max(0.75f, w * 0.028f);
		dl->AddRectFilled(ImVec2(m - w * 0.27f, p.y + h * 0.045f), ImVec2(m + w * 0.27f, p.y + h * 0.97f), u32(core, a), w * 0.08f);
		for(float s : {-1.0f, 1.0f})
		{
			const float x = s < 0 ? m - w * 0.5f : m + w * 0.2f, l = m + s * w * 0.145f;
			dl->AddRectFilled(ImVec2(x, p.y), ImVec2(x + w * 0.3f, p.y + h), u32(shell_light, a), w * 0.13f);
			if(light.w > 0)
				dl->AddRectFilled(ImVec2(l - lamp, p.y + h * 0.10f), ImVec2(l + lamp, p.y + h * 0.88f), u32(light, a), w * 0.03f);
		}
		return;
	}
	// Two flat slabs with a gap
	dl->AddRectFilled(ImVec2(p.x + w * 0.06f, p.y + h * 0.26f), ImVec2(p.x + w, p.y + h * 0.49f), u32(shell_flat, a), h * 0.05f);
	dl->AddRectFilled(ImVec2(p.x, p.y + h * 0.53f), ImVec2(p.x + w * 0.94f, p.y + h * 0.76f), u32(shell_flat, a), h * 0.05f);
	if(light.w > 0)
		dl->AddLine(ImVec2(p.x + w * 0.35f, p.y + h * 0.51f), ImVec2(p.x + w * 0.62f, p.y + h * 0.51f), u32(light, a), std::max(1.0f, h * 0.04f));
}

float draw_chip(ImDrawList *dl, ImVec2 p, const char *text, const ImVec4 &color, Icon icon)
{
	const bool has_icon = icon != Icon::None;
	const float h = dp(26), w = measure(text, 13.5f, true).x + dp(has_icon ? 46 : 40);
	dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), u32(color, 0.14f), h / 2);
	if(has_icon)
		draw_icon(dl, icon, ImVec2(p.x + dp(20), p.y + h / 2), dp(14), u32(color));
	else
		dl->AddCircleFilled(ImVec2(p.x + dp(16), p.y + h / 2), dp(4), u32(color));
	draw_text(dl, ImVec2(p.x + dp(has_icon ? 33 : 27), p.y + h / 2 - dp(8)), text, 13.5f, u32(color), true);
	return p.x + w;
}

float draw_pad_hint(ImDrawList *dl, ImVec2 p, PadButton button, const char *text)
{
	const ImU32 color = u32(col::text_dim);
	float w = dp(20);
	if(button == PadButton::Options || button == PadButton::Shoulders)
	{
		const char *name = button == PadButton::Options ? "Options" : "L1  R1";
		w = measure(name, 11.5f, true).x + dp(14);
		dl->AddRect(ImVec2(p.x, p.y + dp(1)), ImVec2(p.x + w, p.y + dp(19)), u32(col::faint), dp(6), dp(1.5f));
		draw_text(dl, ImVec2(p.x + dp(7), p.y + dp(3)), name, 11.5f, color, true);
	}
	else
	{
		const ImVec2 m(p.x + dp(10), p.y + dp(10));
		const float r = dp(5), t = std::max(1.5f, 1.7f * g_scale);
		dl->AddCircle(m, dp(10), u32(col::faint), 0, t);
		if(const char *letter = g_pad_letters[button == PadButton::Confirm ? 0 : button == PadButton::Cancel ? 1 : 2])
			draw_text_centered(dl, ImVec2(m.x, m.y - dp(8)), letter, 13, color, true);
		else if(button == PadButton::Confirm)
		{
			dl->AddLine(ImVec2(m.x - r * 0.8f, m.y - r * 0.8f), ImVec2(m.x + r * 0.8f, m.y + r * 0.8f), color, t);
			dl->AddLine(ImVec2(m.x + r * 0.8f, m.y - r * 0.8f), ImVec2(m.x - r * 0.8f, m.y + r * 0.8f), color, t);
		}
		else if(button == PadButton::Cancel)
			dl->AddCircle(m, r * 0.9f, color, 0, t);
		else
			dl->AddTriangle(ImVec2(m.x, m.y - r), ImVec2(m.x + r, m.y + r * 0.7f), ImVec2(m.x - r, m.y + r * 0.7f), color, t);
	}
	draw_text(dl, ImVec2(p.x + w + dp(7), p.y + dp(2)), text, 13.5f, color);
	return p.x + w + dp(7) + measure(text, 13.5f).x + dp(22);
}

} // namespace fp::ui
