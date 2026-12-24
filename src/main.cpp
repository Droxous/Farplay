// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "app.h"
#include "crash.h"

#include <csignal>
#include <string>

SDL_AppResult SDL_AppInit(void **appstate, int argc, char **argv)
{
#if !defined(SDL_PLATFORM_WINDOWS)
	// Sending on a connection that is gone fails, and that is dealt with where it happens. Without
	// this it ends the whole app: an iPhone may close an app's sockets while it is suspended.
	signal(SIGPIPE, SIG_IGN);
#endif
	bool demo = false;
	std::string crash;
	for(int i = 1; i < argc; i++)
	{
		const std::string arg = argv[i];
		demo |= arg == "--demo";
		// To see that crash reports work: --crash memory, exception, abort or thread
		if(arg == "--crash" && i + 1 < argc)
			crash = argv[++i];
	}
	if(!demo)
		fp::crash_init(fp::crash_folder());
	if(!crash.empty())
		fp::crash_on_purpose(crash);

	fp::App *app = new fp::App();
	*appstate = app;
	if(!app->init(argc, argv))
	{
		SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Farplay", "Farplay couldn't start. See the log for details.", nullptr);
		return SDL_APP_FAILURE;
	}
	if(app->finished())
		return SDL_APP_SUCCESS;
	return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppEvent(void *appstate, SDL_Event *event)
{
	((fp::App *)appstate)->handle_event(*event);
	return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppIterate(void *appstate)
{
	return ((fp::App *)appstate)->iterate() ? SDL_APP_CONTINUE : SDL_APP_SUCCESS;
}

void SDL_AppQuit(void *appstate, SDL_AppResult)
{
	delete (fp::App *)appstate;
}
