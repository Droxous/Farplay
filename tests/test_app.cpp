// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// The whole app, without a screen, against a console that only exists as a discovery
// answer: what happens around a session that ends.

#include "test.h"

#include "app.h"
#include "main_queue.h"
#include "report_files.h"
#include "stream_session.h"
#include "ui.h"
#include "util.h"

#include <SDL3/SDL.h>
#include <imgui_internal.h>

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
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <set>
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
	// As if the console hadn't confirmed that many of the messages sent to it
	static void unanswered(StreamSession &session, size_t count) { session.session_.stream_connection.takion.send_buffer.packets_count = count; }
	static void patience(StreamSession &session, uint64_t ms) { session.silence_watch_.start(SDL_GetTicks(), ms); }
	static bool gave_up(StreamSession &session) { return session.lost_; }
	// As if the network never got through to the console
	static void unreached(StreamSession &session) { session.session_.connect_info.host_addrinfo_selected = nullptr; }
	// As if it were still looking for a way through PlayStation Network, and the core said this
	static void path_says(StreamSession &session, const char *text)
	{
		session.path_log_.level_mask = CHIAKI_LOG_ALL;
		session.session_started_ = false;
		StreamSession::path_log_cb(CHIAKI_LOG_ERROR, text, &session);
		run_main_queue();
		session.session_started_ = true;
	}
	static void core_says(StreamSession &session, const char *text) { chiaki_log(&session.core_log_, CHIAKI_LOG_ERROR, "%s", text); }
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
	static bool patient(App &app) { return app.flow_.patient; }
	static int tries(App &app) { return app.flow_.tries; }
	static bool failed(App &app) { return app.failure_.active; }
	static bool offers_pairing(App &app) { return app.failure_.help == App::ConnectHelp::PairAgain; }
	static bool offers_nothing(App &app) { return app.failure_.help == App::ConnectHelp::None; }
	static void dismiss(App &app) { app.dismiss_connect_failure(); }
	static void retry(App &app, bool harder = false) { app.retry_after_failure(harder); }
	static bool harder(App &app) { return app.try_harder_; }
	static void try_harder(App &app) { app.try_harder_ = true; }
	static const std::string &failure(App &app) { return app.failure_.text; }
	static std::string &on_start(App &app) { return app.auto_connect_; }
	// As if it had been cancelled long ago and something still held it up
	static void cancelled_long_ago(App &app)
	{
		app.flow_.phase = App::ConnectPhase::Retrying;
		app.flow_.cancel_ms = SDL_GetTicks() - 60000;
	}
	// As if PlayStation Network was being asked about the sign-in
	static void signing_in(App &app)
	{
		app.open_dialog(App::Dialog::PsnLogin);
		app.psn_login_.busy = true;
	}
	static bool still_signing_in(App &app) { return app.psn_login_.busy; }
	static bool sign_in_says(App &app) { return !app.psn_login_.error.empty(); }
	static bool nobody_answered(App &app) { return app.flow_.step == App::ConnectStep::Look; }
	static bool psn(App &app) { return app.flow_.psn; }
	static bool retrying(App &app) { return app.flow_.phase == App::ConnectPhase::Retrying; }
	static bool looking_up(App &app) { return app.flow_.phase == App::ConnectPhase::LookingUp; }
	static const std::string &found_at(App &app) { return app.flow_.address; }
	static bool local(App &app) { return app.stream_is_local_; }
	// As if it had been looked for at home and not been found, so that it is tried over the internet
	static void on_the_internet(App &app)
	{
		app.flow_.psn = true;
		app.flow_.phase = App::ConnectPhase::Retrying;
		app.flow_.phase_started_ms = SDL_GetTicks();
		app.flow_.retry_wait_ms = 0;
	}
	static void through_psn(App &app) { app.flow_.psn = true; }
	static bool forced(App &app) { return app.flow_.psn_forced; }
	static bool asks_for_a_token(App &app) { return app.flow_.phase == App::ConnectPhase::RefreshingToken; }
	// As if the stream had run for a while, over the internet or not
	static void has_streamed(App &app, bool local = true)
	{
		app.stream_connected_ms_ = SDL_GetTicks();
		app.stream_is_local_ = local;
	}
	static void ask_for_the_internet(App &app, const ConsoleEntry &console) { app.connect_to(ConsoleEntry(console), true); }
	// The time for trying again is over, and the last try failed for want of a token
	static void fail_over_the_internet(App &app)
	{
		app.flow_.started_ms -= 70000;
		token_answer(app, false);
	}
	static void token_answer(App &app, bool ok)
	{
		auto waiters = std::move(app.psn_token_waiters_);
		app.psn_token_waiters_.clear();
		app.psn_token_waiters_.push_back([](bool) {}); // nothing is ever asked of PlayStation Network
		for(auto &waiter : waiters)
			waiter(ok);
	}
	static Uint64 searching_for(App &app) { return SDL_GetTicks() - app.discovery_started_ms_; }
	static bool answers_at_home(App &app, const std::string &name)
	{
		for(const ConsoleEntry &c : app.consoles_)
			if(c.name == name)
				return c.discovered;
		return false;
	}
	static void type_account(App &app, const char *id) { SDL_strlcpy(app.pair_.account_id, id, sizeof(app.pair_.account_id)); }
	static void connect_patiently(App &app, const ConsoleEntry &console) { app.connect_to(console, false, false, true); }
	static void pair(App &app, const ConsoleEntry &console) { app.begin_pairing(console); }
	static void enter_code(App &app, const char *code)
	{
		SDL_strlcpy(app.pair_.pin, code, sizeof(app.pair_.pin));
		app.start_pairing();
	}
	static bool pairing(App &app) { return app.pair_.busy; }
	static const std::string &pairing_says(App &app) { return app.pair_.error; }
	// The console says goodbye, as it does when it is turned off
	static void console_leaves(App &app, bool on_our_request)
	{
		app.toasts_.clear();
		app.session_connected_once_ = true;
		app.screen_ = App::Screen::Stream;
		app.flow_cancelled_ = on_our_request;
		app.on_session_quit(CHIAKI_QUIT_REASON_STREAM_CONNECTION_REMOTE_SHUTDOWN, "Server shutting down", false);
	}
	static void toast(App &app, const std::string &text) { app.toast(text); }
	// As if the device had slept since the last turn of the loop
	static void sleep_for(App &app, int seconds) { app.last_turn_s_ -= seconds; }
	static bool shows(App &app, const char *start)
	{
		for(const auto &t : app.toasts_)
			if(t.text.compare(0, strlen(start), start) == 0)
				return true;
		return false;
	}
	static bool network_failed(App &app) { return app.failure_.active && app.failure_.network; }
	// The account never answered which consoles it has
	static void no_answer_from_the_account(App &app)
	{
		app.psn_listed_ = false;
		app.psn_devices_error_ = "timeout";
	}
	static void find_as_known(App &app, const ConsoleEntry &before) { app.flow_.console = app.as_known_now(before); }
	static const ConsoleEntry &tried(App &app) { return app.flow_.console; }
	static std::string pin(App &app) { return app.pair_.pin; }
	static void add_by_address(App &app) { app.open_dialog(App::Dialog::ManualHost); }
	static void flow_console(App &app, const ConsoleEntry &console) { app.flow_.console = console; }
	static void open_page(App &app, int page)
	{
		app.open_settings(page);
	}
	static unsigned selected(App &) { return ImGui::GetCurrentContext()->NavId; }
	static bool in_page_list(App &)
	{
		const ImGuiWindow *window = ImGui::GetCurrentContext()->NavWindow;
		return window && strstr(window->Name, "/nav_") != nullptr;
	}
	static void remember(App &app, double seconds)
	{
		StreamReport report;
		StreamReport::Summary summary;
		summary.seconds = seconds;
		summary.arrived = 1000;
		app.remember_stream(report, summary);
	}
	static StreamHistory &history(App &app) { return app.history(); }
	static bool &help_column(App &) { return ui::g_help_column; }
	static std::string words(App &app) { return app.message_title_ + "\n" + app.message_text_; }
	static bool leads_on(App &app) { return (bool)app.after_psn_login_; }
	static void agree(App &app) { auto then = app.confirm_action_; app.close_dialog(); then(); }
	static bool axis(App &app, SDL_JoystickID which, SDL_GamepadAxis axis, Sint16 value)
	{
		SDL_GamepadAxisEvent event = {};
		event.which = which;
		event.axis = (Uint8)axis;
		event.value = value;
		return app.axis_matters(event);
	}
	// The name of the one on the big card, of these
	static std::string main_of(App &app, const std::vector<ConsoleEntry> &consoles)
	{
		const std::vector<ConsoleEntry> own = app.consoles_;
		app.consoles_ = consoles;
		app.main_key_.clear();
		const std::string name = app.consoles_[app.main_console()].name;
		app.consoles_ = own;
		app.main_key_.clear();
		return name;
	}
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
					if(n < 4 || muted_ || std::strncmp(buf, "SRCH", 4) != 0)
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
		// As if it were off, or out of reach
		void mute(bool on) { muted_ = on; }

	private:
		test_socket sock_ = TEST_BAD_SOCKET;
		std::atomic<bool> stop_{false}, muted_{false};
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
			CHECK(AppTestAccess::failed(app));
			CHECK(AppTestAccess::screen(app) == App::Screen::Connecting);
			CHECK(AppTestAccess::dialog(app) == App::Dialog::None);
			AppTestAccess::dismiss(app);
			CHECK(AppTestAccess::screen(app) == App::Screen::Home);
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

	// Afterwards the console is selected again: one press of Cross and it goes on
	AppTestAccess::try_harder(app);
	StreamSessionTestAccess::quit(*session, CHIAKI_QUIT_REASON_STOPPED);
	CHECK(run_until(app, 15000, [&] { return AppTestAccess::session(app) == nullptr; }));
	run.step(200);
	CHECK(AppTestAccess::screen(app) == App::Screen::Home);
	CHECK(!AppTestAccess::harder(app)); // that was for the one connection
	run.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
	run.button(SDL_GAMEPAD_BUTTON_SOUTH, false);
	CHECK(AppTestAccess::screen(app) == App::Screen::Connecting);
	CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
	session = AppTestAccess::session(app);
	if(!session)
		return;
	StreamSessionTestAccess::on_its_own(*session);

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
		s.stats = StatsView::Off;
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
	CHECK(run.app->settings.stats == StatsView::Off);
	run.key(SDL_SCANCODE_S, false, SDL_KMOD_LCTRL);
	run.key(SDL_SCANCODE_LCTRL, false);
	run.step();
	CHECK_EQ((int)StreamSessionTestAccess::sent(*session).l2_state, 0);
	// ...and the other Ctrl key is still there for shortcuts
	run.key(SDL_SCANCODE_RCTRL, true, SDL_KMOD_RCTRL);
	run.tap(SDL_SCANCODE_S, SDL_KMOD_RCTRL);
	run.key(SDL_SCANCODE_RCTRL, false);
	CHECK(run.app->settings.stats != StatsView::Off);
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

