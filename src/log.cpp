// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "log.h"
#include "crash.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fp {

namespace {

constexpr size_t kMaxLines = 2000;
constexpr long kMaxFileBytes = 8 * 1024 * 1024;

struct LogState
{
	ChiakiLog log{};
	std::mutex mutex;
	std::deque<std::string> lines;
	FILE *file = nullptr;
	std::string file_path;
	long file_bytes = 0;
	bool initialized = false;
};

LogState &state()
{
	// Never destroyed: a thread still waiting for the network when the app ends may log
	static LogState *s = new LogState;
	return *s;
}

FILE *open_for_writing(const std::string &path)
{
#ifdef _WIN32
	// fopen() takes the path in the system's old code page, which has no letters for
	// many user names
	int length = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
	std::wstring wide((size_t)(length > 0 ? length : 1), L'\0');
	if(length > 0)
		MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wide[0], length);
	return _wfopen(wide.c_str(), L"w");
#else
	return fopen(path.c_str(), "w");
#endif
}

void log_cb(ChiakiLogLevel level, const char *msg, void *)
{
	LogState &s = state();
	char prefix[32];
	Uint64 ms = SDL_GetTicks();
	SDL_snprintf(prefix, sizeof(prefix), "[%6llu.%03llu] %c ", (unsigned long long)(ms / 1000),
		(unsigned long long)(ms % 1000), chiaki_log_level_char(level));
	std::string line = std::string(prefix) + msg;

	SDL_LogPriority prio = SDL_LOG_PRIORITY_INFO;
	switch(level)
	{
		case CHIAKI_LOG_DEBUG: prio = SDL_LOG_PRIORITY_DEBUG; break;
		case CHIAKI_LOG_VERBOSE: prio = SDL_LOG_PRIORITY_VERBOSE; break;
		case CHIAKI_LOG_INFO: prio = SDL_LOG_PRIORITY_INFO; break;
		case CHIAKI_LOG_WARNING: prio = SDL_LOG_PRIORITY_WARN; break;
		case CHIAKI_LOG_ERROR: prio = SDL_LOG_PRIORITY_ERROR; break;
	}
	SDL_LogMessage(SDL_LOG_CATEGORY_APPLICATION, prio, "%s", msg);

	std::lock_guard<std::mutex> lock(s.mutex);
	s.lines.push_back(line);
	while(s.lines.size() > kMaxLines)
		s.lines.pop_front();
	crash_note(line.c_str());
	if(s.file && s.file_bytes < kMaxFileBytes)
	{
		int written = fprintf(s.file, "%s\n", line.c_str());
		if(written > 0)
			s.file_bytes += written;
		if(level & (CHIAKI_LOG_ERROR | CHIAKI_LOG_WARNING))
			fflush(s.file);
	}
}

// Lines that repeat, and since when
struct QuietState
{
	ChiakiLog log{};
	std::mutex mutex;
	struct Seen
	{
		Uint64 told_ms = 0;
		int left_out = 0;
	};
	std::map<std::string, Seen> seen;
};

QuietState &quiet_state()
{
	// Never destroyed either: a search that is still looking up a name ends by itself
	static QuietState *s = new QuietState;
	return *s;
}

void quiet_cb(ChiakiLogLevel level, const char *msg, void *user)
{
	int left_out = 0;
	{
		QuietState &q = quiet_state();
		const Uint64 now = SDL_GetTicks();
		std::lock_guard<std::mutex> lock(q.mutex);
		if(q.seen.size() > 200)
			q.seen.clear();
		QuietState::Seen &seen = q.seen[msg];
		if(seen.told_ms && now - seen.told_ms < 60 * 1000)
		{
			seen.left_out++;
			return;
		}
		left_out = seen.left_out;
		seen.told_ms = std::max<Uint64>(now, 1);
		seen.left_out = 0;
	}
	if(!left_out)
		log_cb(level, msg, user);
	else
		log_cb(level, (std::string(msg) + " (and " + std::to_string(left_out) + " times before that)").c_str(), user);
}

void ensure_init()
{
	LogState &s = state();
	if(s.initialized)
		return;
	chiaki_log_init(&s.log, CHIAKI_LOG_ALL & ~(CHIAKI_LOG_VERBOSE | CHIAKI_LOG_DEBUG), log_cb, nullptr);
	chiaki_log_init(&quiet_state().log, CHIAKI_LOG_ALL & ~(CHIAKI_LOG_VERBOSE | CHIAKI_LOG_DEBUG), quiet_cb, nullptr);
	s.initialized = true;
}

} // namespace

ChiakiLog *app_log()
{
	ensure_init();
	return &state().log;
}

ChiakiLog *quiet_log()
{
	ensure_init();
	return &quiet_state().log;
}

void log_init(const std::string &file_path)
{
	ensure_init();
	LogState &s = state();
	std::lock_guard<std::mutex> lock(s.mutex);
	if(s.file)
		fclose(s.file);
	s.file = nullptr;
	s.file_bytes = 0;
	s.file_path = file_path;
	if(!file_path.empty())
		s.file = open_for_writing(file_path);
}

void log_shutdown()
{
	LogState &s = state();
	std::lock_guard<std::mutex> lock(s.mutex);
	if(s.file)
		fclose(s.file);
	s.file = nullptr;
}

void log_set_verbose(bool verbose)
{
	ensure_init();
	uint32_t mask = CHIAKI_LOG_ALL & ~CHIAKI_LOG_VERBOSE;
	if(!verbose)
		mask &= ~CHIAKI_LOG_DEBUG;
	chiaki_log_set_level(&state().log, mask);
}

std::vector<std::string> log_tail(size_t max_lines)
{
	LogState &s = state();
	std::lock_guard<std::mutex> lock(s.mutex);
	size_t count = s.lines.size() < max_lines ? s.lines.size() : max_lines;
	return std::vector<std::string>(s.lines.end() - count, s.lines.end());
}

std::string log_file_path()
{
	LogState &s = state();
	std::lock_guard<std::mutex> lock(s.mutex);
	return s.file_path;
}

} // namespace fp
