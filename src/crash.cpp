// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "crash.h"
#include "util.h"
#include "version.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <stdexcept>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include <unwind.h>
#endif

namespace fp {

namespace {

const char *const kNewName = "new.txt";
constexpr int kKeep = 10;

// ---------------------------------------------------------------------------
// While crashing nothing may be asked of the app that could be what broke: no memory is
// allocated and no lock is waited for. Everything needed is put here beforehand.
// ---------------------------------------------------------------------------

constexpr unsigned kNotes = 60;
constexpr size_t kNoteSize = 240;
char g_notes[kNotes][kNoteSize];
std::atomic<unsigned> g_note_count{0};
char g_header[256];
std::atomic<bool> g_written{false};
Uint64 g_started_ms = 0;

#ifdef _WIN32
wchar_t g_path[1024];
HANDLE g_file = INVALID_HANDLE_VALUE;
DWORD g_main_thread = 0;

bool open_report()
{
	g_file = CreateFileW(g_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	return g_file != INVALID_HANDLE_VALUE;
}

void put(const char *text)
{
	DWORD written = 0;
	WriteFile(g_file, text, (DWORD)strlen(text), &written, nullptr);
}

void close_report()
{
	CloseHandle(g_file);
}

bool on_main_thread()
{
	return GetCurrentThreadId() == g_main_thread;
}

void put_time()
{
	SYSTEMTIME t;
	GetSystemTime(&t);
	char line[80];
	snprintf(line, sizeof(line), "When: %04d-%02d-%02d %02d:%02d UTC", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
	put(line);
}
#else
char g_path[1024];
int g_file = -1;
std::thread::id g_main_thread;

bool open_report()
{
	g_file = open(g_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	return g_file >= 0;
}

void put(const char *text)
{
	size_t left = strlen(text);
	while(left > 0)
	{
		ssize_t n = write(g_file, text, left);
		if(n <= 0)
			return;
		text += n;
		left -= (size_t)n;
	}
}

void close_report()
{
	close(g_file);
}

bool on_main_thread()
{
	return std::this_thread::get_id() == g_main_thread;
}

void put_time()
{
	time_t now = time(nullptr);
	struct tm t = {};
	gmtime_r(&now, &t);
	char line[80];
	snprintf(line, sizeof(line), "When: %04d-%02d-%02d %02d:%02d UTC", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min);
	put(line);
}
#endif

void put_frame(int number, const char *module, unsigned long long offset)
{
	// Only the file's name: the folders before it may have the user's name in them
	const char *name = module;
	for(const char *c = module; *c; c++)
		if(*c == '/' || *c == '\\')
			name = c + 1;
	char line[320];
	snprintf(line, sizeof(line), "%2d  %.200s+0x%llx\n", number, name, offset);
	put(line);
}

// Everything but the stack, which differs from system to system
void begin_report(const char *what)
{
	put("Farplay crash report\n");
	put(g_header);
	put("\n");
	put_time();
	char line[400];
	Uint64 seconds = (SDL_GetTicks() - g_started_ms) / 1000;
	snprintf(line, sizeof(line), ", after %llu:%02llu:%02llu\nWhat: %.300s\nWhere: %s thread\n\nCalls, the last one first\n",
		(unsigned long long)(seconds / 3600), (unsigned long long)(seconds / 60 % 60), (unsigned long long)(seconds % 60),
		what, on_main_thread() ? "the main" : "another");
	put(line);
}

void end_report()
{
	put("\nThe last lines of the log\n");
	unsigned count = g_note_count.load();
	for(unsigned i = count > kNotes ? count - kNotes : 0; i < count; i++)
	{
		char line[kNoteSize + 1];
		memcpy(line, g_notes[i % kNotes], kNoteSize);
		line[kNoteSize] = 0;
		put(line);
		put("\n");
	}
	close_report();
}

// ---------------------------------------------------------------------------
#ifdef _WIN32

void put_stack(const CONTEXT &start)
{
	CONTEXT context = start;
	int number = 0;
	auto put_address = [&number](unsigned long long address) {
		HMODULE module = nullptr;
		static wchar_t wide[1024];
		static char name[3072];
		SDL_strlcpy(name, "unknown", sizeof(name));
		if(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			(LPCWSTR)(uintptr_t)address, &module) && module)
		{
			DWORD length = GetModuleFileNameW(module, wide, (DWORD)(sizeof(wide) / sizeof(wide[0])) - 1);
			wide[length] = 0;
			if(length > 0)
				WideCharToMultiByte(CP_UTF8, 0, wide, -1, name, sizeof(name), nullptr, nullptr);
			put_frame(number++, name, address - (unsigned long long)(uintptr_t)module);
		}
		else
			put_frame(number++, name, address);
	};
#if defined(_M_X64) || defined(__x86_64__)
	for(int depth = 0; depth < 64 && context.Rip; depth++)
	{
		// The address a call returns to belongs to the line after the call
		put_address(depth == 0 ? context.Rip : context.Rip - 1);
		DWORD64 base = 0;
		const DWORD64 before = context.Rsp;
		PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &base, nullptr);
		if(function)
		{
			void *handler_data = nullptr;
			DWORD64 frame = 0;
			RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context.Rip, function, &context, &handler_data, &frame, nullptr);
		}
		else
		{
			// A function that calls nothing, or a jump to nowhere: the return address is on
			// top of the stack, if that can still be read
			SIZE_T got = 0;
			DWORD64 back = 0;
			if(!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(uintptr_t)context.Rsp, &back, sizeof(back), &got) || got != sizeof(back))
				break;
			context.Rip = back;
			context.Rsp += 8;
		}
		if(context.Rsp <= before)
			break;
	}
#else
	(void)context;
	void *frames[62];
	USHORT count = CaptureStackBackTrace(0, 62, frames, nullptr);
	for(USHORT i = 0; i < count; i++)
		put_address((unsigned long long)(uintptr_t)frames[i]);
#endif
}

void write_report(const char *what, const CONTEXT &context)
{
	if(g_written.exchange(true) || !open_report())
		return;
	begin_report(what);
	put_stack(context);
	end_report();
}

LONG WINAPI on_exception(EXCEPTION_POINTERS *info)
{
	const EXCEPTION_RECORD &record = *info->ExceptionRecord;
	static char what[200];
	switch(record.ExceptionCode)
	{
		case EXCEPTION_ACCESS_VIOLATION:
		case EXCEPTION_IN_PAGE_ERROR:
			snprintf(what, sizeof(what), "%s memory at 0x%llx that isn't there",
				record.NumberParameters >= 1 && record.ExceptionInformation[0] == 1 ? "writing to"
					: record.NumberParameters >= 1 && record.ExceptionInformation[0] == 8 ? "running code from" : "reading from",
				record.NumberParameters >= 2 ? (unsigned long long)record.ExceptionInformation[1] : 0ull);
			break;
		case EXCEPTION_STACK_OVERFLOW: SDL_strlcpy(what, "ran out of stack", sizeof(what)); break;
		case EXCEPTION_ILLEGAL_INSTRUCTION: SDL_strlcpy(what, "an instruction this processor doesn't know", sizeof(what)); break;
		case EXCEPTION_INT_DIVIDE_BY_ZERO: SDL_strlcpy(what, "a division by zero", sizeof(what)); break;
		case 0xE06D7363: SDL_strlcpy(what, "a C++ exception that nothing handled", sizeof(what)); break;
		default: snprintf(what, sizeof(what), "exception 0x%08lx", (unsigned long)record.ExceptionCode); break;
	}
	write_report(what, *info->ContextRecord);
	return EXCEPTION_CONTINUE_SEARCH; // what Windows does with crashes is up to its settings
}

void write_report_here(const char *what)
{
	CONTEXT context;
	RtlCaptureContext(&context);
	write_report(what, context);
}

void on_abort(int)
{
	write_report_here("the app or a library it uses gave up (abort)");
}

#else // --------------------------------------------------------------------

struct Walk
{
	int number = 0;
};

_Unwind_Reason_Code put_unwound(struct _Unwind_Context *context, void *arg)
{
	Walk *walk = (Walk *)arg;
	if(walk->number >= 64)
		return _URC_END_OF_STACK;
	int before = 0;
	uintptr_t address = _Unwind_GetIPInfo(context, &before);
	if(!address)
		return _URC_END_OF_STACK;
	if(!before)
		address--; // the call, not the line after it
	Dl_info info = {};
	if(dladdr((void *)address, &info) && info.dli_fname && info.dli_fbase)
		put_frame(walk->number++, info.dli_fname, (unsigned long long)(address - (uintptr_t)info.dli_fbase));
	else
		put_frame(walk->number++, "unknown", (unsigned long long)address);
	return _URC_NO_REASON;
}

void write_report_here(const char *what)
{
	if(g_written.exchange(true) || !open_report())
		return;
	begin_report(what);
	Walk walk;
	_Unwind_Backtrace(put_unwound, &walk);
	end_report();
}

const int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT};
struct sigaction g_before[sizeof(kSignals) / sizeof(kSignals[0])];

