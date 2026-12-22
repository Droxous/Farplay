// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// The whole app, without a screen, against a console that only exists as a discovery
// answer: what happens around a session that ends.

#include "test.h"

#include "app.h"
#include "stream_session.h"
#include "util.h"

#include <SDL3/SDL.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET test_socket;
typedef int test_socklen;
#define TEST_CLOSE closesocket
#define TEST_BAD_SOCKET INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
typedef int test_socket;
typedef socklen_t test_socklen;
#define TEST_CLOSE close
#define TEST_BAD_SOCKET (-1)
#endif

#include <atomic>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace fp {

// As if the console had done these things
struct StreamSessionTestAccess
{
	static void connected(StreamSession &session)
	{
		ChiakiEvent event = {};
		event.type = CHIAKI_EVENT_CONNECTED;
		session.handle_event_main(event, std::string());
	}
	// The real connection gives up after a few seconds without an answer. From here on
	// only the test says when the session ends.
	static void on_its_own(StreamSession &session) { chiaki_session_set_event_cb(&session.session_, nullptr, nullptr); }
	static void quit(StreamSession &session, ChiakiQuitReason reason = CHIAKI_QUIT_REASON_STREAM_CONNECTION_REMOTE_SHUTDOWN)
	{
		ChiakiEvent event = {};
		event.type = CHIAKI_EVENT_QUIT;
		event.quit.reason = reason;
		session.handle_event_main(event, std::string());
	}
	// As the streaming core is while it tries out the connection: it listens to nobody
	static std::thread busy_until(StreamSession &session, const std::atomic<bool> &over)
	{
		std::atomic<bool> begun{false};
		std::thread out([&session, &begun, &over] {
			chiaki_mutex_lock(&session.session_.state_mutex);
			begun = true;
			while(!over)
				SDL_Delay(1);
			chiaki_mutex_unlock(&session.session_.state_mutex);
		});
		while(!begun)
			SDL_Delay(1);
		return out;
	}
	// As if it went through PlayStation Network, which is taken down in the background
	static void through_psn(StreamSession &session, bool on = true) { session.params_.psn = on; }
	static ChiakiControllerState sent(StreamSession &session)
	{
		InputLock lock;
		return session.last_sent_;
	}
	static bool reads_controllers_aside(StreamSession &session) { return session.input_thread_.running(); }
	static bool video(StreamSession &session, std::vector<uint8_t> &sample)
	{
		return StreamSession::video_sample_cb(sample.data(), sample.size(), 0, false, &session);
	}
};

// The door the app leaves open for tests
struct AppTestAccess
{
	static int frames_drawn(App &app) { return app.frame_count_; }
	static void redraw(App &app) { app.request_redraw(); }
	static void end(App &app) { app.end_session(); }
	static bool taking_down(App &app) { return app.session_ending(); }
	static void apply_settings(App &app) { app.apply_settings(); }
	static StreamSession *session(App &app) { return app.session_.get(); }
	static bool session_going(App &app) { return app.pending_session_delete_; }
	static bool pending(App &app) { return app.pending_connect_.active; }
	static App::Screen screen(App &app) { return app.screen_; }
	static App::Dialog dialog(App &app) { return app.dialog_; }
	static void close_dialog(App &app) { app.close_dialog(); }
	static bool &menu(App &app) { return app.stream_menu_open_; }
	static void show(App &app, App::Screen screen, App::Screen back = App::Screen::Home)
	{
		app.settings_return_ = back;
		app.screen_ = screen;
	}
	static bool ending(App &app) { return app.session_end_ != nullptr; }
	static bool toast_with(App &app, const std::string &text, std::string *rest = nullptr)
	{
		for(const auto &t : app.toasts_)
		{
			size_t at = t.text.find(text);
			if(at == std::string::npos)
				continue;
			if(rest)
				*rest = t.text.substr(at + text.size());
			return true;
		}
		return false;
	}
	static void set_resolution(App &app, int resolution) { app.set_stream_resolution(resolution); }
	// Seconds of a stream, all of them with trouble or without
	static void seconds(App &app, int count, bool trouble)
	{
		for(int i = 0; i < count; i++)
			app.note_stream_second(trouble, SDL_GetTicks());
	}
	// A stream of that many seconds that ended, some of them with trouble
	static void settle(App &app, int all, int troubled)
	{
		app.health_seconds_ = all;
		app.health_unstable_seconds_ = troubled;
		app.settle_auto_quality();
	}
	static VideoSettings next_video(App &app) { return app.stream_video(app.stream_is_local_); }
	static int offer(App &app) { return app.quality_offer_; }
	// As if the last offer and the last step down were long ago
	static void forget_lowering(App &app) { app.next_quality_offer_ms_ = app.quality_lowered_ms_ = 0; }
	static bool mini(App &app) { return app.mini_; }
	static SDL_Window *window(App &app) { return app.window_; }
	static bool offer_shown(App &app) { return app.quality_offer_until_ms_ > SDL_GetTicks(); }
	static SDL_FRect offer_rect(App &app) { return app.quality_offer_rect_; }
	static void forget_consoles(App &app) { app.consoles_dirty_ = true; }
	static void set_psn(App &app, std::function<void(bool)> waiter) { app.psn_token_waiters_.push_back(std::move(waiter)); }
	static void sign_out(App &app) { app.psn_sign_out(); }
	static size_t psn_waiting(App &app) { return app.psn_token_waiters_.size(); }
	static void update_result(App &app, const UpdateCheck &r, bool asked) { app.on_update_check(r, asked); }
	static std::string newer(App &app) { return app.newer_version(); }
	static void graphics_reset(App &app) { app.graphics_reset(); }
	static void save_png(App &app, const std::string &path)
	{
		app.screenshot_path_ = path;
		app.take_screenshot();
		app.screenshot_path_.clear();
	}
	static int attempts(App &app) { return app.flow_.attempts; }
	static bool controller_only(App &app) { return app.flow_.controller_only; }
	static void cancel(App &app) { app.cancel_connect(); }
	static const std::string &report_text(App &app) { return app.report_text_; }
	static const std::string &report_path(App &app) { return app.report_path_; }
	static void show_report(App &app) { app.open_stream_report(); }
	static const ConsoleEntry *console(App &app, const std::string &name)
	{
		for(const ConsoleEntry &c : app.consoles_)
			if(c.name == name && !c.address.empty())
				return &c;
		return nullptr;
	}
	static void connect(App &app, const ConsoleEntry &console, bool controller_only = false)
	{
		ConsoleEntry copy = console;
		app.connect_to(copy, false, controller_only);
	}
	// As if a stream had been running and its connection then broke off
	static void drop_stream(App &app)
	{
		app.session_connected_once_ = true;
		app.screen_ = App::Screen::Stream;
		app.on_session_quit(CHIAKI_QUIT_REASON_STREAM_CONNECTION_UNKNOWN, std::string(), true);
		// A session reports its end once. The one here is still busy failing to reach a console
		// that doesn't exist and would report that as well, so it goes now, the way the app's
		// loop lets it go at its next turn.
		if(app.pending_session_delete_)
		{
			app.pending_session_delete_ = false;
			app.session_.reset();
		}
	}
};

} // namespace fp

using namespace fp;

