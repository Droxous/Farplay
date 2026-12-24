// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "app.h"
#include "crash.h"
#include "direct_video.h"

#include "http.h"
#include "log.h"
#include "main_queue.h"
#include "report_files.h"
#include "ui.h"
#include "screenshot.h"
#include "shortcuts.h"
#include "stream_tuning.h"
#include "util.h"
#include "version.h"

#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

extern "C" {
#include <libavutil/frame.h>
}

#if !defined(_WIN32)
#include <openssl/crypto.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <system_error>
#include <thread>

extern "C" {
extern const unsigned char icon_png[];
extern const size_t icon_png_size;
}


#ifdef FARPLAY_EMBED_CA_BUNDLE
extern "C" {
extern const unsigned char ca_bundle_pem[];
extern const size_t ca_bundle_pem_size;
}
#endif

namespace fp {

namespace {

// Phones give apps no certificate file to verify HTTPS servers with, so the app brings
// its own: as a file for the streaming core's requests, in memory for ours.
void install_ca_bundle()
{
#ifdef FARPLAY_EMBED_CA_BUNDLE
	std::string pem((const char *)ca_bundle_pem, ca_bundle_pem_size);
	http_set_ca_bundle(pem);
	std::string path = pref_path() + "cacert.pem";
	size_t existing_size = 0;
	void *existing = SDL_LoadFile(path.c_str(), &existing_size);
	bool same = existing && existing_size == pem.size() && memcmp(existing, pem.data(), pem.size()) == 0;
	SDL_free(existing);
	if(!same && !SDL_SaveFile(path.c_str(), pem.data(), pem.size()))
	{
		LOGE("Writing %s failed: %s", path.c_str(), SDL_GetError());
		return;
	}
	SDL_setenv_unsafe("SSL_CERT_FILE", path.c_str(), 1);
#endif
}

const Uint64 kWakeResendMs = 2000;
const Uint64 kWakeResendForMs = 20000;
const Uint64 kWakeTimeoutMs = 90000;
const Uint64 kReadyGraceMs = 1500;
const Uint64 kRetryDelayMs = 1500;
const Uint64 kRetryWindowMs = 25000;
const int kMaxAttempts = 3;
const Uint64 kCancelForceMs = 6000;
const Uint64 kSettingsSaveDelayMs = 800;
// How long a console may take to answer before it counts as not being on this network
const Uint64 kDiscoveryGraceMs = 3000;
// Right after the start a paired console gets this long to answer at home, before the way
// over the internet is taken
const Uint64 kLookFirstMs = 1500;
// Trying to get a stream back ends after this long
const Uint64 kPatienceHomeMs = 45000;
const Uint64 kPatienceInternetMs = 60000;
// Each of these wakes the console and looks for a route again
const int kReachedAtMost = 3;
// A console that hasn't answered for so long isn't on this network any more
const Uint64 kGoneFromHomeMs = 8000;
// The loop never stands still for so long: this device was asleep
const int64_t kSleptS = 5 * 60;
// Pictures of a running stream are never further apart than this (30 a second is 33 ms)
const Uint64 kPictureFlowMs = 50;

int state_rank(const ConsoleEntry &c)
{
	if(c.ready())
		return 0;
	if(c.standby())
		return 1;
	if(c.discovered)
		return 2;
	if(c.psn)
		return 3;
	return 4;
}

} // namespace

std::string ConsoleEntry::key() const
{
	if(has_mac)
		return "mac:" + hex_encode(mac.data(), mac.size());
	if(discovered)
		return "addr:" + host.addr;
	if(manual)
		return "manual:" + manual_address;
	return "psn:" + duid;
}

std::vector<ConsoleEntry> merge_consoles(const std::vector<DiscoveredHost> &discovered,
	const Settings &settings, const std::vector<psn::Device> &psn_devices)
{
	std::vector<ConsoleEntry> out;
	auto find_by_mac = [&out](const std::array<uint8_t, 6> &mac) -> ConsoleEntry * {
		for(auto &e : out)
			if(e.has_mac && e.mac == mac)
				return &e;
		return nullptr;
	};
	// Which entry answered at each typed-in address
	std::map<std::string, size_t> by_manual_address;

	for(const auto &h : discovered)
	{
		ConsoleEntry *e = h.mac_valid ? find_by_mac(h.mac) : nullptr;
		if(!e && !h.mac_valid)
		{
			for(auto &c : out)
				if(c.discovered && !c.has_mac && c.host.addr == h.addr)
					e = &c;
		}
		if(e)
		{
			// Seen twice (e.g. by broadcast and at a typed-in address): keep the more useful answer
			bool better = (h.state == CHIAKI_DISCOVERY_HOST_STATE_READY && !e->ready()) || (e->host.manual && !h.manual && h.state == e->host.state);
			if(better)
			{
				e->host = h;
				e->address = h.addr;
			}
		}
		else
		{
			ConsoleEntry n;
			n.name = h.name.empty() ? h.addr : h.name;
			n.ps5 = h.ps5;
			n.discovered = true;
			n.host = h;
			n.has_mac = h.mac_valid;
			n.mac = h.mac;
			n.address = h.addr;
			out.push_back(std::move(n));
			e = &out.back();
		}
		if(!h.manual_host.empty())
			by_manual_address[h.manual_host] = (size_t)(e - out.data());
	}

	for(const auto &r : settings.registered_hosts)
	{
		ConsoleEntry *e = find_by_mac(r.mac);
		if(!e)
		{
			ConsoleEntry n;
			n.name = r.nickname.empty() ? (r.is_ps5() ? "PS5" : "PS4") : r.nickname;
			n.ps5 = r.is_ps5();
			n.has_mac = true;
			n.mac = r.mac;
			out.push_back(std::move(n));
			e = &out.back();
		}
		e->registered = true;
		if(!r.duid.empty())
			e->duid = r.duid;
	}

	for(const auto &m : settings.manual_hosts)
	{
		ConsoleEntry *e = nullptr;
		std::vector<uint8_t> mac;
		if(!m.mac_hex.empty() && hex_decode(m.mac_hex, mac) && mac.size() == 6)
		{
			std::array<uint8_t, 6> arr{};
			std::copy(mac.begin(), mac.end(), arr.begin());
			e = find_by_mac(arr);
		}
		if(!e)
		{
			auto it = by_manual_address.find(m.address);
			if(it != by_manual_address.end())
				e = &out[it->second];
		}
		if(!e)
		{
			for(auto &c : out)
			{
				if(c.discovered && c.host.addr == m.address)
				{
					e = &c;
					break;
				}
			}
		}
		if(!e)
		{
			ConsoleEntry n;
			n.name = m.address;
			out.push_back(std::move(n));
			e = &out.back();
		}
		e->manual = true;
		e->manual_address = m.address;
		if(e->address.empty())
			e->address = m.address;
	}

	for(const auto &d : psn_devices)
	{
		if(!d.remoteplay_enabled)
			continue;
		ConsoleEntry *e = nullptr;
		for(auto &c : out)
		{
			if(!c.duid.empty() && c.duid == d.duid)
			{
				e = &c;
				break;
			}
		}
		if(!e)
		{
			// The account's console list has no MAC address; the name is all there is to go by
			for(auto &c : out)
			{
				if(!c.psn && c.duid.empty() && c.ps5 == d.ps5 && (c.registered || c.discovered) && c.name == d.name)
				{
					e = &c;
					break;
				}
			}
		}
		if(!e)
		{
			ConsoleEntry n;
			n.name = d.name.empty() ? (d.ps5 ? "PS5" : "PS4") : d.name;
			n.ps5 = d.ps5;
			out.push_back(std::move(n));
			e = &out.back();
		}
		e->psn = true;
		e->duid = d.duid;
	}

	std::stable_sort(out.begin(), out.end(), [](const ConsoleEntry &a, const ConsoleEntry &b) {
		int ra = state_rank(a), rb = state_rank(b);
		if(ra != rb)
			return ra < rb;
		return to_lower(a.name) < to_lower(b.name);
	});
	return out;
}

bool quit_reason_is_retryable(ChiakiQuitReason reason)
{
	switch(reason)
	{
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN:
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_CONNECTION_REFUSED:
		case CHIAKI_QUIT_REASON_CTRL_UNKNOWN:
		case CHIAKI_QUIT_REASON_CTRL_CONNECT_FAILED:
		case CHIAKI_QUIT_REASON_CTRL_CONNECTION_REFUSED:
		case CHIAKI_QUIT_REASON_STREAM_CONNECTION_UNKNOWN:
			return true;
		default:
			return false;
	}
}

int next_try_ms(bool psn, int tries, int reached, uint64_t since_start_ms)
{
	static const int home[] = {1000, 2000, 4000, 8000};
	static const int internet[] = {3000, 6000, 12000};
	const int step = std::max(tries - 1, 0);
	const int wait = psn ? internet[std::min(step, 2)] : home[std::min(step, 3)];
	if(psn && reached >= kReachedAtMost)
		return -1;
	return since_start_ms + (uint64_t)wait <= (psn ? kPatienceInternetMs : kPatienceHomeMs) ? wait : -1;
}

uint64_t psn_retry_ms(int failures)
{
	return failures <= 1 ? 5000 : failures == 2 ? 15000 : failures == 3 ? 60000 : 5 * 60 * 1000;
}

std::string describe_quit_reason(ChiakiQuitReason reason, const std::string &detail, bool psn)
{
	std::string text;
	switch(reason)
	{
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_CONNECTION_REFUSED:
		case CHIAKI_QUIT_REASON_CTRL_CONNECTION_REFUSED:
			text = "The console refused the connection. Check that it is on and that Remote Play is enabled "
				"(Settings > System > Remote Play).";
			break;
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_IN_USE:
			text = "Remote Play is already in use on this console. Disconnect the other device first.";
			break;
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_CRASH:
			text = "Remote Play on the console stopped working. Restart the console and try again.";
			break;
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_VERSION_MISMATCH:
			text = "The console's system software and this version of Farplay don't match. "
				"Update Farplay, or pair with the console again after a system software update.";
			break;
		case CHIAKI_QUIT_REASON_CTRL_CONNECT_FAILED:
		case CHIAKI_QUIT_REASON_CTRL_UNKNOWN:
			text = psn ? "The console couldn't be reached over the internet. Some routers and mobile networks block the "
					"direct path Remote Play needs; try another network."
				: "The console couldn't be reached. Check that it is on or in rest mode, and on the same network as this device. "
					"If it is switched off completely, it has to be turned on with its power button.";
			break;
		case CHIAKI_QUIT_REASON_STREAM_CONNECTION_UNKNOWN:
			text = "The connection to the console was lost.";
			break;
		case CHIAKI_QUIT_REASON_STREAM_CONNECTION_REMOTE_DISCONNECTED:
			text = "The console ended the session.";
			break;
		case CHIAKI_QUIT_REASON_STREAM_CONNECTION_REMOTE_SHUTDOWN:
			text = "The console was turned off or put into rest mode.";
			break;
		case CHIAKI_QUIT_REASON_PSN_REGIST_FAILED:
			text = "Linking this device with the console through PlayStation Network failed. "
				"Pair with the console on your home network once, then try again.";
			break;
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN:
			text = psn ? "The connection through PlayStation Network couldn't be set up."
				: "The console didn't accept the session. If you recently reset the console or changed accounts, pair with it again.";
			break;
		case CHIAKI_QUIT_REASON_NONE:
			// What the streaming core leaves when no path for the picture could be opened
			text = psn ? "The console couldn't be reached over the internet. Some routers and mobile networks block the "
					"direct path Remote Play needs; try another network."
				: "The session ended unexpectedly.";
			break;
		default:
			text = "The session ended unexpectedly.";
			break;
	}
	if(!detail.empty() && detail != chiaki_quit_reason_string(reason))
		text += "\n\nDetails: " + detail;
	return text;
}

App::App() = default;

App::~App()
{
	shutdown();
	SDL_RemoveEventWatch(pad_event_watch, &gamepads_);
}

// Called by SDL the moment something is reported, on the thread that reads the controllers:
// while a stream runs that isn't the main thread (see InputThread)
bool App::pad_event_watch(void *userdata, SDL_Event *event)
{
	if(event->type != SDL_EVENT_GAMEPAD_ADDED && event->type != SDL_EVENT_GAMEPAD_REMOVED)
		((Gamepads *)userdata)->handle_event(*event);
	return true;
}

bool App::init(int argc, char **argv)
{
	int window_w = 0, window_h = 0;
	bool verbose = false;
	for(int i = 1; i < argc; i++)
	{
		std::string arg = argv[i];
		auto next = [&]() -> std::string { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
		if(arg == "--settings")
			settings_path_ = next();
		else if(arg == "--screenshot")
			screenshot_path_ = next();
		else if(arg == "--frames")
			screenshot_after_frames_ = atoi(next().c_str());
		else if(arg == "--demo")
		{
			demo_mode_ = next();
			// "home+pad": as it looks with a controller in hand
			if(demo_mode_.size() > 4 && demo_mode_.compare(demo_mode_.size() - 4, 4, "+pad") == 0)
			{
				demo_mode_.resize(demo_mode_.size() - 4);
				demo_pad_ = true;
			}
		}
		else if(arg == "--scale")
			scale_override_ = (float)atof(next().c_str());
		else if(arg == "--size")
		{
			std::string size = next();
			if(sscanf(size.c_str(), "%dx%d", &window_w, &window_h) != 2)
				window_w = window_h = 0;
		}
		else if(arg == "--connect")
			auto_connect_ = next();
		else if(arg == "--wake")
			wake_target_ = next();
		else if(arg == "--headless")
			headless_ = true;
		else if(arg == "--verbose")
			verbose = true;
	}
	if(!screenshot_path_.empty() && screenshot_after_frames_ <= 0)
		screenshot_after_frames_ = 10;

	SDL_SetAppMetadata("Farplay", app_version(), "io.github.farplay");
	SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, "1");
	SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
	SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");
	SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
	SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
	// A mouse on a phone or tablet is a mouse, and not also a finger
	SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
	// Sound goes to the device in small portions (about 10 ms), so less of it is on its way at any time
	SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512");
	// On Windows the graphics device is otherwise made for one thread only, and the
	// decoder, which works on a thread of its own, could not share it (direct video)
	SDL_SetHint(SDL_HINT_RENDER_DIRECT3D_THREADSAFE, "1");
	// What closing the window means is decided here (see close_requested)
	SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
	// The display stays on during a stream and while one is being set up, and only then (see iterate)
	SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");

	if(!wake_target_.empty())
	{
		// Nothing but the wake-up signal: no window, and gone again right away
		if(settings_path_.empty())
			settings_path_ = pref_path() + "settings.json";
		settings.load(settings_path_);
		finished_ = true;
		if(chiaki_lib_init() != CHIAKI_ERR_SUCCESS)
			return false;
		run_wake();
		return true;
	}

	if(settings_path_.empty())
		settings_path_ = pref_path() + "settings.json";
	log_init(demo_mode_.empty() ? pref_path() + "farplay.log" : std::string());
	LOGI("Farplay %s on %s", app_version_text(), SDL_GetPlatform());

#if defined(SDL_PLATFORM_LINUX)
	if(demo_mode_.empty())
	{
		// The settings proper are read further down; this has to be known before
		Settings early;
		direct_video_prepare_window(early.load(settings_path_) && early.direct_video && early.hardware_decoding);
	}
#endif
	if(!SDL_Init(SDL_INIT_VIDEO))
	{
		LOGE("Starting the video system failed: %s", SDL_GetError());
		return false;
	}
	if(!SDL_InitSubSystem(SDL_INIT_AUDIO))
		LOGW("No sound: %s", SDL_GetError());
	if(!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
		LOGW("No game controller support: %s", SDL_GetError());
	// Two more events for every report of a controller, which nothing here listens to
	SDL_SetEventEnabled(SDL_EVENT_JOYSTICK_UPDATE_COMPLETE, false);
	SDL_SetEventEnabled(SDL_EVENT_GAMEPAD_UPDATE_COMPLETE, false);
	if(!SDL_InitSubSystem(SDL_INIT_SENSOR))
		LOGW("No motion sensor support: %s", SDL_GetError());

	if(demo_mode_.empty() || demo_mode_ == "saved")
	{
		switch(settings.load_or_recover(settings_path_))
		{
			case Settings::LoadResult::Recovered:
				toast("The settings file was damaged. The settings from an earlier start are used.");
				// Into a file of their own right away: another start without one would be the first
				save_settings();
				break;
			case Settings::LoadResult::Damaged:
				toast("The settings file was damaged and couldn't be repaired. Consoles have to be paired again.");
				break;
			case Settings::LoadResult::Locked:
				settings_locked_ = true;
				toast("The settings file can't be read right now. Changes won't be kept; try starting Farplay again.");
				break;
			case Settings::LoadResult::Loaded:
				note_settings_saved();
				break;
			case Settings::LoadResult::Missing:
				break;
		}
	}
	if(verbose)
		settings.verbose_log = true;
	log_set_verbose(settings.verbose_log);
	apply_gamepad_options();
	if(auto_connect_.empty() && demo_mode_.empty() && !settings.connect_on_start.empty())
	{
		auto_connect_ = settings.connect_on_start;
		auto_connect_from_settings_ = true;
	}

#if !defined(_WIN32)
	// A request to PlayStation Network may still be on its way when the app ends. Without this
	// OpenSSL is cleaned up under its hands, which can crash.
	OPENSSL_init_crypto(OPENSSL_INIT_NO_ATEXIT, nullptr);
#endif
	ChiakiErrorCode err = chiaki_lib_init();
	if(err != CHIAKI_ERR_SUCCESS)
	{
		LOGE("Starting the streaming core failed: %s", chiaki_error_string(err));
		return false;
	}
	install_ca_bundle();
	http_global_init();

	SDL_AddEventWatch(pad_event_watch, &gamepads_);

	bool mobile = is_mobile_platform();
	SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
	if(headless_)
		flags |= SDL_WINDOW_HIDDEN;
	if(mobile)
		flags |= SDL_WINDOW_FULLSCREEN;
	if(window_w <= 0 || window_h <= 0)
	{
		window_w = std::clamp(settings.window_width, 640, 16384);
		window_h = std::clamp(settings.window_height, 360, 16384);
	}
	window_ = SDL_CreateWindow("Farplay", window_w, window_h, flags);
	if(!window_)
	{
		LOGE("Creating the window failed: %s", SDL_GetError());
		return false;
	}
	if(!mobile)
	{
		const float scale = window_scale();
		// Made big enough first: the limit alone would leave the window and what is drawn
		// into it with different sizes until the next resize
		const int min_w = (int)(640 * scale), min_h = (int)(360 * scale);
		if(window_w < min_w || window_h < min_h)
		{
			SDL_SetWindowSize(window_, std::max(window_w, min_w), std::max(window_h, min_h));
			SDL_SyncWindow(window_);
		}
		SDL_SetWindowMinimumSize(window_, min_w, min_h);
#if !defined(SDL_PLATFORM_APPLE)
		// Apple platforms take the icon from the app bundle
		if(SDL_Surface *icon = SDL_LoadPNG_IO(SDL_IOFromConstMem(icon_png, icon_png_size), true))
		{
			SDL_SetWindowIcon(window_, icon);
			SDL_DestroySurface(icon);
		}
#endif
	}

#if defined(SDL_PLATFORM_WINDOWS) || defined(SDL_PLATFORM_APPLE)
	if(settings.hdr_output && demo_mode_.empty())
	{
		// A renderer that can show more than standard brightness, where the display does
		SDL_PropertiesID props = SDL_CreateProperties();
		SDL_SetPointerProperty(props, SDL_PROP_RENDERER_CREATE_WINDOW_POINTER, window_);
		SDL_SetNumberProperty(props, SDL_PROP_RENDERER_CREATE_OUTPUT_COLORSPACE_NUMBER, SDL_COLORSPACE_SRGB_LINEAR);
		renderer_ = SDL_CreateRendererWithProperties(props);
		SDL_DestroyProperties(props);
		if(renderer_)
			LOGI("HDR output: the display has HDR %s", SDL_GetBooleanProperty(SDL_GetRendererProperties(renderer_),
				SDL_PROP_RENDERER_HDR_ENABLED_BOOLEAN, false) ? "on" : "off");
		else
			LOGW("HDR output isn't available here (%s); showing the normal picture", SDL_GetError());
	}
#endif
	if(!renderer_)
		renderer_ = SDL_CreateRenderer(window_, nullptr);
	if(!renderer_)
	{
		LOGE("Creating the renderer failed: %s", SDL_GetError());
		return false;
	}
	if(!SDL_SetRenderVSync(renderer_, settings.vsync ? 1 : 0) && settings.vsync)
		LOGW("VSync isn't available: %s", SDL_GetError());
	LOGI("Renderer: %s", SDL_GetRendererName(renderer_) ? SDL_GetRendererName(renderer_) : "unknown");

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO &io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.LogFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
	io.ConfigInputTextCursorBlink = false; // would need redraws while nothing happens
	io.ConfigErrorRecoveryEnableTooltip = !demo_mode_.empty(); // for whoever works on the screens
	io.ConfigWindowsMoveFromTitleBarOnly = true;
	ImGui_ImplSDL3_InitForSDLRenderer(window_, renderer_);
	ImGui_ImplSDLRenderer3_Init(renderer_);
	ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
	setup_fonts();
	apply_ui_scale();
	ui::g_prefer_onscreen_keys = mobile;

	video_ = std::make_unique<VideoRenderer>(renderer_);
	video_->set_sharpen(settings.sharpen);
	video_->set_upscale(settings.upscale);
	video_->set_glow(settings.glow);
	if(!demo_mode_.empty())
		video_->glow().allow_software();

	std::weak_ptr<bool> alive = alive_;
	discovery_ = std::make_unique<Discovery>([this, alive] {
		post_to_main([this, alive] {
			if(alive.expired())
				return;
			consoles_dirty_ = true;
		});
	});

	initialized_ = true;
	if(!demo_mode_.empty())
		setup_demo();
	else
	{
		update_discovery_hosts();
		start_discovery();
		if(settings.psn_signed_in() && !settings.psn_refresh_token.empty())
			psn_refresh_devices();
		if(take_new_crash(crash_folder(), crash_text_, crash_path_))
		{
			LOGW("The last start ended with a crash");
			// Not in the way of somebody who wants to be playing already
			if(auto_connect_.empty())
				open_crash_report(true);
			else
				toast("Farplay crashed last time. Settings > Help and reports > Last crash says more.");
		}
	}
	if(!headless_)
		SDL_ShowWindow(window_);
	return true;
}

void App::shutdown()
{
	if(!initialized_)
		return;
	initialized_ = false;
	alive_.reset();
	if(window_)
		SDL_HideWindow(window_); // the rest can take a moment
	if(session_ && settings.disconnect_action == DisconnectAction::Sleep && session_->connected())
	{
		session_->sleep_console();
		if(session_->is_psn())
			SDL_Delay(900); // so that the request can be repeated if it got lost on the way
	}
	link_probe_.reset();
	test_.probe.reset();
	test_.router_probe.reset();
	if(session_ && !pending_session_delete_)
	{
		// Closing the window is an ordinary way to end a stream: what belongs to its end
		// is done here as well
		if(session_connected_once_ && !flow_.controller_only)
			settle_auto_quality();
		session_->finish_captures();
		keep_stream_report();
	}
	// Without a network, taking down what follows can take many seconds, in which somebody
	// may turn the computer off
	save_settings();
	session_.reset();
	session_end_.reset();
	if(screenshot_thread_.joinable())
		screenshot_thread_.join(); // the file is still wanted
	registration_.reset();
	discovery_.reset();
	save_settings();
	video_.reset();
	ImGui_ImplSDLRenderer3_Shutdown();
	ImGui_ImplSDL3_Shutdown();
	ImGui::DestroyContext();
	if(renderer_)
		SDL_DestroyRenderer(renderer_);
	if(window_)
		SDL_DestroyWindow(window_);
	renderer_ = nullptr;
	window_ = nullptr;
	log_shutdown();
}

void App::save_settings()
{
	settings_dirty_ = false;
	if(!demo_mode_.empty() && demo_mode_ != "saved")
		return;
	if(settings_locked_)
		return;
	// Without a change the file is left alone: another Farplay that is running may have
	// put something new in it, such as a console that was just paired
	std::string now = settings.to_json();
	if(now == settings_on_disk_)
		return;
	// What another one switched meanwhile has to wait while a stream is running, but it stays in
	// the file: settings_on_disk_ is only what this one put there, so the next save after the
	// stream finds the difference and takes it over.
	Settings before, theirs;
	const bool later = (session_ || flow_.phase != ConnectPhase::Idle) && !settings_on_disk_.empty()
		&& before.from_json(settings_on_disk_) && theirs.load(settings_path_);
	take_over_outside_changes();
	now = settings.to_json();
	Settings file = settings;
	if(later)
		file.take_over(before, theirs);
	if(file.save(settings_path_))
		settings_on_disk_ = std::move(now);
	else
		LOGE("Saving the settings to %s failed", settings_path_.c_str());
}

void App::take_over_outside_changes()
{
	Settings theirs;
	if(settings_on_disk_.empty() || !theirs.load(settings_path_))
		return;
	Settings before;
	if(theirs.to_json() == settings_on_disk_ || !before.from_json(settings_on_disk_))
		return;
	const std::string account = settings.account();
	// The switches of a running stream stay as they are
	if(!settings.take_over(before, theirs, !session_ && flow_.phase == ConnectPhase::Idle))
		return;
	LOGI("Another Farplay changed the settings; its changes are kept");
	consoles_dirty_ = true;
	update_discovery_hosts();
	if(!session_)
	{
		const bool dirty = settings_dirty_;
		apply_settings();
		settings_dirty_ = dirty; // it is being saved right now
		ui_size_changed_ = true;
	}
	if(settings.account() == account)
		return;
	psn_devices_.clear();
	psn_next_check_ms_ = 0;
	for(const auto &waiter : psn_account_changed())
		waiter(false);
	if(!psn_login_.busy)
		return;
	// Signing in here was under way; the answer to that no longer counts
	psn_login_.busy = false;
	if(!settings.psn_signed_in())
		psn_login_.error = "The sign-in was changed in another Farplay window. Open the sign-in page once more.";
	else if(dialog_ == Dialog::PsnLogin)
	{
		after_psn_login_ = nullptr;
		close_dialog();
	}
}

void App::mark_settings_dirty()
{
	settings_dirty_ = true;
	settings_dirty_ms_ = SDL_GetTicks();
}

void App::apply_ui_scale()
{
	float scale = 1.0f;
	if(scale_override_ > 0)
		scale = scale_override_;
	else if(window_)
	{
		float display = SDL_GetWindowDisplayScale(window_);
		float density = SDL_GetWindowPixelDensity(window_);
		if(display > 0 && density > 0)
			scale = display / density;
	}
	if(settings.ui_size > 100 && !is_mobile_platform() && window_)
	{
		// Larger on request, but never so large that things no longer fit into the window
		int w = 0, h = 0;
		SDL_GetWindowSize(window_, &w, &h);
		const float room = std::min((float)w / 640.0f, (float)h / 360.0f);
		scale = std::max(scale, std::min(scale * (float)settings.ui_size / 100.0f, room));
	}
	scale = std::clamp(scale, 0.75f, 4.0f);
	if(scale == applied_scale_)
		return;
	applied_scale_ = scale;
	ui_scale_ = scale;
	setup_style(scale);
	request_redraw();
}

void App::apply_settings()
{
	if(renderer_)
		SDL_SetRenderVSync(renderer_, settings.vsync ? 1 : 0);
	log_set_verbose(settings.verbose_log);
	if(video_)
	{
		video_->set_sharpen(settings.sharpen);
		video_->set_upscale(settings.upscale);
		video_->set_glow(settings.glow);
	}
	if(session_)
		session_->apply_settings();
	else
		apply_gamepad_options();
	mark_settings_dirty();
}

void App::apply_gamepad_options()
{
	// A session sets these itself, knowing which console it talks to. Outside of one they
	// only matter for what the settings screen shows of the controller.
	Gamepads::Options options;
	options.map = settings.resolved_pad_map();
	options.swap_sticks = settings.swap_sticks;
	options.stick_deadzone = settings.stick_deadzone;
	options.rumble_strength = settings.rumble_strength;
	options.adaptive_triggers = settings.adaptive_triggers;
	gamepads_.set_options(options);
}

void App::update_discovery_hosts()
{
	if(!discovery_)
		return;
	std::vector<std::string> hosts;
	for(const auto &m : settings.manual_hosts)
		hosts.push_back(m.address);
	// Broadcasts don't get through every network; consoles we know are also asked directly
	for(const auto &r : settings.registered_hosts)
		if(!r.last_address.empty())
			hosts.push_back(r.last_address);
	discovery_->set_manual_hosts(hosts);
}

void App::start_discovery()
{
	if(!discovery_ || !demo_mode_.empty())
		return;
	discovery_->set_active(true);
	discovery_started_ms_ = SDL_GetTicks();
	auto_scanned_ = false;
}

void App::scan_network()
{
	if(!discovery_ || !discovery_->active())
		return;
	// An iPhone first has to ask its user for access to the local network, which takes them a while
#if defined(SDL_PLATFORM_IOS)
	discovery_->scan_network(15);
#else
	discovery_->scan_network(3);
#endif
	auto_scanned_ = true;
	request_redraw();
}

ConsoleEntry *App::find_console(const std::string &key)
{
	for(auto &c : consoles_)
		if(c.key() == key)
			return &c;
	return nullptr;
}

// The console as the list has it now. An address it was reached at before is kept as a last
// resort: the list only has one while the console answers.
ConsoleEntry App::as_known_now(const ConsoleEntry &before)
{
	const ConsoleEntry *current = find_console(before.key());
	ConsoleEntry console = current ? *current : before;
	if(console.address.empty())
		console.address = before.address;
	return console;
}

void App::refresh_consoles()
{
	consoles_dirty_ = false;
	std::vector<DiscoveredHost> hosts = !demo_mode_.empty() ? demo_hosts_ : discovery_->hosts();
	std::vector<psn::Device> devices = psn_devices_;
	if(!psn_listed_ && demo_mode_.empty() && settings.psn_signed_in() && !settings.psn_refresh_token.empty())
	{
		// The account hasn't said yet which consoles it has, which without a network it can't.
		// The ones that are paired were reachable that way before.
		for(const auto &r : settings.registered_hosts)
			if(r.is_ps5() && !r.duid.empty() && std::none_of(devices.begin(), devices.end(), [&](const psn::Device &d) { return d.duid == r.duid; }))
			{
				psn::Device d;
				d.name = r.nickname;
				d.duid = r.duid;
				d.remoteplay_enabled = true;
				devices.push_back(d);
			}
	}
	consoles_ = merge_consoles(hosts, settings, devices);

	bool changed = false;
	for(const auto &c : consoles_)
	{
		if(!c.registered || !c.has_mac)
			continue;
		RegisteredHost *reg = settings.find_registered(c.mac.data());
		if(!reg)
			continue;
		if(c.discovered && !c.host.addr.empty() && reg->last_address != c.host.addr)
		{
			reg->last_address = c.host.addr;
			changed = true;
		}
		if(c.discovered && !c.host.name.empty() && reg->nickname != c.host.name)
		{
			// The console was given another name: what goes by the old one goes along
			if(!settings.connect_on_start.empty() && to_lower(settings.connect_on_start) == to_lower(reg->nickname))
				settings.connect_on_start = c.host.name;
			if(!auto_connect_.empty() && to_lower(auto_connect_) == to_lower(reg->nickname))
				auto_connect_ = c.host.name;
			reg->nickname = c.host.name;
			changed = true;
		}
		if(c.psn && !c.duid.empty() && reg->duid != c.duid)
		{
			reg->duid = c.duid;
			changed = true;
		}
	}
	if(changed)
	{
		mark_settings_dirty();
		update_discovery_hosts();
	}
	request_redraw();
}

bool App::streaming_input() const
{
	return screen_ == Screen::Stream && session_ && !stream_menu_open_ && dialog_ == Dialog::None && !covered_;
}

void App::set_fullscreen(bool fullscreen)
{
	if(!window_ || is_mobile_platform())
		return;
	set_mini(false);
	SDL_SetWindowFullscreen(window_, fullscreen);
	request_redraw();
}

void App::maybe_check_for_update(Uint64 now)
{
	constexpr int64_t kDay = 24 * 60 * 60;
	if(!settings.update_check || update_busy_ || !demo_mode_.empty() || headless_ || background_ || now < 8000
		|| screen_ != Screen::Home || session_ || flow_.phase != ConnectPhase::Idle)
		return;
	const int64_t since = unix_time() - settings.update_checked;
	if(since >= 0 && since < kDay)
		return;
	const char *driver = SDL_GetCurrentVideoDriver();
	if(!driver || !SDL_strcmp(driver, "dummy"))
		return; // nobody is looking
	start_update_check(false);
}

void App::start_update_check(bool asked)
{
	if(update_busy_)
		return;
	update_busy_ = true;
	update_answer_ = "Looking...";
	// Noted whatever comes of it, so a network without a way out isn't bothered all the time
	settings.update_checked = unix_time();
	mark_settings_dirty();
	std::weak_ptr<bool> alive = alive_;
	std::thread([this, alive, asked] {
		const UpdateCheck result = check_for_update(app_version());
		post_to_main([this, alive, result, asked] {
			if(!alive.expired())
				on_update_check(result, asked);
		});
	}).detach();
}

void App::on_update_check(const UpdateCheck &result, bool asked)
{
	update_busy_ = false;
	switch(result.state)
	{
		case UpdateCheck::State::Newer:
			update_answer_ = "Farplay " + result.version + " is available.";
			if(!asked && settings.update_version != result.version)
				toast(update_answer_);
			settings.update_version = result.version;
			break;
		case UpdateCheck::State::Current:
			update_answer_ = "This is the latest version.";
			settings.update_version.clear();
			break;
		case UpdateCheck::State::NothingPublished:
			update_answer_ = "No version has been published on GitHub so far.";
			settings.update_version.clear();
			break;
		case UpdateCheck::State::Failed:
			update_answer_ = "Asking GitHub didn't work. " + result.error;
			break;
	}
	LOGI("Looking for a new version: %s", update_answer_.c_str());
	mark_settings_dirty();
	request_redraw();
}

std::string App::newer_version() const
{
	// Compared again: the update may have been installed since it was found
	return version_is_newer(settings.update_version, app_version()) ? settings.update_version : std::string();
}

void App::open_releases_page()
{
	if(!SDL_OpenURL(kReleasesPage))
		toast(std::string("The page couldn't be opened: ") + kReleasesPage);
}

float App::window_scale() const
{
	// In the window's own units, which are pixels where the system scales by itself
	if(scale_override_ > 0)
		return scale_override_;
	if(window_ && SDL_GetWindowPixelDensity(window_) > 0 && SDL_GetWindowDisplayScale(window_) > 0)
		return std::clamp(SDL_GetWindowDisplayScale(window_) / SDL_GetWindowPixelDensity(window_), 1.0f, 2.0f);
	return 1.0f;
}

void App::set_mini(bool mini)
{
	if(!window_ || is_mobile_platform() || mini == mini_)
		return;
	const float scale = window_scale();
	request_redraw();
	if(!mini)
	{
		// Noted first: what the window reports from here on is about the normal one again
		mini_ = false;
		SDL_SetWindowAlwaysOnTop(window_, false);
		SDL_SetWindowAspectRatio(window_, 0.0f, 0.0f);
		SDL_SetWindowSize(window_, before_mini_.w, before_mini_.h);
		SDL_SetWindowPosition(window_, before_mini_.x, before_mini_.y);
		SDL_SyncWindow(window_);
		SDL_SetWindowMinimumSize(window_, (int)(640 * scale), (int)(360 * scale));
		if(before_mini_maximized_)
			SDL_MaximizeWindow(window_);
		if(before_mini_fullscreen_)
			SDL_SetWindowFullscreen(window_, true);
		SDL_SyncWindow(window_);
		if(before_mini_background_.empty())
			SDL_ResetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS);
		else
			SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, before_mini_background_.c_str());
		return;
	}
	if(screen_ != Screen::Stream || !session_ || session_->controller_only())
		return;
	stream_menu_open_ = false;
	before_mini_fullscreen_ = (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
	if(before_mini_fullscreen_)
	{
		SDL_SetWindowFullscreen(window_, false);
		SDL_SyncWindow(window_);
	}
	before_mini_maximized_ = (SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED) != 0;
	if(before_mini_maximized_)
	{
		SDL_RestoreWindow(window_);
		SDL_SyncWindow(window_);
	}
	SDL_GetWindowPosition(window_, &before_mini_.x, &before_mini_.y);
	SDL_GetWindowSize(window_, &before_mini_.w, &before_mini_.h);

	// Where it was the last time, or else in the lower right corner of this display. Always
	// inside a display: the one it was on may be gone.
	const bool used_before = settings.mini_width > 0;
	int border_top = 0, border_right = 0, border_bottom = 0;
	SDL_GetWindowBordersSize(window_, &border_top, nullptr, &border_bottom, &border_right);
	int width = used_before ? settings.mini_width : (int)(480 * scale);
	SDL_Rect wanted{settings.mini_x, settings.mini_y, width, width * 9 / 16};
	SDL_DisplayID display = used_before ? SDL_GetDisplayForRect(&wanted) : 0;
	if(!display)
		display = SDL_GetDisplayForWindow(window_);
	SDL_Rect room{};
	if(SDL_GetDisplayUsableBounds(display, &room) && room.w > 0 && room.h > 0)
	{
		const int smallest = (int)(256 * scale), largest = std::min(room.w, room.h * 16 / 9) * 3 / 4;
		wanted.w = std::clamp(width, smallest, std::max(smallest, largest));
		wanted.h = wanted.w * 9 / 16;
		if(!used_before)
		{
			const int gap = (int)(16 * scale);
			wanted.x = room.x + room.w - wanted.w - border_right - gap;
			wanted.y = room.y + room.h - wanted.h - border_bottom - gap;
		}
		wanted.x = std::clamp(wanted.x, room.x, std::max(room.x, room.x + room.w - wanted.w));
		wanted.y = std::clamp(wanted.y, room.y + border_top, std::max(room.y + border_top, room.y + room.h - wanted.h));
	}
	mini_ = true;
	SDL_SetWindowMinimumSize(window_, (int)(256 * scale), (int)(144 * scale));
	SDL_SetWindowSize(window_, wanted.w, wanted.h);
	SDL_SetWindowAspectRatio(window_, 16.0f / 9.0f, 16.0f / 9.0f);
	SDL_SetWindowPosition(window_, wanted.x, wanted.y);
	SDL_SyncWindow(window_);
	if(!SDL_SetWindowAlwaysOnTop(window_, true))
	{
		LOGW("Keeping the window on top failed: %s", SDL_GetError());
		toast("This system doesn't let Farplay stay on top");
	}
	// The controller goes on playing while the user types into something else
	const char *background = SDL_GetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS);
	before_mini_background_ = background ? background : "";
	SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
	settings.mini_width = wanted.w;
	settings.mini_x = wanted.x;
	settings.mini_y = wanted.y;
	mark_settings_dirty();
	toast("F7 goes back to the normal window");
}