void on_signal(int signal, siginfo_t *info, void *)
{
	char what[200];
	switch(signal)
	{
		case SIGSEGV:
		case SIGBUS: snprintf(what, sizeof(what), "used memory at 0x%llx that isn't there", (unsigned long long)(uintptr_t)(info ? info->si_addr : nullptr)); break;
		case SIGILL:
		case SIGTRAP: snprintf(what, sizeof(what), "an instruction that can't be run"); break;
		case SIGFPE: snprintf(what, sizeof(what), "a calculation with no result, such as a division by zero"); break;
		default: snprintf(what, sizeof(what), "the app or a library it uses gave up (abort)"); break;
	}
	write_report_here(what);
	// Then whatever would have happened without us
	for(size_t i = 0; i < sizeof(kSignals) / sizeof(kSignals[0]); i++)
		sigaction(kSignals[i], &g_before[i], nullptr);
	raise(signal);
}

#endif // ------------------------------------------------------------------

[[noreturn]] void on_terminate()
{
	static char what[256];
	SDL_strlcpy(what, "a C++ exception that nothing handled", sizeof(what));
	if(std::exception_ptr current = std::current_exception())
	{
		try
		{
			std::rethrow_exception(current);
		}
		catch(const std::exception &e)
		{
			std::string text = crash_redact(e.what());
			snprintf(what, sizeof(what), "an exception that nothing handled: %.180s", text.c_str());
		}
		catch(...)
		{
		}
	}
	write_report_here(what);
	std::abort();
}

