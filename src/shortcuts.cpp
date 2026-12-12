// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "shortcuts.h"
#include "log.h"

#include <SDL3/SDL.h>

#include <cstddef>

#if defined(SDL_PLATFORM_WINDOWS)
#include <windows.h>
#include <objbase.h>
#include <shlguid.h>
#include <shlobj.h>
#include <shobjidl.h>
#elif defined(SDL_PLATFORM_LINUX)
#include <sys/stat.h>
#include <unistd.h>
#endif

extern "C" {
extern const unsigned char icon_png[];
extern const size_t icon_png_size;
}

namespace fp {

std::string shortcut_file_name(const std::string &name)
{
	std::string out;
	for(unsigned char c : name)
	{
		if(c < 0x20 || c == 0x7f)
			continue;
		if(c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
			out += ' ';
		else
			out += (char)c;
	}
	// No leading or trailing spaces or dots: Windows drops them and then can't find the file
	while(!out.empty() && (out.back() == ' ' || out.back() == '.'))
		out.pop_back();
	size_t start = 0;
	while(start < out.size() && (out[start] == ' ' || out[start] == '.'))
		start++;
	out = out.substr(start);
	if(out.size() > 80)
	{
		out.resize(80);
		// Not in the middle of a character
		while(!out.empty() && ((unsigned char)out.back() & 0xc0) == 0x80)
			out.pop_back();
		if(!out.empty() && ((unsigned char)out.back() & 0x80))
			out.pop_back();
	}
	return out.empty() ? "Farplay" : out;
}

std::string windows_argument_string(const std::vector<std::string> &arguments)
{
	std::string out;
	for(const std::string &arg : arguments)
	{
		if(!out.empty())
			out += ' ';
		if(!arg.empty() && arg.find_first_of(" \t\"") == std::string::npos)
		{
			out += arg;
			continue;
		}
		out += '"';
		size_t backslashes = 0;
		for(char c : arg)
		{
			if(c == '\\')
			{
				backslashes++;
				continue;
			}
			// Backslashes only need doubling where a quote follows them
			if(c == '"')
				out.append(backslashes * 2 + 1, '\\');
			else
				out.append(backslashes, '\\');
			backslashes = 0;
			out += c;
		}
		out.append(backslashes * 2, '\\');
		out += '"';
	}
	return out;
}

namespace {

// One argument of an Exec line, before the escaping every value of a desktop entry gets
std::string exec_argument(const std::string &arg)
{
	bool plain = !arg.empty();
	for(char c : arg)
	{
		bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
			|| c == '-' || c == '_' || c == '.' || c == '/' || c == '+' || c == ',' || c == ':' || c == '@' || c == '=';
		if(!safe)
			plain = false;
	}
	if(plain)
		return arg;
	std::string out = "\"";
	for(char c : arg)
	{
		if(c == '"' || c == '`' || c == '$' || c == '\\')
			out += '\\';
		if(c == '%')
			out += '%'; // a single one would start a field code
		if(c == '\n' || c == '\r')
			c = ' ';
		out += c;
	}
	out += '"';
	return out;
}

std::string entry_value(const std::string &text)
{
	std::string out;
	for(char c : text)
	{
		if(c == '\\')
			out += "\\\\";
		else if(c == '\n' || c == '\r')
			out += ' ';
		else
			out += c;
	}
	return out;
}

#if defined(SDL_PLATFORM_WINDOWS)
std::wstring widen(const std::string &text)
{
	int len = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
	if(len <= 0)
		return std::wstring();
	std::wstring out((size_t)len, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, &out[0], len);
	out.resize((size_t)len - 1);
	return out;
}
#endif

#if defined(SDL_PLATFORM_LINUX) && !defined(SDL_PLATFORM_ANDROID)
// The program as the user would start it: the AppImage file when running from one
std::string own_executable()
{
	if(const char *appimage = SDL_getenv("APPIMAGE"))
		if(*appimage)
			return appimage;
	char buf[4096];
	ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
	if(len <= 0)
		return std::string();
	return std::string(buf, (size_t)len);
}

std::string data_home()
{
	if(const char *xdg = SDL_getenv("XDG_DATA_HOME"))
		if(*xdg)
			return std::string(xdg) + "/";
	if(const char *home = SDL_getenv("HOME"))
		if(*home)
			return std::string(home) + "/.local/share/";
	return std::string();
}

bool make_directories(const std::string &path)
{
	// SDL creates the parents as well
	return SDL_CreateDirectory(path.c_str());
}
#endif

} // namespace

std::string desktop_entry_text(const std::string &name, const std::string &executable, const std::vector<std::string> &arguments,
	const std::string &comment, const std::string &icon)
{
	std::string exec = exec_argument(executable);
	for(const std::string &arg : arguments)
		exec += " " + exec_argument(arg);
	std::string out = "[Desktop Entry]\nType=Application\nVersion=1.0\n";
	out += "Name=" + entry_value(name) + "\n";
	if(!comment.empty())
		out += "Comment=" + entry_value(comment) + "\n";
	out += "Exec=" + entry_value(exec) + "\n";
	if(!icon.empty())
		out += "Icon=" + entry_value(icon) + "\n";
	out += "Terminal=false\nCategories=Game;\n";
	return out;
}

bool shortcuts_supported()
{
#if defined(SDL_PLATFORM_WINDOWS)
	return true;
#elif defined(SDL_PLATFORM_LINUX) && !defined(SDL_PLATFORM_ANDROID)
	return true;
#else
	return false;
#endif
}

bool create_shortcut(const std::string &name, const std::vector<std::string> &arguments, const std::string &description,
	std::string &created, std::string &error)
{
#if defined(SDL_PLATFORM_WINDOWS)
	const char *desktop = SDL_GetUserFolder(SDL_FOLDER_DESKTOP);
	if(!desktop || !*desktop)
	{
		error = "the desktop folder wasn't found";
		return false;
	}
	wchar_t exe[32768];
	DWORD exe_len = GetModuleFileNameW(nullptr, exe, (DWORD)(sizeof(exe) / sizeof(exe[0])));
	if(exe_len == 0 || exe_len >= sizeof(exe) / sizeof(exe[0]))
	{
		error = "the program's own location wasn't found";
		return false;
	}
	std::wstring exe_path(exe, exe_len);
	std::wstring exe_dir = exe_path.substr(0, exe_path.find_last_of(L"\\/"));
	std::string path = std::string(desktop) + shortcut_file_name(name) + ".lnk";

	HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	bool ok = false;
	IShellLinkW *link = nullptr;
	HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void **)&link);
	if(SUCCEEDED(hr) && link)
	{
		link->SetPath(exe_path.c_str());
		link->SetArguments(widen(windows_argument_string(arguments)).c_str());
		link->SetWorkingDirectory(exe_dir.c_str());
		link->SetDescription(widen(description).c_str());
		link->SetIconLocation(exe_path.c_str(), 0);
		IPersistFile *file = nullptr;
		hr = link->QueryInterface(IID_IPersistFile, (void **)&file);
		if(SUCCEEDED(hr) && file)
		{
			hr = file->Save(widen(path).c_str(), TRUE);
			ok = SUCCEEDED(hr);
			file->Release();
		}
		link->Release();
	}
	if(SUCCEEDED(init))
		CoUninitialize();
	if(!ok)
	{
		char code[64];
		SDL_snprintf(code, sizeof(code), "Windows refused (0x%08lx)", (unsigned long)hr);
		error = code;
		return false;
	}
	created = path;
	return true;
#elif defined(SDL_PLATFORM_LINUX) && !defined(SDL_PLATFORM_ANDROID)
	std::string exe = own_executable();
	std::string data = data_home();
	if(exe.empty() || data.empty())
	{
		error = "the program's own location wasn't found";
		return false;
	}
	// The icon, where desktops look for icons by name
	std::string icon = "farplay";
	std::string icon_dir = data + "icons/hicolor/256x256/apps";
	if(!make_directories(icon_dir) || !SDL_SaveFile((icon_dir + "/farplay.png").c_str(), icon_png, icon_png_size))
		icon.clear();

	std::string text = desktop_entry_text(name, exe, arguments, description, icon);
	std::string file = "farplay-" + shortcut_file_name(name) + ".desktop";
	for(char &c : file)
		if(c == ' ')
			c = '-';
	bool any = false;
	// The applications menu: also where Steam and launchers find programs
	std::string menu_dir = data + "applications";
	if(make_directories(menu_dir) && SDL_SaveFile((menu_dir + "/" + file).c_str(), text.data(), text.size()))
	{
		chmod((menu_dir + "/" + file).c_str(), 0755);
		created = menu_dir + "/" + file;
		any = true;
	}
	if(const char *desktop = SDL_GetUserFolder(SDL_FOLDER_DESKTOP))
	{
		std::string path = std::string(desktop) + file;
		if(*desktop && SDL_SaveFile(path.c_str(), text.data(), text.size()))
		{
			// Desktops only start entries that are marked as programs
			chmod(path.c_str(), 0755);
			created = path;
			any = true;
		}
	}
	if(!any)
		error = SDL_GetError();
	return any;
#else
	(void)name;
	(void)arguments;
	(void)description;
	(void)created;
	error = "not available on this system";
	return false;
#endif
}

} // namespace fp
