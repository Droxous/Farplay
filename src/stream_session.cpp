// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "stream_session.h"
#include "direct_video.h"
#include "log.h"
#include "main_queue.h"
#include "screenshot.h"
#include "stream_tuning.h"
#include "util.h"
#include "version.h"

#include <chiaki/videoreceiver.h>

#include <cstring>
#include <system_error>

namespace fp {

namespace {

constexpr int kMicFrameSamples = 480; // 10 ms at 48 kHz
constexpr int kMicRate = 48000;
constexpr int kMicChannels = 2;
constexpr int kHapticsPacketsPerRumble = 3;
constexpr float kHapticsRumbleThreshold = 0.004f;
constexpr Uint64 kHapticsProbeIntervalMs = 3000;
// Resend the state now and then even when idle, so the console never works from a lost update
constexpr Uint64 kInputKeepaliveMs = 200;
constexpr double kLossToldMaxHome = 0.05;
constexpr double kLossToldMaxInternet = 0.15;
// Room in the system for stream data that arrives while it isn't being read
constexpr int kReceiveBufferBytes = 2 * 1024 * 1024;
// What the streaming core puts down as the ping when it couldn't measure any
constexpr uint64_t kPingUnknownUs = 1000;
// A request to rest that got lost is repeated after 400 ms: time for that to happen twice
constexpr Uint64 kRestMs = 1000;
// A microphone that stays muted this long is let go of. A headset that also plays the game's
// sound otherwise stays in its telephone mode.
constexpr Uint64 kMicMutedCloseMs = 15000;

const char *codec_text(ChiakiCodec codec)
{
	switch(codec)
	{
		case CHIAKI_CODEC_H264: return "H.264";
		case CHIAKI_CODEC_H265_HDR: return "H.265 HDR";
		default: return "H.265";
	}
}

RegisteredHost convert_registered_host(const ChiakiRegisteredHost &r)
{
	RegisteredHost host;
	host.target = r.target;
	host.nickname = std::string(r.server_nickname, strnlen(r.server_nickname, sizeof(r.server_nickname)));
	memcpy(host.mac.data(), r.server_mac, 6);
	memcpy(host.regist_key.data(), r.rp_regist_key, host.regist_key.size());
	memcpy(host.rp_key.data(), r.rp_key, host.rp_key.size());
	host.rp_key_type = r.rp_key_type;
	return host;
}

} // namespace

StreamSession::StreamSession(const Settings &settings, Gamepads &gamepads, VideoRenderer &renderer)
	: settings_(settings), gamepads_(gamepads), renderer_(renderer)
{
	chiaki_controller_state_set_idle(&last_sent_);
	chiaki_controller_state_set_idle(&local_input_);
}

void StreamSession::detach()
{
	if(detached_)
		return;
	detached_ = true;
	input_thread_.stop();
	// Work that is still queued for the main thread, or is added from now on, is dropped
	*alive_ = false;
	// The microphone feeds the encoder, which sends through the session's connection:
	// it has to be silent before that connection is taken down
	mic_live_ = false;
	mic_.close();
	device_motion_.set_enabled(false);
	gamepads_.set_streaming(false);
	av_frame_free(&shown_frame_);
	renderer_.reset();
}

StreamSession::~StreamSession()
{
	detach();
	if(psn_thread_.joinable())
	{
		psn_cancelled_ = true;
		if(session_initialized_ && session_.holepunch_session)
			chiaki_holepunch_main_thread_cancel(session_.holepunch_session, true);
		psn_thread_.join();
	}
	// While it looks for a way to the console, nothing else makes it stop
	if(session_started_ && !connected_ && session_.holepunch_session)
		chiaki_holepunch_main_thread_cancel(session_.holepunch_session, false);
	if(stop_thread_.joinable())
		stop_thread_.join();
	if(session_started_)
	{
		chiaki_session_stop(&session_);
		chiaki_session_join(&session_);
	}
	// No other thread is left to queue work now. What is already queued for the main
	// thread must not touch this object any more.
	alive_.reset();
	if(session_initialized_)
		chiaki_session_fini(&session_);
	if(opus_initialized_)
	{
		chiaki_opus_decoder_fini(&opus_decoder_);
		chiaki_opus_encoder_fini(&opus_encoder_);
	}
	decoder_.shutdown();
	audio_.close();
	haptics_.close();
}

void StreamSession::post(std::function<void()> fn)
{
	std::weak_ptr<bool> alive = alive_;
	post_to_main([alive, fn = std::move(fn)] {
		// The flag itself is only touched by the main thread
		std::shared_ptr<bool> here = alive.lock();
		if(here && *here)
			fn();
	});
}

void StreamSession::apply_settings()
{
	if(session_initialized_)
		chiaki_log_set_level(&core_log_, app_log()->level_mask | CHIAKI_LOG_ERROR);
	audio_.set_device(settings_.audio_out_device);
	audio_.set_volume((float)settings_.volume / 100.0f);
	audio_.set_night(settings_.night_sound);
	keyboard_.set_key_map(settings_.key_map);
	keyboard_.set_mouse_mode(settings_.mouse_mode);
	keyboard_.set_mouse_sensitivity(settings_.mouse_sensitivity);
	keyboard_.set_ps5_touchpad(is_ps5());
	touch_.set_opacity((float)settings_.touch_opacity / 100.0f);
	touch_.set_scale((float)settings_.touch_scale / 100.0f);
	touch_.set_placements(settings_.touch_layout);
	touch_.set_ps5_touchpad(is_ps5());
	{
		InputLock lock;
		assist_.configure(settings_.controls());
	}
	reduce_noise_ = settings_.mic_noise_reduction;
	renderer_.set_sharpen(settings_.sharpen);
	renderer_.set_upscale(settings_.upscale);
	if(settings_.upscale)
		renderer_.sharpens_on_card(); // gets it ready now rather than with the first picture
	decoder_.set_direct_output(direct_video_ && !sharpens_in_memory());
	// Phones and tablets have nowhere the user could reach to put a video file
	recorder_.set_replay_seconds(is_mobile_platform() || params_.controller_only ? 0 : settings_.replay_seconds);
	if(settings_.touch_controls == TouchControlsMode::Always || (params_.controller_only && is_mobile_platform()))
		touch_.set_visible(true);
	else if(settings_.touch_controls == TouchControlsMode::Never)
		touch_.set_visible(false);
	else if(is_mobile_platform() && gamepads_.count() == 0)
		touch_.set_visible(true);
	device_motion_.set_enabled(settings_.device_motion && is_mobile_platform());
	if(haptics_mode_ != (int)settings_.haptics)
		haptics_probes_ = kHapticsProbes;
	haptics_mode_ = (int)settings_.haptics;
	rumble_strength_ = settings_.rumble_strength;
	follow_mic(); // another one may have been chosen
	if(settings_.haptics != HapticsMode::Auto)
		haptics_.close();
	if(settings_.haptics == HapticsMode::Off)
		stop_rumble();

	Gamepads::Options options;
	options.map = settings_.resolved_pad_map();
	options.swap_sticks = settings_.swap_sticks;
	options.stick_deadzone = settings_.stick_deadzone;
	options.rumble_strength = settings_.rumble_strength;
	options.adaptive_triggers = settings_.adaptive_triggers;
	options.ps5_touchpad = is_ps5();
	gamepads_.set_options(options);
	if(connected_ && !quit_received_ && !stop_requested_)
		run_input_thread();
	input_dirty_ = true;
}

bool StreamSession::start(const Params &params, Callbacks callbacks, std::string &error)
{
	if(session_initialized_)
	{
		error = "This session was already started";
		return false;
	}
	params_ = params;
	callbacks_ = std::move(callbacks);
	bool ps5 = chiaki_target_is_ps5(params_.target);

	ChiakiConnectVideoProfile profile = params_.video.to_profile(ps5);
	if(profile.codec == CHIAKI_CODEC_H265_HDR && !renderer_.supports_hdr())
	{
		LOGW("This device's graphics backend can't show HDR video, streaming in SDR instead");
		profile.codec = CHIAKI_CODEC_H265;
	}

	if(params_.controller_only)
	{
		// The smallest stream there is: it is never looked at
		VideoSettings smallest;
		smallest.resolution = 360;
		smallest.fps = 30;
		smallest.codec = CHIAKI_CODEC_H264;
		profile = smallest.to_profile(ps5);
	}
	else
	{
		VideoDecoder::Config decoder_config;
		decoder_config.codec = profile.codec;
		decoder_config.hardware = settings_.hardware_decoding;
		decoder_config.width = (int)profile.width;
		decoder_config.height = (int)profile.height;
		decoder_config.fps = (int)profile.max_fps;
		AVBufferRef *direct_device = nullptr;
		direct_asked_ = settings_.direct_video;
		direct_why_.clear();
		if(direct_asked_ && !settings_.hardware_decoding)
			direct_why_ = "hardware decoding is switched off";
		else if(direct_asked_ && sharpens_in_memory())
			// Sharpening needs every picture in memory. Fetching it from the device that
			// is also busy drawing is slower than the usual decoding, so that is used.
			direct_why_ = "sharpening is on and can't be done on the graphics card: " + renderer_.why_not_on_card();
		else if(direct_asked_)
			direct_device = renderer_.direct_device(profile.codec == CHIAKI_CODEC_H265_HDR, &direct_why_);
		const bool direct_tried = direct_device != nullptr;
		decoder_config.direct_device = direct_device;
		bool decoder_ok = decoder_.init(decoder_config, error);
		if(!decoder_ok && profile.codec != CHIAKI_CODEC_H264)
		{
			// No HEVC decoder on this device: H.264 always works
			LOGW("%s. Falling back to H.264.", error.c_str());
			profile.codec = CHIAKI_CODEC_H264;
			decoder_config.codec = profile.codec;
			decoder_ok = decoder_.init(decoder_config, error);
		}
		av_buffer_unref(&direct_device);
		if(!decoder_ok)
			return false;
		direct_video_ = decoder_.direct();
		if(direct_tried && !direct_video_)
			direct_why_ = "the decoder couldn't work with the graphics device the app draws with";
		direct_checks_left_ = direct_video_ ? kDirectChecks : 0;
		direct_shown_ = 0;
		direct_late_ = 0;
		if(direct_asked_)
			LOGI("Direct video: %s", direct_text().c_str());
		decoder_.set_direct_output(direct_video_ && !sharpens_in_memory());
		decoder_.set_frame_callback([] { wake_main(); });
		// Decoding gets a thread of its own, so the thread the stream arrives on is back
		// with the network and the sound at once
		decoder_.start_thread();

		// The console always sends 48 kHz stereo; this is corrected later if it ever doesn't
		audio_.open(settings_.audio_out_device, 2, 48000);

		StreamRecorder::Config recorder_config;
		recorder_config.hevc = profile.codec != CHIAKI_CODEC_H264;
		recorder_config.width = (int)profile.width;
		recorder_config.height = (int)profile.height;
		recorder_config.fps = (int)profile.max_fps;
		recorder_config.audio = settings_.record_audio;
		recorder_.configure(recorder_config);
	}

	ChiakiConnectInfo info = {};
	info.ps5 = ps5;
	info.host = params_.address.c_str();
	profile_ = profile;
	info.video_profile = profile;
	info.video_profile_auto_downgrade = true;
	info.enable_keyboard = settings_.console_keyboard;
	info.enable_dualsense = true;
	info.audio_video_disabled = params_.controller_only ? CHIAKI_AUDIO_VIDEO_DISABLED : CHIAKI_NONE_DISABLED;
	info.auto_regist = params_.auto_regist;
	// How much loss the console is told about at most; it sends less when it hears of
	// loss. At home a burst on the Wi-Fi shouldn't cost the picture its quality for long.
	// Over the internet loss usually means the path is full, and the console has to know.
	info.packet_loss_max = params_.psn || !params_.local ? kLossToldMaxInternet : kLossToldMaxHome;
	info.enable_idr_on_fec_failure = true;
	info.holepunch_session = nullptr;

	ChiakiHolepunchSession holepunch = nullptr;
	if(params_.psn)
	{
		std::vector<uint8_t> account_id;
		if(!base64_decode(params_.account_id_b64, account_id) || account_id.size() != CHIAKI_PSN_ACCOUNT_ID_SIZE)
		{
			error = "The PSN account ID is not valid. Sign in to PSN again.";
			return false;
		}
		memcpy(info.psn_account_id, account_id.data(), CHIAKI_PSN_ACCOUNT_ID_SIZE);
		// Never with the details: there the core takes messages from outside for a format
		chiaki_log_init(&path_log_, app_log()->level_mask | CHIAKI_LOG_ERROR, path_log_cb, this);
		holepunch = chiaki_holepunch_session_init(params_.psn_token.c_str(), &path_log_);
		if(!holepunch)
		{
			error = "Could not set up the connection through PlayStation Network";
			return false;
		}
		chiaki_holepunch_session_force_port_guessing(holepunch, params_.port_guessing);
		info.holepunch_session = holepunch;
	}
	if(!params_.psn || !params_.auto_regist)
	{
		memcpy(info.regist_key, params_.regist_key.data(), sizeof(info.regist_key));
		memcpy(info.morning, params_.morning.data(), sizeof(info.morning));
	}

	chiaki_log_init(&core_log_, app_log()->level_mask | CHIAKI_LOG_ERROR, core_log_cb, this);
	ChiakiErrorCode err = chiaki_session_init(&session_, &info, &core_log_);
	if(err != CHIAKI_ERR_SUCCESS)
	{
		// On failure the session has already released the holepunch session it was given
		error = err == CHIAKI_ERR_PARSE_ADDR
			? "The address " + params_.address + " couldn't be looked up. Check this device's network connection, and the address."
			: std::string("Could not set up the session: ") + chiaki_error_string(err);
		return false;
	}
	session_initialized_ = true;

	chiaki_opus_decoder_init(&opus_decoder_, app_log());
	chiaki_opus_encoder_init(&opus_encoder_, app_log());
	opus_initialized_ = true;

	ChiakiCtrlDisplaySink display_sink;
	display_sink.user = this;
	display_sink.cantdisplay_cb = cant_display_cb;
	chiaki_session_ctrl_set_display_sink(&session_, &display_sink);

	chiaki_opus_decoder_set_cb(&opus_decoder_, audio_settings_cb, audio_frame_cb, this);
	// Sound arrives as Opus packets: the recorder keeps them as they are, the decoder plays them
	chiaki_opus_decoder_get_sink(&opus_decoder_, &opus_sink_);
	ChiakiAudioSink audio_sink = {};
	audio_sink.user = this;
	audio_sink.header_cb = opus_header_cb;
	audio_sink.frame_cb = opus_frame_cb;
	chiaki_session_set_audio_sink(&session_, &audio_sink);

	ChiakiAudioHeader mic_header;
	chiaki_audio_header_set(&mic_header, kMicChannels, 16, kMicRate, kMicFrameSamples);
	chiaki_opus_encoder_header(&mic_header, &opus_encoder_, &session_);

	ChiakiAudioSink haptics_sink = {};
	haptics_sink.user = this;
	haptics_sink.frame_cb = haptics_frame_cb;
	chiaki_session_set_haptics_sink(&session_, &haptics_sink);

	chiaki_session_set_video_sample_cb(&session_, video_sample_cb, this);
	chiaki_session_set_event_cb(&session_, event_cb, this);

	gamepads_.set_streaming(true);
	apply_settings();
	if(settings_.haptics == HapticsMode::Auto && gamepads_.has_dualsense())
		haptics_.open();
	last_haptics_probe_ms_ = SDL_GetTicks();

	if(params_.psn)
	{
		status_ = "Contacting PlayStation Network...";
		stage_ = Stage::Account;
		psn_thread_ = std::thread(&StreamSession::psn_connect_thread, this, params_.duid, ps5);
	}
	else
	{
		status_ = "Connecting to " + (params_.nickname.empty() ? params_.address : params_.nickname) + "...";
		stage_ = Stage::Stream;
		err = chiaki_session_start(&session_);
		if(err != CHIAKI_ERR_SUCCESS)
		{
			error = std::string("Could not start the session: ") + chiaki_error_string(err);
			return false;
		}
		session_started_ = true;
	}
	return true;
}

static const char kStepWake[] = "starting the session on the console";
static const char kConsoleSilent[] = "The console didn't answer. If it is switched off completely, it can't be turned on from here: "
	"somebody has to press its power button.\n\nIn rest mode it can be woken when \"Stay Connected to the Internet\" and "
	"\"Enable Turning On PS5 from Network\" are on (on the console: Settings > System > Power Saving > Features Available in Rest Mode).";

void StreamSession::psn_connect_thread(std::string duid, bool ps5)
{
	ChiakiHolepunchSession holepunch = session_.holepunch_session;
	std::vector<uint8_t> duid_bytes;
	ChiakiErrorCode err = CHIAKI_ERR_SUCCESS;
	const char *step = "";
	if(!hex_decode(duid, duid_bytes) || duid_bytes.size() != 32)
	{
		err = CHIAKI_ERR_INVALID_DATA;
		step = "reading the console's device ID";
	}
	if(err == CHIAKI_ERR_SUCCESS)
	{
		step = "looking for a UPnP router";
		err = chiaki_holepunch_upnp_discover(holepunch);
	}
	if(err == CHIAKI_ERR_SUCCESS)
	{
		step = "creating the PSN session";
		err = chiaki_holepunch_session_create(holepunch);
	}
	if(err == CHIAKI_ERR_SUCCESS)
	{
		step = "preparing the connection offer";
		err = holepunch_session_create_offer(holepunch);
	}
	// Given up in the meantime: nothing is to be started on the console any more
	if(psn_cancelled_)
		return;
	if(err == CHIAKI_ERR_SUCCESS)
	{
		post([this] {
			status_ = "Waiting for the console to answer...";
			stage_ = Stage::Console;
		});
		step = kStepWake;
		err = chiaki_holepunch_session_start(holepunch, duid_bytes.data(),
			ps5 ? CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5 : CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS4);
	}
	if(err == CHIAKI_ERR_SUCCESS)
	{
		post([this] {
			status_ = "Opening a path through your router...";
			stage_ = Stage::Path;
		});
		step = "opening a path to the console";
		err = chiaki_holepunch_session_punch_hole(holepunch, CHIAKI_HOLEPUNCH_PORT_TYPE_CTRL);
	}

	if(psn_cancelled_)
		return;

	std::string step_str = step;
	post([this, err, step_str] {
		if(psn_thread_.joinable())
			psn_thread_.join();
		if(quit_received_)
			return; // said already, see network_blocked
		if(stop_requested_)
		{
			quit_received_ = true;
			if(callbacks_.quit)
				callbacks_.quit(CHIAKI_QUIT_REASON_STOPPED, "", false);
			return;
		}
		if(err != CHIAKI_ERR_SUCCESS)
		{
			std::string message;
			if(err == CHIAKI_ERR_HOST_DOWN)
				message = kConsoleSilent;
			else if(err == CHIAKI_ERR_HOST_UNREACH)
			{
				message = "The console answered but no direct connection could be made between your network and its network. "
					"This happens with some routers and mobile networks (strict or symmetric NAT).";
				if(!params_.port_guessing)
					message += " Turning on \"Try harder over the internet\" in the settings can help.";
				else
					message += " Another network may work.";
#if defined(SDL_PLATFORM_IOS)
				message += " At home, check that Farplay may use the local network (Settings > Privacy & Security > Local Network).";
#endif
			}
			else if(err == CHIAKI_ERR_HTTP_NONOK && step_str == kStepWake)
				message = std::string("PlayStation Network couldn't pass the request on. ") + kConsoleSilent;
			else
				message = "Connecting through PlayStation Network failed while " + step_str + " (" + chiaki_error_string(err) + ").";
			LOGE("PSN connection failed while %s: %s", step_str.c_str(), chiaki_error_string(err));
			quit_received_ = true;
			if(callbacks_.quit)
				callbacks_.quit(CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN, message, true);
			return;
		}
		status_ = params_.auto_regist ? "Linking this device with the console..." : "Starting the stream...";
		ChiakiErrorCode start_err = chiaki_session_start(&session_);
		if(start_err != CHIAKI_ERR_SUCCESS)
		{
			quit_received_ = true;
			if(callbacks_.quit)
				callbacks_.quit(CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN,
					std::string("Could not start the session: ") + chiaki_error_string(start_err), true);
			return;
		}
		session_started_ = true;
	});
}

void StreamSession::stop()
{
	if(stop_requested_ || quit_received_)
		return;
	stop_requested_ = true;
	input_thread_.stop();
	mic_live_ = false;
	mic_.set_paused(true);
	if(session_started_)
	{
		if(!connected_ && session_.holepunch_session)
			chiaki_holepunch_main_thread_cancel(session_.holepunch_session, false);
		// While it is still connecting, the streaming core only listens between one step and
		// the next, which can take many seconds. The window must not stand still for that.
		if(connected_)
			chiaki_session_stop(&session_);
		else if(!stop_thread_.joinable())
		{
			try
			{
				stop_thread_ = std::thread([this] { chiaki_session_stop(&session_); });
			}
			catch(const std::system_error &)
			{
				chiaki_session_stop(&session_);
			}
		}
	}
	else if(psn_thread_.joinable() && session_.holepunch_session)
		chiaki_holepunch_main_thread_cancel(session_.holepunch_session, false);
}

void StreamSession::sleep_console()
{
	if(session_started_ && connected_)
		chiaki_session_goto_bed(&session_);
}

void StreamSession::sleep_and_stop()
{
	const bool can_ask = session_started_ && connected_ && !quit_received_ && !stop_requested_;
	// At home the request goes over a connection that sees to it itself that it arrives
	if(!can_ask || !params_.psn || rest_until_ms_)
	{
		if(can_ask && !rest_until_ms_)
			sleep_console();
		stop();
		return;
	}
	sleep_console();
	rest_until_ms_ = SDL_GetTicks() + kRestMs;
	input_dirty_ = true; // nothing is held any more
}

void StreamSession::go_home()
{
	if(session_started_ && connected_)
		chiaki_session_go_home(&session_);
}

void StreamSession::set_login_pin(const std::string &pin)
{
	if(session_started_)
		chiaki_session_set_login_pin(&session_, (const uint8_t *)pin.data(), pin.size());
}

void StreamSession::keyboard_set_text(const std::string &text)
{
	if(session_started_ && connected_ && !quit_received_)
		chiaki_session_keyboard_set_text(&session_, text.c_str());
}

void StreamSession::keyboard_finish(bool accept)
{
	if(!session_started_ || !connected_ || quit_received_)
		return;
	if(accept)
		chiaki_session_keyboard_accept(&session_);
	else
		chiaki_session_keyboard_reject(&session_);
}

bool StreamSession::open_mic()
{
	const bool opened = mic_.open(settings_.audio_in_device, kMicChannels, kMicRate, kMicFrameSamples,
		[this](int16_t *samples, size_t count) {
			if(!mic_live_)
				return;
			if(reduce_noise_)
				noise_reducer_.process(samples, count / kMicChannels, kMicChannels);
			chiaki_opus_encoder_frame(samples, &opus_encoder_);
		});
	if(opened)
		mic_.set_paused(mic_muted_);
	return opened;
}

bool StreamSession::toggle_mic()
{
	if(!audio_ready_ || !session_started_ || quit_received_)
		return true;
	// Opened when it is turned on for the first time, and again when another one was chosen
	// or the one in use is gone
	if(mic_muted_ && !mic_.usable(settings_.audio_in_device))
	{
		if(!open_mic())
		{
			LOGE("No microphone could be opened, leaving it muted");
			return false;
		}
		if(!mic_connected_)
			chiaki_session_connect_microphone(&session_);
		mic_connected_ = true;
	}
	chiaki_session_toggle_microphone(&session_, mic_muted_);
	mic_muted_ = !mic_muted_;
	mic_muted_since_ms_ = SDL_GetTicks();
	mic_live_ = !mic_muted_;
	mic_.set_paused(mic_muted_);
	gamepads_.set_mic_led(mic_muted_);
	return true;
}

void StreamSession::follow_mic()
{
	// Muted, there is nothing to do: turning it on looks for the right one itself.
	// The system may go on with a dead one as if nothing had happened, so it is asked
	// whether there is any at all.
	if(mic_muted_ || quit_received_ || (MicInput::any() && (mic_.usable(settings_.audio_in_device) || open_mic())))
		return;
	LOGW("The microphone is gone, so it is muted now");
	toggle_mic();
	mic_.close(); // to be opened anew when it is turned on again
}

void StreamSession::set_input_blocked(bool blocked)
{
	if(input_blocked_ == blocked)
		return;
	InputLock lock;
	input_blocked_ = blocked;
	if(blocked)
	{
		keyboard_.reset();
		touch_.reset();
		// Nothing stays held behind the menu's back
		assist_.reset();
	}
	else
	{
		ChiakiControllerState pads = gamepads_.state();
		held_over_buttons_ = pads.buttons;
		held_over_l2_ = pads.l2_state > 0;
		held_over_r2_ = pads.r2_state > 0;
	}
	collect_local_input();
	input_dirty_ = true;
}

bool StreamSession::handle_event(const SDL_Event &event)
{
	bool changed = false;
	switch(event.type)
	{
		case SDL_EVENT_AUDIO_DEVICE_ADDED:
			if(event.adevice.recording)
				follow_mic(); // the chosen one may be back
			else
			{
				audio_.devices_changed();
				haptics_probes_ = kHapticsProbes;
			}
			return false;
		case SDL_EVENT_AUDIO_DEVICE_REMOVED:
			if(event.adevice.recording)
			{
				follow_mic();
				return false;
			}
			audio_.devices_changed();
			// It may have been the controller; a later probe reopens it if it is still there
			haptics_.close();
			haptics_probes_ = kHapticsProbes;
			return false;
		case SDL_EVENT_GAMEPAD_ADDED:
		case SDL_EVENT_GAMEPAD_REMOVED:
			last_haptics_probe_ms_ = 0;
			haptics_probes_ = kHapticsProbes;
			if(settings_.touch_controls == TouchControlsMode::Auto && event.type == SDL_EVENT_GAMEPAD_ADDED && touch_.visible())
			{
				touch_.set_visible(false);
				input_dirty_ = true; // a finger that was on a button isn't any more
			}
			return false;
		case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
			if(settings_.touch_controls == TouchControlsMode::Auto && touch_.visible())
			{
				touch_.set_visible(false);
				input_dirty_ = true;
			}
			return false;
		case SDL_EVENT_FINGER_DOWN:
			if(settings_.touch_controls == TouchControlsMode::Auto && !touch_.visible() && !input_blocked_)
			{
				// First touch only brings the controls up
				touch_.set_visible(true);
				return false;
			}
			break;
		default:
			break;
	}
	if(input_blocked_)
		return false;
	if(touch_.handle_event(event, video_rect_))
		changed = true;
	if(keyboard_.handle_event(event, video_rect_))
		changed = true;
	if(device_motion_.handle_event(event))
		changed = true;
	if(changed)
		input_dirty_ = true;
	return changed;
}

void StreamSession::collect_local_input()
{
	InputLock lock;
	chiaki_controller_state_or(&local_input_, const_cast<ChiakiControllerState *>(&keyboard_.state()),
		const_cast<ChiakiControllerState *>(&touch_.state()));
	local_motion_ = device_motion_.active();
	if(local_motion_)
	{
		const ChiakiControllerState &m = device_motion_.state();
		local_input_.gyro_x = m.gyro_x;
		local_input_.gyro_y = m.gyro_y;
		local_input_.gyro_z = m.gyro_z;
		local_input_.accel_x = m.accel_x;
		local_input_.accel_y = m.accel_y;
		local_input_.accel_z = m.accel_z;
		local_input_.orient_x = m.orient_x;
		local_input_.orient_y = m.orient_y;
		local_input_.orient_z = m.orient_z;
		local_input_.orient_w = m.orient_w;
	}
}

void StreamSession::run_input_thread()
{
	if(settings_.fast_input && InputThread::supported())
		input_thread_.start([this] { input_tick(); });
	else
		input_thread_.stop();
}

void StreamSession::input_tick()
{
	InputLock lock;
	if(gamepads_.changes() != pad_changes_seen_ || (!input_blocked_ && assist_.time_dependent()))
		send_input(false);
}

void StreamSession::send_input(bool force)
{
	InputLock lock;
	pad_changes_seen_ = gamepads_.changes();
	ChiakiControllerState state;
	chiaki_controller_state_set_idle(&state);
	if(!input_blocked_ && !rest_until_ms_)
	{
		ChiakiControllerState pads = gamepads_.state();
		held_over_buttons_ &= pads.buttons;
		pads.buttons &= ~held_over_buttons_;
		held_over_l2_ = held_over_l2_ && pads.l2_state > 0;
		held_over_r2_ = held_over_r2_ && pads.r2_state > 0;
		if(held_over_l2_)
			pads.l2_state = 0;
		if(held_over_r2_)
			pads.r2_state = 0;
		chiaki_controller_state_or(&state, &pads, &local_input_);
		if(local_motion_ && !gamepads_.has_motion())
		{
			const ChiakiControllerState &m = local_input_;
			state.gyro_x = m.gyro_x;
			state.gyro_y = m.gyro_y;
			state.gyro_z = m.gyro_z;
			state.accel_x = m.accel_x;
			state.accel_y = m.accel_y;
			state.accel_z = m.accel_z;
			state.orient_x = m.orient_x;
			state.orient_y = m.orient_y;
			state.orient_z = m.orient_z;
			state.orient_w = m.orient_w;
		}
		assist_.apply(state, SDL_GetTicks());
	}
	if(!force && chiaki_controller_state_equals(&state, &last_sent_))
		return;
	last_sent_ = state;
	last_send_ms_ = SDL_GetTicks();
	chiaki_session_set_controller_state(&session_, &state);
}

bool StreamSession::update(bool take_picture)
{
	Uint64 now = SDL_GetTicks();

	if(rest_until_ms_ && now >= rest_until_ms_)
		stop();
	watch_silence(now);

	// Before anything that takes time, such as the picture
	if(!input_blocked_ && keyboard_.tick(now))
		input_dirty_ = true;
	if(session_started_ && !quit_received_)
	{
		if(input_dirty_)
		{
			input_dirty_ = false;
			collect_local_input();
			send_input(false);
		}
		else
			input_tick();
		if(connected_ && now >= last_send_ms_ + kInputKeepaliveMs)
			send_input(true);
	}

	if(mic_muted_ && mic_.is_open() && now - mic_muted_since_ms_ > kMicMutedCloseMs && !is_mobile_platform())
		mic_.close();

	if(settings_.haptics == HapticsMode::Auto && !haptics_.is_open() && gamepads_.has_dualsense()
		&& haptics_probes_ > 0 && now - last_haptics_probe_ms_ > kHapticsProbeIntervalMs)
	{
		last_haptics_probe_ms_ = now;
		// Opening a sound device takes a moment. One that isn't there after a few tries, or
		// is set up in a way that doesn't work, is looked for again when something changes.
		haptics_probes_--;
		if(haptics_.open())
			gamepads_.rumble(0, 0); // the rumble stand-in is no longer needed
	}

	if(connected_ && !quit_received_ && recorder_.wants_keyframe(now))
		chiaki_session_request_idr(&session_);
	StreamRecorder::Finished file;
	while(recorder_.poll_finished(file))
		if(callbacks_.capture_finished)
			callbacks_.capture_finished(file);

	bool new_picture = false;
	// Nothing to show in controller-only mode
	VideoDecoder::Timing timing;
	AVFrame *frame = params_.controller_only || !take_picture ? nullptr : decoder_.take_frame(&timing);
	picture_arrived_ = frame != nullptr;
	if(frame && skip_next_picture_)
	{
		skip_next_picture_ = false;
		frames_skipped_++;
		av_frame_free(&frame);
		report_.note("left a picture out to shorten the delay", SDL_GetTicksNS());
	}
	if(frame)
	{
		// Sharpening may have had to move from the graphics card to memory
		decoder_.set_direct_output(direct_video_ && !sharpens_in_memory());
		picture_ = StreamReport::Picture();
		picture_.arrival_ns = timing.arrival_ns;
		picture_.decoded_ns = timing.decoded_ns;
		picture_.decode_ms = timing.decode_ms;
		picture_.taken_ns = SDL_GetTicksNS();
		new_picture = renderer_.upload(frame);
		if(new_picture && direct_checks_left_ > 0 && direct_video_frame(frame))
			check_direct_picture(frame);
		// Not delivered in time by the decoder: that happens. If it goes on, it is no use.
		// (The one before may have been shown again instead.)
		direct_late_ = renderer_.picture_late() ? direct_late_ + 1 : 0;
		const bool too_often = direct_late_ > 60;
		const bool left_out = direct_late_ > 0 && !too_often && !new_picture;
		if(direct_video_frame(frame) && (too_often || (!new_picture && !left_out)))
		{
			stop_direct_video("a picture couldn't be shown straight from the graphics card");
			if(AVFrame *copy = VideoDecoder::download(frame))
			{
				av_frame_free(&frame);
				frame = copy;
				new_picture = renderer_.upload(frame);
			}
		}
		picture_pending_ = new_picture;
		if(left_out)
			av_frame_free(&frame);
		else
		{
			av_frame_free(&shown_frame_);
			shown_frame_ = frame;
		}
		fps_window_frames_++;
	}
	if(connected_ && !quit_received_ && now - last_reading_ms_ >= 1000)
		report_reading(now);
	if(fps_window_start_ == 0)
		fps_window_start_ = now;
	else if(now - fps_window_start_ >= 1000)
	{
		fps_ = (double)fps_window_frames_ * 1000.0 / (double)(now - fps_window_start_);
		fps_window_frames_ = 0;
		fps_window_start_ = now;
	}

	return new_picture;
}

void StreamSession::core_log_cb(ChiakiLogLevel level, const char *text, void *user)
{
	if(level == CHIAKI_LOG_ERROR && SDL_strstr(text, "failed to send heartbeat"))
		((StreamSession *)user)->failed_heartbeats_.failed(SDL_GetTicks());
	chiaki_log(app_log(), level, "%s", text);
}

void StreamSession::path_log_cb(ChiakiLogLevel level, const char *text, void *user)
{
	StreamSession *self = (StreamSession *)user;
	const StunWatch::Sign sign = self->stun_watch_.heard(text, SDL_GetTicks());
	if(sign == StunWatch::Sign::Blocked)
		self->post([self] { self->network_blocked(); });
	else if(sign == StunWatch::Sign::Quiet)
		self->post([self] {
			if(!self->quit_received_ && !self->stop_requested_ && !self->session_started_)
				self->status_ = "This network seems to block the connection. Still trying...";
		});
	chiaki_log(app_log(), level, "%s", text);
}

void StreamSession::network_blocked()
{
	if(quit_received_ || stop_requested_ || session_started_)
		return;
	LOGE("No STUN server answers: this network doesn't let the stream through");
	quit_received_ = network_blocks_ = true;
	if(callbacks_.quit)
		callbacks_.quit(CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN, std::string("This network doesn't let the connection through that Remote Play needs. "
			"Hotels, offices and guest Wi-Fi often block it. Another network usually works, for example ")
			+ (is_mobile_platform() ? "mobile data." : "your phone's hotspot."), true);
}

bool StreamSession::reached_console() const
{
	// Only compared: what it points to may be gone
	return session_.connect_info.host_addrinfo_selected != nullptr;
}

void StreamSession::note_arrival()
{
	const Uint64 now = SDL_GetTicks(), before = last_arrival_ms_.exchange(now);
	if(before && now > before && now - before > longest_gap_ms_)
		longest_gap_ms_ = now - before;
}

Uint64 StreamSession::take_silence_ms()
{
	const Uint64 now = SDL_GetTicks(), last = last_arrival_ms_, gap = longest_gap_ms_.exchange(0);
	return std::max(gap, last && now > last ? now - last : 0);
}

void StreamSession::watch_silence(Uint64 now)
{
	if(!connected_ || quit_received_ || stop_requested_)
	{
		silence_ = SilenceWatch::State::Fine;
		return;
	}
	SilenceWatch::Look look;
	look.now_ms = now;
	look.last_arrival_ms = last_arrival_ms_;
	// Only a number to look at, and its lock belongs to a part of the core that comes and goes
	look.unanswered = std::max(session_.stream_connection.takion.send_buffer.packets_count, failed_heartbeats_.count(now));
	look.nothing_expected = params_.controller_only;
	silence_ = silence_watch_.look(look);
	if(silence_ != SilenceWatch::State::Lost)
		return;
	LOGW("Nothing arrives from the console any more: the connection is lost");
	report_.note("nothing arrived any more: the connection counted as lost", SDL_GetTicksNS());
	lost_ = true;
	stop();
}

double StreamSession::ping_ms() const
{
	return session_.rtt_us == kPingUnknownUs ? 0 : (double)session_.rtt_us / 1000.0;
}

void StreamSession::stop_direct_video(const char *why)
{
	// From here on the decoder hands the pictures out in memory, as without direct video
	LOGW("Direct video is off for this stream: %s", why);
	report_.note(std::string("direct video stopped: ") + why, SDL_GetTicksNS());
	direct_stopped_ = why;
	direct_video_ = false;
	direct_checks_left_ = 0;
	decoder_.set_direct_output(false);
}

void StreamSession::check_direct_picture(const AVFrame *frame)
{
	// The way over the graphics card depends on drivers, and one that gets it wrong shows
	// black or green instead of saying so. So at the start of a stream a picture is looked at
	// both ways, about once a second until there was one with enough in it to tell.
	if(direct_shown_++ % 60 != 2)
		return;
	direct_checks_left_--;
	AVFrame *copy = VideoDecoder::download(frame);
	if(!copy)
		return;
	const VideoRenderer::Match match = renderer_.compare_with(copy);
	av_frame_free(&copy);
	if(match == VideoRenderer::Match::Different)
		stop_direct_video("the picture came out wrong that way");
	else if(match == VideoRenderer::Match::Same)
	{
		LOGI("Direct video: the picture is the same as through memory");
		direct_checks_left_ = 0;
	}
}

void StreamSession::picture_presented(double display_wait_ms)
{
	picture_held_ms_ = picture_work_ms_ = 0;
	if(!picture_pending_)
		return;
	picture_pending_ = false;
	if(!picture_.arrival_ns)
		return;
	picture_.shown_ns = SDL_GetTicksNS();
	picture_.display_wait_ms = display_wait_ms;
	if(picture_.taken_ns > picture_.arrival_ns)
		picture_held_ms_ = (double)(picture_.taken_ns - picture_.arrival_ns) / 1e6;
	double draw = picture_.shown_ns > picture_.taken_ns ? (double)(picture_.shown_ns - picture_.taken_ns) / 1e6 - std::max(display_wait_ms, 0.0) : 0;
	picture_work_ms_ = std::max(picture_.decode_ms, 0.0) + std::max(draw, 0.0);
	double in_app = picture_.shown_ns > picture_.arrival_ns ? (double)(picture_.shown_ns - picture_.arrival_ns) / 1e6 : 0;
	app_ms_ = app_ms_ > 0 ? app_ms_ * 0.95 + in_app * 0.05 : in_app;
	report_.shown(picture_);
}

void StreamSession::router_answered(const std::vector<float> &ms, bool wifi)
{
	report_.router_answered(ms, wifi, SDL_GetTicksNS());
}

void StreamSession::set_smoothness(Smoothness smoothness, bool on)
{
	const char *name = "";
	if(!on || smoothness == Smoothness::Quickest)
	{
		decoder_.set_reserve(1, 1, 1000);
		name = on ? "quickest" : "";
	}
	else if(smoothness == Smoothness::Auto)
	{
		decoder_.set_reserve(2, 3, 1000);
		name = "automatic";
	}
	else
	{
		decoder_.set_reserve(4, 4, 5000);
		name = "smoothest";
	}
	if(report_device_.smoothness == name)
		return;
	report_device_.smoothness = name;
	report_.set_device(report_device_);
}

void StreamSession::set_display(const std::string &renderer, double refresh_hz, bool vsync)
{
	if(report_device_.renderer == renderer && report_device_.refresh_hz == refresh_hz && report_device_.vsync == vsync)
		return;
	report_device_.renderer = renderer;
	report_device_.refresh_hz = refresh_hz;
	report_device_.vsync = vsync;
	report_.set_device(report_device_);
}

std::string StreamSession::direct_text()
{
	if(!direct_asked_)
		return std::string();
	if(!direct_why_.empty())
		return "not used: " + direct_why_;
	if(!direct_video_)
		return "stopped: " + direct_stopped_;
	if(sharpens_in_memory())
		return "not used while sharpening is on, which can't be done on the graphics card: " + renderer_.why_not_on_card();
	if(!decoder_.direct())
		return "stopped: decoding with the graphics device the app draws with kept failing";
	return "in use";
}

void StreamSession::finish_report()
{
	// What happened since the last reading still counts
	if(session_started_ && report_.started())
		report_reading(SDL_GetTicks());
	report_.end(SDL_GetTicksNS());
}

void StreamSession::report_reading(Uint64 now)
{
	last_reading_ms_ = now;
	if(!report_.started())
		return;
	uint64_t now_ns = SDL_GetTicksNS();
	std::string decoder = decoder_.description();
	if(decoder != report_device_.decoder)
	{
		if(!report_device_.decoder.empty())
			report_.note("decoder is now " + decoder, now_ns);
		report_device_.decoder = decoder;
		report_.set_device(report_device_);
	}
	std::string direct = direct_text();
	if(direct != report_device_.direct_video)
	{
		report_device_.direct_video = direct;
		report_.set_device(report_device_);
	}
	uint64_t fell_behind = decoder_.stats().fell_behind;
	if(fell_behind != fell_behind_noted_)
	{
		fell_behind_noted_ = fell_behind;
		report_.note("the decoder fell behind: pictures left out up to the next keyframe", now_ns);
	}
	int requests = keyframe_requests_;
	if(requests != keyframe_requests_noted_)
	{
		keyframe_requests_noted_ = requests;
		report_.note("a picture could not be decoded: asked for a fresh one", now_ns);
	}
	VideoDecoder::Stats d = decoder_.stats();
	StreamReport::Reading r;
	r.ping_ms = ping_ms();
	r.loss = session_.stream_connection.congestion_control.packet_loss;
	r.lost_total = d.frames_lost;
	r.replaced_total = d.frames_dropped;
	r.skipped_total = (uint64_t)frames_skipped_;
	r.decode_errors_total = d.decode_errors;
	r.audio_queue_ms = audio_.queued_ms();
	r.audio_speed = audio_.speed();
	r.audio_dry_total = audio_.underruns();
	r.audio_dropped_total = audio_.clears();
	report_.reading(r, now_ns);
}

StreamSession::Stats StreamSession::stats()
{
	Stats s;
	s.decoder = decoder_.stats();
	s.decoder_name = decoder_.description();
	s.fps = fps_;
	s.width = renderer_.width();
	s.height = renderer_.height();
	s.audio_queue_ms = audio_.queued_ms();
	s.app_ms = app_ms_;
	s.controller_battery = gamepads_.battery_percent();
	if(session_started_ && connected_ && !quit_received_)
	{
		s.bitrate_mbps = session_.stream_connection.measured_bitrate;
		s.packet_loss = session_.stream_connection.congestion_control.packet_loss;
		s.rtt_ms = ping_ms();
	}
	// Counted by the decoder as frames come in: the receiver itself is freed by the
	// streaming thread when the stream ends
	s.frames_lost = (int)s.decoder.frames_lost;
	s.pictures_missed = pictures_missed_;
	s.frames_skipped = frames_skipped_;
	return s;
}

AVFrame *StreamSession::screenshot_frame(std::string &error)
{
	if(!shown_frame_)
	{
		error = "there is no picture yet";
		return nullptr;
	}
	// A picture on the graphics card is fetched; one in memory only gets another owner
	// (or, where the system has no way to fetch it, read back from what is drawn).
	AVFrame *frame = shown_frame_->hw_frames_ctx ? VideoDecoder::download(shown_frame_)
		: direct_video_frame(shown_frame_) ? renderer_.read_back() : av_frame_clone(shown_frame_);
	if(!frame)
		error = "the picture couldn't be read from the graphics card";
	return frame;
}

bool StreamSession::start_recording(const std::string &path, std::string &error)
{
	if(!connected_ || quit_received_ || params_.controller_only)
	{
		error = "there is no picture to record";
		return false;
	}
	return recorder_.start_recording(path, error);
}

bool StreamSession::save_replay(const std::string &path, std::string &error)
{
	return recorder_.save_replay(path, error);
}

void StreamSession::finish_captures()
{
	recorder_.finish_all();
	StreamRecorder::Finished file;
	while(recorder_.poll_finished(file))
		if(callbacks_.capture_finished)
			callbacks_.capture_finished(file);
}

void StreamSession::stop_rumble()
{
	// The console's own "stop" isn't listened to any more once rumble is turned off
	const bool stand_in = rumble_active_.exchange(false);
	if(console_rumble_ || stand_in)
		gamepads_.rumble(0, 0);
	console_rumble_ = false;
}

void StreamSession::update_dualsense_intensity()
{
	uint8_t trigger = trigger_intensity_ < 0 ? 0xf0 : (uint8_t)trigger_intensity_;
	int rumble_setting = rumble_intensity_;
	uint8_t rumble = rumble_setting < 0 ? 0x0f : (uint8_t)rumble_setting;
	gamepads_.set_dualsense_intensity(trigger | rumble);
}

// --- Callbacks from the streaming threads ----------------------------------

void StreamSession::event_cb(ChiakiEvent *event, void *user)
{
	StreamSession *self = (StreamSession *)user;
	ChiakiEvent copy = *event;
	// The strings an event points to are gone when this returns
	std::string text;
	if(event->type == CHIAKI_EVENT_QUIT)
	{
		if(event->quit.reason_str)
			text = event->quit.reason_str;
		copy.quit.reason_str = nullptr;
	}
	else if(event->type == CHIAKI_EVENT_KEYBOARD_OPEN || event->type == CHIAKI_EVENT_KEYBOARD_TEXT_CHANGE)
	{
		if(event->keyboard.text_str)
			text = event->keyboard.text_str;
		copy.keyboard.text_str = nullptr;
	}
	self->post([self, copy, text] { self->handle_event_main(copy, text); });
}

void StreamSession::handle_event_main(const ChiakiEvent &event, const std::string &text)
{
	const std::string &quit_message = text;
	switch(event.type)
	{
		case CHIAKI_EVENT_CONNECTED:
			connected_ = true;
			last_arrival_ms_ = 0;
			longest_gap_ms_ = 0;
			silence_watch_.start(SDL_GetTicks(), params_.psn || !params_.local ? SilenceWatch::kPatienceInternetMs : SilenceWatch::kPatienceHomeMs);
			status_.clear();
			input_dirty_ = true;
			LOGI("Stream connected");
			run_input_thread();
			{
				int room = stream_receive_buffer((uintptr_t)session_.stream_connection.takion.sock, kReceiveBufferBytes);
				if(room > 0)
					LOGI("Room for arriving stream data: %d KB", room / 1024);
			}
			// Kept in any case: automatic bitrate looks at it as well
			if(!params_.controller_only)
			{
				StreamReport::Setup setup;
				setup.app_version = app_version_text();
				setup.system = SDL_GetPlatform();
				setup.when = local_time_text();
				setup.width = (int)profile_.width;
				setup.height = (int)profile_.height;
				setup.fps = (int)profile_.max_fps;
				setup.bitrate_kbps = (int)profile_.bitrate;
				setup.codec = codec_text(profile_.codec);
				setup.home_network = !params_.psn && params_.local;
				report_.begin(setup, SDL_GetTicksNS());
				report_device_.decoder = decoder_.description();
				report_device_.direct_video = direct_text();
				report_.set_device(report_device_);
			}
			if(callbacks_.connected)
				callbacks_.connected();
			break;
		case CHIAKI_EVENT_QUIT:
		{
			input_thread_.stop();
			connected_ = false;
			quit_received_ = true;
			mic_live_ = false;
			mic_.set_paused(true);
			gamepads_.clear_effects();
			rest_until_ms_ = 0;
			// The core only knows that it was told to stop, not why
			const ChiakiQuitReason reason = lost_ ? CHIAKI_QUIT_REASON_STREAM_CONNECTION_UNKNOWN : event.quit.reason;
			bool error = lost_ || (chiaki_quit_reason_is_error(reason) && !stop_requested_);
			std::string message = chiaki_quit_reason_string(reason);
			if(!quit_message.empty() && !lost_)
				message += " (" + quit_message + ")";
			LOGI("Session ended: %s", message.c_str());
			if(callbacks_.quit)
				callbacks_.quit(reason, message, error);
			break;
		}
		case CHIAKI_EVENT_LOGIN_PIN_REQUEST:
			if(callbacks_.login_pin_requested)
				callbacks_.login_pin_requested(event.login_pin_request.pin_incorrect);
			break;
		case CHIAKI_EVENT_KEYBOARD_OPEN:
			LOGI("The console asks for text");
			if(callbacks_.keyboard_opened)
				callbacks_.keyboard_opened(text);
			break;
		case CHIAKI_EVENT_KEYBOARD_REMOTE_CLOSE:
			if(callbacks_.keyboard_closed)
				callbacks_.keyboard_closed();
			break;
		case CHIAKI_EVENT_HOLEPUNCH:
			status_ = event.data_holepunch.finished ? "Path open, starting the stream..." : "Opening a path for video and audio...";
			stage_ = event.data_holepunch.finished ? Stage::Stream : Stage::Path;
			break;
		case CHIAKI_EVENT_REGIST:
			if(callbacks_.auto_registered)
				callbacks_.auto_registered(convert_registered_host(event.host));
			break;
		case CHIAKI_EVENT_NICKNAME_RECEIVED:
			if(callbacks_.nickname_received)
				callbacks_.nickname_received(std::string(event.server_nickname, strnlen(event.server_nickname, sizeof(event.server_nickname))));
			break;
		case CHIAKI_EVENT_RUMBLE:
			if(rumble_intensity_ < 0 || settings_.haptics == HapticsMode::Off)
				break;
			console_rumble_ = event.rumble.left != 0 || event.rumble.right != 0;
			gamepads_.rumble(event.rumble.left, event.rumble.right);
			break;
		case CHIAKI_EVENT_LED_COLOR:
			gamepads_.set_led(event.led_state[0], event.led_state[1], event.led_state[2]);
			break;
		case CHIAKI_EVENT_PLAYER_INDEX:
			gamepads_.set_player_index(event.player_index);
			break;
		case CHIAKI_EVENT_TRIGGER_EFFECTS:
			gamepads_.set_trigger_effects(event.trigger_effects.type_left, event.trigger_effects.left,
				event.trigger_effects.type_right, event.trigger_effects.right);
			break;
		case CHIAKI_EVENT_MOTION_RESET:
			gamepads_.recenter_motion();
			device_motion_.recenter();
			input_dirty_ = true;
			break;
		case CHIAKI_EVENT_HAPTIC_INTENSITY:
			// ChiakiDualSenseEffectIntensity: 0 off, 1 strong, 2 medium, 3 weak
			switch((int)event.intensity)
			{
				case 0: rumble_intensity_ = -1; gamepads_.set_rumble_scale(0.0f); break;
				case 2: rumble_intensity_ = 0x02; gamepads_.set_rumble_scale(0.5f); break;
				case 3: rumble_intensity_ = 0x03; gamepads_.set_rumble_scale(0.33f); break;
				default: rumble_intensity_ = 0x00; gamepads_.set_rumble_scale(1.0f); break;
			}
			update_dualsense_intensity();
			if(rumble_intensity_ < 0)
				stop_rumble();
			break;
		case CHIAKI_EVENT_TRIGGER_INTENSITY:
			switch((int)event.intensity)
			{
				case 0: trigger_intensity_ = -1; break;
				case 2: trigger_intensity_ = 0x60; break;
				case 3: trigger_intensity_ = 0x90; break;
				default: trigger_intensity_ = 0x00; break;
			}
			update_dualsense_intensity();
			gamepads_.set_console_triggers(trigger_intensity_ >= 0);
			break;
		case CHIAKI_EVENT_VIDEO_FEC_FAILURE:
			if(!event.video_fec_failure.idr_request_sent && session_started_ && !quit_received_)
			{
				// The core couldn't ask for a keyframe itself; ask again from here. Its receiver
				// belongs to the streaming thread, which may be taking it down just now.
				chiaki_session_request_idr(&session_);
			}
			break;
		default:
			break;
	}
}

void StreamSession::audio_settings_cb(uint32_t channels, uint32_t rate, void *user)
{
	StreamSession *self = (StreamSession *)user;
	self->post([self, channels, rate] {
		if(!self->audio_.is_open() || self->audio_.channels() != (int)channels || self->audio_.rate() != (int)rate)
		{
			self->audio_.open(self->settings_.audio_out_device, (int)channels, (int)rate);
			self->audio_.set_volume((float)self->settings_.volume / 100.0f);
			self->audio_.set_night(self->settings_.night_sound);
		}
		bool first = !self->audio_ready_;
		self->audio_ready_ = true;
		if(first && self->settings_.start_mic_unmuted)
			self->toggle_mic();
	});
}

int StreamSession::pictures_missing()
{
	// Runs inside the receiver's own callback, so it is there and doesn't change meanwhile
	const ChiakiVideoReceiver *receiver = session_.stream_connection.video_receiver;
	if(!receiver || receiver->frame_index_cur < 0)
		return -1;
	uint16_t number = (uint16_t)receiver->frame_index_cur;
	int missing = 0;
	if(last_picture_number_ >= 0)
	{
		uint16_t step = (uint16_t)(number - (uint16_t)last_picture_number_);
		// A jump further than any loss is the numbering starting over
		if(step > 1 && step < 2000)
			missing = step - 1;
	}
	last_picture_number_ = number;
	return missing;
}

bool StreamSession::video_sample_cb(uint8_t *buf, size_t buf_size, int32_t frames_lost, bool frame_recovered, void *user)
{
	StreamSession *self = (StreamSession *)user;
	// The thread the stream arrives on shouldn't have to wait behind background work
	stream_thread_raise_priority();
	self->note_arrival();
	self->sound_count_.correct(self->session_.stream_connection.packet_stats);
	if(self->params_.controller_only)
		return true;
	if(!VideoDecoder::is_header(buf, buf_size, self->profile_.codec != CHIAKI_CODEC_H264))
	{
		const int missing = self->pictures_missing();
		self->report_.arrived(SDL_GetTicksNS(), buf_size, missing);
		if(missing > 0)
		{
			self->pictures_missed_ += missing;
			// When several in a row fail, the receiver counts the first ones again with each
			frames_lost = std::min(frames_lost, (int32_t)missing);
		}
	}
	self->recorder_.on_video(buf, buf_size, frames_lost);
	bool ok = VideoDecoder::sample_cb(buf, buf_size, frames_lost, frame_recovered, &self->decoder_);
	if(self->decoder_.take_keyframe_request())
	{
		// A picture couldn't be decoded, or the decoder fell behind and let go of what
		// was waiting. What follows builds on it, so only a fresh keyframe helps; the
		// receiver leaves out what comes before that.
		if(chiaki_session_request_idr(&self->session_) == CHIAKI_ERR_SUCCESS && self->session_.stream_connection.video_receiver)
			chiaki_video_receiver_set_waiting_for_idr(self->session_.stream_connection.video_receiver, true);
		self->keyframe_requests_++;
	}
	return ok;
}

void StreamSession::opus_header_cb(ChiakiAudioHeader *header, void *user)
{
	StreamSession *self = (StreamSession *)user;
	if(self->opus_sink_.header_cb)
		self->opus_sink_.header_cb(header, self->opus_sink_.user);
}

void StreamSession::opus_frame_cb(uint8_t *buf, size_t buf_size, void *user)
{
	StreamSession *self = (StreamSession *)user;
	self->note_arrival();
	self->sound_count_.correct(self->session_.stream_connection.packet_stats);
	self->recorder_.on_audio(buf, buf_size);
	// For a lost block the receiver hands over an empty one, and Opus makes something up
	self->sound_made_up_ = buf_size == 0;
	if(self->opus_sink_.frame_cb)
		self->opus_sink_.frame_cb(buf, buf_size, self->opus_sink_.user);
}

void StreamSession::audio_frame_cb(int16_t *buf, size_t samples_count, void *user)
{
	StreamSession *self = (StreamSession *)user;
	self->report_.sound_arrived(SDL_GetTicksNS());
	self->audio_.push(buf, samples_count, self->sound_made_up_);
}

void StreamSession::haptics_frame_cb(uint8_t *buf, size_t buf_size, void *user)
{
	StreamSession *self = (StreamSession *)user;
	if(buf_size == 0 || buf_size % 4 != 0)
		return;
	int mode = self->haptics_mode_;
	if(mode == (int)HapticsMode::Off || self->rumble_intensity_ < 0)
		return;
	float strength = (float)self->rumble_strength_.load() / 100.0f;
	const bool felt = self->haptics_.is_open();
	if(felt)
		self->haptics_.push(buf, buf_size, strength);
	// A DualSense can be connected, for charging say, while another controller is played with
	if(felt && !self->gamepads_.plays_without_haptics())
	{
		if(self->rumble_active_.exchange(false))
			self->post([self] { self->gamepads_.rumble(0, 0, true); });
		return;
	}

	// No DualSense audio channel: approximate the haptics with ordinary rumble
	float left, right;
	haptics_amplitude(buf, buf_size, left, right);
	self->rumble_accum_left_ += left;
	self->rumble_accum_right_ += right;
	if(++self->rumble_accum_count_ < kHapticsPacketsPerRumble)
		return;
	left = self->rumble_accum_left_ / (float)self->rumble_accum_count_;
	right = self->rumble_accum_right_ / (float)self->rumble_accum_count_;
	self->rumble_accum_left_ = self->rumble_accum_right_ = 0;
	self->rumble_accum_count_ = 0;
	if(left < kHapticsRumbleThreshold)
		left = 0;
	if(right < kHapticsRumbleThreshold)
		right = 0;
	bool active = left > 0 || right > 0;
	if(!active && !self->rumble_active_.exchange(false))
		return; // silence, and the motors are already stopped
	if(active)
		self->rumble_active_ = true;
	// Mean amplitude is well below peak, so double it; Gamepads applies the user's strength
	uint8_t l = (uint8_t)SDL_clamp(left * 2.0f * 255.0f, 0.0f, 255.0f);
	uint8_t r = (uint8_t)SDL_clamp(right * 2.0f * 255.0f, 0.0f, 255.0f);
	self->post([self, l, r, felt] { self->gamepads_.rumble(l, r, felt); });
}

void StreamSession::cant_display_cb(void *user, bool cant_display)
{
	StreamSession *self = (StreamSession *)user;
	self->post([self, cant_display] { self->cant_display_ = cant_display; });
}

} // namespace fp
