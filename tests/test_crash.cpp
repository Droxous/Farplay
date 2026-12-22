// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "test.h"

#include "crash.h"
#include "util.h"
#include "version.h"

#include <SDL3/SDL.h>

using namespace fp;

namespace {

struct CrashFolder
{
	std::string path;
	CrashFolder()
	{
		path = pref_path() + "crash-test-" + std::to_string(SDL_GetTicksNS()) + "/";
		SDL_CreateDirectory(path.c_str());
	}
	~CrashFolder()
	{
		for(const std::string &name : names())
			SDL_RemovePath((path + name).c_str());
		SDL_RemovePath(path.c_str());
	}
	std::vector<std::string> names() const
	{
		std::vector<std::string> out;
		int count = 0;
		char **found = SDL_GlobDirectory(path.c_str(), nullptr, 0, &count);
		for(int i = 0; found && i < count; i++)
			out.push_back(found[i]);
		SDL_free(found);
		return out;
	}
};

// Runs this program again and lets it crash. False if it couldn't be started.
bool crash_child(const char *kind, const std::string &folder, int &exit_code)
{
	const char *args[] = {fptest::program, "--crash", kind, folder.c_str(), nullptr};
	SDL_PropertiesID props = SDL_CreateProperties();
	SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void *)args);
	SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_NULL);
	SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
	SDL_Process *process = SDL_CreateProcessWithProperties(props);
	SDL_DestroyProperties(props);
	if(!process)
	{
		std::printf("    could not start it: %s\n", SDL_GetError());
		return false;
	}
	bool ended = SDL_WaitProcess(process, true, &exit_code);
	SDL_DestroyProcess(process);
	return ended;
}

bool contains(const std::string &text, const char *what)
{
	return text.find(what) != std::string::npos;
}

} // namespace

TEST(crash_writes_a_report)
{
	struct Kind
	{
		const char *name;
		const char *what;
		const char *where;
	};
	for(const Kind &kind : {Kind{"memory", "at 0x0", "the main thread"}, Kind{"abort", "gave up", "the main thread"},
		Kind{"exception", "exception", "the main thread"}, Kind{"thread", "at 0x0", "another thread"}})
	{
		CrashFolder folder;
		int code = 0;
		CHECK(crash_child(kind.name, folder.path, code));
		CHECK(code != 0);
		std::string text, path;
		CHECK(take_new_crash(folder.path, text, path));
		if(!contains(text, kind.what) || !contains(text, kind.where))
			std::printf("    %s:\n%s\n", kind.name, text.c_str());
		CHECK(contains(text, "Farplay crash report"));
		CHECK(contains(text, app_version_text()));
		CHECK(contains(text, kind.what));
		CHECK(contains(text, kind.where));
		// Where it was: the program itself has to be among the calls
		CHECK(contains(text, "farplay_tests"));
		CHECK(contains(text, "+0x"));
		CHECK(contains(text, "the last thing before the crash"));
		CHECK(!contains(text, "192.168"));
		CHECK(contains(text, "[address]"));
		// It is told about once, and can be looked up later
		std::string again, again_path;
		CHECK(!take_new_crash(folder.path, again, again_path));
		CHECK(load_newest_crash(folder.path, again, again_path));
		CHECK(again == text);
		CHECK(again_path == path);
	}
}

TEST(crash_reports_do_not_pile_up)
{
	CrashFolder folder;
	std::string text, path;
	CHECK(!take_new_crash(folder.path, text, path));
	CHECK(!load_newest_crash(folder.path, text, path));
	CHECK(!take_new_crash(std::string(), text, path));
	for(int i = 0; i < 14; i++)
	{
		char name[64];
		SDL_snprintf(name, sizeof(name), "crash-2020-01-%02d-120000.txt", i + 1);
		SDL_SaveFile((folder.path + name).c_str(), "old", 3);
	}
	SDL_SaveFile((folder.path + "new.txt").c_str(), "fresh", 5);
	CHECK(take_new_crash(folder.path, text, path));
	CHECK(text == "fresh");
	CHECK_EQ(folder.names().size(), 10u);
	CHECK(load_newest_crash(folder.path, text, path));
	CHECK(text == "fresh");
}

TEST(crash_reports_name_nobody)
{
	auto same = [](const char *in, const char *out) {
		std::string got = crash_redact(in);
		if(got != out)
			std::printf("    \"%s\" became \"%s\"\n", in, got.c_str());
		return got == out;
	};
	CHECK(same("[   1.234] I Stream connected", "[   1.234] I Stream connected"));
	CHECK(same("connecting to 192.168.1.20:9295", "connecting to [address]:9295"));
	CHECK(same("10.0.0.1", "[address]"));
	CHECK(same("from fe80::1a2b:3c4d and 2001:db8::7", "from [address] and [address]"));
	CHECK(same("mac 00:1f:a7:01:02:03 found", "mac [address] found"));
	CHECK(same("at 12:34:56 UTC", "at 12:34:56 UTC"));
	CHECK(same("StreamSession::start", "StreamSession::start"));
	CHECK(same("version 0.2.0.", "version 0.2.0."));
	CHECK(same("/home/sam/.local/share/Farplay/farplay.log", "/home/[user]/.local/share/Farplay/farplay.log"));
	CHECK(same("C:\\Users\\Sam Doe\\AppData\\x.log", "C:\\Users\\[user]\\AppData\\x.log"));
	CHECK(same("duid 0000000700410080a1b2c3d4e5f6a7b8 online", "duid [code] online"));
	CHECK(same("token eyJhbGciOiJIUzI1NiJ9 expired", "token [code] expired"));
	CHECK(same("hevc_d3d11va decoder, 1920x1080", "hevc_d3d11va decoder, 1920x1080"));
	CHECK(same("offset 0  12 34 56 78 9a bc de f0", ""));
	CHECK(same("", ""));
}