void App::toast(const std::string &text)
{
	// Long enough to read it, even with a path or the way through the settings in it
	toasts_.push_back({text, SDL_GetTicks() + std::clamp<Uint64>(2000 + 60 * (Uint64)text.size(), 3500, 12000)});
	if(toasts_.size() > 3)
		toasts_.erase(toasts_.begin());
	request_redraw();
}

void App::show_message(const std::string &title, const std::string &text)
{
	message_title_ = title;
	message_text_ = text;
	open_dialog(Dialog::Message);
}

void App::show_confirm(const std::string &title, const std::string &text, const std::string &ok_label, std::function<void()> on_ok, bool danger)
{
	confirm_danger_ = danger;
	message_title_ = title;
	message_text_ = text;
	confirm_ok_label_ = ok_label;
	confirm_action_ = std::move(on_ok);
	open_dialog(Dialog::Confirm);
}

void App::open_dialog(Dialog dialog)
{
	dialog_ = dialog;
	dialog_just_opened_ = true;
	request_redraw();
}

void App::close_dialog()
{
	dialog_ = Dialog::None;
	request_redraw();
}

void App::go_home()
{
	try_harder_ = false;
	connecting_focus_ = 0;
	home_focus_pending_ = true;
	screen_ = Screen::Home;
	request_redraw();
}