namespace {

// Answers discovery like a PS5 that is on; nothing else of a console is there
class ConsoleStub
{
	public:
		ConsoleStub()
		{
			sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
			if(sock_ == TEST_BAD_SOCKET)
				return;
			struct sockaddr_in addr = {};
			addr.sin_family = AF_INET;
			addr.sin_port = htons(9302);
			addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			if(bind(sock_, (struct sockaddr *)&addr, sizeof(addr)) != 0)
			{
				TEST_CLOSE(sock_);
				sock_ = TEST_BAD_SOCKET;
				return;
			}
#ifdef _WIN32
			DWORD timeout = 100;
			setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
#else
			struct timeval timeout = {0, 100 * 1000};
			setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
#endif
			thread_ = std::thread([this] {
				char buf[1024];
				while(!stop_)
				{
					struct sockaddr_in from = {};
					test_socklen from_len = sizeof(from);
					int n = (int)recvfrom(sock_, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &from_len);
					if(n < 4 || std::strncmp(buf, "SRCH", 4) != 0)
						continue;
					static const char reply[] = "HTTP/1.1 200 Ok\nhost-id:001FA7010203\nhost-type:PS5\nhost-name:Test PS5\n"
						"host-request-port:997\ndevice-discovery-protocol-version:00030010\nsystem-version:09600004\n";
					sendto(sock_, reply, (int)sizeof(reply) - 1, 0, (struct sockaddr *)&from, from_len);
				}
			});
		}
		~ConsoleStub()
		{
			stop_ = true;
			if(thread_.joinable())
				thread_.join();
			if(sock_ != TEST_BAD_SOCKET)
				TEST_CLOSE(sock_);
		}
		bool ok() const { return sock_ != TEST_BAD_SOCKET; }

	private:
		test_socket sock_ = TEST_BAD_SOCKET;
		std::atomic<bool> stop_{false};
		std::thread thread_;
};

// Takes the connection a session opens to the console and never answers, so the session
// stays busy waiting instead of failing at once
class SilentSessionPort
{
	public:
		SilentSessionPort()
		{
			sock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if(sock_ == TEST_BAD_SOCKET)
				return;
			int yes = 1;
			setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));
			struct sockaddr_in addr = {};
			addr.sin_family = AF_INET;
			addr.sin_port = htons(9295);
			addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			if(bind(sock_, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(sock_, 4) != 0)
			{
				TEST_CLOSE(sock_);
				sock_ = TEST_BAD_SOCKET;
				return;
			}
			thread_ = std::thread([this] {
				while(!stop_)
				{
					fd_set set;
					FD_ZERO(&set);
					FD_SET(sock_, &set);
					struct timeval timeout = {0, 100 * 1000};
					if(select((int)sock_ + 1, &set, nullptr, nullptr, &timeout) <= 0)
						continue;
					test_socket client = accept(sock_, nullptr, nullptr);
					if(client != TEST_BAD_SOCKET)
						clients_.push_back(client);
				}
			});
		}
		~SilentSessionPort()
		{
			stop_ = true;
			if(thread_.joinable())
				thread_.join();
			for(test_socket client : clients_)
				TEST_CLOSE(client);
			if(sock_ != TEST_BAD_SOCKET)
				TEST_CLOSE(sock_);
		}
		bool ok() const { return sock_ != TEST_BAD_SOCKET; }

	private:
		test_socket sock_ = TEST_BAD_SOCKET;
		std::atomic<bool> stop_{false};
		std::thread thread_;
		std::vector<test_socket> clients_;
};

// Runs the app's loop for a while
void run_for(App &app, Uint64 until_ms, bool keep_asking_for_redraws = false)
{
	while(SDL_GetTicks() < until_ms)
	{
		SDL_Event event;
		while(SDL_PollEvent(&event))
			app.handle_event(event);
		if(keep_asking_for_redraws)
			AppTestAccess::redraw(app);
		app.iterate();
	}
}

// Runs the app's loop until the condition holds
bool run_until(App &app, int timeout_ms, const std::function<bool()> &condition)
{
	Uint64 deadline = SDL_GetTicks() + (Uint64)timeout_ms;
	for(;;)
	{
		SDL_Event event;
		while(SDL_PollEvent(&event))
			app.handle_event(event);
		app.iterate();
		if(condition())
			return true;
		if(SDL_GetTicks() >= deadline)
			return false;
		SDL_Delay(5);
	}
}

} // namespace

TEST(app_reconnects_after_a_dropped_stream)
{
	ConsoleStub stub;
	CHECK(stub.ok());
	if(!stub.ok())
		return;

	// A paired console, as the settings file of a set-up app has it
	std::string path = pref_path() + "farplay-test-app-settings.json";
	{
		Settings s;
		RegisteredHost host;
		host.nickname = "Test PS5";
		host.mac = {0x00, 0x1f, 0xa7, 0x01, 0x02, 0x03};
		SDL_strlcpy(host.regist_key.data(), "1a2b3c4d", host.regist_key.size());
		host.rp_key.fill(0x42);
		host.rp_key_type = 2;
		host.last_address = "127.0.0.1"; // where the app asks for it directly
		s.registered_hosts.push_back(host);
		s.auto_reconnect = true;
		s.wake_on_connect = false;
		s.auto_profiles = false;
		CHECK(s.save(path));
	}

	SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
	SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
	SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
	{
		App app;
		const char *args[] = {"farplay", "--settings", path.c_str(), "--size", "640x360"};
		bool started = app.init(5, (char **)args);
		CHECK(started);
		if(!started)
		{
			std::printf("    the app didn't start here: %s\n", SDL_GetError());
			SDL_RemovePath(path.c_str());
			return;
		}
		// The console shows up
		CHECK(run_until(app, 15000, [&] { return AppTestAccess::console(app, "Test PS5") != nullptr; }));
		const ConsoleEntry *console = AppTestAccess::console(app, "Test PS5");
		if(!console)
		{
			app.shutdown();
			SDL_RemovePath(path.c_str());
			return;
		}
		CHECK(console->registered);

		AppTestAccess::connect(app, *console);
		CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
		StreamSession *first = AppTestAccess::session(app);
		CHECK(first != nullptr);
		CHECK(AppTestAccess::screen(app) == App::Screen::Connecting);

		// The stream "ran" and broke off: the app says it is reconnecting...
		AppTestAccess::drop_stream(app);
		CHECK(AppTestAccess::pending(app));
		CHECK(AppTestAccess::screen(app) == App::Screen::Connecting);
		CHECK(AppTestAccess::dialog(app) == App::Dialog::None);
		// ...and then really does: a new session is started once the old one is gone
		bool restarted = run_until(app, 10000, [&] {
			return !AppTestAccess::pending(app) && AppTestAccess::session(app) && !AppTestAccess::session_going(app);
		});
		CHECK(restarted);
		CHECK(AppTestAccess::screen(app) == App::Screen::Connecting);
		CHECK(AppTestAccess::attempts(app) >= 1);

		// A second break right after the first: no endless loop, the user is asked instead
		if(restarted)
		{
			AppTestAccess::drop_stream(app);
			CHECK(!AppTestAccess::pending(app));
			CHECK(AppTestAccess::dialog(app) == App::Dialog::Confirm);
			CHECK(AppTestAccess::screen(app) == App::Screen::Home);
			AppTestAccess::close_dialog(app);
			CHECK(AppTestAccess::session(app) == nullptr);
		}

		// Controller only: starts without a decoder or sound, and can be called off
		console = AppTestAccess::console(app, "Test PS5");
		CHECK(console != nullptr);
		if(console)
		{
			AppTestAccess::connect(app, *console, true);
			CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
			CHECK(AppTestAccess::controller_only(app));
			StreamSession *session = AppTestAccess::session(app);
			if(session)
			{
				CHECK(session->controller_only());
				CHECK(!session->replay_enabled());
				CHECK(!session->recording());
			}
			AppTestAccess::cancel(app);
			CHECK(run_until(app, 15000, [&] { return AppTestAccess::session(app) == nullptr; }));
			CHECK(AppTestAccess::screen(app) == App::Screen::Home);
			CHECK(AppTestAccess::dialog(app) == App::Dialog::None);
		}
		app.shutdown();
	}
	SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
	SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
	SDL_ResetHint(SDL_HINT_RENDER_DRIVER);
	SDL_RemovePath(path.c_str());
}