bool read_file(const std::string &path, std::string &text)
{
	size_t size = 0;
	void *data = SDL_LoadFile(path.c_str(), &size);
	if(!data)
		return false;
	text.assign((const char *)data, size);
	SDL_free(data);
	return !text.empty();
}

std::vector<std::string> saved_reports(const std::string &folder)
{
	std::vector<std::string> names;
	int count = 0;
	char **found = SDL_GlobDirectory(folder.c_str(), "crash-*.txt", 0, &count);
	for(int i = 0; found && i < count; i++)
		names.push_back(found[i]);
	SDL_free(found);
	std::sort(names.begin(), names.end()); // the date is in the name
	return names;
}

} // namespace

std::string crash_folder()
{
	std::string folder = pref_path() + "crashes/";
	return SDL_CreateDirectory(folder.c_str()) ? folder : std::string();
}

void crash_init(const std::string &folder)
{
	if(folder.empty())
		return;
	const std::string path = folder + kNewName;
	if(path.size() >= sizeof(g_path) / sizeof(g_path[0]))
		return;
	g_started_ms = SDL_GetTicks();
	g_written = false;
	snprintf(g_header, sizeof(g_header), "Farplay %s on %s, %d processors, %d MB of memory", app_version_text(), SDL_GetPlatform(),
		SDL_GetNumLogicalCPUCores(), SDL_GetSystemRAM());
	std::set_terminate(on_terminate);
#ifdef _WIN32
	if(MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, g_path, (int)(sizeof(g_path) / sizeof(g_path[0]))) <= 0)
		return;
	g_main_thread = GetCurrentThreadId();
	// Room to write the report in when the stack is what ran out
	ULONG reserve = 64 * 1024;
	SetThreadStackGuarantee(&reserve);
	SetUnhandledExceptionFilter(on_exception);
	signal(SIGABRT, on_abort);
#else
	SDL_strlcpy(g_path, path.c_str(), sizeof(g_path));
	g_main_thread = std::this_thread::get_id();
	// The handler gets a stack of its own, for when the stack is what ran out
	static char stack[128 * 1024];
	stack_t alternate = {};
	alternate.ss_sp = stack;
	alternate.ss_size = sizeof(stack);
	sigaltstack(&alternate, nullptr);
	for(size_t i = 0; i < sizeof(kSignals) / sizeof(kSignals[0]); i++)
	{
		struct sigaction action = {};
		action.sa_sigaction = on_signal;
		action.sa_flags = SA_SIGINFO | SA_ONSTACK;
		sigemptyset(&action.sa_mask);
		sigaction(kSignals[i], &action, &g_before[i]);
	}
#endif
}