// ---------------------------------------------------------------------------
// Connecting
// ---------------------------------------------------------------------------

void App::wake_console(const ConsoleEntry &console)
{
	const RegisteredHost *reg = console.has_mac ? settings.find_registered(console.mac.data()) : nullptr;
	if(!reg || console.address.empty())
		return;
	Discovery::wakeup(console.address, reg->regist_key.data(), reg->is_ps5());
}

void App::connect_to(const ConsoleEntry &console, bool force_psn, bool controller_only, bool patient, bool went_psn)
{
	if(session_ || flow_.phase != ConnectPhase::Idle)
		return;
	auto_connect_.clear(); // the player was faster
	failure_ = ConnectFailure();
	if(session_ending())
	{
		// The console and PlayStation Network still have the last stream open: this one
		// starts as soon as that has ended
		pending_connect_.active = true;
		pending_connect_.console = console;
		pending_connect_.psn = force_psn || went_psn;
		pending_connect_.psn_forced = force_psn;
		pending_connect_.controller_only = controller_only;
		pending_connect_.patient = patient;
		flow_ = ConnectFlow();
		flow_.console = console;
		flow_.status = "Ending the last stream...";
		screen_ = Screen::Connecting;
		request_redraw();
		return;
	}
	const RegisteredHost *reg = console.has_mac ? settings.find_registered(console.mac.data()) : nullptr;
	bool psn_ready = settings.psn_signed_in() && !settings.psn_refresh_token.empty();
	bool can_local = !console.address.empty() && !force_psn && (!went_psn || (console.discovered && reg));
	// The address of a console that doesn't answer there is of no use when the account can
	// reach it. It gets a moment to answer after the start, though.
	if(can_local && console.remote_only() && !console.duid.empty() && psn_ready && (console.ps5 || reg)
		&& SDL_GetTicks() - discovery_started_ms_ > kDiscoveryGraceMs)
		can_local = false;

	if(!can_local && !force_psn && reg && console.psn && SDL_GetTicks() - discovery_started_ms_ < kLookFirstMs && discovery_ && discovery_->active())
	{
		// It may well be in the next room and just hasn't had the time to answer
		flow_ = ConnectFlow();
		flow_.console = console;
		flow_.controller_only = controller_only;
		flow_.patient = patient;
		flow_.went_psn = went_psn;
		flow_.phase = ConnectPhase::Looking;
		flow_.started_ms = flow_.phase_started_ms = SDL_GetTicks();
		flow_.status = "Looking for " + console.name + " on this network...";
		flow_cancelled_ = false;
		screen_ = Screen::Connecting;
		request_redraw();
		return;
	}
	if(can_local && !reg)
	{
		begin_pairing(console);
		return;
	}
	if(!can_local)
	{
		if(!console.psn || console.duid.empty() || !psn_ready)
		{
			explain_unreachable(console, controller_only);
			return;
		}
		if(!console.ps5 && !reg)
		{
			show_message("Pair this console first", "A PS4 has to be paired on your home network before it can be reached over the internet.");
			return;
		}
	}

	flow_ = ConnectFlow();
	flow_.console = console;
	flow_.psn = !can_local;
	flow_.psn_forced = force_psn;
	flow_.seen_ms = console.discovered ? SDL_GetTicks() : 0;
	flow_.controller_only = controller_only;
	flow_.patient = patient;
	flow_.started_ms = flow_.phase_started_ms = SDL_GetTicks();
	flow_cancelled_ = false;
	session_connected_once_ = false;
	screen_ = Screen::Connecting;
	request_redraw();

	if(flow_.psn)
		begin_psn_connection();
	else if(console.standby())
	{
		if(!settings.wake_on_connect)
		{
			flow_ = ConnectFlow();
			screen_ = Screen::Home;
			ConsoleEntry copy = console;
			show_confirm(console.name + " is in rest mode", "Wake the console up and connect?", "Wake up", [this, copy, controller_only, patient] {
				bool saved = settings.wake_on_connect;
				settings.wake_on_connect = true;
				connect_to(copy, false, controller_only, patient);
				settings.wake_on_connect = saved;
			});
			return;
		}
		flow_.phase = ConnectPhase::WaitingAfterWake;
		flow_.woken = true;
		flow_.status = "Waking up " + console.name + "...";
		flow_.last_wake_ms = SDL_GetTicks();
		wake_console(console);
	}
	else
		begin_local_session();
}

void App::explain_unreachable(const ConsoleEntry &console, bool controller_only)
{
	const RegisteredHost *reg = console.has_mac ? settings.find_registered(console.mac.data()) : nullptr;
	const bool signed_in = settings.psn_signed_in() && !settings.psn_refresh_token.empty();
	const std::string here = console.name + " isn't answering on this network. If you are at home, check that it is on or in rest mode and "
		"connected to the same network. If it is switched off completely, it has to be turned on with its power button."
#if defined(SDL_PLATFORM_IOS)
		" Farplay also has to be allowed to use the local network (Settings > Privacy & Security > Local Network)."
#endif
		;
	const std::string address = "If the console is on another network segment or behind a VPN, add its address with the + button.";
	if(!signed_in && (console.psn || !console.duid.empty() || (reg && console.ps5)))
	{
		show_confirm(console.name + " wasn't found here", here + "\n\nAway from home it is reached through your PlayStation Network account. "
			+ (settings.psn_signed_in() ? "Your sign-in has expired: sign in again to continue." : "Sign in to continue."),
			"Sign in", [this, key = console.key(), known = !console.duid.empty(), controller_only] {
				// With a console the account has listed before, it goes straight on
				after_psn_login_ = nullptr;
				if(known)
					after_psn_login_ = [this, key, controller_only] {
						refresh_consoles();
						if(const ConsoleEntry *found = find_console(key))
							connect_to(ConsoleEntry(*found), false, controller_only);
					};
				auto next = after_psn_login_;
				psn_begin_sign_in();
				after_psn_login_ = next;
			});
		return;
	}
	if(!console.ps5)
		show_message(console.name + " wasn't found", here + " A PS4 can only be played on its own network.\n\n" + address);
	else if(signed_in && !psn_listed_ && !psn_devices_error_.empty())
		show_message(console.name + " wasn't found", here + "\n\nWhether it can be reached over the internet isn't known either: your account couldn't be asked. "
			"Check the internet connection.");
	else if(signed_in)
		show_message(console.name + " wasn't found", here + "\n\nIt isn't among the consoles your account can reach over the internet either. "
			"Pair with it on your home network once, and check that Remote Play is enabled on it.\n\n" + address);
	else
		show_message(console.name + " wasn't found", here + "\n\nTo play away from home, sign in to PlayStation Network. " + address);
}

void App::begin_psn_connection()
{
	flow_.phase = ConnectPhase::RefreshingToken;
	flow_.phase_started_ms = SDL_GetTicks();
	flow_.status = "Signing in to PlayStation Network...";
	psn_with_token([this, generation = ++flow_generation_](bool ok) {
		// An answer for an attempt that was given up in the meantime is not for the current one
		if(generation != flow_generation_ || flow_.phase != ConnectPhase::RefreshingToken)
			return;
		if(flow_cancelled_)
		{
			flow_ = ConnectFlow();
			go_home();
			return;
		}
		if(ok)
			begin_psn_session();
		else if(settings.psn_refresh_token.empty())
			fail_connect("Your PlayStation Network sign-in has expired. Sign in again to play away from home.", ConnectHelp::SignIn);
		else if(!flow_.patient || !try_again_later(false))
			fail_connect("Your PlayStation Network sign-in couldn't be renewed. Check your internet connection.");
	});
}

bool App::try_again_later(bool reached_console)
{
	const Uint64 now = SDL_GetTicks();
	flow_.tries++;
	flow_.reached += reached_console ? 1 : 0;
	const int wait = next_try_ms(flow_.psn, flow_.tries, flow_.reached, now - flow_.started_ms);
	if(wait < 0)
		return false;
	LOGI("Trying again in %d ms", wait);
	if(session_)
		pending_session_delete_ = true;
	flow_.phase = ConnectPhase::Retrying;
	flow_.phase_started_ms = now;
	flow_.retry_wait_ms = (Uint64)wait;
	flow_.status = "Trying again...";
	request_redraw();
	return true;
}

std::vector<App::ConnectStep> App::connect_steps() const
{
	if(flow_.psn)
		return {ConnectStep::Account, ConnectStep::Console, ConnectStep::Path, ConnectStep::Stream};
	if(flow_.woken)
		return {ConnectStep::Wake, ConnectStep::Stream};
	return {ConnectStep::Look, ConnectStep::Stream};
}

App::ConnectStep App::connect_step() const
{
	switch(flow_.phase)
	{
		case ConnectPhase::Looking:
		case ConnectPhase::LookingUp:
			return ConnectStep::Look;
		case ConnectPhase::WaitingAfterWake:
		case ConnectPhase::Waking:
			return ConnectStep::Wake;
		case ConnectPhase::RefreshingToken:
			return ConnectStep::Account;
		case ConnectPhase::Starting:
			if(session_ && flow_.psn)
				switch(session_->stage())
				{
					case StreamSession::Stage::Account: return ConnectStep::Account;
					case StreamSession::Stage::Console: return ConnectStep::Console;
					case StreamSession::Stage::Path: return ConnectStep::Path;
					case StreamSession::Stage::Stream: return ConnectStep::Stream;
				}
			return ConnectStep::Stream;
		default:
			// Between two tries it stays where the last one got to
			return flow_.step != ConnectStep::Count ? flow_.step : flow_.psn ? ConnectStep::Account : ConnectStep::Look;
	}
}

void App::note_connect_step()
{
	const ConnectStep step = connect_step();
	if(step == flow_.step)
		return;
	const Uint64 now = SDL_GetTicks();
	if(flow_.step != ConnectStep::Count)
		flow_.step_took_ms[(int)flow_.step] = now - flow_.step_began_ms[(int)flow_.step];
	flow_.step = step;
	flow_.step_began_ms[(int)step] = now;
	request_redraw();
}

void App::show_connect_failure(const std::string &title, const std::string &text, ConnectHelp help)
{
	failure_ = ConnectFailure();
	failure_.active = true;
	failure_.title = title;
	failure_.text = text;
	failure_.help = help;
	screen_ = Screen::Connecting;
	request_redraw();
}

void App::dismiss_connect_failure()
{
	failure_ = ConnectFailure();
	go_home();
}

void App::retry_after_failure(bool harder)
{
	try_harder_ = try_harder_ || harder;
	const ConsoleEntry console = flow_.console;
	const bool psn = flow_.psn, forced = flow_.psn_forced, controller_only = flow_.controller_only;
	failure_ = ConnectFailure();
	// Whatever connect_to decides, a dialog perhaps, it starts from here
	screen_ = Screen::Home;
	connect_to(as_known_now(console), forced, controller_only, false, psn);
	request_redraw();
}

// The console was added by a name. Finding out its address can take long, so that is done aside.
void App::look_up_console()
{
	flow_.phase = ConnectPhase::LookingUp;
	flow_.phase_started_ms = SDL_GetTicks();
	flow_.status = "Looking up " + flow_.console.address + "...";
	flow_.address.clear();
	request_redraw();
	std::weak_ptr<bool> alive = alive_;
	std::thread([this, alive, name = flow_.console.address, generation = ++flow_generation_] {
		const std::string address = Discovery::look_up(name);
		post_to_main([this, alive, name, address, generation] {
			// An answer for an attempt that was given up in the meantime is not for the current one
			if(alive.expired() || generation != flow_generation_ || flow_.phase != ConnectPhase::LookingUp)
				return;
			flow_.address = address;
			if(!address.empty())
				begin_local_session();
			else if(!flow_.patient || !try_again_later(false))
				fail_connect("The address " + name + " couldn't be looked up. Check this device's network connection, and the address.");
			request_redraw();
		});
	}).detach();
}

void App::begin_local_session()
{
	const ConsoleEntry &console = flow_.console;
	const RegisteredHost *reg = console.has_mac ? settings.find_registered(console.mac.data()) : nullptr;
	if(!reg)
	{
		fail_connect("This console isn't paired with this device any more.", ConnectHelp::PairAgain);
		return;
	}
	if(!Discovery::is_name(console.address))
		flow_.address = console.address;
	else if(flow_.phase != ConnectPhase::LookingUp)
	{
		look_up_console(); // and then here again
		return;
	}
	StreamSession::Params params;
	params.nickname = console.name;
	params.target = reg->target;
	params.address = flow_.address;
	params.regist_key = reg->regist_key;
	params.morning = reg->rp_key;
	stream_is_local_ = is_local_address(flow_.address);
	params.local = stream_is_local_;
	params.video = stream_video(stream_is_local_);
	params.controller_only = flow_.controller_only;
	start_session(params);
}

void App::begin_psn_session()
{
	const ConsoleEntry &console = flow_.console;
	const RegisteredHost *reg = console.has_mac ? settings.find_registered(console.mac.data()) : nullptr;
	if(!reg && !console.duid.empty())
		reg = settings.find_registered_by_duid(console.duid);
	StreamSession::Params params;
	params.nickname = console.name;
	params.psn = true;
	params.duid = console.duid;
	params.psn_token = settings.psn_access_token;
	params.account_id_b64 = settings.psn_account_id;
	params.target = console.ps5 ? CHIAKI_TARGET_PS5_1 : CHIAKI_TARGET_PS4_10;
	if(reg)
	{
		params.target = reg->target;
		params.regist_key = reg->regist_key;
		params.morning = reg->rp_key;
	}
	else
		params.auto_regist = true;
	flow_.linking = params.auto_regist;
	flow_.linked = false;
	params.port_guessing = settings.port_guessing || try_harder_;
	stream_is_local_ = false;
	params.local = false;
	params.video = stream_video(false);
	params.controller_only = flow_.controller_only;
	start_session(params);
}

void App::start_session(const StreamSession::Params &params)
{
	flow_.phase = ConnectPhase::Starting;
	flow_.phase_started_ms = SDL_GetTicks();
	flow_.attempts++;
	flow_.status.clear();
	pending_session_delete_ = false;
	session_.reset();
	session_ = std::make_unique<StreamSession>(settings, gamepads_, *video_);

	StreamSession::Callbacks cbs;
	cbs.connected = [this] {
		session_connected_once_ = true;
		flow_.phase = ConnectPhase::Idle;
		flow_.patient = false;
		stood_still_ = false;
		screen_ = Screen::Stream;
		stream_menu_open_ = false;
		stream_hint_until_ms_ = SDL_GetTicks() + 5000;
		last_mouse_activity_ms_ = SDL_GetTicks();
		stream_connected_ms_ = SDL_GetTicks();
		// The one that is offered first from now on
		if(flow_.console.has_mac)
		{
			settings.last_console = hex_encode(flow_.console.mac.data(), flow_.console.mac.size());
			mark_settings_dirty();
		}
		main_key_.clear();
		health_checked_ms_ = 0;
		health_frames_lost_ = 0;
		unstable_until_ms_ = 0;
		health_seconds_ = 0;
		health_unstable_seconds_ = 0;
		connection_watch_.reset();
		quality_offer_ = 0;
		quality_offer_until_ms_ = 0;
		stream_tuning_begin();
		report_display();
		frame_pacer_.reset();
		display_turn_.reset();
		picture_pace_ = PicturePace();
		last_picture_ms_ = 0;
		if(discovery_)
			discovery_->set_active(false);
		// Who still answers when the stream has trouble: the router, and at home the console.
		// The console's answers also say which game it is running, for the profiles.
		running_title_id_.clear();
		running_title_name_.clear();
		title_switch_pending_ = false;
		link_probe_.reset();
		link_watch_ = LinkWatch(!flow_.psn && stream_is_local_);
		weak_link_ = WeakLink::Unknown;
		link_medium_ = LinkMedium::Unknown;
		if(!flow_.psn && !flow_.console.address.empty() && flow_.console.discovered)
			on_running_title(flow_.console.host.running_app_titleid, flow_.console.host.running_app_name);
		{
			std::weak_ptr<bool> alive = alive_;
			std::string last_id, last_name;
			bool told = false;
			link_probe_ = std::make_unique<LinkProbe>(flow_.psn ? std::string() : flow_.console.address,
				[this, alive, last_id, last_name, told](const DiscoveredHost &host) mutable {
					if(told && host.running_app_titleid == last_id && host.running_app_name == last_name)
						return;
					told = true;
					last_id = host.running_app_titleid;
					last_name = host.running_app_name;
					std::string id = last_id, name = last_name;
					post_to_main([this, alive, id, name] {
						if(!alive.expired() && session_ && session_->connected())
							on_running_title(id, name);
					});
				});
		}
		// The mini window stays one when the stream starts again
		if(!mini_)
		{
			was_fullscreen_before_stream_ = window_ && (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN);
			if(settings.fullscreen && !was_fullscreen_before_stream_)
				set_fullscreen(true);
		}
		if(settings.start_mic_unmuted && session_ && session_->mic_muted())
			toggle_microphone(false);
		request_redraw();
	};
	cbs.quit = [this](ChiakiQuitReason reason, const std::string &message, bool error) {
		on_session_quit(reason, message, error);
	};
	cbs.keyboard_opened = [this](const std::string &text) {
		// Never over a dialog that is waiting for an answer of its own
		if(dialog_ != Dialog::None && dialog_ != Dialog::ConsoleKeyboard)
		{
			if(session_)
				session_->keyboard_finish(false);
			return;
		}
		SDL_strlcpy(console_keyboard_.text, text.c_str(), sizeof(console_keyboard_.text));
		console_keyboard_.sent = console_keyboard_.text;
		stream_menu_open_ = false;
		open_dialog(Dialog::ConsoleKeyboard);
	};
	cbs.keyboard_closed = [this] {
		if(dialog_ == Dialog::ConsoleKeyboard)
			close_dialog();
	};
	cbs.capture_finished = [this](const StreamRecorder::Finished &file) { on_capture_finished(file); };
	cbs.login_pin_requested = [this](bool incorrect) {
		const ConsoleEntry &console = flow_.console;
		RegisteredHost *reg = console.has_mac ? settings.find_registered(console.mac.data()) : nullptr;
		if(!reg && !console.duid.empty())
			reg = settings.find_registered_by_duid(console.duid);
		if(reg && !reg->login_pin.empty() && !incorrect && session_)
		{
			session_->set_login_pin(reg->login_pin);
			return;
		}
		if(reg && incorrect && !reg->login_pin.empty())
		{
			// The remembered passcode no longer works
			reg->login_pin.clear();
			mark_settings_dirty();
		}
		login_pin_ = LoginPinState();
		login_pin_.incorrect = incorrect;
		open_dialog(Dialog::LoginPin);
	};
	cbs.auto_registered = [this](const RegisteredHost &host) {
		RegisteredHost h = host;
		h.duid = flow_.console.duid;
		if(h.nickname.empty())
			h.nickname = flow_.console.name;
		settings.upsert_registered(h);
		flow_.console.registered = true;
		flow_.console.has_mac = true;
		flow_.console.mac = h.mac;
		flow_.linked = true;
		save_settings();
		consoles_dirty_ = true;
		LOGI("Linked with %s through PlayStation Network", h.nickname.c_str());
	};
	cbs.nickname_received = [this](const std::string &nickname) {
		if(nickname.empty())
			return;
		flow_.console.name = nickname;
		RegisteredHost *reg = flow_.console.has_mac ? settings.find_registered(flow_.console.mac.data()) : nullptr;
		if(reg && reg->nickname != nickname)
		{
			reg->nickname = nickname;
			mark_settings_dirty();
			consoles_dirty_ = true;
		}
	};

	std::string error;
	if(!session_->start(params, std::move(cbs), error))
	{
		session_.reset();
		if(flow_.patient && try_again_later(false))
			return;
		fail_connect(error.empty() ? "The session couldn't be started." : error);
	}
}