// Square does nothing in the lists, so it mustn't take the selection away either
TEST(app_square_leaves_the_selection_alone)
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
	run.button(SDL_GAMEPAD_BUTTON_WEST, true);
	run.button(SDL_GAMEPAD_BUTTON_WEST, false);
	run.step(100);
	run.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
	run.button(SDL_GAMEPAD_BUTTON_SOUTH, false);
	CHECK(AppTestAccess::screen(*run.app) == App::Screen::Connecting);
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

TEST(app_brings_together_what_two_of_it_changed)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	run.step(1200);
	run.app->save_settings();
	Settings other;
	CHECK(other.load(run.path));
	RegisteredHost second = other.registered_hosts[0];
	second.mac[5] = 0x77;
	second.nickname = "Second";
	other.registered_hosts.push_back(second);
	CHECK(other.save(run.path));
	// This one changes something else, which it used to write over the other's console
	run.app->settings.volume = 33;
	run.app->save_settings();
	Settings after;
	CHECK(after.load(run.path));
	CHECK_EQ(after.registered_hosts.size(), (size_t)2);
	CHECK_EQ(after.volume, 33);
	CHECK_EQ(run.app->settings.registered_hosts.size(), (size_t)2);
	// Forgetting one is not undone by that
	auto &hosts = run.app->settings.registered_hosts;
	hosts.erase(hosts.begin());
	run.app->save_settings();
	CHECK(after.load(run.path));
	CHECK_EQ(after.registered_hosts.size(), (size_t)1);
	CHECK_EQ(after.registered_hosts[0].nickname, std::string("Second"));
}