std::string crash_redact(const std::string &line)
{
	// Dumps of what went over the network: rows of two-digit numbers
	int pairs = 0;
	for(size_t i = 0; i + 2 < line.size(); i++)
	{
		if(isxdigit((unsigned char)line[i]) && isxdigit((unsigned char)line[i + 1]) && line[i + 2] == ' ' && (i == 0 || line[i - 1] == ' '))
		{
			if(++pairs >= 6)
				return std::string();
			i += 2;
		}
	}

	std::string out;
	size_t i = 0;
	const size_t n = line.size();
	auto digit = [&line, n](size_t at) { return at < n && isdigit((unsigned char)line[at]); };
	auto hex = [&line, n](size_t at) { return at < n && isxdigit((unsigned char)line[at]); };
	auto word = [&line, n](size_t at) {
		return at < n && (isalnum((unsigned char)line[at]) || line[at] == '+' || line[at] == '=' || line[at] == '-' || line[at] == '_');
	};
	while(i < n)
	{
		const bool starts = i == 0 || !isalnum((unsigned char)line[i - 1]);
		if(starts && digit(i))
		{
			// 192.168.1.20
			size_t at = i;
			int parts = 0;
			while(parts < 4)
			{
				size_t from = at;
				while(digit(at) && at - from < 3)
					at++;
				if(at == from)
					break;
				parts++;
				if(parts < 4)
				{
					if(at >= n || line[at] != '.')
						break;
					at++;
				}
			}
			if(parts == 4 && !digit(at) && !(at < n && line[at] == '.' && digit(at + 1)))
			{
				out += "[address]";
				i = at;
				continue;
			}
		}
		if(starts && (hex(i) || line[i] == ':'))
		{
			// fe80::1, 00:1f:a7:01:02:03: three colons or more among hexadecimal digits
			size_t at = i;
			int colons = 0;
			while(at < n && (hex(at) || line[at] == ':'))
				colons += line[at++] == ':';
			if(colons >= 3 || (colons >= 2 && line.compare(i, at - i, "::") != 0 && line.substr(i, at - i).find("::") != std::string::npos))
			{
				out += "[address]";
				i = at;
				continue;
			}
		}
		// The folder named after the user: what comes after it is enough
		bool folder = false;
		for(const char *home : {"/home/", "/Users/", "\\Users\\", "\\users\\"})
		{
			const size_t length = strlen(home);
			if(line.compare(i, length, home) == 0)
			{
				size_t end = line.find_first_of("/\\", i + length);
				out += home;
				out += "[user]";
				i = end == std::string::npos ? n : end;
				folder = true;
				break;
			}
		}
		if(folder)
			continue;
		if(word(i) && (i == 0 || !word(i - 1)))
		{
			// Keys and tokens: long, and with digits in them
			size_t at = i;
			bool digits = false;
			while(word(at))
				digits |= digit(at++);
			if(at - i >= 16 && digits)
			{
				out += "[code]";
				i = at;
				continue;
			}
			out.append(line, i, at - i);
			i = at;
			continue;
		}
		out += line[i++];
	}
	return out;
}

void crash_note(const char *line)
{
	std::string text = crash_redact(line);
	if(text.empty())
		return;
	SDL_strlcpy(g_notes[g_note_count.fetch_add(1) % kNotes], text.c_str(), kNoteSize);
}

bool take_new_crash(const std::string &folder, std::string &text, std::string &path)
{
	if(folder.empty())
		return false;
	const std::string fresh = folder + kNewName;
	SDL_PathInfo info;
	if(!SDL_GetPathInfo(fresh.c_str(), &info) || !read_file(fresh, text))
		return false;
	SDL_DateTime t = {};
	SDL_TimeToDateTime(info.modify_time, &t, true);
	char name[64];
	SDL_snprintf(name, sizeof(name), "crash-%04d-%02d-%02d-%02d%02d%02d.txt", t.year, t.month, t.day, t.hour, t.minute, t.second);
	path = folder + name;
	if(!SDL_RenamePath(fresh.c_str(), path.c_str()))
	{
		// It must not be shown again at every start
		SDL_RemovePath(fresh.c_str());
		path.clear();
	}
	std::vector<std::string> names = saved_reports(folder);
	for(size_t i = 0; i + kKeep < names.size(); i++)
		SDL_RemovePath((folder + names[i]).c_str());
	return true;
}

bool load_newest_crash(const std::string &folder, std::string &text, std::string &path)
{
	if(folder.empty())
		return false;
	std::vector<std::string> names = saved_reports(folder);
	if(names.empty())
		return false;
	path = folder + names.back();
	return read_file(path, text);
}

namespace {

// Where the compiler can't see what is coming
void write_through(volatile int *where)
{
	*where = 1;
}

int *volatile g_nowhere = nullptr;

} // namespace

void crash_on_purpose(const std::string &kind)
{
	if(kind == "memory")
		write_through(g_nowhere);
	else if(kind == "exception")
		throw std::runtime_error("a test of the crash report");
	else if(kind == "abort")
		std::abort();
	else if(kind == "thread")
		std::thread([] { write_through(g_nowhere); }).join();
}

} // namespace fp