// From test_video.cpp
std::vector<std::vector<uint8_t>> encode_test_stream(bool hevc, int count, bool separate_header);

TEST(app_shows_each_stream_picture_once)
{
	const int count = 45;
	auto stream = encode_test_stream(false, count, true);
	if(stream.empty())
	{
		std::printf("    skipped: this FFmpeg has no software H.264 encoder\n");
		return;
	}
	ConsoleStub stub;
	SilentSessionPort port;
	CHECK(stub.ok());
	CHECK(port.ok());
	if(!stub.ok() || !port.ok())
		return;

	std::string path = pref_path() + "farplay-test-app-stream-settings.json";
	{
		Settings s;
		RegisteredHost host;
		host.nickname = "Test PS5";
		host.mac = {0x00, 0x1f, 0xa7, 0x01, 0x02, 0x03};
		SDL_strlcpy(host.regist_key.data(), "1a2b3c4d", host.regist_key.size());
		host.rp_key.fill(0x42);
		host.rp_key_type = 2;
		host.last_address = "127.0.0.1";
		s.registered_hosts.push_back(host);
		s.auto_reconnect = false;
		s.wake_on_connect = false;
		s.auto_profiles = false;
		s.hardware_decoding = false;
		for(VideoSettings *video : {&s.video_local, &s.video_remote})
		{
			video->codec = CHIAKI_CODEC_H264;
			video->resolution = 360;
		}
		CHECK(s.save(path));
	}

	SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
	SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
	SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
	{
		App app;
		const char *args[] = {"farplay", "--settings", path.c_str(), "--size", "640x360"};
		bool started = app.init(5, (char **)args);
		CHECK(started);
		const ConsoleEntry *console = nullptr;
		if(started)
		{
			CHECK(run_until(app, 15000, [&] { return AppTestAccess::console(app, "Test PS5") != nullptr; }));
			console = AppTestAccess::console(app, "Test PS5");
		}
		StreamSession *session = nullptr;
		if(console)
		{
			AppTestAccess::connect(app, *console);
			CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
			session = AppTestAccess::session(app);
		}
		if(session)
		{
			// The console "accepts", and pictures start to arrive: 30 a second, so on this
			// 60 Hz "display" there is room for another frame between any two of them
			StreamSessionTestAccess::connected(*session);
			CHECK(session->connected());
			CHECK(AppTestAccess::screen(app) == App::Screen::Stream);
			run_for(app, SDL_GetTicks() + 100);
			CHECK(StreamSessionTestAccess::video(*session, stream[0])); // the header: nothing to show yet
			// The first picture, shown before the counting starts: until there is one, the
			// interface is drawn whenever it asks
			size_t next = 1;
			CHECK(StreamSessionTestAccess::video(*session, stream[next++]));
			CHECK(run_until(app, 2000, [&] { return session->report().summary().shown == 1; }));
			run_for(app, SDL_GetTicks() + 20);

			// While they arrive the interface asks to be redrawn all the time, as it does with
			// the statistics on screen or a moving mouse. It is drawn with the pictures: one
			// frame per picture, none in between that would make the next picture wait.
			const int first_part = 30;
			const Uint64 interval = 33;
			int before = AppTestAccess::frames_drawn(app);
			Uint64 start = SDL_GetTicks();
			int late = 0;
			for(int i = 0; i < first_part; i++)
			{
				if(SDL_GetTicks() > start + (Uint64)i * interval + 15)
					late++; // the machine running this was busy: a gap in the pictures
				CHECK(StreamSessionTestAccess::video(*session, stream[next++]));
				run_for(app, start + (Uint64)(i + 1) * interval, true);
			}
			int drawn = AppTestAccess::frames_drawn(app) - before;
			CHECK(drawn >= first_part);
			CHECK(drawn <= first_part + 1 + 2 * late);
			CHECK_EQ(session->stats().frames_skipped, 0);
			CHECK_EQ(session->stats().decoder.frames_decoded, (uint64_t)first_part + 1);
			CHECK_EQ(session->stats().decoder.frames_dropped, (uint64_t)0);

			// The report followed every one of them through the app
			StreamReport::Summary summary = session->report().summary();
			CHECK_EQ(summary.arrived, (uint64_t)first_part + 1); // the header isn't a picture
			CHECK_EQ(summary.shown, (uint64_t)first_part + 1);
			CHECK(summary.in_app.typical > 0);
			CHECK(summary.in_app.typical < 100);
			CHECK(summary.decode.typical < summary.in_app.typical);
			CHECK(summary.gap.typical > 25 && summary.gap.typical < 45);
			CHECK(session->stats().app_ms > 0);

			// A picture that is to be left out is not shown...
			session->skip_next_picture();
			before = AppTestAccess::frames_drawn(app);
			CHECK(StreamSessionTestAccess::video(*session, stream[next++]));
			run_for(app, SDL_GetTicks() + 16);
			CHECK_EQ(AppTestAccess::frames_drawn(app), before);
			CHECK_EQ(session->stats().frames_skipped, 1);
			// ...and the one after it is, as usual
			CHECK(StreamSessionTestAccess::video(*session, stream[next++]));
			run_for(app, SDL_GetTicks() + 16);
			CHECK_EQ(AppTestAccess::frames_drawn(app), before + 1);
			CHECK_EQ(session->stats().frames_skipped, 1);

			// When no pictures come, the interface is drawn by itself again
			run_for(app, SDL_GetTicks() + 120);
			before = AppTestAccess::frames_drawn(app);
			AppTestAccess::redraw(app);
			run_for(app, SDL_GetTicks() + 50);
			CHECK(AppTestAccess::frames_drawn(app) > before);

			AppTestAccess::cancel(app);
			CHECK(run_until(app, 15000, [&] { return AppTestAccess::session(app) == nullptr; }));

			// The stream's report was kept and saved, and can be looked at
			const std::string &report = AppTestAccess::report_text(app);
			CHECK(report.find("Farplay stream report") == 0);
			CHECK(report.find("Stream: 640x360 at ") != std::string::npos);
			CHECK(report.find(" pictures a second, H.264, ") != std::string::npos);
			CHECK(report.find("h264 (software)") != std::string::npos);
			CHECK(report.find("left a picture out to shorten the delay") != std::string::npos);
			std::string saved = AppTestAccess::report_path(app);
			CHECK(!saved.empty());
			size_t size = 0;
			void *data = saved.empty() ? nullptr : SDL_LoadFile(saved.c_str(), &size);
			CHECK(data != nullptr);
			if(data)
				CHECK_EQ(std::string((const char *)data, size), report);
			SDL_free(data);
			AppTestAccess::show_report(app);
			CHECK(AppTestAccess::dialog(app) == App::Dialog::StreamReport);
			run_for(app, SDL_GetTicks() + 60);
			if(!saved.empty())
				SDL_RemovePath(saved.c_str());
		}
		if(started)
			app.shutdown();
	}
	SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
	SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
	SDL_ResetHint(SDL_HINT_RENDER_DRIVER);
	SDL_RemovePath(path.c_str());
}

// ---------------------------------------------------------------------------
// The app from the user's side: keys, controller, window
// ---------------------------------------------------------------------------

namespace {

// An app that has one paired console, which it can find and open a session to
struct AppRun
{
	ConsoleStub stub;
	SilentSessionPort port;
	std::string path = pref_path() + "farplay-test-app-shell.json";
	std::unique_ptr<App> app;
	SDL_Joystick *pad = nullptr;
	SDL_JoystickID pad_id = 0;
	bool ok = false;