void App::fail_connect(const std::string &text, ConnectHelp help)
{
	continue_recording_ = false;
	const bool patient = flow_.patient && stream_connected_ms_;
	end_session();
	show_connect_failure(patient ? "The stream couldn't be brought back" : "Couldn't connect", text, help);
}

void App::end_session()
{
	link_probe_.reset();
	if(session_)
	{
		// A recording is completed before the session goes, so that it can still be reported
		if(!pending_session_delete_)
		{
			if(session_->recording())
				continue_recording_ = true;
			session_->finish_captures();
			keep_stream_report();
		}
		pending_session_delete_ = true;
	}
	flow_.phase = ConnectPhase::Idle;
	stream_menu_open_ = false;
	settings_return_ = Screen::Home; // the settings may be open, and there is no stream to go back to
	if(dialog_ == Dialog::LoginPin || dialog_ == Dialog::ConsoleKeyboard)
		close_dialog();
	if(screen_ == Screen::Stream || screen_ == Screen::Connecting)
		screen_ = Screen::Home;
	stream_tuning_end();
	if(window_ && !is_mobile_platform())
	{
		if(!pending_connect_.active)
			set_mini(false);
		bool is_fullscreen = SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN;
		if(session_connected_once_ && is_fullscreen && !was_fullscreen_before_stream_ && settings.fullscreen)
			set_fullscreen(false);
	}
	if(mouse_captured_ && window_)
		SDL_SetWindowRelativeMouseMode(window_, false);
	mouse_captured_ = false;
	unstable_until_ms_ = 0;
	quality_offer_ = 0;
	quality_offer_until_ms_ = 0;
	SDL_ShowCursor();
	start_discovery();
#if !defined(SDL_PLATFORM_IOS)
	// The stream came over the internet, so this is somebody else's network: no need to ask
	// every one of its addresses whether it is the console. (An iPhone has no other way.)
	if(flow_.psn && session_connected_once_)
		auto_scanned_ = true;
#endif
	consoles_dirty_ = true;
	request_redraw();
}

void App::keep_stream_report()
{
	if(!session_ || !session_->report().started())
		return;
	session_->finish_report();
	if(!settings.stream_reports)
		return;
	const StreamReport &report = session_->report();
	StreamReport::Summary summary = report.summary();
	report_text_ = report.text();
	report_lines_.clear();
	report_path_.clear();
	for(const std::string &finding : summary.findings)
		LOGI("Stream report: %s", finding.c_str());
	if(demo_mode_.empty())
	{
		report_path_ = save_report(report_folder(), report_text_);
		if(report_path_.empty())
			LOGW("The stream report couldn't be saved");
	}
	remember_stream(report, summary);
	if(summary.trouble)
		toast("This stream had hiccups. Settings > Help and reports > Last stream says where.");
}

void App::open_stream_report()
{
	if(report_text_.empty() && demo_mode_.empty())
		load_newest_report(report_folder(), report_text_, report_path_);
	if(report_text_.empty())
	{
		toast("There is no stream report yet");
		return;
	}
	report_lines_ = split_lines(report_text_);
	open_dialog(Dialog::StreamReport);
}

void App::open_crash_report(bool fresh)
{
	crash_fresh_ = fresh;
	if(!fresh)
	{
		if(demo_mode_.empty())
			crash_text_.clear();
		if(crash_text_.empty() && !load_newest_crash(crash_folder(), crash_text_, crash_path_))
		{
			toast("Farplay hasn't crashed on this device");
			return;
		}
	}
	crash_lines_ = split_lines(crash_text_);
	open_dialog(Dialog::CrashReport);
}

void App::report_display()
{
	if(!session_)
		return;
	const SDL_DisplayMode *mode = window_ ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_)) : nullptr;
	const char *name = renderer_ ? SDL_GetRendererName(renderer_) : nullptr;
	std::string renderer = name ? name : "";
	const bool on_card = video_ && (settings.sharpen > 0 || settings.upscale) && video_->sharpens_on_card();
	if(settings.sharpen > 0)
		renderer += on_card ? ", sharpening on the graphics card" : ", sharpening in memory";
	if(settings.upscale && on_card)
		renderer += ", careful enlarging";
	session_->set_display(renderer, mode && mode->refresh_rate > 0 ? (double)mode->refresh_rate : 0, settings.vsync);
}

void App::on_session_quit(ChiakiQuitReason reason, const std::string &message, bool error)
{
	bool was_connected = session_connected_once_;
	bool psn = flow_.psn;
	const bool forced = flow_.psn_forced;
	bool controller_only = flow_.controller_only;
	const StreamSession::Stage stage = session_ ? session_->stage() : StreamSession::Stage::Stream;
	if(was_connected && !controller_only)
		settle_auto_quality();
	// The session logs the reason itself; this adds which attempt it was
	LOGI("Attempt %d ended (%s)", flow_.attempts, error ? "failed" : "finished");

	Uint64 now = SDL_GetTicks();
	if(flow_.linking && !flow_cancelled_)
	{
		flow_.linking = false;
		if(flow_.linked)
		{
			// Paired through PSN. That session is over by design: now start the one that streams.
			pending_session_delete_ = true;
			flow_.phase = ConnectPhase::Retrying;
			flow_.phase_started_ms = now;
			flow_.retry_wait_ms = kRetryDelayMs;
			flow_.started_ms = now;
			flow_.attempts = 0;
			flow_.status = "Starting the stream...";
			request_redraw();
			return;
		}
		if(!error)
		{
			fail_connect(describe_quit_reason(CHIAKI_QUIT_REASON_PSN_REGIST_FAILED, std::string(), true));
			return;
		}
	}
	// A stream that ran a moment ago is wanted back, and the network may need some time for
	// that. The console may also not have noticed yet that the last one is over.
	if(error && !was_connected && !flow_cancelled_ && flow_.patient
		&& (quit_reason_is_retryable(reason) || reason == CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_IN_USE || (psn && reason == CHIAKI_QUIT_REASON_NONE))
		&& try_again_later(stage != StreamSession::Stage::Account))
		return;
	// Other connections through PSN are not retried blindly: each attempt wakes the console
	// and negotiates a route again, and a failure there rarely goes away by itself
	if(error && !flow_.patient && !was_connected && !flow_cancelled_ && !psn && quit_reason_is_retryable(reason)
		&& flow_.attempts < kMaxAttempts && now - flow_.started_ms < kRetryWindowMs)
	{
		pending_session_delete_ = true;
		flow_.phase = ConnectPhase::Retrying;
		flow_.phase_started_ms = now;
		flow_.retry_wait_ms = kRetryDelayMs;
		flow_.status = "Trying again...";
		request_redraw();
		return;
	}

	ConsoleEntry console = flow_.console;
	bool cancelled = flow_cancelled_;
	// The core has one name for a console that wasn't there and for one that said no
	const bool unreached = !psn && !was_connected && reason == CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN && session_ && !session_->reached_console();
	const bool patient = flow_.patient && stream_connected_ms_;
	const bool network_blocks = session_ && session_->network_blocks();
	const bool slept = was_connected && slept_until_ms_ > stream_connected_ms_ && now - slept_until_ms_ < 60000;
	const Screen seen = screen_;
	end_session();
	if(quit_after_stream_)
	{
		quit_ = true;
		return;
	}
	if(pending_connect_.active)
	{
		// Ended on purpose to start again (another resolution): no detour over the home screen
		flow_ = ConnectFlow();
		flow_.console = console;
		flow_.psn = psn;
		flow_.controller_only = controller_only;
		flow_.status = "Starting the stream again...";
		screen_ = Screen::Connecting;
		return;
	}
	if(!error || cancelled)
	{
		continue_recording_ = false;
		try_harder_ = false;
		if(screen_ == Screen::Home)
			go_home();
		// Not asked for here, and no fault either
		if(was_connected && !cancelled && reason == CHIAKI_QUIT_REASON_STREAM_CONNECTION_REMOTE_SHUTDOWN)
			toast(describe_quit_reason(reason, std::string(), psn));
		return;
	}
	std::string text = describe_quit_reason(unreached ? CHIAKI_QUIT_REASON_CTRL_CONNECT_FAILED : reason, unreached ? std::string() : message, psn);
	if(unreached && !flow_.woken)
		flow_.step = ConnectStep::Look;
	// A stream that was running and then broke off (Wi-Fi hiccup, the device slept for a
	// moment): get it back without asking, but not over and over
	bool dropout = reason == CHIAKI_QUIT_REASON_CTRL_UNKNOWN || reason == CHIAKI_QUIT_REASON_STREAM_CONNECTION_UNKNOWN;
	if(was_connected && dropout && settings.auto_reconnect && !background_ && !slept
		&& (last_auto_reconnect_ms_ == 0 || now - last_auto_reconnect_ms_ > 60000))
	{
		last_auto_reconnect_ms_ = now;
		LOGI("The stream was cut off, reconnecting");
		// The session that just ended is still being taken down; the new one starts right after
		pending_connect_.active = true;
		pending_connect_.console = console;
		pending_connect_.psn = psn;
		pending_connect_.psn_forced = forced;
		pending_connect_.controller_only = controller_only;
		pending_connect_.patient = true;
		flow_ = ConnectFlow();
		flow_.console = console;
		flow_.psn = psn;
		flow_.controller_only = controller_only;
		flow_.status = "Reconnecting...";
		screen_ = Screen::Connecting;
		toast("The connection was lost. Reconnecting...");
		return;
	}
	continue_recording_ = false;
	// Hours later nobody expects a stream to start by itself, and it would wake the console
	if(slept && dropout)
		text = "This device was asleep, and the stream ended meanwhile.";
	// What went wrong on the way through PlayStation Network is said in full already
	if(psn && !message.empty() && reason == CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN && !was_connected)
		text = message;
#if defined(SDL_PLATFORM_IOS)
	if(unreached)
		text += "\n\nFarplay also needs permission for the local network: Settings > Privacy & Security > Local Network.";
#endif
	ConnectHelp help = ConnectHelp::None;
	if(psn && !was_connected && !settings.port_guessing && !try_harder_
		&& (reason == CHIAKI_QUIT_REASON_NONE || (stage == StreamSession::Stage::Path && quit_reason_is_retryable(reason))))
		help = ConnectHelp::TryHarder;
	else if(!psn && !was_connected && !unreached && (reason == CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN || reason == CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_VERSION_MISMATCH))
		help = ConnectHelp::PairAgain;
	const char *title = was_connected ? "Connection lost" : patient ? "The stream couldn't be brought back" : "Couldn't connect";
	if(seen == Screen::Stream || seen == Screen::Connecting)
	{
		show_connect_failure(title, text, help);
		failure_.network = network_blocks;
	}
	else
		// Not in the middle of changing a setting
		show_confirm(title, text, "Reconnect", [this, console, psn, forced, controller_only] {
			connect_to(as_known_now(console), forced, controller_only, false, psn);
		});
}

void App::cancel_connect()
{
	pending_connect_ = PendingConnect();
	continue_recording_ = false;
	if(flow_.phase == ConnectPhase::Idle && !session_)
	{
		go_home();
		return;
	}
	flow_cancelled_ = true;
	if(session_ && !pending_session_delete_ && flow_.phase == ConnectPhase::Starting)
	{
		// The quit callback finishes the job
		flow_.status = "Cancelling...";
		flow_.cancel_ms = SDL_GetTicks();
		session_->stop();
		return;
	}
	if(flow_.phase == ConnectPhase::RefreshingToken)
	{
		// The token request can't be interrupted; its answer is ignored
		flow_.status = "Cancelling...";
		flow_.cancel_ms = SDL_GetTicks();
		return;
	}
	end_session();
	go_home();
}

void App::request_disconnect()
{
	if(!session_)
		return;
	switch(settings.disconnect_action)
	{
		case DisconnectAction::Sleep:
			flow_cancelled_ = true;
			session_->sleep_and_stop();
			break;
		case DisconnectAction::StayOn:
			flow_cancelled_ = true;
			session_->stop();
			break;
		default:
			stream_menu_open_ = true;
			break;
	}
	request_redraw();
}

void App::update_connect_flow()
{
	if(flow_.phase == ConnectPhase::Idle)
		return;
	Uint64 now = SDL_GetTicks();
	if(flow_.cancel_ms && now - flow_.cancel_ms > kCancelForceMs)
	{
		flow_ = ConnectFlow();
		end_session();
		go_home();
		return;
	}
	note_connect_step();
	const ConsoleEntry *at_home = find_console(flow_.console.key());
	if(at_home && at_home->discovered)
		flow_.seen_ms = now;
	// It answers at home again before the way over the internet is ready: Retrying goes back there
	if(flow_.psn && flow_.went_over && !flow_cancelled_ && at_home && at_home->discovered && at_home->registered
		&& (flow_.phase == ConnectPhase::RefreshingToken || flow_.phase == ConnectPhase::Starting))
	{
		LOGI("%s answers at home again", flow_.console.name.c_str());
		dispose_session();
		flow_.phase = ConnectPhase::Retrying;
		flow_.phase_started_ms = now;
		flow_.retry_wait_ms = 0;
	}
	switch(flow_.phase)
	{
		case ConnectPhase::Looking:
		{
			const ConsoleEntry *current = find_console(flow_.console.key());
			const bool found = current && current->discovered;
			if(!found && now - discovery_started_ms_ < kLookFirstMs)
				break;
			const ConsoleEntry console = current ? *current : flow_.console;
			const bool controller_only = flow_.controller_only, patient = flow_.patient, went_psn = flow_.went_psn;
			flow_.phase = ConnectPhase::Idle;
			screen_ = Screen::Home; // connect_to may have something to ask
			connect_to(console, false, controller_only, patient, went_psn);
			break;
		}
		case ConnectPhase::WaitingAfterWake:
		{
			ConsoleEntry *current = find_console(flow_.console.key());
			if(current && current->ready())
			{
				if(!flow_.ready_since_ms)
				{
					flow_.ready_since_ms = now;
					flow_.status = "Connecting to " + flow_.console.name + "...";
				}
				// Remote Play takes a moment longer to come up than the console's network answer
				if(now - flow_.ready_since_ms >= kReadyGraceMs)
				{
					flow_.console = *current;
					begin_local_session();
				}
				break;
			}
			flow_.ready_since_ms = 0;
			if(now - flow_.last_wake_ms >= kWakeResendMs && now - flow_.phase_started_ms < kWakeResendForMs)
			{
				flow_.last_wake_ms = now;
				wake_console(flow_.console);
			}
			if(now - flow_.phase_started_ms > kWakeTimeoutMs)
				fail_connect("The console didn't wake up. On the console, check Settings > System > Power Saving > "
					"Features Available in Rest Mode: \"Stay Connected to the Internet\" and \"Enable Turning On PS5 from Network\" must be on.");
			break;
		}
		case ConnectPhase::Retrying:
			if(!session_ && !session_ending() && now - flow_.phase_started_ms >= flow_.retry_wait_ms)
			{
				const ConsoleEntry *current = find_console(flow_.console.key());
				// It is in the same house after all: the network was only slower than this app
				const bool home = flow_.psn && !flow_.psn_forced && current && current->discovered && current->registered;
				// Or the other way round: this device is on another network now
				const bool away = !flow_.psn && !flow_.went_over && current && current->remote_only() && !current->duid.empty()
					&& (current->ps5 || current->registered) && settings.psn_signed_in() && !settings.psn_refresh_token.empty()
					&& now - std::max(discovery_started_ms_, flow_.seen_ms) > kGoneFromHomeMs;
				if(home || away)
				{
					const ConsoleEntry console = *current;
					const bool controller_only = flow_.controller_only, patient = flow_.patient, went_over = flow_.went_over || away;
					flow_.phase = ConnectPhase::Idle;
					screen_ = Screen::Home;
					connect_to(console, false, controller_only, patient);
					flow_.went_over = went_over;
					break;
				}
				if(current && !current->address.empty())
					flow_.console.address = current->address;
				if(flow_.psn)
					begin_psn_connection();
				else
					begin_local_session();
			}
			break;
		default:
			break;
	}
}

void App::toggle_stream_menu()
{
	stream_menu_open_ = !stream_menu_open_;
	if(stream_menu_open_)
		SDL_ShowCursor();
	request_redraw();
}

// ---------------------------------------------------------------------------
// PlayStation Network
// ---------------------------------------------------------------------------

void App::psn_begin_sign_in()
{
	psn_login_ = PsnLoginState();
	psn_login_.url = psn::login_url();
	open_dialog(Dialog::PsnLogin);
}

void App::psn_finish_sign_in(const std::string &redirect_url)
{
	if(psn_login_.busy)
		return;
	std::string code = psn::code_from_redirect(trim(redirect_url));
	if(code.empty())
	{
		psn_login_.error = "That isn't the address of the page you land on after signing in. It starts with "
			"https://remoteplay.dl.playstation.net/remoteplay/redirect and contains \"code=\".";
		return;
	}
	psn_login_.busy = true;
	psn_login_.error.clear();
	const unsigned generation = psn_generation_;
	std::weak_ptr<bool> alive = alive_;
	std::thread([this, alive, code, generation] {
		psn::TokenResult result = psn::sign_in(code);
		post_to_main([this, alive, result, generation] {
			if(alive.expired())
				return;
			if(generation != psn_generation_)
				return; // signed out in the meantime
			psn_login_.busy = false;
			if(!result.ok)
			{
				psn_login_.error = result.error.empty() ? "Signing in failed." : result.error;
				request_redraw();
				return;
			}
			settings.psn_account_id = result.account_id_b64;
			settings.psn_online_id = result.online_id;
			settings.psn_access_token = result.access_token;
			settings.psn_refresh_token = result.refresh_token;
			settings.psn_token_expiry = unix_time() + result.expires_in;
			save_settings();
			for(const auto &waiter : psn_account_changed())
				waiter(true);
			psn_login_ = PsnLoginState();
			if(dialog_ == Dialog::PsnLogin)
				close_dialog();
			toast(settings.psn_online_id.empty() ? "Signed in to PlayStation Network" : "Signed in as " + settings.psn_online_id);
			psn_refresh_devices();
			if(after_psn_login_)
			{
				auto next = std::move(after_psn_login_);
				after_psn_login_ = nullptr;
				next();
			}
		});
	}).detach();
}

