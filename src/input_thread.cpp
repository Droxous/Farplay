// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "input_thread.h"

#include <SDL3/SDL.h>

#include <utility>

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#endif

namespace fp {

namespace {

// Controllers report every 1 to 8 ms, depending on the kind and the cable
constexpr Uint32 kIntervalMs = 2;

} // namespace

InputLock::InputLock()
{
	SDL_LockJoysticks();
}

InputLock::~InputLock()
{
	SDL_UnlockJoysticks();
}

bool InputThread::supported()
{
#if defined(SDL_PLATFORM_WINDOWS) || (defined(SDL_PLATFORM_LINUX) && !defined(SDL_PLATFORM_ANDROID))
	return true;
#else
	return false;
#endif
}

InputThread::~InputThread()
{
	stop();
}

void InputThread::start(std::function<void()> tick)
{
	if(thread_.joinable())
		return;
	stop_ = false;
	thread_ = std::thread([this, tick = std::move(tick)] {
#ifdef _WIN32
		// Some kinds of controllers are looked for through COM
		const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
		SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
		while(!stop_)
		{
			SDL_UpdateGamepads();
			tick();
			SDL_Delay(kIntervalMs);
		}
#ifdef _WIN32
		if(SUCCEEDED(com))
			CoUninitialize();
#endif
	});
}

void InputThread::stop()
{
	if(!thread_.joinable())
		return;
	stop_ = true;
	thread_.join();
}

} // namespace fp
