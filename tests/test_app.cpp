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
	static StreamSession *session(App &app) { return app.session_.get(); }
	static bool session_going(App &app) { return app.pending_session_delete_; }
	static bool pending(App &app) { return app.pending_connect_.active; }
	static App::Screen screen(App &app) { return app.screen_; }
	static App::Dialog dialog(App &app) { return app.dialog_; }
	static void close_dialog(App &app) { app.close_dialog(); }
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