std::vector<std::function<void(bool ok)>> App::psn_account_changed()
{
	psn_generation_++;
	psn_devices_loading_ = false;
	psn_listed_ = false;
	psn_failed_checks_ = 0;
	psn_renewed_after_refusal_ = false;
	psn_devices_error_.clear();
	std::vector<std::function<void(bool ok)>> waiters;
	waiters.swap(psn_token_waiters_);
	return waiters;
}

void App::psn_sign_out()
{
	auto waiters = psn_account_changed();
	psn_login_.busy = false;
	settings.psn_account_id.clear();
	settings.psn_online_id.clear();
	settings.psn_access_token.clear();
	settings.psn_refresh_token.clear();
	settings.psn_token_expiry = 0;
	psn_devices_.clear();
	psn_devices_error_.clear();
	consoles_dirty_ = true;
	save_settings();
	if(settings_on_disk_ == settings.to_json() && demo_mode_.empty())
		Settings::forget_copies(settings_path_);
	toast("Signed out");
	for(const auto &waiter : waiters)
		waiter(false);
}

void App::psn_with_token(std::function<void(bool ok)> then)
{
	if(settings.psn_token_valid(unix_time()))
	{
		then(true);
		return;
	}
	if(settings.psn_refresh_token.empty())
	{
		then(false);
		return;
	}
	psn_token_waiters_.push_back(std::move(then));
	if(psn_token_waiters_.size() > 1)
		return; // already on its way
	std::string refresh_token = settings.psn_refresh_token;
	const unsigned generation = psn_generation_;
	std::weak_ptr<bool> alive = alive_;
	std::thread([this, alive, refresh_token, generation] {
		psn::TokenResult result = psn::refresh(refresh_token);
		post_to_main([this, alive, result, generation] {
			// An answer from before signing out or in again must not bring the old account back
			if(alive.expired() || generation != psn_generation_)
				return;
			if(result.ok)
			{
				settings.psn_access_token = result.access_token;
				if(!result.refresh_token.empty())
					settings.psn_refresh_token = result.refresh_token;
				settings.psn_token_expiry = unix_time() + result.expires_in;
				save_settings();
			}
			else if(result.unauthorized)
			{
				// The account ID stays: pairing on the home network still works without tokens
				settings.psn_access_token.clear();
				settings.psn_refresh_token.clear();
				settings.psn_token_expiry = 0;
				psn_devices_.clear();
				consoles_dirty_ = true;
				save_settings();
				toast("Your PlayStation Network sign-in has expired");
			}
			else
				LOGW("Renewing the PlayStation Network sign-in failed: %s", result.error.c_str());
			std::vector<std::function<void(bool ok)>> waiters;
			waiters.swap(psn_token_waiters_);
			for(const auto &waiter : waiters)
				waiter(result.ok);
		});
	}).detach();
}

void App::psn_refresh_devices()
{
	if(psn_devices_loading_ || !settings.psn_signed_in() || settings.psn_refresh_token.empty())
		return;
	psn_devices_loading_ = true;
	psn_next_check_ms_ = SDL_GetTicks() + 5 * 60 * 1000;
	psn_with_token([this](bool ok) {
		if(!ok)
		{
			psn_devices_loading_ = false;
			if(!settings.psn_refresh_token.empty())
				psn_check_failed("The sign-in couldn't be renewed");
			request_redraw();
			return;
		}
		std::string token = settings.psn_access_token;
		const unsigned generation = psn_generation_;
		std::weak_ptr<bool> alive = alive_;
		std::thread([this, alive, token, generation] {
			std::vector<psn::Device> devices;
			std::string error;
			bool refused = false;
			bool ok = psn::list_devices(token, devices, error, refused);
			post_to_main([this, alive, ok, devices, error, refused, generation] {
				if(alive.expired() || generation != psn_generation_)
					return;
				psn_devices_loading_ = false;
				if(ok)
				{
					psn_devices_ = devices;
					psn_listed_ = true;
					psn_devices_error_.clear();
					psn_failed_checks_ = 0;
					psn_renewed_after_refusal_ = false;
				}
				else if(refused && !psn_renewed_after_refusal_)
				{
					// The sign-in may have ended before its time. A fresh one is only a question away.
					LOGW("PlayStation Network refused to list the consoles: renewing the sign-in");
					psn_renewed_after_refusal_ = true;
					settings.psn_token_expiry = 0;
					psn_refresh_devices();
				}
				else
					psn_check_failed(error);
				consoles_dirty_ = true;
			});
		}).detach();
	});
}

void App::psn_check_failed(const std::string &error)
{
	psn_devices_error_ = error;
	psn_failed_checks_++;
	// Soon again at first: the network may only just be coming up
	const uint64_t wait = psn_retry_ms(psn_failed_checks_);
	psn_next_check_ms_ = SDL_GetTicks() + wait;
	LOGW("Getting the consoles of the account failed: %s. Next try in %d s", error.c_str(), (int)(wait / 1000));
}

// ---------------------------------------------------------------------------
// Pairing
// ---------------------------------------------------------------------------

void App::begin_pairing(const ConsoleEntry &console)
{
	// A pairing attempt that is still talking to a console has to finish (or be cancelled) first
	if(pair_.busy)
		return;
	pair_ = PairState();
	pair_.console = console;
	open_dialog(Dialog::Pair);
}

void App::start_pairing()
{
	if(pair_.busy)
		return;
	pair_.error.clear();
	std::string account = settings.psn_account_id;
	if(account.empty())
	{
		account = trim(pair_.account_id);
		std::vector<uint8_t> raw;
		if(!base64_decode(account, raw) || raw.size() != CHIAKI_PSN_ACCOUNT_ID_SIZE)
		{
			pair_.error = "That account ID isn't valid. It is 12 characters ending in \"=\". Signing in fills it in for you.";
			return;
		}
	}
	std::string pin = pair_.pin;
	if(pin.size() != 8)
	{
		pair_.error = "Enter the 8 digits shown on the console.";
		return;
	}
	if(pair_.console.address.empty())
	{
		pair_.error = "This console has no known address on this network.";
		return;
	}

	Registration::Params params;
	params.host = pair_.console.address;
	params.broadcast = false;
	params.target = pair_.console.ps5 ? CHIAKI_TARGET_PS5_1 : CHIAKI_TARGET_PS4_10;
	if(pair_.console.discovered && pair_.console.host.target != CHIAKI_TARGET_PS4_UNKNOWN && pair_.console.host.target != CHIAKI_TARGET_PS5_UNKNOWN)
		params.target = pair_.console.host.target;
	params.account_id_b64 = account;
	params.online_id = settings.psn_online_id;
	params.pin = (uint32_t)strtoul(pin.c_str(), nullptr, 10);
	params.login_pin = pair_.login_pin;

	std::string address = pair_.console.address;
	std::string login_pin = pair_.login_pin;
	std::string duid = pair_.console.duid;
	std::string manual_address = pair_.console.manual ? pair_.console.manual_address : std::string();
	std::weak_ptr<bool> alive = alive_;
	registration_ = std::make_unique<Registration>();
	std::string error;
	bool started = registration_->start(params, [this, alive, address, login_pin, duid, manual_address](Registration::Result result, const RegisteredHost &host) {
		post_to_main([this, alive, address, login_pin, duid, manual_address, result, host] {
			if(alive.expired())
				return;
			pair_.busy = false;
			request_redraw();
			if(result == Registration::Result::Canceled)
				return;
			if(result != Registration::Result::Success)
			{
				const bool typed = settings.psn_account_id.empty();
				const std::string who = typed ? "the account whose ID is entered here" : settings.psn_online_id.empty() ? "the account signed in here"
					: "the account " + settings.psn_online_id;
				if(result == Registration::Result::NoPage)
					pair_.error = "The console isn't showing the page with the code, or can't be reached. Open the page again and enter the code it shows then.";
				else if(result == Registration::Result::WrongCode)
					pair_.error = "The console didn't accept the code. Enter the one it shows now: it changes each time the page is opened. "
						"The page has to be opened with " + who + ".";
				else if(result == Registration::Result::WrongAccount)
					pair_.error = "The console doesn't know " + who
						+ (typed ? ". Check the ID, or sign in to have it filled in." : ". Open the page there with that account, or sign in here with the one that is used there.");
				else
					pair_.error = "Pairing failed. Check the code, and that the console is still showing the Link Device screen. "
						"The page has to be opened with " + who + ".";
				pair_.pin[0] = 0;
				return;
			}
			RegisteredHost h = host;
			h.last_address = address;
			h.login_pin = login_pin;
			if(!duid.empty())
				h.duid = duid;
			settings.upsert_registered(h);
			// A typed-in address now belongs to this console
			for(auto &m : settings.manual_hosts)
				if(m.address == manual_address && m.mac_hex.empty())
					m.mac_hex = hex_encode(h.mac.data(), h.mac.size());
			save_settings();
			update_discovery_hosts();
			consoles_dirty_ = true;
			if(dialog_ == Dialog::Pair)
				close_dialog();
			toast("Paired with " + (h.nickname.empty() ? std::string("the console") : h.nickname));
		});
	}, error);
	if(!started)
	{
		registration_.reset();
		pair_.error = error.empty() ? "Pairing couldn't be started." : error;
		return;
	}
	pair_.busy = true;
}

// ---------------------------------------------------------------------------
// Events and the main loop
// ---------------------------------------------------------------------------

bool App::axis_matters(const SDL_GamepadAxisEvent &axis)
{
	// A stick that rests between two positions reports a change many times a second. The
	// interface only looks at a stick once it is a good way out, and the settings show a
	// trigger as pressed from an eighth on.
	const bool trigger = axis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || axis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
	const int limit = trigger ? 3500 : 8000;
	const uint32_t bit = 1u << (axis.axis & 31);
	uint32_t &moved = pad_axes_moved_[axis.which];
	const bool before = (moved & bit) != 0, now = axis.value > limit || axis.value < -limit;
	moved = now ? moved | bit : moved & ~bit;
	return before || now;
}

void App::handle_event(const SDL_Event &event)
{
	if(!initialized_)
		return;
	if(event.type == main_queue_event_type())
		return; // only there to wake the loop up

	bool wants_redraw = true;
	switch(event.type)
	{
		case SDL_EVENT_QUIT:
			quit_ = true;
			return;
		case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
			if(event.window.windowID == SDL_GetWindowID(window_) && close_requested())
				quit_ = true;
			break;
		case SDL_EVENT_RENDER_DEVICE_RESET:
			graphics_reset();
			break;
		case SDL_EVENT_RENDER_DEVICE_LOST:
			LOGE("The graphics device was lost and didn't come back");
			SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Farplay", "The graphics driver stopped working. Please start Farplay again.", window_);
			quit_ = true;
			return;
#if defined(SDL_PLATFORM_IOS)
		case SDL_EVENT_WILL_ENTER_BACKGROUND:
			// iOS says this whenever something lies over the app: control centre, a call, the
			// question whether the microphone may be used. The stream goes on underneath.
			covered_ = true;
			request_redraw();
			return;
		case SDL_EVENT_DID_ENTER_BACKGROUND:
#else
		case SDL_EVENT_WILL_ENTER_BACKGROUND:
#endif
			// Phones suspend apps in the background; end the stream properly while we still can
			background_ = was_away_ = true;
			if(session_ && !pending_session_delete_ && session_->connected() && !flow_cancelled_)
			{
				resume_offer_ = true;
				resume_console_ = flow_.console;
				resume_psn_ = flow_.psn;
				resume_psn_forced_ = flow_.psn_forced;
				resume_controller_only_ = flow_.controller_only;
			}
			if(session_ && !pending_session_delete_)
			{
				flow_cancelled_ = true;
				session_->stop();
			}
			else if(flow_.phase != ConnectPhase::Idle)
				cancel_connect(); // waking, waiting or signing in: nothing would continue it in the background
			if(settings_dirty_)
				save_settings();
			return;
		case SDL_EVENT_DID_ENTER_FOREGROUND:
			background_ = false;
			covered_ = false;
			consoles_dirty_ = true;
			auto_scanned_ = false;
			discovery_started_ms_ = SDL_GetTicks();
			if(discovery_ && discovery_->active())
			{
				// The system may have closed the sockets meanwhile
				discovery_->set_active(false);
				start_discovery();
			}
			break;
		case SDL_EVENT_WINDOW_RESIZED:
		case SDL_EVENT_WINDOW_MOVED:
			if(window_ && !is_mobile_platform() && !(SDL_GetWindowFlags(window_) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED)))
			{
				// As it is now: the event may be from before the window became the mini
				// window, or the other way round
				if(mini_)
				{
					SDL_GetWindowSize(window_, &settings.mini_width, nullptr);
					SDL_GetWindowPosition(window_, &settings.mini_x, &settings.mini_y);
				}
				else
					SDL_GetWindowSize(window_, &settings.window_width, &settings.window_height);
				mark_settings_dirty();
			}
			break;
		case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
		case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
			apply_ui_scale();
			break;
		case SDL_EVENT_WINDOW_FOCUS_GAINED:
#if defined(SDL_PLATFORM_IOS)
			// iOS asks its user before a look at the clipboard, and also takes the focus for a
			// moment when something only lies over the app: one look for each real return
			if(!was_away_)
				break;
			was_away_ = false;
#endif
			// Coming back from the browser with the redirect address copied
			if(dialog_ == Dialog::PsnLogin && !psn_login_.busy && SDL_HasClipboardText())
			{
				if(char *clip = SDL_GetClipboardText())
				{
					std::string text = trim(clip);
					SDL_free(clip);
					if(psn::is_redirect_url(text))
					{
						SDL_strlcpy(psn_login_.redirect, text.c_str(), sizeof(psn_login_.redirect));
						psn_finish_sign_in(text);
					}
				}
			}
			break;
		case SDL_EVENT_KEY_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
			if(!is_mobile_platform() && !(event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.which == SDL_TOUCH_MOUSEID))
				ui::g_prefer_onscreen_keys = false;
			pad_navigation_ = false;
			key_navigation_ = event.type == SDL_EVENT_KEY_DOWN;
			break;
		case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
			ui::g_prefer_onscreen_keys = true;
			{
				SDL_Gamepad *pad = SDL_GetGamepadFromID(event.gbutton.which);
				const SDL_GamepadButton at[3] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_NORTH};
				for(int i = 0; i < 3; i++)
				{
					const SDL_GamepadButtonLabel l = pad ? SDL_GetGamepadButtonLabel(pad, at[i]) : SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN;
					ui::g_pad_letters[i] = l == SDL_GAMEPAD_BUTTON_LABEL_A ? "A" : l == SDL_GAMEPAD_BUTTON_LABEL_B ? "B" : l == SDL_GAMEPAD_BUTTON_LABEL_X ? "X" : l == SDL_GAMEPAD_BUTTON_LABEL_Y ? "Y" : nullptr;
				}
			}
			pad_navigation_ = true;
			key_navigation_ = false;
			break;
		case SDL_EVENT_FINGER_DOWN:
			ui::g_prefer_onscreen_keys = true;
			pad_navigation_ = key_navigation_ = false;
			break;
		case SDL_EVENT_MOUSE_MOTION:
			pad_navigation_ = key_navigation_ = false;
			if(!mouse_captured_)
				last_mouse_activity_ms_ = SDL_GetTicks();
			break;
		default:
			break;
	}

	if(event.type >= SDL_EVENT_GAMEPAD_AXIS_MOTION && event.type <= SDL_EVENT_GAMEPAD_STEAM_HANDLE_UPDATED)
	{
		// What controllers do was already noted when it happened (see pad_event_watch).
		// Opening and closing them is left to this thread.
		if(event.type == SDL_EVENT_GAMEPAD_ADDED || event.type == SDL_EVENT_GAMEPAD_REMOVED)
			gamepads_.handle_event(event);
		// A button given the microphone's job (a DualSense's mute button, unless changed)
		if(event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && streaming_input())
		{
			int source = pad_source_from_sdl(event.gbutton.button);
			int target = source >= 0 ? settings.resolved_pad_map()[source] : kPadTargetNone;
			if(target == kPadTargetMic && session_->mic_allowed())
			{
				toggle_microphone(true);
			}
			else if(target == kPadTargetReplay)
				save_replay();
			else if(target == kPadTargetScreenshot)
				save_stream_screenshot();
		}
	}

	if(event.type == SDL_EVENT_WINDOW_FOCUS_LOST)
		gamepads_.rest_motion();
	if(streaming_input())
	{
		if(stream_handle_hotkey(event))
		{
			request_redraw();
			return;
		}
		// The game has the keyboard and controllers; the interface only follows the pointer and the window
		bool for_imgui = !(event.type >= SDL_EVENT_KEY_DOWN && event.type < SDL_EVENT_MOUSE_MOTION)
			&& !(event.type >= SDL_EVENT_JOYSTICK_AXIS_MOTION && event.type <= SDL_EVENT_GAMEPAD_STEAM_HANDLE_UPDATED);
		// It has to hear which controllers there are, or the menu doesn't listen to one that came later
		if(event.type == SDL_EVENT_GAMEPAD_ADDED || event.type == SDL_EVENT_GAMEPAD_REMOVED)
			for_imgui = true;
		// While the stream holds the pointer, the mouse is a controller as well
		if(mouse_captured_ && event.type >= SDL_EVENT_MOUSE_MOTION && event.type <= SDL_EVENT_MOUSE_REMOVED)
			for_imgui = false;
		// Something pressed in the menu may be let go in the game. The interface would take it
		// for still held, and ignore the next press.
		if(event.type == SDL_EVENT_KEY_UP || event.type == SDL_EVENT_MOUSE_BUTTON_UP)
			for_imgui = true;
		if(for_imgui)
			ImGui_ImplSDL3_ProcessEvent(&event);
		session_->handle_event(event);
		// Input goes to the console; the picture only changes with the next video frame
		wants_redraw = (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST)
			|| (event.type == SDL_EVENT_MOUSE_MOTION && !mouse_captured_) || event.type == SDL_EVENT_FINGER_DOWN || event.type == SDL_EVENT_FINGER_UP
			|| event.type == SDL_EVENT_FINGER_MOTION || event.type == SDL_EVENT_GAMEPAD_ADDED || event.type == SDL_EVENT_GAMEPAD_REMOVED;
	}
	else
	{
		if(rebinding_input_ >= 0 && event.type == SDL_EVENT_KEY_DOWN)
		{
			// The settings screen is waiting for the key to use for a button
			SDL_Scancode sc = event.key.scancode;
			if(sc != SDL_SCANCODE_ESCAPE && sc != SDL_SCANCODE_AC_BACK && sc > SDL_SCANCODE_UNKNOWN && sc < SDL_SCANCODE_COUNT)
			{
				PadInput input = (PadInput)rebinding_input_;
				for(auto it = settings.key_map.begin(); it != settings.key_map.end();)
				{
					if(it->second == input || it->first == (int)sc)
						it = settings.key_map.erase(it);
					else
						++it;
				}
				settings.key_map[(int)sc] = input;
				apply_settings();
			}
			rebinding_input_ = -1;
			request_redraw();
			return;
		}
		// Alt+Enter is the full screen, and not also a press of the selected button
		const bool alt_enter = event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_RETURN
			&& (event.key.mod & SDL_KMOD_ALT) != 0;
		if(!alt_enter)
			ImGui_ImplSDL3_ProcessEvent(&event);
		if(session_)
			session_->handle_event(event);

		if(event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat)
		{
			SDL_Scancode sc = event.key.scancode;
			if(sc == SDL_SCANCODE_F11 || alt_enter)
				set_fullscreen(!(SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN));
			else if(sc == SDL_SCANCODE_AC_BACK || (sc == SDL_SCANCODE_ESCAPE && dialog_ == Dialog::None && rebinding_input_ < 0))
			{
				if(dialog_ != Dialog::None || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
				{
					// The dialog sees to it, or it only closes an open list. That one doesn't
					// know the back button of a phone.
					if((dialog_ == Dialog::None || ui::list_open()) && sc == SDL_SCANCODE_AC_BACK)
					{
						ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
						ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
					}
				}
				else if(screen_ == Screen::Stream && stream_menu_open_)
					stream_menu_open_ = false;
				else if(screen_ == Screen::Settings && !ImGui::GetIO().WantTextInput)
					leave_settings();
				else if(screen_ == Screen::TouchEditor)
					close_touch_editor();
				else if(screen_ == Screen::Connecting && failure_.active)
					dismiss_connect_failure();
				else if(screen_ == Screen::Connecting)
					cancel_connect();
				else if(screen_ == Screen::History)
					close_history();
#if defined(SDL_PLATFORM_ANDROID)
				else if(screen_ == Screen::Home && sc == SDL_SCANCODE_AC_BACK)
					SDL_SendAndroidBackButton(); // nothing left to go back to: let the system leave the app
#endif
			}
			else if(screen_ == Screen::Stream && stream_menu_open_ && (sc == SDL_SCANCODE_F1 || (sc == SDL_SCANCODE_M && (event.key.mod & SDL_KMOD_CTRL))))
				stream_menu_open_ = false;
		}
		if(event.type >= SDL_EVENT_GAMEPAD_SENSOR_UPDATE && event.type <= SDL_EVENT_GAMEPAD_STEAM_HANDLE_UPDATED)
			wants_redraw = false;
		if(event.type == SDL_EVENT_SENSOR_UPDATE)
			wants_redraw = false;
		// The same again, as the plain joystick that every controller also is
		if(event.type >= SDL_EVENT_JOYSTICK_AXIS_MOTION && event.type <= SDL_EVENT_JOYSTICK_UPDATE_COMPLETE
			&& event.type != SDL_EVENT_JOYSTICK_ADDED && event.type != SDL_EVENT_JOYSTICK_REMOVED)
			wants_redraw = false;
		if(event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && !axis_matters(event.gaxis))
			wants_redraw = false;
		if(event.type == SDL_EVENT_GAMEPAD_REMOVED)
			pad_axes_moved_.erase(event.gdevice.which);
	}
	if(wants_redraw)
		request_redraw();
}

