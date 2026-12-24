// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "app.h"
#include "log.h"
#include "ui.h"
#include "util.h"

#include <SDL3/SDL.h>

extern "C" {
extern const unsigned char font_inter_regular[];
extern const size_t font_inter_regular_size;
extern const unsigned char font_inter_semibold[];
extern const size_t font_inter_semibold_size;
}

namespace fp {

namespace ui {

float g_scale = 1.0f;
ImFont *g_font_regular = nullptr;
ImFont *g_font_bold = nullptr;
bool g_prefer_onscreen_keys = false;

void apply_style(float scale)
{
	g_scale = scale;
	ImGuiStyle style;
	ImGui::StyleColorsDark(&style);

	style.WindowPadding = ImVec2(20, 20);
	style.FramePadding = ImVec2(13, 9);
	style.ItemSpacing = ImVec2(10, 10);
	style.ItemInnerSpacing = ImVec2(8, 6);
	style.CellPadding = ImVec2(8, 8);
	style.ScrollbarSize = 10;
	style.GrabMinSize = 18;
	style.WindowRounding = 0;
	style.ChildRounding = 16;
	style.FrameRounding = 11;
	style.PopupRounding = 14;
	style.GrabRounding = 9;
	style.ScrollbarRounding = 6;
	style.TabRounding = 8;
	style.WindowBorderSize = 0;
	style.ChildBorderSize = 1;
	style.FrameBorderSize = 1;
	style.PopupBorderSize = 1;
	style.SeparatorTextBorderSize = 1;
	style.WindowTitleAlign = ImVec2(0.5f, 0.5f);
	style.ButtonTextAlign = ImVec2(0.5f, 0.5f);
	style.DisabledAlpha = 0.45f;

	ImVec4 *c = style.Colors;
	c[ImGuiCol_Text] = col::text;
	c[ImGuiCol_TextDisabled] = col::text_dim;
	c[ImGuiCol_WindowBg] = col::bg;
	c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
	c[ImGuiCol_PopupBg] = col::surface;
	c[ImGuiCol_Border] = col::border;
	c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
	c[ImGuiCol_FrameBg] = col::surface_hi;
	c[ImGuiCol_FrameBgHovered] = col::surface_top;
	c[ImGuiCol_FrameBgActive] = col::surface_top;
	c[ImGuiCol_TitleBg] = col::surface;
	c[ImGuiCol_TitleBgActive] = col::surface;
	c[ImGuiCol_TitleBgCollapsed] = col::surface;
	c[ImGuiCol_MenuBarBg] = col::surface;
	c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
	c[ImGuiCol_ScrollbarGrab] = col::surface_top;
	c[ImGuiCol_ScrollbarGrabHovered] = col::off;
	c[ImGuiCol_ScrollbarGrabActive] = col::text_dim;
	c[ImGuiCol_CheckMark] = col::link;
	c[ImGuiCol_SliderGrab] = col::link;
	c[ImGuiCol_SliderGrabActive] = col::white;
	c[ImGuiCol_Button] = col::surface_hi;
	c[ImGuiCol_ButtonHovered] = col::surface_top;
	c[ImGuiCol_ButtonActive] = col::surface;
	c[ImGuiCol_Header] = col::surface_hi;
	c[ImGuiCol_HeaderHovered] = col::surface_top;
	c[ImGuiCol_HeaderActive] = col::surface_top;
	c[ImGuiCol_Separator] = col::border;
	c[ImGuiCol_SeparatorHovered] = col::border;
	c[ImGuiCol_SeparatorActive] = col::border;
	c[ImGuiCol_Tab] = col::surface;
	c[ImGuiCol_TabHovered] = col::surface_top;
	c[ImGuiCol_TabSelected] = col::surface_hi;
	c[ImGuiCol_TableHeaderBg] = col::surface;
	c[ImGuiCol_TableBorderStrong] = col::border;
	c[ImGuiCol_TableBorderLight] = col::border;
	c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
	c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.02f);
	c[ImGuiCol_TextSelectedBg] = ImVec4(col::accent.x, col::accent.y, col::accent.z, 0.45f);
	c[ImGuiCol_NavCursor] = col::white; // to be seen on the blue button as well, and from the sofa
	c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.62f);

	style.ScaleAllSizes(scale);
	style.FontSizeBase = 16.0f;
	style.FontScaleDpi = scale;
	ImGui::GetStyle() = style;
}

} // namespace ui