	explicit AppRun(const std::function<void(Settings &)> &change = nullptr, bool controller = false)
	{
		if(!stub.ok() || !port.ok())
			return;
		clean();
		Settings s;
		RegisteredHost host;
		host.nickname = "Test PS5";
		host.mac = {0x00, 0x1f, 0xa7, 0x01, 0x02, 0x03};
		SDL_strlcpy(host.regist_key.data(), "1a2b3c4d", host.regist_key.size());
		host.rp_key.fill(0x42);
		host.rp_key_type = 2;
		host.last_address = "127.0.0.1";
		s.registered_hosts.push_back(host);
		s.auto_reconnect = false;
		s.auto_profiles = false;
		s.hardware_decoding = false;
		if(change)
			change(s);
		if(!s.save(path))
			return;
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
		SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
		SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
		SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
		app = std::make_unique<App>();
		const char *args[] = {"farplay", "--settings", path.c_str(), "--size", "800x600"};
		if(!app->init(5, (char **)args))
			return;
		if(controller)
		{
			SDL_VirtualJoystickDesc desc;
			SDL_INIT_INTERFACE(&desc);
			desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
			desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
			desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
			desc.name = "Farplay test controller";
			pad_id = SDL_AttachVirtualJoystick(&desc);
			pad = SDL_OpenJoystick(pad_id);
			if(!pad)
				return;
		}
		ok = run_until(*app, 15000, [&] { return AppTestAccess::console(*app, "Test PS5") != nullptr; });
		run_for(*app, SDL_GetTicks() + 200);
	}
	~AppRun()
	{
		if(pad)
			SDL_CloseJoystick(pad);
		if(pad_id)
			SDL_DetachVirtualJoystick(pad_id);
		if(app)
			app->shutdown();
		app.reset();
		SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
		SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
		SDL_ResetHint(SDL_HINT_RENDER_DRIVER);
		SDL_ResetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS);
		clean();
	}
	void clean()
	{
		SDL_RemovePath(path.c_str());
		SDL_RemovePath((path + ".bak").c_str());
	}
	void step(int ms = 80)
	{
		run_for(*app, SDL_GetTicks() + (Uint64)ms);
		// On a slow machine a single frame can take longer than that
		for(int i = 0; i < 4; i++)
			run_for(*app, SDL_GetTicks() + 1);
	}
	void key(SDL_Scancode code, bool down, SDL_Keymod mod = SDL_KMOD_NONE)
	{
		int count = 0;
		SDL_Window **windows = SDL_GetWindows(&count);
		SDL_Event e{};
		e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
		e.key.scancode = code;
		e.key.key = SDL_GetKeyFromScancode(code, SDL_KMOD_NONE, false);
		e.key.mod = mod;
		e.key.down = down;
		e.key.windowID = count > 0 ? SDL_GetWindowID(windows[0]) : 0;
		SDL_free(windows);
		app->handle_event(e);
	}
	void tap(SDL_Scancode code, SDL_Keymod mod = SDL_KMOD_NONE)
	{
		key(code, true, mod);
		step(40);
		key(code, false, mod);
		step(40);
	}
	void button(int b, bool down)
	{
		SDL_SetJoystickVirtualButton(pad, b, down);
		step();
	}
	// Up to the point where the console has accepted
	StreamSession *stream()
	{
		const ConsoleEntry *console = AppTestAccess::console(*app, "Test PS5");
		if(!console)
			return nullptr;
		AppTestAccess::connect(*app, *console);
		if(!run_until(*app, 5000, [&] { return AppTestAccess::session(*app) != nullptr; }))
			return nullptr;
		StreamSession *session = AppTestAccess::session(*app);
		StreamSessionTestAccess::on_its_own(*session);
		step(200);
		StreamSessionTestAccess::connected(*session);
		step();
		return AppTestAccess::screen(*app) == App::Screen::Stream ? AppTestAccess::session(*app) : nullptr;
	}
};

} // namespace

TEST(app_leaves_the_settings_when_their_stream_is_gone)
{
	AppRun run;
	CHECK(run.ok);
	StreamSession *session = run.ok ? run.stream() : nullptr;
	CHECK(session != nullptr);
	if(!session)
		return;
	// Settings opened from the stream menu, then the console is switched off
	AppTestAccess::menu(*run.app) = true;
	AppTestAccess::show(*run.app, App::Screen::Settings, App::Screen::Stream);
	run.step();
	StreamSessionTestAccess::quit(*session);
	CHECK(run_until(*run.app, 15000, [&] { return AppTestAccess::session(*run.app) == nullptr; }));
	AppTestAccess::close_dialog(*run.app);
	run.step();
	CHECK(AppTestAccess::screen(*run.app) == App::Screen::Settings);
	run.tap(SDL_SCANCODE_ESCAPE);
	CHECK(AppTestAccess::screen(*run.app) == App::Screen::Home);
	// And should it ever get to the stream's screen without a stream, it doesn't stay there
	AppTestAccess::show(*run.app, App::Screen::Stream);
	run.step();
	CHECK(AppTestAccess::screen(*run.app) == App::Screen::Home);
}

TEST(app_with_nothing_but_a_controller)
{
	AppRun run(nullptr, true);
	if(run.app && !run.pad)
	{
		std::printf("    skipped: no virtual controller on this system (%s)\n", SDL_GetError());
		return;
	}
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	const uint32_t circle = CHIAKI_CONTROLLER_BUTTON_MOON, cross = CHIAKI_CONTROLLER_BUTTON_CROSS;
	// The very first press of Cross on the home screen connects
	run.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
	run.button(SDL_GAMEPAD_BUTTON_SOUTH, false);
	CHECK(AppTestAccess::screen(app) == App::Screen::Connecting);
	CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
	StreamSession *session = AppTestAccess::session(app);
	if(!session)
		return;
	StreamSessionTestAccess::on_its_own(*session);
	run.step(200);
	StreamSessionTestAccess::connected(*session);
	run.step();
	CHECK(AppTestAccess::screen(app) == App::Screen::Stream);

	// In the game a button is a button
	run.button(SDL_GAMEPAD_BUTTON_EAST, true);
	CHECK_EQ(StreamSessionTestAccess::sent(*session).buttons, circle);
	run.button(SDL_GAMEPAD_BUTTON_EAST, false);
	CHECK_EQ(StreamSessionTestAccess::sent(*session).buttons, 0u);

	const int chord[] = {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK};
	auto open_menu = [&] {
		for(bool down : {true, false})
			for(int b : chord)
				run.button(b, down);
		CHECK(AppTestAccess::menu(app));
	};
	// Circle closes the menu, and the game sees nothing of it until it is pressed again
	open_menu();
	run.button(SDL_GAMEPAD_BUTTON_EAST, true);
	CHECK(!AppTestAccess::menu(app));
	CHECK_EQ(StreamSessionTestAccess::sent(*session).buttons, 0u);
	run.button(SDL_GAMEPAD_BUTTON_NORTH, true); // another one meanwhile is for the game
	CHECK_EQ(StreamSessionTestAccess::sent(*session).buttons, (uint32_t)CHIAKI_CONTROLLER_BUTTON_PYRAMID);
	run.button(SDL_GAMEPAD_BUTTON_NORTH, false);
	run.button(SDL_GAMEPAD_BUTTON_EAST, false);
	run.button(SDL_GAMEPAD_BUTTON_EAST, true);
	CHECK_EQ(StreamSessionTestAccess::sent(*session).buttons, circle);
	run.button(SDL_GAMEPAD_BUTTON_EAST, false);
	// "Back to the game" is selected when the menu opens: one press of Cross is enough
	open_menu();
	run.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
	run.button(SDL_GAMEPAD_BUTTON_SOUTH, false);
	CHECK(!AppTestAccess::menu(app));
	CHECK_EQ(StreamSessionTestAccess::sent(*session).buttons & cross, 0u);

	// Holding a direction keeps drawing, so that the selection can move on by itself
	AppTestAccess::cancel(app);
	StreamSessionTestAccess::quit(*session, CHIAKI_QUIT_REASON_STOPPED);
	CHECK(run_until(app, 15000, [&] { return AppTestAccess::session(app) == nullptr; }));
	AppTestAccess::show(app, App::Screen::Settings);
	run.step(300);
	int before = AppTestAccess::frames_drawn(app);
	SDL_SetJoystickVirtualButton(run.pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN, true);
	CHECK(run_until(app, 10000, [&] { return AppTestAccess::frames_drawn(app) - before >= 20; }));
	run.button(SDL_GAMEPAD_BUTTON_DPAD_DOWN, false);
	run.step(200);
	before = AppTestAccess::frames_drawn(app);
	run.step(300);
	CHECK(AppTestAccess::frames_drawn(app) - before <= 3);
}