bool App::iterate()
{
	if(!initialized_)
		return false;
	const int64_t time_s = unix_time();
	const bool woke = last_turn_s_ && time_s - last_turn_s_ > kSleptS;
	if(woke)
		slept_until_ms_ = SDL_GetTicks();
	last_turn_s_ = time_s;
	run_main_queue();
	// A stream that was just being brought back isn't expected any more either
	const bool pending_back = pending_connect_.active && pending_connect_.patient;
	if(woke && stream_connected_ms_ && !flow_cancelled_ && (pending_back || (flow_.patient && flow_.phase != ConnectPhase::Idle)))
	{
		if(pending_back)
			flow_.psn_forced = pending_connect_.psn_forced;
		flow_.patient = true;
		pending_connect_ = PendingConnect();
		fail_connect("This device was asleep, and the stream ended meanwhile.");
	}

	if(pending_session_delete_)
	{
		pending_session_delete_ = false;
		dispose_session();
	}
	if(session_end_ && session_end_->done)
		session_end_.reset();
	// The question that closing the window raised was answered with "play on"
	if(quit_after_stream_ && session_ && !flow_cancelled_ && screen_ == Screen::Stream && !stream_menu_open_)
		quit_after_stream_ = false;
	// Nothing to go back to, whichever way this came about
	if(screen_ == Screen::Stream && !session_ && demo_mode_.empty())
		go_home();
	if(resume_offer_ && !background_ && !session_ && flow_.phase == ConnectPhase::Idle && dialog_ == Dialog::None)
	{
		resume_offer_ = false;
		show_confirm("The stream has ended", "Apps in the background can't keep a stream open, so it was ended when Farplay was left.", "Reconnect",
			[this, console = resume_console_, psn = resume_psn_, forced = resume_psn_forced_, controller_only = resume_controller_only_] {
				connect_to(as_known_now(console), forced, controller_only, true, psn);
			});
	}
	if(pending_connect_.active && !session_ && !session_ending() && flow_.phase == ConnectPhase::Idle)
	{
		PendingConnect pending = pending_connect_;
		pending_connect_ = PendingConnect();
		// Whatever connect_to decides (connect, or a dialog because something changed), it starts from here
		screen_ = Screen::Home;
		ConsoleEntry *current = find_console(pending.console.key());
		// The search for consoles rests during a stream, so the list may have lost the address
		connect_to(current && (pending.psn || !current->address.empty()) ? ConsoleEntry(*current) : pending.console, pending.psn_forced || (pending.stay && pending.psn), pending.controller_only, pending.patient, pending.psn);
		if(pending.stay)
			flow_.psn_forced = pending.psn_forced; // that was for this one start
		if(flow_.phase == ConnectPhase::Idle)
			continue_recording_ = false;
		request_redraw();
	}
	if(live_step_ && screen_ == Screen::Home && !session_ && !pending_connect_.active && flow_.phase == ConnectPhase::Idle && dialog_ == Dialog::None)
		live_step_ = 0; // the next stream gets another chance
	maybe_check_for_update(SDL_GetTicks());
	// Everything but the game itself needs the room of the normal window
	if(mini_ && (stream_menu_open_ || dialog_ != Dialog::None || failure_.active
		|| !(screen_ == Screen::Stream || screen_ == Screen::Connecting || pending_connect_.active)))
		set_mini(false);
	update_connect_flow();
	// Setting a stream up can take longer than a phone waits before it locks itself, and that
	// would end the attempt
	const bool display_on = flow_.phase != ConnectPhase::Idle || pending_connect_.active
		|| (session_ && !pending_session_delete_ && session_->connected());
	if(display_on == SDL_ScreenSaverEnabled())
		display_on ? SDL_DisableScreenSaver() : SDL_EnableScreenSaver();
	if(consoles_dirty_)
		refresh_consoles();

	Uint64 now = SDL_GetTicks();
	bool new_picture = false;
	if(session_ && !pending_session_delete_)
	{
		session_->set_input_blocked(!streaming_input());
		const bool reserve = keeps_reserve();
		session_->set_smoothness(smoothness(), reserve || smoothness() == Smoothness::Quickest);
		// A display that shows one picture per refresh spaces them by itself, unless it is
		// faster than the stream. With other drivers that isn't known.
#if defined(SDL_PLATFORM_IOS)
		const bool by_refresh = true;
#else
		const bool by_refresh = one_picture_waits();
#endif
		const int fps = std::max(session_->params().video.fps, 1);
		picture_pace_.set(reserve && (!by_refresh || display_hz_ > 1.3 * fps) ? fps : 0);
		const double taken_ms = (double)SDL_GetTicksNS() / 1e6;
		new_picture = session_->update(picture_wait_ms() <= 0);
		if(session_->picture_arrived())
			picture_pace_.taken(taken_ms);
		// A picture that is left out is still a sign that pictures are flowing
		if(session_->picture_arrived())
		{
			last_picture_ms_ = now;
			if(continue_recording_)
			{
				// The stream was started again under a running recording. It goes on in a new
				// file, now that the first picture says what the stream looks like.
				continue_recording_ = false;
				if(!session_->recording())
					toggle_recording();
			}
		}
		if(screen_ == Screen::Stream)
		{
			// L1 + R1 + L3 + R3 opens the menu from a controller
			const uint32_t chord = CHIAKI_CONTROLLER_BUTTON_L1 | CHIAKI_CONTROLLER_BUTTON_R1 | CHIAKI_CONTROLLER_BUTTON_L3 | CHIAKI_CONTROLLER_BUTTON_R3;
			bool down = (gamepads_.state().buttons & chord) == chord;
			if(down && !menu_chord_down_ && dialog_ == Dialog::None)
				toggle_stream_menu();
			menu_chord_down_ = down;
			if(session_->touch().take_menu_request() && !stream_menu_open_)
				toggle_stream_menu();
		}
	}

	// Writing a file can hold the picture up for a moment. During a game that can wait a
	// little, as small things such as the place of the window are all that changes then.
	if(settings_dirty_ && now - settings_dirty_ms_ > (streaming_input() ? 60 * 1000 : kSettingsSaveDelayMs))
		save_settings();

	// Where broadcasts find nothing (some networks drop them, iPhones may not send them),
	// ask the addresses of the local network one by one
	if(!auto_connect_.empty() && screen_ == Screen::Home && !session_ && flow_.phase == ConnectPhase::Idle
		&& dialog_ == Dialog::None && demo_mode_.empty())
	{
		// Started with --connect: go straight to the console once it has had a moment to answer
		std::string wanted = to_lower(auto_connect_);
		const ConsoleEntry *match = nullptr;
		for(const auto &c : consoles_)
		{
			if(to_lower(c.name) == wanted || c.address == auto_connect_ || c.manual_address == auto_connect_)
			{
				match = &c;
				break;
			}
		}
		Uint64 waited = now - discovery_started_ms_;
		const bool way = match && (!match->address.empty() || (match->psn && settings.psn_signed_in() && !settings.psn_refresh_token.empty()));
		if(match && (match->discovered || waited > (way ? 4000 : kPatienceHomeMs)))
		{
			// The network may still be coming up after the start of the computer
			ConsoleEntry target = *match;
			auto_connect_.clear();
			connect_to(target, false, false, true);
		}
		else if(!match && waited > 10000)
		{
			if(auto_connect_from_settings_)
				toast("\"" + auto_connect_ + "\" wasn't found, so it wasn't connected to");
			else
				show_message("Console not found", "No console called \"" + auto_connect_ + "\" is known. Pair with it first, or check the name.");
			auto_connect_.clear();
		}
	}

	if(!auto_scanned_ && screen_ == Screen::Home && discovery_ && discovery_->active() && !background_)
	{
#if defined(SDL_PLATFORM_IOS)
		const Uint64 wait_ms = 300;
#else
		const Uint64 wait_ms = 4000;
#endif
		bool any_found = std::any_of(consoles_.begin(), consoles_.end(), [](const ConsoleEntry &c) { return c.discovered; });
		if(any_found)
			auto_scanned_ = true;
		else if(now - discovery_started_ms_ > wait_ms)
			scan_network();
	}

	// Periodically look for changes in the account's consoles while the home screen is up
	if(screen_ == Screen::Home && !session_ && demo_mode_.empty() && settings.psn_signed_in()
		&& !settings.psn_refresh_token.empty() && now >= psn_next_check_ms_ && !psn_devices_loading_)
		psn_refresh_devices();

	if(quit_)
		return false;

	// With the mouse as the camera, the stream holds the pointer while the game has the input
	bool want_capture = streaming_input() && settings.mouse_mode == MouseMode::Camera && !is_mobile_platform()
		&& window_ && (SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS);
	if(want_capture != mouse_captured_ && window_)
	{
		SDL_SetWindowRelativeMouseMode(window_, want_capture);
		mouse_captured_ = want_capture;
		last_mouse_activity_ms_ = now;
		request_redraw();
	}
	if(screen_ == Screen::Stream && session_ && session_->connected())
	{
		watch_stream_health(now);
		apply_title_profile();
		if(session_->stands_still() != stood_still_)
		{
			stood_still_ = !stood_still_;
			request_redraw();
		}
	}

	const auto read = std::remove_if(toasts_.begin(), toasts_.end(), [now](const Toast &t) { return t.until_ms <= now; });
	if(read != toasts_.end())
	{
		toasts_.erase(read, toasts_.end());
		request_redraw();
	}
	if(!screenshot_path_.empty())
		request_redraw();
	// A direction that is held moves on by itself, which takes frames to happen in
	static const ImGuiKey repeating[] = {ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight,
		ImGuiKey_GamepadLStickUp, ImGuiKey_GamepadLStickDown, ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight,
		ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_LeftArrow, ImGuiKey_RightArrow};
	bool direction_held = !streaming_input()
		&& std::any_of(std::begin(repeating), std::end(repeating), [](ImGuiKey key) { return ImGui::IsKeyDown(key); });
	bool animating = (screen_ == Screen::Connecting && !failure_.active) || !toasts_.empty() || psn_login_.busy || pair_.busy || direction_held
		|| (screen_ == Screen::Stream && (stream_hint_until_ms_ > now || unstable_until_ms_ > now || quality_offer_until_ms_ > now || volume_shown_until_ms_ > now || settings.stats != StatsView::Off
			|| (session_ && session_->recording())))
		|| (dialog_ == Dialog::ConnectionTest && test_.probe)
		|| (screen_ == Screen::Home && consoles_.empty());
	// Animations don't need more than the display can show, with or without vsync
	// The sign that consoles are still being looked for can be there for hours: half the
	// pictures do for it
	const bool only_searching = screen_ == Screen::Home && toasts_.empty() && dialog_ == Dialog::None && !direction_held;
	bool animation_due = animating && now - last_render_ms_ >= (direction_held ? 16u : screen_ == Screen::Stream ? 250u : only_searching ? 33u : 16u);

	// While pictures keep coming, the interface is drawn together with the next one. A frame
	// of its own in between would take that picture's turn on the display and make it late.
	bool with_next_picture = !new_picture && screen_ == Screen::Stream && session_ && last_picture_ms_
		&& now - last_picture_ms_ < kPictureFlowMs;
	// Nobody sees a minimised window. The pictures are taken all the same, so that the one
	// that is shown first afterwards is a new one.
	const bool unseen = window_ && screenshot_path_.empty() && (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED);
	if(unseen && new_picture && session_)
		session_->picture_presented(0);
	if(!background_ && !unseen && (new_picture || (!with_next_picture && (redraw_frames_ > 0 || animation_due))))
	{
		if(redraw_frames_ > 0)
			redraw_frames_--;
		render();
		last_render_ms_ = SDL_GetTicks();
		if(new_picture)
		{
			if(session_)
				session_->picture_presented(last_present_wait_ms_);
			pace_picture(last_render_ms_);
		}
	}
	else
	{
#if !defined(SDL_PLATFORM_IOS)
		// While Windows moves the window it calls this from a loop of its own, again and again.
		// Waiting here would hold that loop up: the window would not follow the mouse, and
		// would stick to it after the button is let go.
		if(system_moves_window())
			return !quit_;
		int timeout = background_ ? 250 : session_ ? 4 : animating && !unseen ? 8 : 100;
		const double turn = picture_wait_ms();
		if(turn > 0 && turn < 2.0)
#if defined(_WIN32)
			SDL_DelayPrecise((Uint64)(turn * 1e6)); // the system's own waiting isn't exact enough
#else
			SDL_DelayNS((Uint64)(turn * 1e6));
#endif
		else
			SDL_WaitEventTimeout(nullptr, turn > 0 ? std::min(timeout, (int)(turn - 1.0)) : timeout);
#endif
	}
	return !quit_;
}

void App::render()
{
	ImGuiIO &io = ImGui::GetIO();
	if(streaming_input())
		io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard);
	else
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;

	pad_navigation_ = pad_navigation_ || demo_pad_;
	// With a controller in hand the selection has to be visible: without it the first
	// presses would do nothing. The same goes for the stream menu opened with a key.
	if((pad_navigation_ || (key_navigation_ && stream_menu_open_)) && !streaming_input())
		ImGui::SetNavCursorVisible(true);

	if(ui_size_changed_)
	{
		ui_size_changed_ = false;
		apply_ui_scale();
	}
	ImGui_ImplSDLRenderer3_NewFrame();
	ImGui_ImplSDL3_NewFrame();
	if(demo_mode_ == "console-keyboard" && dialog_ == Dialog::ConsoleKeyboard)
	{
		// Scripted typing, to see that the console would be sent every change
		if(frame_count_ == 5)
			io.AddKeyEvent(ImGuiKey_End, true);
		else if(frame_count_ == 6)
		{
			io.AddKeyEvent(ImGuiKey_End, false);
			io.AddInputCharactersUTF8(" tonight");
		}
		else if(frame_count_ == 9)
			LOGI("Demo: the console was sent \"%s\"", console_keyboard_.sent.c_str());
	}
	if(demo_mode_ == "touch-editor-drag" && editor_touch_)
	{
		// A scripted finger for checking the editor without a person: picks up the D-pad,
		// drags it right and down, lets go
		SDL_FRect box;
		static ImVec2 finger;
		if(frame_count_ == 3 && editor_touch_->group_bounds("dpad", box))
		{
			finger = ImVec2(box.x + box.w / 2, box.y + box.h * 0.2f);
			io.AddMousePosEvent(finger.x, finger.y);
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
		}
		else if(frame_count_ >= 4 && frame_count_ <= 6)
		{
			finger.x += 60;
			finger.y += 25;
			io.AddMousePosEvent(finger.x, finger.y);
		}
		else if(frame_count_ == 7)
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
		else if(frame_count_ == 9)
			for(const auto &[group, placement] : settings.touch_layout)
				LOGI("Demo: %s moved by %.3f, %.3f", group.c_str(), placement.dx, placement.dy);
	}
	ImGui::NewFrame();
	ui::keep_selection();

	safe_min_ = ImVec2(0, 0);
	safe_max_ = io.DisplaySize;
	SDL_Rect safe;
	if(SDL_GetWindowSafeArea(window_, &safe) && safe.w > 0 && safe.h > 0)
	{
		safe_min_ = ImVec2((float)safe.x, (float)safe.y);
		safe_max_ = ImVec2((float)(safe.x + safe.w), (float)(safe.y + safe.h));
	}

	if(screen_ != Screen::Settings)
	{
		// They can be left in other ways than by going back, such as a stream that drops
		ui::g_help_column = false;
		rebinding_input_ = -1;
	}
	switch(screen_)
	{
		case Screen::Home:
			draw_home();
			break;
		case Screen::Settings:
			draw_settings();
			break;
		case Screen::Connecting:
			draw_connecting();
			break;
		case Screen::Stream:
			draw_stream();
			break;
		case Screen::TouchEditor:
			draw_touch_editor();
			break;
		case Screen::History:
			draw_history();
			break;
	}
	draw_dialogs();
	draw_toasts();
	input_was_taken_ = ui::input_taken();
	ImGui::Render();

	// The picture also lies behind the on-screen controls while they are being arranged
	bool stream = screen_ == Screen::Stream || (screen_ == Screen::TouchEditor && session_);
	int out_w = 0, out_h = 0;
	SDL_GetCurrentRenderOutputSize(renderer_, &out_w, &out_h);
	const SDL_FRect area{0, 0, (float)out_w, (float)out_h};
	if(stream && video_)
		video_->prepare(area, settings.aspect);
	if(stream)
		SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
	else
		SDL_SetRenderDrawColor(renderer_, (Uint8)(ui::col::bg.x * 255), (Uint8)(ui::col::bg.y * 255), (Uint8)(ui::col::bg.z * 255), 255);
	SDL_RenderClear(renderer_);

	if(stream && video_ && video_->has_frame())
	{
		video_->draw(area, settings.aspect);
		if(session_)
		{
			// Pointer and touch positions are in window units, the picture in pixels
			float sx = io.DisplayFramebufferScale.x > 0 ? io.DisplayFramebufferScale.x : 1.0f;
			float sy = io.DisplayFramebufferScale.y > 0 ? io.DisplayFramebufferScale.y : 1.0f;
			const SDL_FRect &d = video_->dest();
			session_->set_video_rect(SDL_FRect{d.x / sx, d.y / sy, d.w / sx, d.h / sy});
		}
	}

	SDL_SetRenderScale(renderer_, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
	ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
	SDL_SetRenderScale(renderer_, 1.0f, 1.0f);

	frame_count_++;
	if(!screenshot_path_.empty() && frame_count_ >= screenshot_after_frames_)
	{
		take_screenshot();
		quit_ = true;
	}
	const double before = (double)SDL_GetTicksNS() / 1e6;
	SDL_RenderPresent(renderer_);
	const double after = (double)SDL_GetTicksNS() / 1e6;
	last_present_wait_ms_ = after - before;
	display_turn_.handed_over(before, after);
}

