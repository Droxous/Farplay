// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "util.h"

#include <chiaki/base64.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fp {

std::string local_time_text()
{
	SDL_Time now = 0;
	SDL_DateTime dt;
	if(!SDL_GetCurrentTime(&now) || !SDL_TimeToDateTime(now, &dt, true))
		return "unknown time";
	char buf[64];
	SDL_snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d", dt.year, dt.month, dt.day, dt.hour, dt.minute);
	return buf;
}

bool system_moves_window()
{
#ifdef _WIN32
	GUITHREADINFO info = {};
	info.cbSize = sizeof(info);
	return GetGUIThreadInfo(GetCurrentThreadId(), &info) && (info.flags & (GUI_INMOVESIZE | GUI_INMENUMODE | GUI_SYSTEMMENUMODE)) != 0;
#else
	return false;
#endif
}

std::string hex_encode(const uint8_t *data, size_t size)
{
	static const char digits[] = "0123456789abcdef";
	std::string out;
	out.reserve(size * 2);
	for(size_t i = 0; i < size; i++)
	{
		out.push_back(digits[data[i] >> 4]);
		out.push_back(digits[data[i] & 0xf]);
	}
	return out;
}

static int hex_value(char c)
{
	if(c >= '0' && c <= '9')
		return c - '0';
	if(c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if(c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

bool hex_decode(const std::string &hex, std::vector<uint8_t> &out)
{
	out.clear();
	if(hex.size() % 2)
		return false;
	out.reserve(hex.size() / 2);
	for(size_t i = 0; i < hex.size(); i += 2)
	{
		int hi = hex_value(hex[i]);
		int lo = hex_value(hex[i + 1]);
		if(hi < 0 || lo < 0)
		{
			out.clear();
			return false;
		}
		out.push_back((uint8_t)((hi << 4) | lo));
	}
	return true;
}

std::string base64_encode(const uint8_t *data, size_t size)
{
	std::string out(((size + 2) / 3) * 4 + 1, '\0');
	if(chiaki_base64_encode(data, size, out.data(), out.size()) != CHIAKI_ERR_SUCCESS)
		return {};
	out.resize(strlen(out.c_str()));
	return out;
}

bool base64_decode(const std::string &b64, std::vector<uint8_t> &out)
{
	// The library's decoder looks up plain characters only and reads past its table for others
	for(char c : b64)
	{
		if((unsigned char)c > 127)
		{
			out.clear();
			return false;
		}
	}
	out.assign(b64.size() + 4, 0);
	size_t size = out.size();
	if(chiaki_base64_decode(b64.data(), b64.size(), out.data(), &size) != CHIAKI_ERR_SUCCESS)
	{
		out.clear();
		return false;
	}
	out.resize(size);
	return true;
}

std::string url_encode(const std::string &s)
{
	static const char digits[] = "0123456789ABCDEF";
	std::string out;
	for(unsigned char c : s)
	{
		if(std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
			out.push_back((char)c);
		else
		{
			out.push_back('%');
			out.push_back(digits[c >> 4]);
			out.push_back(digits[c & 0xf]);
		}
	}
	return out;
}

std::string url_decode(const std::string &s)
{
	std::string out;
	for(size_t i = 0; i < s.size(); i++)
	{
		if(s[i] == '%' && i + 2 < s.size() && hex_value(s[i + 1]) >= 0 && hex_value(s[i + 2]) >= 0)
		{
			out.push_back((char)((hex_value(s[i + 1]) << 4) | hex_value(s[i + 2])));
			i += 2;
		}
		else if(s[i] == '+')
			out.push_back(' ');
		else
			out.push_back(s[i]);
	}
	return out;
}

std::string url_query_param(const std::string &url, const std::string &name)
{
	size_t q = url.find('?');
	if(q == std::string::npos)
		return {};
	size_t end = url.find('#', q);
	std::string query = url.substr(q + 1, end == std::string::npos ? std::string::npos : end - q - 1);
	size_t pos = 0;
	while(pos <= query.size())
	{
		size_t amp = query.find('&', pos);
		std::string pair = query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
		size_t eq = pair.find('=');
		if(eq != std::string::npos && pair.substr(0, eq) == name)
			return url_decode(pair.substr(eq + 1));
		if(amp == std::string::npos)
			break;
		pos = amp + 1;
	}
	return {};
}

std::vector<std::string> split_lines(const std::string &text)
{
	std::vector<std::string> lines;
	size_t at = 0;
	while(at < text.size())
	{
		size_t nl = text.find('\n', at);
		if(nl == std::string::npos)
			nl = text.size();
		lines.push_back(text.substr(at, nl - at));
		at = nl + 1;
	}
	return lines;
}

std::string trim(const std::string &s)
{
	size_t begin = 0;
	size_t end = s.size();
	while(begin < end && std::isspace((unsigned char)s[begin]))
		begin++;
	while(end > begin && std::isspace((unsigned char)s[end - 1]))
		end--;
	return s.substr(begin, end - begin);
}

std::string to_lower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
	return s;
}

bool starts_with(const std::string &s, const std::string &prefix)
{
	return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

bool contains_ci(const std::string &haystack, const std::string &needle)
{
	return to_lower(haystack).find(to_lower(needle)) != std::string::npos;
}

std::string format_mac(const uint8_t mac[6])
{
	char buf[32];
	SDL_snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	return buf;
}

bool is_local_address(const std::string &host)
{
	if(host.find(':') != std::string::npos)
	{
		std::string h = to_lower(host);
		return starts_with(h, "fc") || starts_with(h, "fd") || starts_with(h, "fe80");
	}
	unsigned a = 0, b = 0, c = 0, d = 0;
	char tail = 0;
	if(SDL_sscanf(host.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4)
		return false;
	if(a > 255 || b > 255 || c > 255 || d > 255)
		return false;
	return a == 10 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b <= 31) || (a == 169 && b == 254);
}

const std::string &pref_path()
{
	static std::string path;
	if(path.empty())
	{
		char *p = SDL_GetPrefPath("Farplay", "Farplay");
		if(p)
		{
			path = p;
			SDL_free(p);
		}
		else
			path = "./";
	}
	return path;
}

uint64_t now_ms()
{
	return SDL_GetTicks();
}

int64_t unix_time()
{
	return (int64_t)time(nullptr);
}

bool is_mobile_platform()
{
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
	return true;
#else
	return false;
#endif
}

} // namespace fp
