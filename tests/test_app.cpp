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

namespace fp {

// The door the app leaves open for tests
struct AppTestAccess
{
	static StreamSession *session(App &app) { return app.session_.get(); }
	static bool session_going(App &app) { return app.pending_session_delete_; }
	static bool pending(App &app) { return app.pending_connect_.active; }
	static App::Screen screen(App &app) { return app.screen_; }
	static App::Dialog dialog(App &app) { return app.dialog_; }
	static void close_dialog(App &app) { app.close_dialog(); }
	static int attempts(App &app) { return app.flow_.attempts; }
	static bool controller_only(App &app) { return app.flow_.controller_only; }
	static void cancel(App &app) { app.cancel_connect(); }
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