bool App::one_picture_waits() const
{
#if defined(_WIN32)
	// SDL sets Direct3D 11 up that way
	const char *name = settings.vsync && renderer_ ? SDL_GetRendererName(renderer_) : nullptr;
	return name && SDL_strcmp(name, "direct3d11") == 0;
#else
	return false;
#endif
}

bool App::keeps_reserve() const
{
	if(smoothness() == Smoothness::Quickest)
		return false;
#if defined(SDL_PLATFORM_IOS)
	return true;
#else
#if defined(__ANDROID__)
	// The pictures belong to the decoder there, which stops when too many are kept from it
	if(session_ && session_->direct_video())
		return false;
#endif
	return settings.vsync;
#endif
}

double App::picture_wait_ms() const
{
	if(!session_ || screen_ != Screen::Stream || background_)
		return 0;
	const double now = (double)SDL_GetTicksNS() / 1e6;
	double wait = picture_pace_.wait_ms(now);
#if defined(SDL_PLATFORM_IOS)
	// The system calls the app once per refresh: the call nearest to the right time is it
	return wait <= 500.0 / display_hz_ ? 0 : wait;
#else
	if(one_picture_waits())
		wait = std::max(wait, display_turn_.wait_ms(now));
	return wait;
#endif
}

void App::pace_picture(Uint64 now)
{
	if(!session_ || screen_ != Screen::Stream)
		return;
	if(!refresh_checked_ms_ || now - refresh_checked_ms_ > 2000)
	{
		refresh_checked_ms_ = now;
		const SDL_DisplayMode *mode = window_ ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_)) : nullptr;
		display_hz_ = mode && mode->refresh_rate > 0 ? (double)mode->refresh_rate : 60.0;
		frame_pacer_.set_refresh_rate(display_hz_);
		display_turn_.set_refresh_rate(display_hz_);
		report_display();
	}
#if !defined(SDL_PLATFORM_IOS)
	// On iOS the system calls the app once per screen refresh, so nothing can queue up
	if(!settings.vsync)
		return;
	const bool reserve = keeps_reserve();
	if(reserve && one_picture_waits())
		return;
	// Pictures that wait in reserve do so on purpose, and the reserve sees to it itself
	frame_pacer_.shown(reserve ? 0.0 : session_->picture_held_ms(), session_->picture_work_ms(), last_present_wait_ms_, now);
	if(frame_pacer_.take_skip())
	{
		LOGI("Pictures were waiting behind one another: leaving one out to get rid of the delay");
		session_->skip_next_picture();
	}
#endif
}

void App::watch_stream_health(Uint64 now)
{
	if(now - health_checked_ms_ < 1000)
		return;
	bool first = health_checked_ms_ == 0;
	health_checked_ms_ = now;
	if(!controller_sound_told_ && settings.audio_out_device.empty() && !session_->controller_only() && default_output_is_controller())
	{
		// Windows likes to make it the default when it is plugged in
		controller_sound_told_ = true;
		toast("The sound goes to the controller. Settings > Sound > Output device changes that.");
	}
	StreamSession::Stats s = session_->stats();
	// Pictures that never arrived, or a lot of lost packets: the network isn't keeping up
	int newly_lost = s.frames_lost - health_frames_lost_;
	health_frames_lost_ = s.frames_lost;
	health_seconds_++;
	// Nothing at all for most of a second is the worst there is, and leaves no trace in the
	// other two. Not a picture alone: the console leaves some out when nothing moves.
	const Uint64 silence_ms = session_->take_silence_ms();
	const bool silent = silence_ms > 700 && !session_->controller_only() && !session_->cant_display() && now - stream_connected_ms_ > 5000;
	const bool trouble = !first && (newly_lost >= 3 || s.packet_loss > 0.05 || silent);
	if(link_probe_ && !first)
	{
		const LinkSecond answers = link_probe_->take();
		link_watch_.second(trouble, answers);
		session_->router_answered(answers.router_ms, link_probe_->medium() == LinkMedium::Wifi);
		const WeakLink found = link_watch_.verdict();
		const LinkMedium medium = link_probe_->medium();
		if(found != weak_link_ || medium != link_medium_)
		{
			weak_link_ = found;
			link_medium_ = medium;
			const std::string text = weak_link_text(found, medium);
			if(!text.empty())
				LOGI("%s", text.c_str());
			session_->set_weak_link(text);
		}
	}
	note_stream_second(trouble, now);
	if(s.controller_battery >= 0 && s.controller_battery <= 15)
	{
		if(!low_battery_warned_)
		{
			low_battery_warned_ = true;
			toast("The controller's battery is low (" + std::to_string(s.controller_battery) + "%)");
		}
	}
	else if(s.controller_battery < 0 || s.controller_battery > 25)
		low_battery_warned_ = false;
}

void App::note_stream_second(bool trouble, Uint64 now)
{
	connection_watch_.second(trouble);
	if(trouble)
	{
		health_unstable_seconds_++;
		if(unstable_until_ms_ <= now)
			request_redraw();
		unstable_until_ms_ = now + 4000;
	}
	if(!session_ || session_->controller_only() || settings.bad_connection == BadConnection::Nothing)
	{
		quality_offer_ = 0;
		quality_offer_until_ms_ = 0;
		return;
	}
	if(quality_offer_ && connection_watch_.steady())
	{
		// It got better by itself
		quality_offer_ = 0;
		quality_offer_until_ms_ = 0;
		request_redraw();
	}
	if(!connection_watch_.struggling() || !streaming_input() || pending_connect_.active)
		return;
	const int lower = lower_resolution();
	if(!lower)
		return;
	// Over the internet starting again can take half a minute, or not work the first time:
	// that is left to the user in any case
	if(settings.bad_connection == BadConnection::Lower && !session_->is_psn())
	{
		if(quality_lowered_ms_ && now - quality_lowered_ms_ < 60 * 1000)
			return;
		toast("The connection kept struggling, so the stream goes on at " + std::to_string(lower) + "p");
		lower_stream_resolution();
		return;
	}
	if(quality_offer_ || now < next_quality_offer_ms_)
		return;
	LOGI("The connection stays bad: offering %dp", lower);
	quality_offer_ = lower;
	quality_offer_until_ms_ = now + 15 * 1000;
	next_quality_offer_ms_ = now + 10 * 60 * 1000;
	request_redraw();
}

int App::lower_resolution() const
{
	if(!session_)
		return 0;
	const VideoSettings &now = session_->params().video;
	const int lower = now.stepped_down(1).resolution;
	return lower < now.resolution ? lower : 0;
}

void App::lower_stream_resolution()
{
	const int lower = lower_resolution();
	if(!lower)
		return;
	LOGI("The connection stays bad: going on with %dp", lower);
	quality_offer_ = 0;
	quality_offer_until_ms_ = 0;
	quality_lowered_ms_ = SDL_GetTicks();
	if(settings.auto_quality)
	{
		// Remembered for the next stream as well, which finds its own way back up. The
		// seconds that led here have had their effect with that.
		int &step = stream_is_local_ ? settings.auto_step_local : settings.auto_step_remote;
		step = std::min(step + 1, kQualityStepMax);
		health_seconds_ = health_unstable_seconds_ = 0;
		mark_settings_dirty();
	}
	else
		live_step_++;
	reconnect_stream();
}

VideoSettings App::stream_video(bool local) const
{
	const VideoSettings &chosen = local ? settings.video_local : settings.video_remote;
	const int step = settings.auto_quality ? (local ? settings.auto_step_local : settings.auto_step_remote) : 0;
	VideoSettings out = chosen.stepped_down(step + live_step_);
	if(out.bitrate <= 0)
		out.bitrate = out.automatic_bitrate(local, local ? settings.learned_bitrate_local : settings.learned_bitrate_remote);
	return out;
}

void App::settle_auto_quality()
{
	int seconds = health_seconds_, unstable = health_unstable_seconds_;
	health_seconds_ = health_unstable_seconds_ = 0;
	if(seconds <= 0)
		return;
	const VideoSettings &chosen = stream_is_local_ ? settings.video_local : settings.video_remote;
	int &step = stream_is_local_ ? settings.auto_step_local : settings.auto_step_remote;
	const double share = (double)unstable / (double)seconds;
	const StreamReport::Summary report = session_ ? session_->report().summary() : StreamReport::Summary();
	int next = settings.auto_quality ? next_quality_step(step, share, (double)seconds) : step;
	// Pictures that keep coming late in bunches are no reason for more of them
	if(report.held_up_share > kOftenHeldUp)
		next = std::max(next, step);
	if(chosen.bitrate <= 0 && session_)
	{
		// The bitrate comes down first. Once it is at half of what is usual and that didn't
		// help, it is the resolution's turn; on the way back up the resolution comes first.
		const VideoSettings &used = session_->params().video;
		const bool resolution_first = settings.auto_quality && (share > 0.05 ? used.bitrate <= used.default_bitrate() / 2 : next < step);
		LearnedBitrates &all_learned = stream_is_local_ ? settings.learned_bitrate_local : settings.learned_bitrate_remote;
		BitrateFall fall = all_learned.fall(used.resolution);
		const int learned = next_automatic_bitrate(used, stream_is_local_, share, (double)seconds,
			report.mbit_peak * 1000.0, report.held_up_share, settings.auto_quality ? nullptr : &fall);
		if(!(fall == all_learned.fall(used.resolution)))
		{
			all_learned.fall(used.resolution) = fall;
			mark_settings_dirty();
		}
		if(!resolution_first)
		{
			next = step;
			if(learned != used.bitrate)
			{
				all_learned.of(used.resolution) = learned;
				mark_settings_dirty();
				LOGI("Automatic bitrate: %d of %d seconds were unstable and %.0f %% had hold-ups at %d kbit/s, the next stream uses %d",
					unstable, seconds, report.held_up_share * 100.0, used.bitrate, learned);
				char text[128];
				SDL_snprintf(text, sizeof(text), learned < used.bitrate ? "The connection struggled, so the next stream starts at %.0f Mbit/s"
					// What began with an earlier version: nothing was measured at the usual yet
					: share > 0.05 && !fall.unstable ? "There were still dropouts, so the next stream tries %.0f Mbit/s once more"
					: share > 0.05 ? "Less data didn't help against the dropouts, so the next stream uses %.0f Mbit/s again"
					: "The connection was steady, so the next stream may use %.0f Mbit/s", learned / 1000.0);
				toast(text);
			}
		}
	}
	if(!settings.auto_quality)
		return;
	int before = chosen.stepped_down(step).resolution, after = chosen.stepped_down(next).resolution;
	// A step that changes nothing (already at the lowest resolution) isn't taken, so the
	// way back up is never longer than the way down was
	if(next == step || (next > step && after == before))
		return;
	step = next;
	mark_settings_dirty();
	LOGI("Automatic quality: %d of %d seconds were unstable, the next stream uses %dp", unstable, seconds, after);
	if(after < before)
		toast("The connection struggled, so the next stream starts at " + std::to_string(after) + "p");
	else if(after > before)
		toast("The connection was steady, so the next stream goes back up to " + std::to_string(after) + "p");
}

void App::reconnect_stream()
{
	if(!session_ || !session_->connected() || pending_session_delete_)
		return;
	pending_connect_.active = true;
	pending_connect_.console = flow_.console;
	pending_connect_.psn = flow_.psn;
	pending_connect_.psn_forced = flow_.psn_forced;
	pending_connect_.stay = true;
	pending_connect_.controller_only = flow_.controller_only;
	pending_connect_.patient = true;
	flow_cancelled_ = true;
	quit_after_stream_ = false;
	stream_menu_open_ = false;
	session_->stop();
}

void App::set_stream_resolution(int resolution)
{
	VideoSettings &chosen = stream_is_local_ ? settings.video_local : settings.video_remote;
	chosen.resolution = resolution;
	// A choice made by hand is the new starting point for automatic quality
	(stream_is_local_ ? settings.auto_step_local : settings.auto_step_remote) = 0;
	live_step_ = 0;
	mark_settings_dirty();
	reconnect_stream();
}

void App::use_profile(const std::string &name, bool announce)
{
	std::string before = settings.active_profile;
	if(!settings.activate_profile(name) || settings.active_profile == before)
		return;
	rebinding_input_ = -1;
	apply_settings();
	LOGI("Controls in use: %s", settings.active_profile.empty() ? "standard" : settings.active_profile.c_str());
	if(announce)
		toast(settings.active_profile.empty() ? "Standard controls" : "Controls: " + settings.active_profile);
}

void App::on_running_title(const std::string &title_id, const std::string &title_name)
{
	if(title_id != running_title_id_)
	{
		running_title_id_ = title_id;
		running_title_name_ = title_name;
		title_switch_pending_ = true;
		if(!title_id.empty())
			LOGI("The console is running %s (%s)", title_name.c_str(), title_id.c_str());
	}
	else if(!title_name.empty())
		running_title_name_ = title_name;
	apply_title_profile();
}

void App::apply_title_profile()
{
	// Not while the controls may be open in the settings: wait until the game is back on screen
	if(!title_switch_pending_ || screen_ != Screen::Stream || dialog_ != Dialog::None)
		return;
	title_switch_pending_ = false;
	if(!settings.auto_profiles)
		return;
	std::string wanted;
	if(const GameProfile *profile = settings.find_profile_for_title(running_title_id_))
		wanted = profile->name;
	else
	{
		// No profile for this game. One that belongs to another game makes way for the
		// standard controls; one chosen by hand that belongs to no game stays.
		const GameProfile *active = settings.find_profile(settings.active_profile);
		if(!active || active->title_id.empty())
			return;
	}
	use_profile(wanted, true);
}

void App::toggle_recording()
{
	if(!session_ || is_mobile_platform())
		return;
	if(session_->recording())
	{
		continue_recording_ = false;
		session_->stop_recording();
		return; // the result is announced when the file is complete
	}
	std::string path = next_video_path();
	std::string error;
	if(path.empty())
		error = "no folder to save it in";
	if(error.empty() && session_->start_recording(path, error))
	{
		LOGI("Recording to %s", path.c_str());
		toast("Recording. F10 stops it.");
	}
	else
	{
		LOGW("Recording failed: %s", error.c_str());
		toast("The recording couldn't be started (" + error + ")");
	}
}

void App::save_replay()
{
	if(!session_ || is_mobile_platform())
		return;
	if(!session_->replay_enabled())
	{
		toast("Instant replay is turned off. Turn it on in the settings, under Video.");
		return;
	}
	std::string path = next_video_path();
	std::string error;
	if(path.empty())
		error = "no folder to save it in";
	if(error.empty() && session_->save_replay(path, error))
		toast("Saving the last seconds...");
	else
	{
		LOGW("Saving the replay failed: %s", error.c_str());
		toast("Nothing was saved (" + error + ")");
	}
}

void App::on_capture_finished(const StreamRecorder::Finished &file)
{
	const char *what = file.replay ? "Replay" : "Recording";
	if(file.ok)
	{
		LOGI("%s saved: %s (%.0f seconds)", what, file.path.c_str(), file.seconds);
		toast(std::string(what) + " saved to " + file.path);
	}
	else if(file.partial)
	{
		LOGW("%s cut short after %.0f seconds: %s", what, file.seconds, file.path.c_str());
		toast(std::string(what) + " cut short: the disk is full or can't be written to. What there was until then is in " + file.path);
	}
	else
	{
		LOGW("%s failed: %s", what, file.path.c_str());
		toast(file.replay ? "The replay couldn't be saved" : "The recording couldn't be saved");
	}
}

void App::begin_connection_test(const ConsoleEntry &console)
{
	if(console.address.empty())
		return;
	test_.probe.reset();
	test_.console = console;
	test_.result = ProbeResult();
	test_.router_probe.reset();
	test_.router = ProbeResult();
	test_.medium = LinkMedium::Unknown;
	std::weak_ptr<bool> alive = alive_;
	// 25 questions, ten a second
	test_.probe = std::make_unique<HostProbe>(console.address, 25, 100, [this, alive](const ProbeResult &result) {
		post_to_main([this, alive, result] {
			if(alive.expired() || !test_.probe)
				return;
			test_.result = result;
			if(test_.router_probe)
			{
				test_.router = test_.router_probe->result();
				test_.medium = test_.router_probe->medium();
				if(result.finished)
					test_.router_probe.reset();
			}
			request_redraw();
		});
	});
	// The router at the same time: whichever answers badly is the side to look at
	test_.router_probe = std::make_unique<RouterProbe>(console.address, 0, 100);
	open_dialog(Dialog::ConnectionTest);
}

void App::make_shortcuts(const ConsoleEntry &console)
{
	std::string created, error;
	bool play = create_shortcut("Play on " + console.name, {"--connect", console.name},
		"Connect to " + console.name + " with Farplay", created, error);
	bool wake = play && create_shortcut("Wake " + console.name, {"--wake", console.name},
		"Wake " + console.name + " from rest mode", created, error);
	if(play && wake)
		toast("Two shortcuts were made: \"Play on " + console.name + "\" and \"Wake " + console.name + "\"");
	else
	{
		LOGW("Making a shortcut failed: %s", error.c_str());
		show_message("No shortcut was made", "The shortcut couldn't be written (" + error + ").");
	}
}

bool App::run_wake()
{
	std::string wanted = to_lower(wake_target_);
	const RegisteredHost *host = nullptr;
	for(const auto &h : settings.registered_hosts)
		if(to_lower(h.nickname) == wanted || (!h.last_address.empty() && h.last_address == wake_target_))
			host = &h;
	std::string address;
	if(host)
	{
		address = host->last_address;
		std::string mac_hex = hex_encode(host->mac.data(), host->mac.size());
		for(const auto &m : settings.manual_hosts)
			if(address.empty() && m.mac_hex == mac_hex)
				address = m.address;
	}
	if(!host || address.empty())
	{
		std::string text = !host ? "No paired console is called \"" + wake_target_ + "\"."
			: "It isn't known where \"" + wake_target_ + "\" is on the network. Connect to it once from Farplay first.";
		std::fprintf(stderr, "%s\n", text.c_str());
		SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Farplay", text.c_str(), nullptr);
		return false;
	}
	// The signal is one small packet that can get lost: send it a few times
	bool sent = false;
	for(int i = 0; i < 3; i++)
	{
		if(i > 0)
			SDL_Delay(250);
		sent = Discovery::wakeup(address, host->regist_key.data(), host->is_ps5()) || sent;
	}
	std::printf("%s %s at %s\n", sent ? "Wake-up signal sent to" : "The wake-up signal couldn't be sent to", host->nickname.c_str(), address.c_str());
	if(!sent)
	{
		std::string text = "The wake-up signal couldn't be sent to " + host->nickname + ". Is this device connected to the network?";
		SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Farplay", text.c_str(), nullptr);
	}
	return sent;
}

