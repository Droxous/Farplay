// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "stream_tuning.h"
#include "log.h"

#include <SDL3/SDL.h>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#else
#include <sys/socket.h>
#endif

namespace fp {

namespace {

bool g_active = false;

#ifdef _WIN32

// --- Wi-Fi ---
// The few pieces of wlanapi.h that are needed. The library is loaded while running rather
// than linked: Windows editions without the wireless service don't have it, and the app
// has to start there too.
struct WlanInterfaceInfo
{
	GUID guid;
	WCHAR description[256];
	DWORD state;
};
struct WlanInterfaceInfoList
{
	DWORD count;
	DWORD index;
	WlanInterfaceInfo items[1];
};
constexpr DWORD kWlanClientVersion = 2;
constexpr DWORD kWlanStateConnected = 1;
constexpr DWORD kWlanOpcodeBackgroundScan = 2;
constexpr DWORD kWlanOpcodeMediaStreamingMode = 3;

typedef DWORD(WINAPI *WlanOpenHandleFn)(DWORD, PVOID, PDWORD, PHANDLE);
typedef DWORD(WINAPI *WlanCloseHandleFn)(HANDLE, PVOID);
typedef DWORD(WINAPI *WlanEnumInterfacesFn)(HANDLE, PVOID, WlanInterfaceInfoList **);
typedef DWORD(WINAPI *WlanSetInterfaceFn)(HANDLE, const GUID *, DWORD, DWORD, const PVOID, PVOID);
typedef VOID(WINAPI *WlanFreeMemoryFn)(PVOID);
typedef HRESULT(WINAPI *DwmEnableMMCSSFn)(BOOL);

HMODULE g_wlan_lib = nullptr;
HANDLE g_wlan_client = nullptr;
HMODULE g_dwm_lib = nullptr;
DWORD g_previous_priority_class = 0;

template<typename Fn> Fn library_function(HMODULE lib, const char *name)
{
	return reinterpret_cast<Fn>(reinterpret_cast<void *>(GetProcAddress(lib, name)));
}

void wlan_begin()
{
	g_wlan_lib = LoadLibraryExW(L"wlanapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if(!g_wlan_lib)
		return;
	auto open = library_function<WlanOpenHandleFn>(g_wlan_lib, "WlanOpenHandle");
	auto enumerate = library_function<WlanEnumInterfacesFn>(g_wlan_lib, "WlanEnumInterfaces");
	auto set = library_function<WlanSetInterfaceFn>(g_wlan_lib, "WlanSetInterface");
	auto free_memory = library_function<WlanFreeMemoryFn>(g_wlan_lib, "WlanFreeMemory");
	auto close = library_function<WlanCloseHandleFn>(g_wlan_lib, "WlanCloseHandle");
	if(!open || !enumerate || !set || !free_memory || !close)
		return;
	DWORD version = 0;
	HANDLE client = nullptr;
	if(open(kWlanClientVersion, nullptr, &version, &client) != ERROR_SUCCESS || !client)
		return;
	// Both settings last as long as this handle is open, and only apply to a connected adapter
	g_wlan_client = client;
	WlanInterfaceInfoList *list = nullptr;
	if(enumerate(client, nullptr, &list) != ERROR_SUCCESS || !list)
		return;
	int tuned = 0;
	for(DWORD i = 0; i < list->count; i++)
	{
		if(list->items[i].state != kWlanStateConnected)
			continue;
		BOOL on = TRUE, off = FALSE;
		bool streaming = set(client, &list->items[i].guid, kWlanOpcodeMediaStreamingMode, sizeof(on), &on, nullptr) == ERROR_SUCCESS;
		bool no_scan = set(client, &list->items[i].guid, kWlanOpcodeBackgroundScan, sizeof(off), &off, nullptr) == ERROR_SUCCESS;
		if(streaming || no_scan)
			tuned++;
	}
	free_memory(list);
	if(tuned)
		LOGI("Wi-Fi set up for streaming (no background scans) on %d adapter(s)", tuned);
}

void wlan_end()
{
	if(g_wlan_client && g_wlan_lib)
	{
		if(auto close = library_function<WlanCloseHandleFn>(g_wlan_lib, "WlanCloseHandle"))
			close(g_wlan_client, nullptr);
	}
	g_wlan_client = nullptr;
	if(g_wlan_lib)
		FreeLibrary(g_wlan_lib);
	g_wlan_lib = nullptr;
}

void desktop_priority(bool on)
{
	if(on && !g_dwm_lib)
		g_dwm_lib = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if(!g_dwm_lib)
		return;
	if(auto enable = library_function<DwmEnableMMCSSFn>(g_dwm_lib, "DwmEnableMMCSS"))
		enable(on ? TRUE : FALSE);
	if(!on)
	{
		FreeLibrary(g_dwm_lib);
		g_dwm_lib = nullptr;
	}
}

// Windows slows down apps it considers to be in the background (a covered or minimised
// window is enough) and stops honouring their timers. A stream needs neither.
void power_saving(bool allowed)
{
#ifdef PROCESS_POWER_THROTTLING_CURRENT_VERSION
	PROCESS_POWER_THROTTLING_STATE state = {};
	state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
	if(allowed)
	{
		// Back to the system deciding
		SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
		return;
	}
	const ULONG speed = 0x1;            // PROCESS_POWER_THROTTLING_EXECUTION_SPEED
	const ULONG timer_resolution = 0x4; // PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION, Windows 11
	state.ControlMask = speed | timer_resolution;
	state.StateMask = 0;
	if(!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state)))
	{
		state.ControlMask = speed;
		SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
	}
#else
	(void)allowed;
#endif
}

void platform_begin()
{
	wlan_begin();
	desktop_priority(true);
	power_saving(false);
	g_previous_priority_class = GetPriorityClass(GetCurrentProcess());
	if(g_previous_priority_class == NORMAL_PRIORITY_CLASS)
		SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
	else
		g_previous_priority_class = 0; // chosen by the user or already raised: left alone
}

void platform_end()
{
	if(g_previous_priority_class)
		SetPriorityClass(GetCurrentProcess(), g_previous_priority_class);
	g_previous_priority_class = 0;
	power_saving(true);
	desktop_priority(false);
	wlan_end();
}

#else

void platform_begin() {}
void platform_end() {}

#endif

} // namespace

void stream_tuning_begin()
{
	if(g_active)
		return;
	g_active = true;
	// The main thread reads the controller and puts the picture on screen
	SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
	platform_begin();
}

void stream_tuning_end()
{
	if(!g_active)
		return;
	g_active = false;
	platform_end();
	SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_NORMAL);
}

int stream_receive_buffer(uintptr_t socket, int bytes)
{
#ifdef _WIN32
	SOCKET s = (SOCKET)socket;
	typedef int Length;
#else
	int s = (int)socket;
	typedef socklen_t Length;
#endif
	int size = 0;
	Length length = sizeof(size);
	if(getsockopt(s, SOL_SOCKET, SO_RCVBUF, (char *)&size, &length) != 0)
		return 0;
	if(size >= bytes)
		return size;
	// The system may grant less than is asked for; what it did grant is read back
	setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&bytes, sizeof(bytes));
	int after = 0;
	length = sizeof(after);
	if(getsockopt(s, SOL_SOCKET, SO_RCVBUF, (char *)&after, &length) != 0)
		return 0;
	return after;
}

void stream_thread_raise_priority()
{
	static thread_local bool raised = false;
	if(raised)
		return;
	raised = true;
	SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
}

} // namespace fp