TEST(app_sends_a_press_while_the_picture_waits_for_the_display)
{
	AppRun run(nullptr, true);
	if(run.app && !run.pad)
	{
		std::printf("    skipped: no virtual controller on this system (%s)\n", SDL_GetError());
		return;
	}
	CHECK(run.ok);
	StreamSession *session = run.ok ? run.stream() : nullptr;
	CHECK(session != nullptr);
	if(!session)
		return;
	if(!InputThread::supported())
	{
		CHECK(!StreamSessionTestAccess::reads_controllers_aside(*session));
		return;
	}
	CHECK(StreamSessionTestAccess::reads_controllers_aside(*session));
	// How long until a press is on its way while this thread, which draws, does nothing at all
	auto wait_for = [&](uint32_t buttons) {
		const Uint64 from = SDL_GetTicksNS();
		while(StreamSessionTestAccess::sent(*session).buttons != buttons && SDL_GetTicksNS() - from < 1000 * SDL_NS_PER_MS)
			SDL_DelayNS(100 * SDL_NS_PER_US);
		return (double)(SDL_GetTicksNS() - from) / 1e6;
	};
	double worst = 0, sum = 0;
	const int presses = 40;
	for(int i = 0; i < presses; i++)
	{
		const bool down = i % 2 == 0;
		SDL_SetJoystickVirtualButton(run.pad, SDL_GAMEPAD_BUTTON_SOUTH, down);
		const double took = wait_for(down ? (uint32_t)CHIAKI_CONTROLLER_BUTTON_CROSS : 0u);
		worst = std::max(worst, took);
		sum += took;
		SDL_Delay(1 + i % 3);
	}
	std::printf("    a press was sent after %.1f ms on average, %.1f ms at worst\n", sum / presses, worst);
	CHECK(sum / presses < 50); // this machine may be busy with other things
	CHECK(worst < 1000);

	// Keys held on the keyboard stay held when a controller moves
	run.key(SDL_SCANCODE_RETURN, true);
	run.step();
	const uint32_t enter = StreamSessionTestAccess::sent(*session).buttons;
	CHECK(enter != 0);
	SDL_SetJoystickVirtualButton(run.pad, SDL_GAMEPAD_BUTTON_NORTH, true);
	wait_for(enter | CHIAKI_CONTROLLER_BUTTON_PYRAMID);
	CHECK_EQ(StreamSessionTestAccess::sent(*session).buttons, enter | (uint32_t)CHIAKI_CONTROLLER_BUTTON_PYRAMID);
	run.key(SDL_SCANCODE_RETURN, false);
	run.step();
	CHECK_EQ(StreamSessionTestAccess::sent(*session).buttons, (uint32_t)CHIAKI_CONTROLLER_BUTTON_PYRAMID);

	// Behind the menu nothing gets through, on this thread or the other
	AppTestAccess::menu(*run.app) = true;
	run.step();
	CHECK_EQ(StreamSessionTestAccess::sent(*session).buttons, 0u);
	SDL_SetJoystickVirtualButton(run.pad, SDL_GAMEPAD_BUTTON_WEST, true);
	SDL_Delay(30);
	CHECK_EQ(StreamSessionTestAccess::sent(*session).buttons, 0u);
	SDL_SetJoystickVirtualButton(run.pad, SDL_GAMEPAD_BUTTON_WEST, false);
	SDL_SetJoystickVirtualButton(run.pad, SDL_GAMEPAD_BUTTON_NORTH, false);
	run.step();
	AppTestAccess::menu(*run.app) = false;
	run.step();

	// Turned off, the drawing thread does it all, as it does on other systems
	run.app->settings.fast_input = false;
	AppTestAccess::apply_settings(*run.app);
	CHECK(!StreamSessionTestAccess::reads_controllers_aside(*session));
	run.button(SDL_GAMEPAD_BUTTON_EAST, true);
	CHECK_EQ(StreamSessionTestAccess::sent(*session).buttons, (uint32_t)CHIAKI_CONTROLLER_BUTTON_MOON);
	run.button(SDL_GAMEPAD_BUTTON_EAST, false);
	run.app->settings.fast_input = true;
	AppTestAccess::apply_settings(*run.app);
	CHECK(StreamSessionTestAccess::reads_controllers_aside(*session));
	// It ends with the stream
	StreamSessionTestAccess::quit(*session);
	CHECK(!StreamSessionTestAccess::reads_controllers_aside(*session));
}

TEST(app_goes_on_when_connecting_is_cancelled)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	const ConsoleEntry *console = AppTestAccess::console(app, "Test PS5");
	CHECK(console != nullptr);
	if(!console)
		return;
	AppTestAccess::connect(app, *console);
	CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
	StreamSession *session = AppTestAccess::session(app);
	if(!session)
		return;
	StreamSessionTestAccess::on_its_own(*session);
	std::atomic<bool> over{false};
	std::thread busy = StreamSessionTestAccess::busy_until(*session, over);
	// Would the app wait for it, it would do so for good
	std::thread rescue([&over] {
		for(int i = 0; i < 2000 && !over; i++)
			SDL_Delay(10);
		CHECK(over);
		over = true;
	});
	AppTestAccess::cancel(app);
	run.step(100);
	// Even when the session is given up while the streaming core is still at it
	AppTestAccess::end(app);
	run.step(100);
	over = true;
	busy.join();
	rescue.join();
	CHECK(run_until(app, 10000, [&] { return !AppTestAccess::taking_down(app); }));
}

TEST(app_keeps_recovered_settings)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	run.app->shutdown();
	// The file is damaged. The next start takes the copy from the start before, and writes it
	// down right away: if that one is ended the hard way, the pairing would be gone otherwise.
	Settings good;
	CHECK(good.load(run.path));
	CHECK(good.save(run.path + ".bak"));
	CHECK(SDL_SaveFile(run.path.c_str(), "{\"version\":", 11));
	run.app = std::make_unique<App>();
	const char *args[] = {"farplay", "--settings", run.path.c_str(), "--size", "800x600"};
	CHECK(run.app->init(5, (char **)args));
	Settings after;
	CHECK(after.load(run.path));
	CHECK_EQ(after.registered_hosts.size(), (size_t)1);
	SDL_RemovePath((run.path + ".damaged").c_str());
}