TEST(app_notices_when_the_connection_is_gone)
{
	AppRun run([](Settings &s) { s.auto_reconnect = true; });
	CHECK(run.ok);
	StreamSession *session = run.ok ? run.stream() : nullptr;
	CHECK(session != nullptr);
	if(!session)
		return;
	App &app = *run.app;
	// Quiet, but the console still confirms what it gets
	StreamSessionTestAccess::patience(*session, 300);
	run.step(2000);
	CHECK(session->stands_still());
	CHECK(!StreamSessionTestAccess::gave_up(*session));
	// Now this device's network is gone: nothing can even be sent
	for(int i = 0; i < 3; i++)
		StreamSessionTestAccess::core_says(*session, "StreamConnection failed to send heartbeat");
	run.step(300);
	CHECK(!StreamSessionTestAccess::gave_up(*session));
	StreamSessionTestAccess::core_says(*session, "StreamConnection failed to send heartbeat");
	CHECK(run_until(app, 1000, [&] { return StreamSessionTestAccess::gave_up(*session); }));
	// The core reports nothing but that it was told to stop
	StreamSessionTestAccess::quit(*session, CHIAKI_QUIT_REASON_STOPPED);
	CHECK(AppTestAccess::pending(app));
	CHECK(AppTestAccess::screen(app) == App::Screen::Connecting);
	CHECK(run_until(app, 10000, [&] { return !AppTestAccess::pending(app) && AppTestAccess::session(app) && !AppTestAccess::session_going(app); }));
	CHECK(AppTestAccess::patient(app));
	// The network needs a while: it goes on trying
	for(int i = 1; i <= 2; i++)
	{
		if(!AppTestAccess::session(app))
			break;
		StreamSessionTestAccess::on_its_own(*AppTestAccess::session(app));
		StreamSessionTestAccess::quit(*AppTestAccess::session(app), CHIAKI_QUIT_REASON_SESSION_REQUEST_CONNECTION_REFUSED);
		CHECK_EQ(AppTestAccess::tries(app), i);
		CHECK(!AppTestAccess::failed(app));
		CHECK(run_until(app, 10000, [&] { return AppTestAccess::session(app) && !AppTestAccess::session_going(app); }));
	}
	// And it can be called off
	AppTestAccess::cancel(app);
	if(AppTestAccess::session(app))
		StreamSessionTestAccess::quit(*AppTestAccess::session(app), CHIAKI_QUIT_REASON_STOPPED);
	CHECK(run_until(app, 15000, [&] { return AppTestAccess::session(app) == nullptr; }));
	CHECK(AppTestAccess::screen(app) == App::Screen::Home);
	CHECK(!AppTestAccess::failed(app));
}

TEST(app_says_why_connecting_failed_and_goes_on_from_there)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	auto fail = [&](ChiakiQuitReason reason) {
		if(!run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr && !AppTestAccess::session_going(app); }))
			return false;
		StreamSessionTestAccess::on_its_own(*AppTestAccess::session(app));
		StreamSessionTestAccess::quit(*AppTestAccess::session(app), reason);
		run.step(200);
		return true;
	};
	AppTestAccess::connect(app, *AppTestAccess::console(app, "Test PS5"));
	CHECK(fail(CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_IN_USE));
	CHECK(AppTestAccess::failed(app));
	CHECK(AppTestAccess::screen(app) == App::Screen::Connecting);
	CHECK(AppTestAccess::dialog(app) == App::Dialog::None);
	CHECK(AppTestAccess::offers_nothing(app));
	// Escape leaves
	run.tap(SDL_SCANCODE_ESCAPE);
	CHECK(!AppTestAccess::failed(app));
	CHECK(AppTestAccess::screen(app) == App::Screen::Home);

	CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) == nullptr; }));
	AppTestAccess::connect(app, *AppTestAccess::console(app, "Test PS5"));
	CHECK(fail(CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_VERSION_MISMATCH));
	CHECK(AppTestAccess::offers_pairing(app));
	CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) == nullptr; }));
	// And again, harder
	AppTestAccess::retry(app, true);
	CHECK(!AppTestAccess::failed(app));
	CHECK(AppTestAccess::harder(app));
	CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
	CHECK(AppTestAccess::screen(app) == App::Screen::Connecting);
	CHECK(fail(CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_IN_USE));
	CHECK(AppTestAccess::failed(app));
	AppTestAccess::dismiss(app);
	CHECK(!AppTestAccess::harder(app));

	// Nothing answered at all: pairing again wouldn't help
	for(bool reached : {false, true})
	{
		CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) == nullptr; }));
		AppTestAccess::connect(app, *AppTestAccess::console(app, "Test PS5"));
		for(int i = 0; i < 3; i++)
		{
			CHECK(run_until(app, 8000, [&] { return AppTestAccess::session(app) != nullptr && !AppTestAccess::session_going(app); }));
			StreamSession *session = AppTestAccess::session(app);
			if(!session)
				break;
			StreamSessionTestAccess::on_its_own(*session);
			if(!reached)
				StreamSessionTestAccess::unreached(*session);
			StreamSessionTestAccess::quit(*session, CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN);
		}
		CHECK(AppTestAccess::failed(app));
		if(!reached)
		{
			CHECK(AppTestAccess::offers_nothing(app));
			CHECK(AppTestAccess::nobody_answered(app));
			CHECK(AppTestAccess::failure(app).find("reached") != std::string::npos);
			CHECK_EQ(AppTestAccess::failure(app).find("Details"), std::string::npos);
		}
		AppTestAccess::dismiss(app);
	}
}

TEST(app_starts_afresh_after_a_cancel_that_took_too_long)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	AppTestAccess::show(app, App::Screen::Connecting);
	AppTestAccess::try_harder(app);
	AppTestAccess::cancelled_long_ago(app);
	run.step(100);
	CHECK(AppTestAccess::screen(app) == App::Screen::Home);
	CHECK(!AppTestAccess::harder(app));
}

// Whoever connects by hand has taken over from what was to happen on start, also when the console isn't there
TEST(app_connects_on_start_only_until_the_player_does)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	ConsoleEntry gone = *AppTestAccess::console(app, "Test PS5");
	gone.address.clear();
	gone.manual_address.clear();
	AppTestAccess::on_start(app) = "Gone";
	AppTestAccess::connect(app, gone);
	CHECK(AppTestAccess::on_start(app).empty());
	CHECK(AppTestAccess::session(app) == nullptr);
}

TEST(app_streaming_leaves_what_another_one_switched)
{
	AppRun run;
	CHECK(run.ok);
	StreamSession *session = run.ok ? run.stream() : nullptr;
	CHECK(session != nullptr);
	if(!session)
		return;
	App &app = *run.app;
	app.save_settings();
	Settings other;
	CHECK(other.load(run.path));
	const int volume = app.settings.volume;
	other.volume = 41;
	CHECK(other.save(run.path));
	app.settings.glow = 12;
	app.save_settings();
	Settings file;
	CHECK(file.load(run.path));
	CHECK_EQ(app.settings.volume, volume); // not in the middle of the stream
	CHECK_EQ(file.volume, 41);             // and not undone either
	CHECK_EQ(file.glow, 12);
	// Again, with the same stream
	app.settings.glow = 13;
	app.save_settings();
	CHECK(file.load(run.path));
	CHECK_EQ(file.volume, 41);
	CHECK_EQ(file.glow, 13);
	// Afterwards it arrives here too
	StreamSessionTestAccess::quit(*session, CHIAKI_QUIT_REASON_STOPPED);
	CHECK(run_until(app, 15000, [&] { return AppTestAccess::session(app) == nullptr; }));
	app.settings.glow = 14;
	app.save_settings();
	CHECK_EQ(app.settings.volume, 41);
	CHECK(file.load(run.path));
	CHECK_EQ(file.volume, 41);
	CHECK_EQ(file.glow, 14);
}

