// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "report_files.h"
#include "util.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <vector>

namespace fp {

namespace {

const char *const kPattern = "Stream *.txt";

// Names of the reports in the folder, oldest first (the names sort by date)
std::vector<std::string> report_names(const std::string &folder)
{
	std::vector<std::string> names;
	int count = 0;
	char **found = SDL_GlobDirectory(folder.c_str(), kPattern, 0, &count);
	if(!found)
		return names;
	for(int i = 0; i < count; i++)
		names.emplace_back(found[i]);
	SDL_free(found);
	std::sort(names.begin(), names.end());
	return names;
}

} // namespace

std::string report_folder()
{
	std::string dir = pref_path() + "reports/";
	if(!SDL_CreateDirectory(dir.c_str()))
		return std::string();
	return dir;
}

std::string save_report(const std::string &folder, const std::string &text, int keep)
{
	if(folder.empty() || text.empty())
		return std::string();
	SDL_Time now = 0;
	SDL_DateTime dt = {};
	SDL_GetCurrentTime(&now);
	SDL_TimeToDateTime(now, &dt, true);
	char name[96];
	SDL_snprintf(name, sizeof(name), "Stream %04d-%02d-%02d %02d.%02d.%02d", dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second);
	std::string file = std::string(name) + ".txt";
	std::vector<std::string> names = report_names(folder);
	// More than one in the same second: a letter keeps the names apart and in order,
	// also when the first of them has been removed again
	const size_t stem = SDL_strlen(name);
	if(!names.empty() && names.back().compare(0, stem, name) == 0)
	{
		char last = names.back().size() > stem ? names.back()[stem] : '.';
		char next = last >= 'b' && last < 'z' ? (char)(last + 1) : last == '.' ? 'b' : 0;
		if(!next)
			return std::string();
		file = std::string(name) + next + ".txt";
	}
	std::string path = folder + file;
	if(!SDL_SaveFile(path.c_str(), text.data(), text.size()))
		return std::string();
	names.push_back(file);
	for(size_t i = 0; i + (size_t)std::max(keep, 1) < names.size(); i++)
		SDL_RemovePath((folder + names[i]).c_str());
	return path;
}

bool load_newest_report(const std::string &folder, std::string &text, std::string &path)
{
	if(folder.empty())
		return false;
	std::vector<std::string> names = report_names(folder);
	if(names.empty())
		return false;
	if(!load_report(folder, names.back(), text))
		return false;
	path = folder + names.back();
	return true;
}

bool load_report(const std::string &folder, const std::string &file, std::string &text)
{
	if(folder.empty() || file.empty())
		return false;
	size_t size = 0;
	void *data = SDL_LoadFile((folder + file).c_str(), &size);
	if(!data)
		return false;
	text.assign((const char *)data, size);
	SDL_free(data);
	return !text.empty();
}

std::string shorten_report(const std::string &text, size_t rows)
{
	size_t part = text.find("\nSecond by second");
	if(part == std::string::npos)
		return text;
	// The heading and the line that names the columns stay
	size_t body = text.find('\n', part + 1);
	if(body != std::string::npos)
		body = text.find('\n', body + 1);
	if(body == std::string::npos)
		return text;
	body++;
	std::vector<size_t> starts;
	for(size_t at = body; at < text.size();)
	{
		starts.push_back(at);
		size_t nl = text.find('\n', at);
		if(nl == std::string::npos)
			break;
		at = nl + 1;
	}
	if(starts.size() <= rows)
		return text;
	size_t start = starts[starts.size() - rows];
	return text.substr(0, body) + "  ...\n" + text.substr(start);
}

} // namespace fp