namespace {

// A system font with the characters Inter lacks, for console and account names
struct Fallback
{
	const char *path;
	int face;
};

std::vector<Fallback> fallback_candidates()
{
	std::string lang, country;
	int count = 0;
	if(SDL_Locale **locales = SDL_GetPreferredLocales(&count))
	{
		if(count > 0 && locales[0])
		{
			lang = locales[0]->language ? locales[0]->language : "";
			country = locales[0]->country ? locales[0]->country : "";
		}
		SDL_free(locales);
	}
	bool ja = lang == "ja", ko = lang == "ko", zh = lang == "zh";
	if(!ja && !ko && !zh)
		return {};
	bool traditional = zh && (country == "TW" || country == "HK" || country == "MO");
	int noto_face = ja ? 0 : ko ? 1 : traditional ? 3 : 2;
	std::vector<Fallback> list;
#if defined(SDL_PLATFORM_WINDOWS)
	(void)noto_face;
	if(ja)
		list = {{"C:\\Windows\\Fonts\\YuGothM.ttc", 0}, {"C:\\Windows\\Fonts\\meiryo.ttc", 0}, {"C:\\Windows\\Fonts\\msgothic.ttc", 0}};
	else if(ko)
		list = {{"C:\\Windows\\Fonts\\malgun.ttf", 0}};
	else if(traditional)
		list = {{"C:\\Windows\\Fonts\\msjh.ttc", 0}, {"C:\\Windows\\Fonts\\msyh.ttc", 0}};
	else
		list = {{"C:\\Windows\\Fonts\\msyh.ttc", 0}, {"C:\\Windows\\Fonts\\simsun.ttc", 0}};
#elif defined(SDL_PLATFORM_APPLE)
	(void)noto_face;
	if(ko)
		list = {{"/System/Library/Fonts/AppleSDGothicNeo.ttc", 0}, {"/System/Library/Fonts/CoreAddition/AppleSDGothicNeo.ttc", 0}};
	else
		list = {{"/System/Library/Fonts/PingFang.ttc", 0}, {"/System/Library/Fonts/LanguageSupport/PingFang.ttc", 0},
			{"/System/Library/Fonts/Core/PingFang.ttc", 0}, {"/System/Library/Fonts/Hiragino Sans GB.ttc", 0}};
#elif defined(SDL_PLATFORM_ANDROID)
	list = {{"/system/fonts/NotoSansCJK-Regular.ttc", noto_face}, {"/system/fonts/DroidSansFallback.ttf", 0}};
#else
	list = {{"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", noto_face},
		{"/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc", noto_face},
		{"/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc", noto_face},
		{"/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", 0}};
#endif
	return list;
}

} // namespace

void App::setup_fonts()
{
	ImGuiIO &io = ImGui::GetIO();

	// The fallback file is read once and stays alive for as long as the atlas uses it
	static void *fallback_data = nullptr;
	static size_t fallback_size = 0;
	static int fallback_face = 0;
	if(!fallback_data)
	{
		for(const Fallback &f : fallback_candidates())
		{
			size_t size = 0;
			void *data = SDL_LoadFile(f.path, &size);
			if(data && size > 0 && size < 64u * 1024 * 1024)
			{
				fallback_data = data;
				fallback_size = size;
				fallback_face = f.face;
				LOGI("Using %s for characters the built-in font lacks", f.path);
				break;
			}
			SDL_free(data);
		}
	}

	auto add = [&](const unsigned char *data, size_t size, const char *name) -> ImFont * {
		ImFontConfig cfg;
		cfg.FontDataOwnedByAtlas = false;
		SDL_strlcpy(cfg.Name, name, sizeof(cfg.Name));
		ImFont *font = io.Fonts->AddFontFromMemoryTTF((void *)data, (int)size, 0.0f, &cfg);
		if(font && fallback_data)
		{
			ImFontConfig merge;
			merge.FontDataOwnedByAtlas = false;
			merge.MergeMode = true;
			merge.FontNo = fallback_face;
			SDL_strlcpy(merge.Name, "fallback", sizeof(merge.Name));
			io.Fonts->AddFontFromMemoryTTF(fallback_data, (int)fallback_size, 0.0f, &merge);
		}
		return font;
	};

	font_regular_ = add(font_inter_regular, font_inter_regular_size, "Inter");
	font_bold_ = add(font_inter_semibold, font_inter_semibold_size, "Inter SemiBold");
	if(!font_regular_)
		font_regular_ = io.Fonts->AddFontDefault();
	if(!font_bold_)
		font_bold_ = font_regular_;
	font_mono_ = io.Fonts->AddFontDefaultVector();
	io.FontDefault = font_regular_;
	ui::g_font_regular = font_regular_;
	ui::g_font_bold = font_bold_;
}

void App::setup_style(float scale)
{
	ui::apply_style(scale);
}

} // namespace fp