TEST(app_doesnt_wait_for_a_sign_in_that_no_longer_counts)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	app.save_settings();
	for(const char *account : {"AAAAAAAAAAA=", ""})
	{
		AppTestAccess::signing_in(app);
		Settings other;
		CHECK(other.load(run.path));
		other.psn_account_id = account;
		CHECK(other.save(run.path));
		app.settings.glow++;
		app.save_settings();
		CHECK_EQ(app.settings.psn_account_id, std::string(account));
		CHECK(!AppTestAccess::still_signing_in(app));
		// Signed in by now, so there is nothing left to ask; or else it says why it stopped
		CHECK((AppTestAccess::dialog(app) == App::Dialog::PsnLogin) == !*account);
		CHECK_EQ(AppTestAccess::sign_in_says(app), !*account);
	}
}

TEST(app_keeps_trying_when_a_name_cant_be_looked_up)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	ConsoleEntry named = *AppTestAccess::console(app, "Test PS5");
	named.address = "farplay-test.invalid";
	named.mac[5] = 0x66; // nobody the search could find
	RegisteredHost host = app.settings.registered_hosts[0];
	host.mac = named.mac;
	app.settings.registered_hosts.push_back(host);
	AppTestAccess::connect_patiently(app, named);
	// The window goes on meanwhile, however long that takes
	CHECK(AppTestAccess::looking_up(app));
	CHECK(run_until(app, 30000, [&] { return !AppTestAccess::looking_up(app); }));
	CHECK(AppTestAccess::retrying(app));
	CHECK(!AppTestAccess::failed(app));
	AppTestAccess::cancel(app);
	CHECK(AppTestAccess::screen(app) == App::Screen::Home);
	// Cancelled while it is being looked up: the answer changes nothing any more
	AppTestAccess::connect(app, named);
	CHECK(AppTestAccess::looking_up(app));
	AppTestAccess::cancel(app);
	CHECK(AppTestAccess::screen(app) == App::Screen::Home);
	run.step(1500);
	CHECK(!AppTestAccess::failed(app));
	CHECK(AppTestAccess::screen(app) == App::Screen::Home);
	// With somebody waiting at the screen it says so at once
	AppTestAccess::connect(app, named);
	CHECK(run_until(app, 30000, [&] { return AppTestAccess::failed(app); }));
	CHECK(AppTestAccess::failure(app).find("farplay-test.invalid") != std::string::npos);
	AppTestAccess::dismiss(app);

	// One that is known leads to the console
	named.address = "localhost";
	AppTestAccess::connect(app, named);
	CHECK(run_until(app, 30000, [&] { return AppTestAccess::session(app) != nullptr; }));
	CHECK_EQ(AppTestAccess::found_at(app), std::string("127.0.0.1"));
	if(AppTestAccess::session(app))
		StreamSessionTestAccess::on_its_own(*AppTestAccess::session(app));
}

TEST(app_comes_back_from_the_internet_when_the_console_is_right_here)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	CHECK(run_until(app, 5000, [&] { const ConsoleEntry *c = AppTestAccess::console(app, "Test PS5"); return c && c->discovered; }));
	AppTestAccess::connect(app, *AppTestAccess::console(app, "Test PS5"));
	CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
	if(!AppTestAccess::session(app))
		return;
	StreamSessionTestAccess::on_its_own(*AppTestAccess::session(app));
	AppTestAccess::end(app);
	CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) == nullptr; }));
	AppTestAccess::show(app, App::Screen::Connecting);
	AppTestAccess::on_the_internet(app);
	AppTestAccess::flow_console(app, *AppTestAccess::console(app, "Test PS5"));
	CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
	CHECK(!AppTestAccess::psn(app));
	CHECK(AppTestAccess::screen(app) == App::Screen::Connecting);
	if(AppTestAccess::session(app))
		StreamSessionTestAccess::on_its_own(*AppTestAccess::session(app));
}

// The keypad is there for a controller or a finger; whoever then uses the keyboard goes on with that
TEST(app_takes_the_code_from_any_keys)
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
	run.button(SDL_GAMEPAD_BUTTON_DPAD_DOWN, true);
	run.button(SDL_GAMEPAD_BUTTON_DPAD_DOWN, false);
	app.settings.psn_account_id = "AAAAAAAAAAA=";
	AppTestAccess::pair(app, *AppTestAccess::console(app, "Test PS5"));
	run.step(200);
	CHECK(AppTestAccess::dialog(app) == App::Dialog::Pair);
	run.button(SDL_GAMEPAD_BUTTON_SOUTH, true); // the 1 is selected
	run.button(SDL_GAMEPAD_BUTTON_SOUTH, false);
	CHECK_EQ(AppTestAccess::pin(app), std::string("1"));
	for(int i = 0; i < 5; i++)
		run.tap((SDL_Scancode)(SDL_SCANCODE_2 + i));
	CHECK_EQ(AppTestAccess::pin(app), std::string("123456"));
	run.tap(SDL_SCANCODE_BACKSPACE);
	// (a slow machine may take the key for held, and take away more than one)
	CHECK(AppTestAccess::pin(app).size() < 6);
	CHECK_EQ(std::string("123456").find(AppTestAccess::pin(app)), (size_t)0);

	// Opened from the keyboard there is a field to type in: the wide digits of a Japanese or
	// Chinese keyboard count, and nothing but digits
	run.tap(SDL_SCANCODE_ESCAPE);
	run.step(200);
	CHECK(AppTestAccess::dialog(app) == App::Dialog::None);
	AppTestAccess::pair(app, *AppTestAccess::console(app, "Test PS5"));
	run.step(200);
	SDL_Event text = {};
	text.type = SDL_EVENT_TEXT_INPUT;
	text.text.windowID = SDL_GetWindowID(AppTestAccess::window(app));
	text.text.text = "\xef\xbc\x91" "a2-" "\xef\xbc\x99";
	app.handle_event(text);
	run.step(100);
	CHECK_EQ(AppTestAccess::pin(app), std::string("129"));
}