TEST(app_menu_listens_the_second_time)
{
	AppRun run(nullptr, true);
	CHECK(run.ok);
	StreamSession *session = run.ok ? run.stream() : nullptr;
	CHECK(session != nullptr);
	if(!session)
		return;
	App &app = *run.app;
	// Enter closes the menu when it goes down and comes up in the game. That must not make
	// the menu deaf to the next one.
	for(int i = 0; i < 3; i++)
	{
		run.tap(SDL_SCANCODE_F1);
		run.step(200);
		CHECK(AppTestAccess::menu(app));
		run.tap(SDL_SCANCODE_RETURN);
		run.step();
		CHECK(!AppTestAccess::menu(app));
	}
	// A controller that is switched on during the stream works in the menu as well
	SDL_CloseJoystick(run.pad);
	SDL_DetachVirtualJoystick(run.pad_id);
	run.step(200);
	SDL_VirtualJoystickDesc desc;
	SDL_INIT_INTERFACE(&desc);
	desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
	desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
	desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
	desc.name = "Farplay late controller";
	run.pad_id = SDL_AttachVirtualJoystick(&desc);
	run.pad = SDL_OpenJoystick(run.pad_id);
	CHECK(run.pad != nullptr);
	run.step(200);
	run.tap(SDL_SCANCODE_F1);
	run.step(200);
	CHECK(AppTestAccess::menu(app));
	SDL_SetJoystickVirtualButton(run.pad, SDL_GAMEPAD_BUTTON_SOUTH, true);
	run_until(app, 1000, [&] { return !AppTestAccess::menu(app); });
	SDL_SetJoystickVirtualButton(run.pad, SDL_GAMEPAD_BUTTON_SOUTH, false);
	CHECK(run_until(app, 5000, [&] { return !AppTestAccess::menu(app); }));
}

TEST(app_keys_during_a_stream)
{
	AppRun run([](Settings &s) {
		s.key_map[(int)SDL_SCANCODE_LCTRL] = PadInput::L2;
		s.key_map[(int)SDL_SCANCODE_S] = PadInput::Square;
		s.show_stats = false;
	});
	CHECK(run.ok);
	StreamSession *session = run.ok ? run.stream() : nullptr;
	CHECK(session != nullptr);
	if(!session)
		return;
	// Ctrl as a button of the game works, also together with other keys...
	run.key(SDL_SCANCODE_LCTRL, true, SDL_KMOD_LCTRL);
	run.step();
	CHECK_EQ((int)StreamSessionTestAccess::sent(*session).l2_state, 0xff);
	run.key(SDL_SCANCODE_S, true, SDL_KMOD_LCTRL);
	run.step();
	CHECK_EQ(StreamSessionTestAccess::sent(*session).buttons, (uint32_t)CHIAKI_CONTROLLER_BUTTON_BOX);
	CHECK(!run.app->settings.show_stats);
	run.key(SDL_SCANCODE_S, false, SDL_KMOD_LCTRL);
	run.key(SDL_SCANCODE_LCTRL, false);
	run.step();
	CHECK_EQ((int)StreamSessionTestAccess::sent(*session).l2_state, 0);
	// ...and the other Ctrl key is still there for shortcuts
	run.key(SDL_SCANCODE_RCTRL, true, SDL_KMOD_RCTRL);
	run.tap(SDL_SCANCODE_S, SDL_KMOD_RCTRL);
	run.key(SDL_SCANCODE_RCTRL, false);
	CHECK(run.app->settings.show_stats);
	run.step();
	CHECK_EQ(StreamSessionTestAccess::sent(*session).buttons, 0u);

	// Another resolution, while the list of consoles has lost the address (nobody looks for
	// consoles during a stream): the stream starts again all the same
	run.app->settings.registered_hosts[0].last_address.clear();
	AppTestAccess::forget_consoles(*run.app);
	run.step(200);
	AppTestAccess::set_resolution(*run.app, 540);
	StreamSessionTestAccess::quit(*session, CHIAKI_QUIT_REASON_STOPPED);
	run.step(400);
	CHECK(AppTestAccess::dialog(*run.app) == App::Dialog::None);
	CHECK(run_until(*run.app, 10000, [&] { return !AppTestAccess::pending(*run.app) && AppTestAccess::session(*run.app); }));
	CHECK(AppTestAccess::screen(*run.app) == App::Screen::Connecting);
}