void App::save_stream_screenshot()
{
	if(!session_)
		return;
	if(screenshot_busy_)
		return; // the key pressed twice
	std::string path = next_screenshot_path();
	std::string error;
	if(path.empty())
		error = "no folder to save it in";
	AVFrame *frame = error.empty() ? session_->screenshot_frame(error) : nullptr;
	if(!frame)
	{
		LOGW("Screenshot failed: %s", error.c_str());
		toast("The screenshot couldn't be saved (" + error + ")");
		return;
	}
	// Turning the picture into a file takes a good part of a second, in which the game
	// must not stand still
	if(screenshot_thread_.joinable())
		screenshot_thread_.join();
	screenshot_busy_ = true;
	std::weak_ptr<bool> alive = alive_;
	screenshot_thread_ = std::thread([this, alive, frame, path] {
		AVFrame *f = frame;
		std::string error;
		bool ok = save_frame_png(f, path, error);
		av_frame_free(&f);
		post_to_main([this, alive, ok, path, error] {
			if(alive.expired())
				return;
			screenshot_busy_ = false;
			if(ok)
			{
				LOGI("Screenshot saved: %s", path.c_str());
				toast("Screenshot saved to " + path);
			}
			else
			{
				LOGW("Screenshot failed: %s", error.c_str());
				toast("The screenshot couldn't be saved (" + error + ")");
			}
		});
	});
}

void App::toggle_microphone(bool announce)
{
	if(!session_)
		return;
	if(!session_->toggle_mic())
		toast("The microphone couldn't be opened. Check that Farplay may use it, and which one is chosen under Settings > Sound.");
	else if(announce)
		toast(session_->mic_muted() ? "Microphone muted" : "Microphone on");
}

void App::graphics_reset()
{
	// After a driver update or crash the graphics card has forgotten the letters and the
	// picture. Both are made again: the letters right away, the picture with the next one.
	LOGW("The graphics device was reset");
	ImGui_ImplSDLRenderer3_DestroyDeviceObjects();
	if(video_)
		video_->graphics_reset();
	request_redraw();
}

void App::dispose_session()
{
	if(!session_)
		return;
	// One that is over goes at once. One that is still connecting may take its time.
	if(!session_->is_psn() && session_->quit_received())
	{
		session_.reset();
		return;
	}
	// Tells PlayStation Network that the session is over and waits for the answer. The
	// window must not stand still for that, least of all when the network is what failed.
	session_->detach();
	session_end_.reset();
	session_end_ = std::make_unique<SessionEnd>();
	SessionEnd *end = session_end_.get();
	StreamSession *session = session_.release();
	auto take_down = [end, session] {
		delete session;
		end->done = true;
		wake_main();
	};
	try
	{
		end->thread = std::thread(take_down);
	}
	catch(const std::system_error &)
	{
		take_down();
	}
}

bool App::close_requested()
{
	if(quit_after_stream_ || !session_ || !session_->connected() || pending_session_delete_ || settings.disconnect_action != DisconnectAction::Ask)
		return true;
	// The menu has both ways to end the stream. Closing the window again ends the app at once.
	quit_after_stream_ = true;
	if(dialog_ != Dialog::None)
		close_dialog();
	screen_ = Screen::Stream;
	stream_menu_open_ = true;
	SDL_ShowCursor();
	toast("Leave the console on or put it in rest mode? Closing again leaves it on.");
	return false;
}

void App::take_screenshot()
{
	SDL_Surface *surface = SDL_RenderReadPixels(renderer_, nullptr);
	if(!surface)
	{
		LOGE("Reading the picture back failed: %s", SDL_GetError());
		return;
	}
	if(!SDL_SavePNG(surface, screenshot_path_.c_str()))
		LOGE("Saving %s failed: %s", screenshot_path_.c_str(), SDL_GetError());
	SDL_DestroySurface(surface);
}

// Fills the screens with made-up consoles so they can be looked at without a PlayStation
void App::setup_demo()
{
	settings.update_version = demo_mode_ == "home-update" ? "999.0.0" : "";
	auto make_host = [](const char *name, const char *addr, const char *id, bool ps5, ChiakiDiscoveryHostState state, const char *app) {
		DiscoveredHost h;
		h.name = name;
		h.addr = addr;
		h.id = id;
		h.ps5 = ps5;
		h.state = state;
		h.target = ps5 ? CHIAKI_TARGET_PS5_1 : CHIAKI_TARGET_PS4_10;
		h.system_version = ps5 ? "12000004" : "11500000";
		h.running_app_name = app;
		std::vector<uint8_t> mac;
		if(hex_decode(h.id, mac) && mac.size() == 6)
		{
			std::copy(mac.begin(), mac.end(), h.mac.begin());
			h.mac_valid = true;
		}
		return h;
	};
	if(demo_mode_ == "empty")
		return;
	demo_hosts_.push_back(make_host("Living Room PS5", "192.168.1.20", "a1b2c3d4e5f6", true, CHIAKI_DISCOVERY_HOST_STATE_READY, "Astro Bot"));
	demo_hosts_.push_back(make_host("Bedroom PS5", "192.168.1.31", "a1b2c3d4e5f7", true, CHIAKI_DISCOVERY_HOST_STATE_STANDBY, ""));
	demo_hosts_.push_back(make_host("Old PS4", "192.168.1.44", "a1b2c3d4e5f8", false, CHIAKI_DISCOVERY_HOST_STATE_READY, ""));
	for(int i = 0; i < 2; i++)
	{
		RegisteredHost r;
		r.nickname = demo_hosts_[i].name;
		r.mac = demo_hosts_[i].mac;
		SDL_strlcpy(r.regist_key.data(), "1a2b3c4d", r.regist_key.size());
		settings.registered_hosts.push_back(r);
	}
	settings.psn_account_id = "AAAAAAAAAAA=";
	settings.psn_online_id = "demo_player";
	settings.psn_refresh_token = "demo";
	psn::Device cabin;
	cabin.name = "Cabin PS5";
	cabin.duid = "0000000700410080aabbccddeeff00112233445566778899aabbccddeeff0011";
	cabin.remoteplay_enabled = true;
	psn_devices_.push_back(cabin);
	psn_listed_ = true;
	if(demo_mode_ == "home-away")
	{
		demo_hosts_.clear();
		settings.registered_hosts.clear();
	}
	consoles_dirty_ = true;
	refresh_consoles();

	settings_focus_pending_ = true;
	if(demo_mode_ == "settings" || demo_mode_ == "settings-direct")
		screen_ = Screen::Settings;
	else if(demo_mode_ == "settings-controller")
	{
		screen_ = Screen::Settings;
		settings_tab_ = 2;
	}
	else if(demo_mode_ == "settings-touch")
	{
		screen_ = Screen::Settings;
		settings_tab_ = 3;
	}
	else if(demo_mode_ == "settings-sound" || demo_mode_ == "settings-general" || demo_mode_ == "settings-help")
	{
		screen_ = Screen::Settings;
		settings_tab_ = demo_mode_ == "settings-sound" ? 1 : demo_mode_ == "settings-general" ? 5 : 6;
	}
	else if(demo_mode_ == "crash-report")
	{
		crash_text_ = std::string("Farplay crash report\nFarplay ") + app_version_text() + " on Windows, 12 processors, 16268 MB of memory\n"
			"When: 2026-12-20 19:42 UTC, after 0:14:07\nWhat: reading from memory at 0x18 that isn't there\nWhere: the main thread\n\n"
			"Calls, the last one first\n 0  Farplay.exe+0x4c1f2\n 1  Farplay.exe+0x3a870\n 2  Farplay.exe+0x11d05\n 3  KERNEL32.DLL+0x17374\n\n"
			"The last lines of the log\n[   0.004] I Farplay on Windows\n[   0.310] I Renderer: direct3d11\n[  12.402] I Stream connected\n";
		crash_path_ = "C:\\Users\\[user]\\AppData\\Roaming\\Farplay\\Farplay\\crashes\\crash-2026-12-20-194207.txt";
		open_crash_report(true);
	}
	else if(demo_mode_ == "settings-profiles" || demo_mode_ == "settings-profiles-empty")
	{
		screen_ = Screen::Settings;
		settings_tab_ = 4;
		running_title_id_ = "PPSA01325";
		running_title_name_ = "Astro Bot";
		if(demo_mode_ == "settings-profiles")
		{
			settings.add_profile("Elden Ring", "PPSA04609", "ELDEN RING");
			settings.swap_sticks = true;
			settings.add_profile("Left-handed");
			settings.activate_profile("Elden Ring");
		}
	}
	else if(demo_mode_ == "settings-assist")
	{
		screen_ = Screen::Settings;
		settings_tab_ = 2;
		settings.gyro_aim = GyroAim::WhileL2;
		settings.hold_buttons = {(int)PadInput::L2, (int)PadInput::L3};
		settings.turbo_buttons = {(int)PadInput::Square};
	}
	else if(demo_mode_ == "connection-test" || demo_mode_ == "connection-test-fair")
	{
		test_.console = consoles_.front();
		test_.result.sent = 25;
		test_.result.answered = demo_mode_ == "connection-test" ? 25 : 24;
		test_.result.average_ms = demo_mode_ == "connection-test" ? 3.2 : 34.0;
		test_.result.worst_ms = demo_mode_ == "connection-test" ? 7.9 : 96.0;
		test_.result.jitter_ms = demo_mode_ == "connection-test" ? 1.1 : 14.5;
		test_.result.finished = true;
		test_.router = test_.result;
		test_.router.answered = 25;
		test_.router.average_ms = 2.1;
		test_.router.worst_ms = 5.0;
		test_.router.jitter_ms = 0.8;
		test_.medium = LinkMedium::Wifi;
		open_dialog(Dialog::ConnectionTest);
	}
	else if(demo_mode_ == "stream-report")
	{
		// Twenty minutes on Wi-Fi with a weak signal now and then
		StreamReport report;
		StreamReport::Setup setup;
		setup.app_version = app_version();
		setup.system = "Windows";
		setup.when = "2026-03-14 20:15";
		setup.width = 1920;
		setup.height = 1080;
		setup.fps = 60;
		setup.bitrate_kbps = 15000;
		setup.codec = "H.265";
		report.begin(setup, 0);
		StreamReport::Device device;
		device.decoder = "hevc (d3d11va)";
		device.renderer = "direct3d11";
		device.refresh_hz = 60;
		report.set_device(device);
		const uint64_t ms = 1000000ull;
		StreamReport::Reading reading;
		uint32_t seed = 7;
		auto random = [&seed] { seed = seed * 1664525u + 1013904223u; return (double)(seed >> 8) / 16777216.0; };
		for(int i = 0; i < 20 * 60 * 60; i++)
		{
			int second = i / 60;
			bool weak = second % 95 > 88; // a few bad seconds every minute and a half
			if(weak && random() < 0.08)
			{
				reading.lost_total++;
				continue;
			}
			uint64_t arrival = (uint64_t)i * 16666667ull + (uint64_t)(random() * (weak ? 45.0 : 2.5) * (double)ms);
			report.arrived(arrival, 31000);
			StreamReport::Picture p;
			p.arrival_ns = arrival;
			p.decode_ms = 1.6 + random() * 1.2;
			p.decoded_ns = arrival + (uint64_t)(p.decode_ms * (double)ms);
			p.taken_ns = p.decoded_ns + (uint64_t)(random() * 1.5 * (double)ms);
			p.display_wait_ms = 0.4 + random() * 3.0;
			p.shown_ns = p.taken_ns + (uint64_t)((0.8 + p.display_wait_ms) * (double)ms);
			report.shown(p);
			if(i % 60 == 59)
			{
				reading.ping_ms = (weak ? 14 : 4) + random() * 3;
				reading.loss = weak ? 0.04 : 0.0;
				reading.audio_queue_ms = (int)(weak ? 20 + random() * 60 : 38 + random() * 12);
				reading.audio_speed = weak ? 0.985 : 1.0;
				if(weak && second % 190 > 180 && second % 3 == 0)
					reading.audio_dry_total++;
				report.reading(reading, (uint64_t)(i + 1) * 16666667ull);
			}
		}
		report.end(20ull * 60 * 1000 * ms);
		report_text_ = report.text();
		open_stream_report();
	}
	else if(demo_mode_ == "history" || demo_mode_ == "home")
	{
		history_loaded_ = true;
		const struct { const char *when; bool home; const char *link; int minutes; double mbit, smooth, lost, delay, ping; } streams[] = {
			{"2026-03-08 21:10", false, "Wi-Fi", 14, 7.6, 0.58, 0.0021, 22, 31}, {"2026-03-09 20:41", false, "Wi-Fi", 35, 7.9, 0.66, 0.0008, 27, 29},
			{"2026-03-12 19:05", true, "Wi-Fi", 92, 14.2, 0.94, 0.0002, 11, 4}, {"2026-03-13 22:20", false, "Wi-Fi", 48, 8.0, 0.71, 0.0, 34, 28},
			{"2026-03-14 20:15", true, "cable", 126, 14.8, 0.99, 0.0, 8, 2}, {"2026-03-15 18:30", false, "cable", 21, 9.8, 0.91, 0.0, 28, 26}};
		for(const auto &s : streams)
		{
			StreamRecord r;
			r.when = s.when;
			r.home = s.home;
			r.link = s.link;
			r.seconds = s.minutes * 60;
			r.height = s.home ? 1080 : 720;
			r.fps = 60;
			r.mbit = s.mbit;
			r.smooth = s.smooth;
			r.lost = s.lost;
			r.delay_ms = s.delay;
			r.ping_ms = s.ping;
			history_.add(r);
		}
		if(demo_mode_ == "history")
			open_history();
	}
	else if(demo_mode_ == "controller-only" || demo_mode_ == "controller-only-touch")
	{
		screen_ = Screen::Stream;
		flow_.console = consoles_.front();
		demo_controller_only_ = true;
		if(demo_mode_ == "controller-only-touch")
		{
			demo_touch_ = std::make_unique<TouchControls>();
			demo_touch_->set_visible(true);
		}
	}
	else if(demo_mode_ == "console-keyboard")
	{
		SDL_strlcpy(console_keyboard_.text, "Looking for a squad", sizeof(console_keyboard_.text));
		console_keyboard_.sent = console_keyboard_.text;
		open_dialog(Dialog::ConsoleKeyboard);
	}
	else if(demo_mode_ == "touch-editor-drag")
		open_touch_editor();
	else if(demo_mode_ == "touch-editor")
	{
		TouchPlacement moved;
		moved.dx = 0.12f;
		moved.dy = -0.1f;
		moved.scale = 1.21f;
		settings.touch_layout["lstick"] = moved;
		TouchPlacement hidden;
		hidden.hidden = true;
		settings.touch_layout["l3"] = hidden;
		open_touch_editor();
		editor_group_ = "lstick";
	}
	else if(demo_mode_ == "pair")
	{
		pair_ = PairState();
		pair_.console = consoles_.back();
		for(const auto &c : consoles_)
			if(!c.registered && c.discovered)
				pair_.console = c;
		SDL_strlcpy(pair_.pin, "1234", sizeof(pair_.pin));
		open_dialog(Dialog::Pair);
	}
	else if(demo_mode_ == "pair-keypad")
	{
		ui::g_prefer_onscreen_keys = true;
		pair_ = PairState();
		pair_.console = consoles_.front();
		SDL_strlcpy(pair_.pin, "1234", sizeof(pair_.pin));
		open_dialog(Dialog::Pair);
	}
	else if(demo_mode_ == "about")
		open_dialog(Dialog::About);
	else if(demo_mode_ == "licences")
	{
		open_dialog(Dialog::Licences);
		toast("Recording saved to C:\\Users\\Somebody\\Videos\\Farplay\\Farplay 2026-01-31 20.15.00.mkv, which is a rather long way to say it");
	}
	else if(demo_mode_ == "psn")
	{
		settings.psn_account_id.clear();
		psn_begin_sign_in();
	}
	else if(demo_mode_ == "console")
	{
		menu_console_ = consoles_.front();
		open_dialog(Dialog::ConsoleMenu);
	}
	else if(demo_mode_ == "connecting" || demo_mode_ == "connecting-mini" || demo_mode_ == "connecting-wake" || demo_mode_ == "connect-failed" || demo_mode_ == "connect-failed-home")
	{
		const bool away = demo_mode_ == "connecting" || demo_mode_ == "connecting-mini" || demo_mode_ == "connect-failed";
		const Uint64 now = SDL_GetTicks();
		flow_.console = consoles_.front();
		flow_.psn = away;
		flow_.woken = demo_mode_ == "connecting-wake";
		flow_.step = away ? ConnectStep::Path : flow_.woken ? ConnectStep::Wake : ConnectStep::Stream;
		flow_.step_began_ms[(int)flow_.step] = now - std::min<Uint64>(now, 4000);
		flow_.step_took_ms[(int)ConnectStep::Account] = 1000;
		flow_.step_took_ms[(int)ConnectStep::Console] = 6200;
		flow_.status = away ? "Opening a path to the console..." : "Waking up " + flow_.console.name + "...";
		screen_ = Screen::Connecting;
		if(demo_mode_ == "connecting-mini")
		{
			SDL_SetWindowMinimumSize(window_, 100, 60);
			SDL_SetWindowSize(window_, 400, 225);
		}
		if(demo_mode_ == "connect-failed")
		{
			flow_.step_took_ms[(int)ConnectStep::Path] = 24000;
			show_connect_failure("Couldn't connect", "The console answered, but the two networks found no direct way to each other. This is common on phone hotspots and some mobile networks.", ConnectHelp::TryHarder);
		}
		else if(demo_mode_ == "connect-failed-home")
			show_connect_failure("Couldn't connect", describe_quit_reason(CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_IN_USE, "", false), ConnectHelp::None);
	}
	else if(demo_mode_ == "stream" || demo_mode_ == "stream-figures" || demo_mode_ == "stream-menu" || demo_mode_ == "stream-touch" || demo_mode_ == "stream-unstable" || demo_mode_ == "stream-offer"
		|| demo_mode_ == "stream-recording" || demo_mode_ == "stream-sharp" || demo_mode_ == "stream-menu-full")
	{
		if(demo_mode_ == "stream-sharp")
			video_->set_sharpen(100);
		// A test picture in place of the console's video
		AVFrame *frame = av_frame_alloc();
		frame->format = AV_PIX_FMT_YUV420P;
		frame->width = 1920;
		frame->height = 1080;
		if(av_frame_get_buffer(frame, 0) == 0)
		{
			for(int y = 0; y < frame->height; y++)
				for(int x = 0; x < frame->width; x++)
					frame->data[0][y * frame->linesize[0] + x] = (uint8_t)(40 + (x * 120 / frame->width) + (((x / 120) + (y / 120)) % 2) * 30);
			for(int y = 0; y < frame->height / 2; y++)
			{
				for(int x = 0; x < frame->width / 2; x++)
				{
					frame->data[1][y * frame->linesize[1] + x] = (uint8_t)(110 + y * 60 / (frame->height / 2));
					frame->data[2][y * frame->linesize[2] + x] = (uint8_t)(100 + x * 50 / (frame->width / 2));
				}
			}
			video_->upload(frame);
		}
		av_frame_free(&frame);
		screen_ = Screen::Stream;
		settings.stats = demo_mode_ == "stream" ? StatsView::Full : demo_mode_ == "stream-touch" || demo_mode_ == "stream-figures" ? StatsView::Figures : StatsView::Off;
		stream_menu_open_ = demo_mode_ == "stream-menu" || demo_mode_ == "stream-menu-full";
		demo_recording_ = demo_mode_ == "stream-recording";
		if(demo_mode_ == "stream-offer" || demo_mode_ == "stream-menu-full")
		{
			quality_offer_ = 720;
			quality_offer_until_ms_ = SDL_GetTicks() + 60 * 1000;
		}
		if(demo_mode_ == "stream-menu-full")
		{
			settings.replay_seconds = 30;
			stream_is_local_ = false;
			demo_recording_ = true;
			settings.add_profile("Elden Ring", "PPSA04609", "ELDEN RING");
		}
		if(demo_mode_ == "stream-touch")
		{
			demo_touch_ = std::make_unique<TouchControls>();
			demo_touch_->set_visible(true);
		}
	}
}

} // namespace fp