// Down goes from line to line and doesn't end up in the list of pages beside them
TEST(app_settings_are_walked_through_line_by_line)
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
	// Each frame by itself: the app would take its time where nothing moves
	auto frames = [&](int count) {
		for(int i = 0; i < count; i++)
		{
			SDL_Event event;
			while(SDL_PollEvent(&event))
				app.handle_event(event);
			AppTestAccess::redraw(app);
			app.iterate();
		}
	};
	auto press = [&](SDL_GamepadButton button) {
		for(bool down : {true, false})
		{
			SDL_SetJoystickVirtualButton(run.pad, button, down);
			frames(down ? 1 : 2); // a single one, or a slow machine takes it for held
		}
	};
	press(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
	// All the way down and up again meets the same lines, and only then what is above the page
	AppTestAccess::open_page(app, 0);
	frames(5);
	std::vector<unsigned> down;
	for(int i = 0; i < 60 && (down.empty() || down.back() != AppTestAccess::selected(app)); i++)
	{
		down.push_back(AppTestAccess::selected(app));
		press(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
	}
	CHECK(down.size() > 10);
	size_t same = 1;
	for(size_t i = down.size() - 1; i-- > 0; same++)
	{
		press(SDL_GAMEPAD_BUTTON_DPAD_UP);
		if(AppTestAccess::selected(app) != down[i])
			break;
	}
	CHECK_EQ(same, down.size());
	press(SDL_GAMEPAD_BUTTON_DPAD_UP);
	press(SDL_GAMEPAD_BUTTON_DPAD_UP);
	CHECK(AppTestAccess::selected(app) != down[0]);

	for(int page : {1, 5, 6}) // short ones with more than one card
	{
		AppTestAccess::open_page(app, page);
		frames(5);
		CHECK(!AppTestAccess::in_page_list(app));
		std::set<unsigned> seen;
		for(int i = 0; i < 12; i++)
		{
			seen.insert(AppTestAccess::selected(app));
			press(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
			CHECK(!AppTestAccess::in_page_list(app));
		}
		CHECK(seen.size() >= 5);
		// Left leads there, and right back
		press(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
		for(int i = 0; i < 6 && !AppTestAccess::in_page_list(app); i++)
		{
			press(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
		}
		CHECK(AppTestAccess::in_page_list(app));
		press(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
		frames(3);
		CHECK(!AppTestAccess::in_page_list(app));
	}
}

TEST(app_keeps_streams_another_one_noted_down)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	const std::string path = report_folder() + "history.json";
	size_t size = 0;
	void *own = SDL_LoadFile(path.c_str(), &size); // of whoever runs the tests
	SDL_RemovePath(path.c_str());
	AppTestAccess::history(app).clear();
	AppTestAccess::remember(app, 600);
	StreamHistory other;
	CHECK(other.load(path));
	StreamRecord r;
	r.when = "2026-12-23 20:00";
	r.seconds = 1234;
	CHECK(other.add(r));
	CHECK(other.save(path));
	AppTestAccess::remember(app, 700);
	CHECK(other.load(path));
	CHECK_EQ(other.records().size(), (size_t)3);
	SDL_RemovePath(path.c_str());
	if(own)
		SDL_SaveFile(path.c_str(), own, size);
	SDL_free(own);
}

TEST(app_says_why_a_console_cant_be_reached)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	ConsoleEntry away;
	away.name = "Far away";
	away.duid = std::string(64, 'a');
	away.has_mac = true;
	away.mac = run.app->settings.registered_hosts[0].mac;
	away.registered = true;
	// Known to the account, but nobody is signed in: that is what is missing
	AppTestAccess::connect(app, away);
	CHECK(AppTestAccess::session(app) == nullptr);
	CHECK(AppTestAccess::dialog(app) == App::Dialog::Confirm);
	CHECK(AppTestAccess::words(app).find("Sign in") != std::string::npos);
	AppTestAccess::agree(app);
	CHECK(AppTestAccess::leads_on(app)); // straight on to the stream afterwards
	AppTestAccess::close_dialog(app);

	// Signed in, and the account doesn't list it
	app.settings.psn_account_id = "AAAAAAAAAAA=";
	app.settings.psn_access_token = app.settings.psn_refresh_token = "x";
	app.settings.psn_token_expiry = 4000000000;
	away.duid.clear();
	AppTestAccess::connect(app, away);
	CHECK(AppTestAccess::dialog(app) == App::Dialog::Message);
	CHECK(AppTestAccess::words(app).find("isn't among the consoles") != std::string::npos);
	AppTestAccess::close_dialog(app);

	// The internet is no way to a PS4
	away.ps5 = false;
	AppTestAccess::connect(app, away);
	CHECK(AppTestAccess::words(app).find("PS4 can only be played on its own network") != std::string::npos);
	AppTestAccess::close_dialog(app);
	CHECK(AppTestAccess::screen(app) == App::Screen::Home);
}

// Asked to pair, it answers with this reason
class PairingStub
{
	public:
		static constexpr const char *kAddress = "127.0.0.5"; // the session port has 127.0.0.1

		explicit PairingStub(const char *reason) : reason_(reason)
		{
			struct sockaddr_in addr = {};
			addr.sin_family = AF_INET;
			addr.sin_port = htons(9295);
			addr.sin_addr.s_addr = htonl(0x7f000005);
			search_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
			asked_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			int yes = 1;
			setsockopt(asked_, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));
			ok_ = search_ != TEST_BAD_SOCKET && asked_ != TEST_BAD_SOCKET && bind(search_, (struct sockaddr *)&addr, sizeof(addr)) == 0
				&& bind(asked_, (struct sockaddr *)&addr, sizeof(addr)) == 0 && listen(asked_, 4) == 0;
			if(ok_)
				thread_ = std::thread([this] { answer(); });
		}
		~PairingStub()
		{
			stop_ = true;
			if(thread_.joinable())
				thread_.join();
			for(test_socket sock : {search_, asked_, client_})
				if(sock != TEST_BAD_SOCKET)
					TEST_CLOSE(sock);
		}
		bool ok() const { return ok_; }

	private:
		static bool ready(test_socket sock)
		{
			fd_set set;
			FD_ZERO(&set);
			FD_SET(sock, &set);
			struct timeval timeout = {0, 20 * 1000};
			return select((int)sock + 1, &set, nullptr, nullptr, &timeout) > 0;
		}
		void answer()
		{
			char buf[2048];
			while(!stop_)
			{
				if(ready(search_))
				{
					struct sockaddr_in from = {};
					test_socklen from_len = sizeof(from);
					if(recvfrom(search_, buf, sizeof(buf), 0, (struct sockaddr *)&from, &from_len) > 0)
						sendto(search_, "RES3", 4, 0, (struct sockaddr *)&from, from_len);
				}
				if(client_ == TEST_BAD_SOCKET && ready(asked_))
					client_ = accept(asked_, nullptr, nullptr);
				if(client_ == TEST_BAD_SOCKET || !ready(client_))
					continue;
				// All of the request first: it comes in two parts, and closing before the second
				// one is here can take the answer back
				std::string request;
				size_t all = std::string::npos;
				for(const Uint64 start = SDL_GetTicks(); request.size() < all && SDL_GetTicks() - start < 5000;)
				{
					if(!ready(client_))
						continue;
					const int n = (int)recv(client_, buf, sizeof(buf), 0);
					if(n <= 0)
						break;
					request.append(buf, (size_t)n);
					const size_t end = request.find("\r\n\r\n"), length = request.find("Content-Length: ");
					if(end != std::string::npos && length < end)
						all = end + 4 + strtoul(request.c_str() + length + 16, nullptr, 10);
				}
				const std::string reply = std::string("HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nRP-Application-Reason: ") + reason_ + "\r\n\r\n";
				if(!request.empty())
					send(client_, reply.c_str(), (int)reply.size(), 0);
				TEST_CLOSE(client_);
				client_ = TEST_BAD_SOCKET;
			}
		}

		const char *reason_;
		test_socket search_ = TEST_BAD_SOCKET, asked_ = TEST_BAD_SOCKET, client_ = TEST_BAD_SOCKET;
		bool ok_ = false;
		std::atomic<bool> stop_{false};
		std::thread thread_;
};

TEST(app_says_why_pairing_failed)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	app.settings.psn_account_id = "AAAAAAAAAAA=";
	app.settings.psn_online_id = "Player_One";
	ConsoleEntry console;
	console.name = "New PS5";
	console.ps5 = true;
	console.address = PairingStub::kAddress;
	const char *typed = nullptr;
	auto says = [&](const char *reason) {
		std::unique_ptr<PairingStub> stub = reason ? std::make_unique<PairingStub>(reason) : nullptr;
		if(stub && !stub->ok())
			return std::string("no stub");
		AppTestAccess::pair(app, console);
		if(typed)
			AppTestAccess::type_account(app, typed);
		AppTestAccess::enter_code(app, "12345678");
		CHECK(run_until(app, 15000, [&] { return !AppTestAccess::pairing(app); }));
		CHECK_EQ(AppTestAccess::pin(app), std::string());
		const std::string text = AppTestAccess::pairing_says(app);
		AppTestAccess::close_dialog(app);
		return text;
	};
	CHECK(says(nullptr).find("isn't showing the page") != std::string::npos);
	const std::string code = says("80108b09");
	if(code == "no stub")
	{
		std::printf("    only one address of this device can be used here: the console's answers are left out\n");
		return;
	}
	CHECK(code.find("didn't accept the code") != std::string::npos);
	CHECK(code.find("Player_One") != std::string::npos);
	CHECK(says("80108b02").find("doesn't know the account Player_One") != std::string::npos);
	CHECK(says("80108bff").find("Pairing failed") != std::string::npos);
	// Nobody is signed in: then it isn't the fault of an account that is
	app.settings.psn_account_id.clear();
	app.settings.psn_online_id.clear();
	typed = "AAAAAAAAAAA=";
	for(const char *reason : {"80108b09", "80108b02", "80108bff"})
	{
		const std::string text = says(reason);
		CHECK(text.find("whose ID is entered") != std::string::npos);
		CHECK(text.find("signed in here") == std::string::npos);
	}
}

TEST(app_says_when_the_account_couldnt_be_asked)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	app.settings.psn_account_id = "AAAAAAAAAAA=";
	app.settings.psn_access_token = app.settings.psn_refresh_token = "x";
	app.settings.psn_token_expiry = 4000000000;
	AppTestAccess::no_answer_from_the_account(app);
	ConsoleEntry away;
	away.name = "Far away";
	away.ps5 = true;
	away.registered = true;
	AppTestAccess::connect(app, away);
	CHECK(AppTestAccess::words(app).find("your account couldn't be asked") != std::string::npos);
	CHECK(AppTestAccess::words(app).find("isn't among the consoles") == std::string::npos);
	AppTestAccess::close_dialog(app);
}