TEST(app_mini_window_and_back)
{
	AppRun run([](Settings &s) { s.auto_reconnect = false; });
	CHECK(run.ok);
	StreamSession *session = run.ok ? run.stream() : nullptr;
	CHECK(session != nullptr);
	if(!session)
		return;
	App &app = *run.app;
	SDL_Window *window = AppTestAccess::window(app);
	int w = 0, h = 0, x = 0, y = 0;
	SDL_SetWindowSize(window, 900, 600);
	run.step(200);
	CHECK_EQ(app.settings.window_width, 900);

	run.tap(SDL_SCANCODE_F7);
	run.step(200);
	CHECK(AppTestAccess::mini(app));
	SDL_GetWindowSize(window, &w, &h);
	CHECK(w < 640 && h < 360);
	CHECK_NEAR((double)w / h, 16.0 / 9.0, 0.02);
	const char *driver = SDL_GetCurrentVideoDriver();
	if(driver && std::string(driver) != "dummy") // which knows nothing about other windows
		CHECK((SDL_GetWindowFlags(window) & SDL_WINDOW_ALWAYS_ON_TOP) != 0);
	// Pushed elsewhere and made a bit larger: remembered, apart from the normal window
	SDL_SetWindowSize(window, 512, 288);
	SDL_SetWindowPosition(window, 40, 60);
	run.step(200);
	CHECK_EQ(app.settings.mini_width, 512);
	CHECK_EQ(app.settings.mini_x, 40);
	CHECK_EQ(app.settings.mini_y, 60);
	CHECK_EQ(app.settings.window_width, 900);
	CHECK_EQ(app.settings.window_height, 600);
	// The menu needs more room
	run.tap(SDL_SCANCODE_F1);
	run.step(200);
	CHECK(AppTestAccess::menu(app));
	CHECK(!AppTestAccess::mini(app));
	SDL_GetWindowSize(window, &w, &h);
	CHECK_EQ(w, 900);
	CHECK_EQ(h, 600);
	CHECK((SDL_GetWindowFlags(window) & SDL_WINDOW_ALWAYS_ON_TOP) == 0);
	run.tap(SDL_SCANCODE_F1);

	// From full screen and back to it
	run.tap(SDL_SCANCODE_F11);
	run.step(300);
	CHECK((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0);
	run.tap(SDL_SCANCODE_F7);
	run.step(300);
	CHECK((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) == 0);
	SDL_GetWindowSize(window, &w, &h);
	CHECK_EQ(w, 512);
	run.tap(SDL_SCANCODE_F7);
	run.step(300);
	CHECK((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0);
	run.tap(SDL_SCANCODE_F11);
	run.step(300);
	SDL_GetWindowSize(window, &w, &h);
	CHECK_EQ(w, 900);

	// The same place again, and it survives the stream starting again
	run.tap(SDL_SCANCODE_F7);
	run.step(200);
	SDL_GetWindowSize(window, &w, &h);
	SDL_GetWindowPosition(window, &x, &y);
	CHECK_EQ(w, 512);
	CHECK_EQ(x, 40);
	CHECK_EQ(y, 60);
	AppTestAccess::set_resolution(app, 540);
	StreamSessionTestAccess::quit(*session, CHIAKI_QUIT_REASON_STOPPED);
	CHECK(run_until(app, 10000, [&] { return !AppTestAccess::pending(app) && AppTestAccess::session(app) && !AppTestAccess::session_going(app); }));
	CHECK(AppTestAccess::mini(app));
	session = AppTestAccess::session(app);
	CHECK(session != nullptr);
	if(!session)
		return;
	StreamSessionTestAccess::on_its_own(*session);
	run.step(200);
	StreamSessionTestAccess::connected(*session);
	run.step(200);
	CHECK(AppTestAccess::mini(app));

	// The end of the stream is the end of it
	StreamSessionTestAccess::quit(*session);
	CHECK(run_until(app, 15000, [&] { return AppTestAccess::session(app) == nullptr; }));
	run.step(200);
	CHECK(!AppTestAccess::mini(app));
	SDL_GetWindowSize(window, &w, &h);
	CHECK_EQ(w, 900);
	CHECK_EQ(h, 600);
	CHECK_EQ(app.settings.window_width, 900);
	AppTestAccess::close_dialog(app);
	// And without a stream there is none
	run.tap(SDL_SCANCODE_F7);
	CHECK(!AppTestAccess::mini(app));
}

TEST(app_says_when_there_is_a_newer_version)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	CHECK_EQ(AppTestAccess::newer(app), std::string());
	UpdateCheck found;
	found.state = UpdateCheck::State::Newer;
	found.version = "999.0.0";
	AppTestAccess::update_result(app, found, false);
	CHECK(AppTestAccess::toast_with(app, "Farplay 999.0.0 is available"));
	CHECK_EQ(AppTestAccess::newer(app), std::string("999.0.0"));
	run.step(100);
	// No answer changes nothing, and none being published takes it back
	AppTestAccess::update_result(app, UpdateCheck(), false);
	CHECK_EQ(AppTestAccess::newer(app), std::string("999.0.0"));
	UpdateCheck none;
	none.state = UpdateCheck::State::NothingPublished;
	AppTestAccess::update_result(app, none, false);
	CHECK_EQ(AppTestAccess::newer(app), std::string());
	// One that was installed in the meantime isn't new any more
	app.settings.update_version = "0.0.1";
	CHECK_EQ(AppTestAccess::newer(app), std::string());
}

TEST(app_offers_a_lower_resolution_when_the_connection_stays_bad)
{
	AppRun run([](Settings &s) { s.video_local.resolution = s.video_remote.resolution = 1080; });
	CHECK(run.ok);
	StreamSession *session = run.ok ? run.stream() : nullptr;
	CHECK(session != nullptr);
	if(!session)
		return;
	App &app = *run.app;
	// Lets the running session end and the next one, if one is waiting, begin
	auto next = [&]() -> StreamSession * {
		StreamSessionTestAccess::quit(*AppTestAccess::session(app), CHIAKI_QUIT_REASON_STOPPED);
		if(!run_until(app, 10000, [&] { return !AppTestAccess::pending(app) && AppTestAccess::session(app) && !AppTestAccess::session_going(app); }))
			return nullptr;
		StreamSession *s = AppTestAccess::session(app);
		StreamSessionTestAccess::on_its_own(*s);
		run.step(200);
		StreamSessionTestAccess::connected(*s);
		run.step();
		return s;
	};
	CHECK_EQ(session->params().video.resolution, 1080);
	{
		// What a stream showed the connection to carry decides about the next one
		const Settings before = app.settings;
		// The console of the tests isn't at an address of a home network
		CHECK_EQ(session->params().video.bitrate, 12000); // automatic, nothing learned yet
		AppTestAccess::settle(app, 600, 0);
		CHECK_EQ(AppTestAccess::next_video(app).bitrate, 12000); // steady, but hardly anything came in
		AppTestAccess::settle(app, 600, 100);
		CHECK_EQ(AppTestAccess::next_video(app).bitrate, 9000);
		CHECK_EQ(AppTestAccess::next_video(app).resolution, 1080);
		// With the resolution adjusted as well, the bitrate still goes first
		app.settings.auto_quality = true;
		AppTestAccess::settle(app, 600, 100);
		CHECK_EQ(app.settings.auto_step_remote, 0);
		// One chosen by hand is left alone, and then it is the resolution's turn
		app.settings.video_remote.bitrate = 20000;
		AppTestAccess::settle(app, 600, 100);
		CHECK_EQ(app.settings.auto_step_remote, 1);
		CHECK_EQ(app.settings.learned_bitrate_remote.of(1080), 9000);
		app.settings = before;
	}
	// A bad moment is nothing yet
	AppTestAccess::seconds(app, 7, true);
	AppTestAccess::seconds(app, 40, false);
	CHECK_EQ(AppTestAccess::offer(app), 0);
	run.tap(SDL_SCANCODE_F8);
	CHECK(!AppTestAccess::pending(app));
	// Ten bad seconds are, and F8 takes the offer
	AppTestAccess::seconds(app, 10, true);
	CHECK_EQ(AppTestAccess::offer(app), 720);
	CHECK(AppTestAccess::offer_shown(app));
	run.step(300);
	const SDL_FRect box = AppTestAccess::offer_rect(app);
	CHECK(box.w > 100 && box.h > 20 && box.x >= 0 && box.y >= 0 && box.x + box.w <= 800 && box.y + box.h <= 600);
	run.tap(SDL_SCANCODE_F8);
	CHECK(AppTestAccess::pending(app));
	session = next();
	CHECK(session != nullptr);
	if(!session)
		return;
	CHECK_EQ(session->params().video.resolution, 720);
	CHECK_EQ(app.settings.video_local.resolution, 1080); // the user's own choice stays
	CHECK_EQ(app.settings.auto_step_local, 0);
	CHECK_EQ(AppTestAccess::offer(app), 0);
	// Not again right away
	AppTestAccess::seconds(app, 30, true);
	CHECK_EQ(AppTestAccess::offer(app), 0);

	// Allowed to do it by itself: first it waits whether the last step was enough
	app.settings.bad_connection = BadConnection::Lower;
	AppTestAccess::seconds(app, 1, true);
	CHECK(!AppTestAccess::pending(app));
	AppTestAccess::forget_lowering(app);
	AppTestAccess::seconds(app, 1, true);
	CHECK(AppTestAccess::pending(app));
	CHECK(AppTestAccess::toast_with(app, "goes on at 540p"));
	session = next();
	CHECK(session != nullptr);
	if(!session)
		return;
	CHECK_EQ(session->params().video.resolution, 540);

	// Over the internet it asks even then, and getting better takes the offer back
	StreamSessionTestAccess::through_psn(*session);
	AppTestAccess::forget_lowering(app);
	AppTestAccess::seconds(app, 12, true);
	CHECK(!AppTestAccess::pending(app));
	CHECK_EQ(AppTestAccess::offer(app), 360);
	AppTestAccess::seconds(app, 61, false);
	CHECK_EQ(AppTestAccess::offer(app), 0);
	StreamSessionTestAccess::through_psn(*session, false);

	// Back at the consoles, the next stream gets another chance
	StreamSessionTestAccess::quit(*session);
	CHECK(run_until(app, 15000, [&] { return AppTestAccess::session(app) == nullptr; }));
	AppTestAccess::close_dialog(app);
	run.step(300);
	CHECK(AppTestAccess::screen(app) == App::Screen::Home);
	// The search for consoles rested during the stream
	CHECK(run_until(app, 15000, [&] { return AppTestAccess::console(app, "Test PS5") != nullptr; }));
	session = run.stream();
	CHECK(session != nullptr);
	if(!session)
		return;
	CHECK_EQ(session->params().video.resolution, 1080);
	// Nothing means nothing
	app.settings.bad_connection = BadConnection::Nothing;
	AppTestAccess::forget_lowering(app);
	AppTestAccess::seconds(app, 30, true);
	CHECK(!AppTestAccess::pending(app));
	CHECK_EQ(AppTestAccess::offer(app), 0);
}

TEST(app_recording_goes_on_after_a_reconnect)
{
	auto stream = encode_test_stream(false, 30, true);
	if(stream.empty())
	{
		std::printf("    skipped: this FFmpeg has no software H.264 encoder\n");
		return;
	}
	AppRun run([](Settings &s) {
		s.auto_reconnect = true;
		for(VideoSettings *video : {&s.video_local, &s.video_remote})
			video->codec = CHIAKI_CODEC_H264;
	});
	CHECK(run.ok);
	StreamSession *session = run.ok ? run.stream() : nullptr;
	CHECK(session != nullptr);
	if(!session)
		return;
	App &app = *run.app;
	auto play = [&](StreamSession &s, size_t count) {
		for(size_t i = 0; i < count; i++)
		{
			StreamSessionTestAccess::video(s, stream[i]);
			run_for(app, SDL_GetTicks() + 33);
		}
	};
	play(*session, 5);
	run.tap(SDL_SCANCODE_F10);
	CHECK(session->recording());
	// A recording begins at a full picture, which here is the first one
	play(*session, 15);
	// The connection breaks off. The session is one that ends in the background.
	StreamSessionTestAccess::through_psn(*session);
	StreamSessionTestAccess::quit(*session, CHIAKI_QUIT_REASON_STREAM_CONNECTION_UNKNOWN);
	CHECK(AppTestAccess::pending(app));
	std::string file;
	CHECK(AppTestAccess::toast_with(app, "Recording saved to ", &file));
	run_until(app, 2000, [&] { return AppTestAccess::session(app) == nullptr || !AppTestAccess::session_going(app); });
	// The next one would go through the account, which nobody is signed in to here
	CHECK(run_until(app, 15000, [&] { return !AppTestAccess::ending(app); }));
	AppTestAccess::close_dialog(app);
	if(!file.empty())
		SDL_RemovePath(file.c_str());

	// Once more, with a session that can be started again
	session = AppTestAccess::session(app) ? AppTestAccess::session(app) : run.stream();
	CHECK(session != nullptr);
	if(!session)
		return;
	StreamSessionTestAccess::on_its_own(*session);
	if(!session->connected())
		StreamSessionTestAccess::connected(*session);
	play(*session, 5);
	if(!session->recording())
		run.tap(SDL_SCANCODE_F10);
	CHECK(session->recording());
	play(*session, 15);
	AppTestAccess::set_resolution(app, 540);
	StreamSessionTestAccess::quit(*session, CHIAKI_QUIT_REASON_STOPPED);
	file.clear();
	CHECK(AppTestAccess::toast_with(app, "Recording saved to ", &file));
	CHECK(run_until(app, 10000, [&] { return !AppTestAccess::pending(app) && AppTestAccess::session(app); }));
	session = AppTestAccess::session(app);
	if(session)
	{
		StreamSessionTestAccess::on_its_own(*session);
		StreamSessionTestAccess::connected(*session);
		run.step();
		CHECK(!session->recording()); // not before there is something to record
		play(*session, 20);
		CHECK(session->recording());
		std::string second;
		run.tap(SDL_SCANCODE_F10);
		CHECK(run_until(app, 5000, [&] {
			std::string rest;
			if(AppTestAccess::toast_with(app, "Recording saved to ", &rest) && rest != file)
				second = rest;
			return !session->recording();
		}));
		run.step(300);
		StreamSessionTestAccess::quit(*session, CHIAKI_QUIT_REASON_STOPPED);
		run.step();
		if(!second.empty())
			SDL_RemovePath(second.c_str());
	}
	if(!file.empty())
		SDL_RemovePath(file.c_str());
}

TEST(app_alt_enter_is_only_the_full_screen)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	run.tap(SDL_SCANCODE_DOWN); // something is selected
	run.key(SDL_SCANCODE_LALT, true, SDL_KMOD_LALT);
	run.tap(SDL_SCANCODE_RETURN, SDL_KMOD_LALT);
	run.key(SDL_SCANCODE_LALT, false);
	run.step();
	CHECK(AppTestAccess::screen(*run.app) == App::Screen::Home);
	CHECK(AppTestAccess::dialog(*run.app) == App::Dialog::None);
	CHECK(AppTestAccess::session(*run.app) == nullptr);
	// By itself, Enter does press it
	run.tap(SDL_SCANCODE_RETURN);
	CHECK(AppTestAccess::screen(*run.app) != App::Screen::Home || AppTestAccess::dialog(*run.app) != App::Dialog::None);
}