TEST(app_says_that_this_network_is_in_the_way)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	AppTestAccess::connect(app, *AppTestAccess::console(app, "Test PS5"));
	CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
	StreamSession *session = AppTestAccess::session(app);
	if(!session)
		return;
	StreamSessionTestAccess::on_its_own(*session);
	AppTestAccess::through_psn(app);
	StreamSessionTestAccess::path_says(*session, "Failed to get external address from stun.example.org:3478, retrying with another STUN server...");
	StreamSessionTestAccess::path_says(*session, "remote/stun.h: Failed to receive STUN response, error was 11 (Resource temporarily unavailable)");
	CHECK(!AppTestAccess::failed(app));
	StreamSessionTestAccess::path_says(*session, "Failed to get external address from any STUN server.");
	CHECK(AppTestAccess::failed(app));
	CHECK(AppTestAccess::network_failed(app));
	CHECK(AppTestAccess::failure(app).find("Another network usually works") != std::string::npos);
	run.step(50); // the page as it is drawn
	AppTestAccess::dismiss(app);
	CHECK(AppTestAccess::screen(app) == App::Screen::Home);
}

TEST(app_says_when_the_console_was_turned_off)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	for(bool ours : {false, true})
	{
		AppTestAccess::connect(app, *AppTestAccess::console(app, "Test PS5"));
		CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) && !AppTestAccess::session_going(app); }));
		if(!AppTestAccess::session(app))
			return;
		StreamSessionTestAccess::on_its_own(*AppTestAccess::session(app));
		AppTestAccess::console_leaves(app, ours);
		CHECK_EQ(AppTestAccess::shows(app, "The console was turned off"), !ours);
		CHECK(AppTestAccess::screen(app) == App::Screen::Home);
		CHECK(AppTestAccess::dialog(app) == App::Dialog::None);
		CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) == nullptr; }));
	}
}

TEST(app_leaves_a_notice_up_long_enough_to_read)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	const std::string lengthy = "Recording cut short: the disk is full or can't be written to. What there was until then is in the folder for videos";
	const Uint64 start = SDL_GetTicks();
	AppTestAccess::toast(app, lengthy);
	AppTestAccess::toast(app, "Microphone on");
	CHECK(run_until(app, 6000, [&] { return !AppTestAccess::shows(app, "Microphone on"); }));
	CHECK(SDL_GetTicks() - start >= 3400);
	// The one before it is still there
	CHECK(AppTestAccess::shows(app, "Recording cut short"));
	CHECK(run_until(app, 12000, [&] { return !AppTestAccess::shows(app, "Recording cut short"); }));
	CHECK(SDL_GetTicks() - start >= 7000);
}

TEST(app_keeps_the_display_on_while_connecting)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	run.step(50);
	CHECK(SDL_ScreenSaverEnabled());
	AppTestAccess::connect(app, *AppTestAccess::console(app, "Test PS5"));
	run.step(50);
	CHECK(!SDL_ScreenSaverEnabled());
	AppTestAccess::cancel(app);
	CHECK(run_until(app, 15000, [] { return SDL_ScreenSaverEnabled(); }));
	CHECK(AppTestAccess::screen(app) == App::Screen::Home);
}

TEST(app_doesnt_bring_a_stream_back_after_a_sleep)
{
	AppRun run([](Settings &s) { s.auto_reconnect = true; });
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	for(bool asleep : {true, false})
	{
		// The search for consoles rested during the stream
		CHECK(run_until(app, 15000, [&] { return AppTestAccess::console(app, "Test PS5") != nullptr; }));
		StreamSession *session = run.stream();
		CHECK(session != nullptr);
		if(!session)
			return;
		AppTestAccess::sleep_for(app, asleep ? 9 * 3600 : 60);
		run_until(app, 1200, [] { return false; }); // it takes a while until the silence is noticed
		AppTestAccess::drop_stream(app);
		CHECK_EQ(AppTestAccess::pending(app), !asleep);
		CHECK_EQ(AppTestAccess::failed(app), asleep);
		if(asleep)
		{
			CHECK(AppTestAccess::failure(app).find("was asleep") != std::string::npos);
			AppTestAccess::dismiss(app);
		}
		else
			AppTestAccess::cancel(app);
		CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) == nullptr; }));
	}
}

// Signed in, but nothing is ever asked of PlayStation Network: somebody waits for the token already
static void sign_in(App &app)
{
	AppTestAccess::set_psn(app, [](bool) {});
	app.settings.psn_account_id = "AAAAAAAAAAA=";
	app.settings.psn_refresh_token = "x";
	app.settings.psn_token_expiry = 0;
	AppTestAccess::forget_consoles(app);
}

TEST(app_comes_home_again_when_it_is_tried_again)
{
	AppRun run([](Settings &s) {
		s.auto_reconnect = true;
		s.registered_hosts[0].duid = std::string(64, 'a');
	});
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	sign_in(app);
	run.step(300);
	AppTestAccess::connect(app, *AppTestAccess::console(app, "Test PS5"));
	CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
	if(!AppTestAccess::session(app))
		return;
	// The router starts again: nothing answers any more, and it goes on over the internet
	AppTestAccess::drop_stream(app);
	run.stub.mute(true);
	CHECK(run_until(app, 40000, [&] { return AppTestAccess::psn(app); }));
	CHECK(!AppTestAccess::forced(app));
	AppTestAccess::fail_over_the_internet(app);
	CHECK(AppTestAccess::failed(app));
	// Tried again too early
	AppTestAccess::retry(app);
	CHECK(run_until(app, 5000, [&] { return AppTestAccess::psn(app); }));
	CHECK(!AppTestAccess::forced(app));
	AppTestAccess::token_answer(app, false);
	CHECK(AppTestAccess::failed(app));
	// The network is back, and the console is in the next room as before
	run.stub.mute(false);
	CHECK(run_until(app, 10000, [&] { return AppTestAccess::answers_at_home(app, "Test PS5"); }));
	AppTestAccess::retry(app);
	CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
	CHECK(!AppTestAccess::psn(app));
	AppTestAccess::cancel(app);
	CHECK(run_until(app, 15000, [&] { return AppTestAccess::screen(app) == App::Screen::Home && !AppTestAccess::session(app); }));

	// Asked for by hand it stays with the internet
	CHECK(run_until(app, 15000, [&] { return AppTestAccess::console(app, "Test PS5") != nullptr; }));
	AppTestAccess::ask_for_the_internet(app, *AppTestAccess::console(app, "Test PS5"));
	CHECK(AppTestAccess::psn(app));
	AppTestAccess::token_answer(app, false);
	CHECK(AppTestAccess::failed(app));
	AppTestAccess::retry(app);
	run.step(300);
	CHECK(AppTestAccess::psn(app));
	CHECK(AppTestAccess::forced(app));
	AppTestAccess::cancel(app);
	CHECK(run_until(app, 15000, [&] { return AppTestAccess::screen(app) == App::Screen::Home; }));
}

TEST(app_stays_at_home_when_the_console_misses_a_moment)
{
	AppRun run([](Settings &s) {
		s.auto_reconnect = true;
		s.registered_hosts[0].duid = std::string(64, 'a');
	});
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	sign_in(app);
	run.step(300);
	AppTestAccess::connect(app, *AppTestAccess::console(app, "Test PS5"));
	CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
	if(!AppTestAccess::session(app))
		return;
	AppTestAccess::drop_stream(app);
	// Long after the search began the console is quiet just when the next try is due
	CHECK(run_until(app, 40000, [&] { return AppTestAccess::retrying(app) && AppTestAccess::searching_for(app) > 8200; }));
	run.stub.mute(true);
	run_until(app, 20000, [&] { return !AppTestAccess::retrying(app); });
	run.stub.mute(false);
	CHECK(!AppTestAccess::psn(app));
	AppTestAccess::cancel(app);
	CHECK(run_until(app, 15000, [&] { return AppTestAccess::screen(app) == App::Screen::Home; }));
}

TEST(app_turns_back_when_the_console_answers_at_home_after_all)
{
	AppRun run([](Settings &s) {
		s.auto_reconnect = true;
		s.registered_hosts[0].duid = std::string(64, 'a');
	});
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	sign_in(app);
	run.step(300);
	AppTestAccess::connect(app, *AppTestAccess::console(app, "Test PS5"));
	CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
	if(!AppTestAccess::session(app))
		return;
	run.stub.mute(true); // it only starts again
	AppTestAccess::drop_stream(app);
	CHECK(run_until(app, 40000, [&] { return AppTestAccess::psn(app); }));
	CHECK(AppTestAccess::asks_for_a_token(app)); // which nobody gives here
	run.stub.mute(false);
	CHECK(run_until(app, 15000, [&] { return !AppTestAccess::psn(app) && AppTestAccess::session(app) && !AppTestAccess::session_going(app); }));
	CHECK(AppTestAccess::patient(app));
	AppTestAccess::cancel(app);
	CHECK(run_until(app, 15000, [&] { return AppTestAccess::screen(app) == App::Screen::Home; }));
}

TEST(app_asks_after_a_sleep_while_reconnecting)
{
	// Asleep before the next session is started, and between two tries
	for(bool waiting : {true, false})
	{
		AppRun run([](Settings &s) { s.auto_reconnect = true; });
		CHECK(run.ok);
		if(!run.ok)
			return;
		App &app = *run.app;
		AppTestAccess::connect(app, *AppTestAccess::console(app, "Test PS5"));
		CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
		if(!AppTestAccess::session(app))
			return;
		AppTestAccess::has_streamed(app);
		AppTestAccess::drop_stream(app);
		CHECK(AppTestAccess::pending(app));
		if(!waiting)
			CHECK(run_until(app, 40000, [&] { return AppTestAccess::retrying(app); }));
		CHECK(!AppTestAccess::failed(app));
		AppTestAccess::sleep_for(app, 9 * 3600);
		run.step(1500);
		CHECK(AppTestAccess::failed(app));
		CHECK(AppTestAccess::failure(app).find("was asleep") != std::string::npos);
		CHECK(!AppTestAccess::pending(app));
		CHECK(run_until(app, 15000, [&] { return AppTestAccess::session(app) == nullptr; }));
		run.step(3500); // and nothing goes on underneath
		CHECK(AppTestAccess::failed(app));
		CHECK(AppTestAccess::session(app) == nullptr);
		AppTestAccess::dismiss(app);
		CHECK(AppTestAccess::screen(app) == App::Screen::Home);
	}
}