TEST(app_closing_the_window_during_a_stream)
{
	auto close_window = [](AppRun &run) {
		int count = 0;
		SDL_Window **windows = SDL_GetWindows(&count);
		SDL_Event e{};
		e.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
		e.window.windowID = count > 0 ? SDL_GetWindowID(windows[0]) : 0;
		SDL_free(windows);
		run.app->handle_event(e);
	};
	AppRun run([](Settings &s) { s.disconnect_action = DisconnectAction::Ask; });
	CHECK(run.ok);
	StreamSession *session = run.ok ? run.stream() : nullptr;
	CHECK(session != nullptr);
	if(!session)
		return;
	run.step(1300); // long enough for a report
	// Asked first, as the setting says
	close_window(run);
	CHECK(run.app->iterate());
	CHECK(AppTestAccess::menu(*run.app));
	// Back to the game: nothing is closed later on either
	run.tap(SDL_SCANCODE_ESCAPE);
	CHECK(!AppTestAccess::menu(*run.app));
	run.step();
	close_window(run);
	CHECK(run.app->iterate());
	// Closing it again while it asks ends the app
	close_window(run);
	CHECK(!run.app->iterate());
	// and the report of that stream is there
	run.app->shutdown();
	CHECK(AppTestAccess::report_text(*run.app).find("Farplay stream report") == 0);
	if(!AppTestAccess::report_path(*run.app).empty())
		SDL_RemovePath(AppTestAccess::report_path(*run.app).c_str());
}

TEST(app_leaves_unchanged_settings_alone)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	run.step(1200); // whatever the start itself changed has been saved
	run.app->save_settings();
	// Meanwhile another Farplay paired with a second console
	Settings other;
	CHECK(other.load(run.path));
	RegisteredHost second = other.registered_hosts[0];
	second.mac[5] = 0x77;
	second.nickname = "Second";
	other.registered_hosts.push_back(second);
	CHECK(other.save(run.path));
	run.app->shutdown();
	Settings after;
	CHECK(after.load(run.path));
	CHECK_EQ(after.registered_hosts.size(), (size_t)2);
}

TEST(app_signing_out_answers_everyone_who_waits)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	int refused = 0;
	for(int i = 0; i < 2; i++)
		AppTestAccess::set_psn(*run.app, [&](bool ok) { refused += !ok; });
	AppTestAccess::sign_out(*run.app);
	CHECK_EQ(refused, 2);
	CHECK_EQ(AppTestAccess::psn_waiting(*run.app), (size_t)0);
}

TEST(app_survives_a_graphics_reset)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	const std::string before = pref_path() + "farplay-test-before.bmp", after = pref_path() + "farplay-test-after.bmp";
	run.step(300);
	AppTestAccess::redraw(*run.app);
	run.step(100);
	AppTestAccess::save_png(*run.app, before);
	AppTestAccess::graphics_reset(*run.app);
	run.step(300);
	AppTestAccess::redraw(*run.app);
	run.step(100);
	AppTestAccess::save_png(*run.app, after);
	size_t a_size = 0, b_size = 0;
	void *a = SDL_LoadFile(before.c_str(), &a_size), *b = SDL_LoadFile(after.c_str(), &b_size);
	CHECK(a && b && a_size > 1000);
	// The same picture, letters included
	CHECK(a && b && a_size == b_size && std::memcmp(a, b, a_size) == 0);
	SDL_free(a);
	SDL_free(b);
	SDL_RemovePath(before.c_str());
	SDL_RemovePath(after.c_str());
}