TEST(app_another_resolution_stays_on_the_way_of_the_stream)
{
	AppRun run([](Settings &s) {
		s.auto_reconnect = true;
		s.registered_hosts[0].duid = std::string(64, 'a');
		s.video_local.resolution = 1080;
		s.video_remote.resolution = 720;
	});
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	sign_in(app);
	run.step(300);
	StreamSession *session = run.stream();
	CHECK(session != nullptr);
	if(!session)
		return;
	// It went over the internet by itself, although the console is right here
	AppTestAccess::through_psn(app);
	AppTestAccess::has_streamed(app, false);
	AppTestAccess::set_resolution(app, 540);
	StreamSessionTestAccess::quit(*session, CHIAKI_QUIT_REASON_STOPPED);
	CHECK(run_until(app, 15000, [&] { return !AppTestAccess::pending(app); }));
	CHECK(AppTestAccess::psn(app));
	CHECK(!AppTestAccess::forced(app)); // it may still come home later
	CHECK_EQ(app.settings.video_remote.resolution, 540);
	CHECK_EQ(app.settings.video_local.resolution, 1080);
	AppTestAccess::cancel(app);
	CHECK(run_until(app, 15000, [&] { return AppTestAccess::screen(app) == App::Screen::Home; }));
}

TEST(app_goes_over_the_internet_when_home_is_out_of_reach)
{
	for(bool added_by_hand : {false, true})
	{
		AppRun run([&](Settings &s) {
			s.auto_reconnect = true;
			RegisteredHost host = s.registered_hosts[0];
			host.nickname = "Away PS5";
			host.mac[5] = 0x66;
			host.last_address = "127.0.0.9";
			host.duid = std::string(64, 'a');
			s.registered_hosts.push_back(host);
			if(added_by_hand)
			{
				ManualHost manual;
				manual.address = "127.0.0.9";
				manual.mac_hex = "001fa7010266";
				s.manual_hosts.push_back(manual);
			}
		});
		CHECK(run.ok);
		if(!run.ok)
			return;
		App &app = *run.app;
		sign_in(app);
		run.step(300);
		// As it was found at home when the stream started
		ConsoleEntry home;
		home.name = "Away PS5";
		home.ps5 = home.has_mac = home.registered = home.psn = home.discovered = true;
		home.mac = {0x00, 0x1f, 0xa7, 0x01, 0x02, 0x66};
		home.duid = std::string(64, 'a');
		home.address = "127.0.0.9";
		// The list knows better by now, but where it was last is kept
		AppTestAccess::find_as_known(app, home);
		CHECK(!AppTestAccess::tried(app).discovered);
		CHECK_EQ(AppTestAccess::tried(app).address, home.address);

		AppTestAccess::connect(app, home);
		CHECK(run_until(app, 5000, [&] { return AppTestAccess::session(app) != nullptr; }));
		if(!AppTestAccess::session(app))
			return;
		CHECK(!AppTestAccess::psn(app));
		AppTestAccess::drop_stream(app);
		CHECK(!AppTestAccess::failed(app));
		CHECK(run_until(app, 40000, [&] { return AppTestAccess::psn(app) || AppTestAccess::failed(app); }));
		CHECK(AppTestAccess::psn(app));
		CHECK(AppTestAccess::patient(app)); // and goes on trying there
		AppTestAccess::cancel(app);
		CHECK(run_until(app, 15000, [&] { return AppTestAccess::screen(app) == App::Screen::Home; }));
	}
}

TEST(app_puts_the_console_played_last_first)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	auto console = [](const char *name, uint8_t last_byte, bool registered, bool on, bool standby = false) {
		ConsoleEntry c;
		c.name = name;
		c.has_mac = true;
		c.mac = {0x00, 0x1f, 0xa7, 0x01, 0x02, last_byte};
		c.registered = registered;
		c.discovered = on || standby;
		c.host.state = on ? CHIAKI_DISCOVERY_HOST_STATE_READY : standby ? CHIAKI_DISCOVERY_HOST_STATE_STANDBY : CHIAKI_DISCOVERY_HOST_STATE_UNKNOWN;
		return c;
	};
	const ConsoleEntry on = console("on", 1, true, true), resting = console("resting", 2, true, false, true), gone = console("gone", 3, true, false),
		strange = console("strange", 4, false, true);
	App &app = *run.app;
	app.settings.last_console.clear();
	CHECK_EQ(AppTestAccess::main_of(app, {strange, gone, resting, on}), std::string("on"));
	CHECK_EQ(AppTestAccess::main_of(app, {strange, gone, resting}), std::string("resting"));
	CHECK_EQ(AppTestAccess::main_of(app, {strange, gone}), std::string("gone"));
	app.settings.last_console = "001fa7010202";
	CHECK_EQ(AppTestAccess::main_of(app, {strange, on, resting}), std::string("resting"));
	// The last one isn't here: something else is
	app.settings.last_console = "001fa7010203";
	CHECK_EQ(AppTestAccess::main_of(app, {strange, on, gone}), std::string("on"));
}

TEST(app_doesnt_redraw_for_a_stick_that_trembles)
{
	AppRun run;
	CHECK(run.ok);
	if(!run.ok)
		return;
	App &app = *run.app;
	for(int i = 0; i < 20; i++)
		CHECK(!AppTestAccess::axis(app, 1, SDL_GAMEPAD_AXIS_LEFTX, i % 2 ? 900 : -900));
	CHECK(AppTestAccess::axis(app, 1, SDL_GAMEPAD_AXIS_LEFTX, 20000));
	CHECK(AppTestAccess::axis(app, 1, SDL_GAMEPAD_AXIS_LEFTX, 20001));
	// Another controller, or another stick, is another matter
	CHECK(!AppTestAccess::axis(app, 2, SDL_GAMEPAD_AXIS_LEFTX, 100));
	CHECK(!AppTestAccess::axis(app, 1, SDL_GAMEPAD_AXIS_LEFTY, 100));
	CHECK(AppTestAccess::axis(app, 1, SDL_GAMEPAD_AXIS_LEFTX, 0)); // back in the middle: once
	CHECK(!AppTestAccess::axis(app, 1, SDL_GAMEPAD_AXIS_LEFTX, 0));
	CHECK(AppTestAccess::axis(app, 1, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 5000));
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
