// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// Runs the real discovery code against a stand-in console on the loopback interface.

#include "test.h"

#include "discovery.h"
#include "util.h"

#include <SDL3/SDL.h>

#include <chiaki/session.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET socket_t;
typedef int socklen_type;
#define CLOSE_SOCKET closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
typedef int socket_t;
typedef socklen_t socklen_type;
#define CLOSE_SOCKET close
#define INVALID_SOCKET (-1)
#endif

#include <atomic>
#include <functional>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

using namespace fp;

namespace {

// Answers discovery requests like a PS5 does, on the PS5 discovery port
class FakeConsole
{
	public:
		// versioned: whether it says which system software it runs, as every console does
		explicit FakeConsole(bool standby, bool versioned = true) : standby_(standby), versioned_(versioned)
		{
			sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
			if(sock_ == INVALID_SOCKET)
				return;
			struct sockaddr_in addr = {};
			addr.sin_family = AF_INET;
			addr.sin_port = htons(9302);
			addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			if(bind(sock_, (struct sockaddr *)&addr, sizeof(addr)) != 0)
			{
				CLOSE_SOCKET(sock_);
				sock_ = INVALID_SOCKET;
				return;
			}
#ifdef _WIN32
			DWORD timeout = 100;
			setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
#else
			struct timeval timeout = {0, 100 * 1000};
			setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
#endif
			thread_ = std::thread([this] { run(); });
		}

		~FakeConsole()
		{
			stop_ = true;
			if(thread_.joinable())
				thread_.join();
			if(sock_ != INVALID_SOCKET)
				CLOSE_SOCKET(sock_);
		}

		bool ok() const { return sock_ != INVALID_SOCKET; }
		int searches() const { return searches_; }
		std::string wakeup_packet()
		{
			std::lock_guard<std::mutex> lock(mutex_);
			return wakeup_;
		}

	private:
		void run()
		{
			char buf[1024];
			while(!stop_)
			{
				struct sockaddr_in from = {};
				socklen_type from_len = sizeof(from);
				int n = (int)recvfrom(sock_, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &from_len);
				if(n <= 0)
					continue;
				buf[n] = 0;
				if(std::strncmp(buf, "SRCH", 4) == 0)
				{
					searches_++;
					std::string reply = standby_ ? "HTTP/1.1 620 Server Standby\n" : "HTTP/1.1 200 Ok\n";
					reply += "host-id:001FA7010203\n"
						"host-type:PS5\n"
						"host-name:Test PS5\n"
						"host-request-port:997\n"
						"device-discovery-protocol-version:00030010\n";
					if(versioned_)
						reply += "system-version:09600004\n";
					if(!standby_)
						reply += "running-app-titleid:PPSA00000\nrunning-app-name:Some Game\n";
					sendto(sock_, reply.data(), (int)reply.size(), 0, (struct sockaddr *)&from, from_len);
				}
				else if(std::strncmp(buf, "WAKEUP", 6) == 0)
				{
					std::lock_guard<std::mutex> lock(mutex_);
					wakeup_ = buf;
				}
			}
		}

		socket_t sock_ = INVALID_SOCKET;
		bool standby_;
		bool versioned_;
		std::atomic<bool> stop_{false};
		std::atomic<int> searches_{0};
		std::mutex mutex_;
		std::string wakeup_;
		std::thread thread_;
};

bool wait_for(int timeout_ms, const std::function<bool()> &condition)
{
	Uint64 deadline = SDL_GetTicks() + (Uint64)timeout_ms;
	while(SDL_GetTicks() < deadline)
	{
		if(condition())
			return true;
		SDL_Delay(50);
	}
	return condition();
}

} // namespace

TEST(discovery_finds_console_at_address)
{
	FakeConsole console(false);
	if(!console.ok())
	{
		std::printf("    skipped: UDP port 9302 is in use on this machine\n");
		return;
	}
	std::atomic<int> changes{0};
	Discovery discovery([&changes] { changes++; });
	discovery.set_manual_hosts({"127.0.0.1"});
	discovery.set_active(true);

	DiscoveredHost host;
	bool found = wait_for(10000, [&] {
		for(const auto &h : discovery.hosts())
		{
			if(h.name == "Test PS5")
			{
				host = h;
				return true;
			}
		}
		return false;
	});
	CHECK(found);
	if(found)
	{
		CHECK(changes > 0);
		CHECK(host.ps5);
		CHECK_EQ((int)host.state, (int)CHIAKI_DISCOVERY_HOST_STATE_READY);
		CHECK_EQ(host.addr, std::string("127.0.0.1"));
		CHECK(host.mac_valid);
		const std::array<uint8_t, 6> mac = {0x00, 0x1f, 0xa7, 0x01, 0x02, 0x03};
		CHECK(host.mac == mac);
		CHECK_EQ((int)host.request_port, 997);
		CHECK(chiaki_target_is_ps5(host.target));
		CHECK_EQ(host.running_app_name, std::string("Some Game"));
		CHECK(host.manual);
		CHECK_EQ(host.manual_host, std::string("127.0.0.1"));
	}

	// Taking the address away forgets the console
	discovery.set_manual_hosts({});
	CHECK(wait_for(3000, [&] {
		for(const auto &h : discovery.hosts())
			if(h.name == "Test PS5")
				return false;
		return true;
	}));
	discovery.set_active(false);
	CHECK(discovery.hosts().empty());
}

TEST(discovery_reports_standby_and_wakes)
{
	FakeConsole console(true);
	if(!console.ok())
	{
		std::printf("    skipped: UDP port 9302 is in use on this machine\n");
		return;
	}
	Discovery discovery(nullptr);
	discovery.set_manual_hosts({"127.0.0.1"});
	discovery.set_active(true);
	bool found = wait_for(10000, [&] {
		for(const auto &h : discovery.hosts())
			if(h.name == "Test PS5" && h.state == CHIAKI_DISCOVERY_HOST_STATE_STANDBY)
				return true;
		return false;
	});
	CHECK(found);

	char key[CHIAKI_SESSION_AUTH_SIZE] = {0};
	std::memcpy(key, "1a2b3c4d", 8);
	CHECK(Discovery::wakeup("127.0.0.1", key, true));
	CHECK(wait_for(3000, [&] { return !console.wakeup_packet().empty(); }));
	std::string packet = console.wakeup_packet();
	// 0x1a2b3c4d
	CHECK(packet.find("user-credential:439041101\n") != std::string::npos);
	CHECK(packet.find("device-discovery-protocol-version:00030010") != std::string::npos);

	char bad[CHIAKI_SESSION_AUTH_SIZE] = {0};
	CHECK(!Discovery::wakeup("127.0.0.1", bad, true));
	discovery.set_active(false);
}

TEST(discovery_survives_an_incomplete_answer)
{
	FakeConsole console(false, false);
	CHECK(console.ok());
	if(!console.ok())
		return;
	Discovery discovery([] {});
	discovery.set_manual_hosts({"127.0.0.1"});
	discovery.set_active(true);
	CHECK(wait_for(10000, [&] { return !discovery.hosts().empty(); }));
	auto hosts = discovery.hosts();
	CHECK(!hosts.empty());
	if(hosts.empty())
		return;
	CHECK_EQ(hosts[0].name, std::string("Test PS5"));
	CHECK(hosts[0].ps5);
	CHECK(hosts[0].system_version.empty());
	CHECK(chiaki_target_is_ps5(hosts[0].target));
}

TEST(discovery_lets_go_of_names_quickly)
{
	// Looking up a name can take many seconds. Nothing on the main thread may wait for that.
	const std::string name = "farplay-test-console.invalid";
	Uint64 started = SDL_GetTicks();
	std::atomic<int> late_calls{0};
	std::atomic<bool> gone{false};
	{
		Discovery discovery([&] { if(gone) late_calls++; });
		discovery.set_manual_hosts({name, "127.0.0.1"});
		discovery.set_active(true);
		discovery.set_manual_hosts({"127.0.0.1"});
		discovery.set_manual_hosts({name});
		discovery.set_active(false);
		discovery.set_active(true);
		HostProbe probe(name, 0, 50, [&](const ProbeResult &) { if(gone) late_calls++; });
	}
	gone = true;
	// Without the lookup, ending a service or a probe takes a few milliseconds
	CHECK(SDL_GetTicks() - started < 3000);
	SDL_Delay(300);
	CHECK_EQ(late_calls.load(), 0);
}

TEST(connection_grades)
{
	ProbeResult r;
	CHECK(grade_connection(r) == ConnectionGrade::None);
	r.sent = 20;
	CHECK(grade_connection(r) == ConnectionGrade::None); // nothing came back
	r.answered = 20;
	r.average_ms = 3;
	r.jitter_ms = 1;
	CHECK(grade_connection(r) == ConnectionGrade::Excellent);
	r.average_ms = 18;
	CHECK(grade_connection(r) == ConnectionGrade::Good);
	r.average_ms = 3;
	r.jitter_ms = 6;
	CHECK(grade_connection(r) == ConnectionGrade::Good);
	r.jitter_ms = 15;
	CHECK(grade_connection(r) == ConnectionGrade::Fair);
	r.jitter_ms = 1;
	r.average_ms = 45;
	CHECK(grade_connection(r) == ConnectionGrade::Fair);
	r.average_ms = 3;
	r.answered = 19; // one in twenty lost
	CHECK_NEAR(r.loss(), 0.05, 1e-9);
	CHECK(grade_connection(r) == ConnectionGrade::Fair);
	r.answered = 15;
	CHECK(grade_connection(r) == ConnectionGrade::Poor);
	r.answered = 20;
	r.average_ms = 120;
	CHECK(grade_connection(r) == ConnectionGrade::Poor);
	r.average_ms = 3;
	r.jitter_ms = 40;
	CHECK(grade_connection(r) == ConnectionGrade::Poor);

	CHECK_EQ(suggested_resolution(ConnectionGrade::Excellent), 1080);
	CHECK_EQ(suggested_resolution(ConnectionGrade::Good), 1080);
	CHECK_EQ(suggested_resolution(ConnectionGrade::Fair), 720);
	CHECK_EQ(suggested_resolution(ConnectionGrade::Poor), 540);
	CHECK_EQ(suggested_resolution(ConnectionGrade::None), 540);
}

TEST(probe_measures_a_console)
{
	FakeConsole console(false);
	CHECK(console.ok());
	if(!console.ok())
		return;
	std::atomic<int> calls{0};
	std::atomic<bool> finished{false};
	{
		HostProbe probe("127.0.0.1", 8, 20, [&](const ProbeResult &r) {
			calls++;
			if(r.finished)
				finished = true;
		});
		CHECK(wait_for(10000, [&] { return finished.load(); }));
		ProbeResult r = probe.result();
		CHECK(r.finished);
		CHECK_EQ(r.sent, 8);
		CHECK_EQ(r.answered, 8);
		CHECK_NEAR(r.loss(), 0.0, 1e-9);
		CHECK(r.average_ms > 0 && r.average_ms < 200);
		CHECK(r.worst_ms >= r.average_ms);
		CHECK(r.jitter_ms >= 0 && r.jitter_ms < 200);
		CHECK(grade_connection(r) != ConnectionGrade::None);
		// What the console said about itself came along
		CHECK(r.has_host);
		CHECK(r.host.ps5);
		CHECK(r.host.state == CHIAKI_DISCOVERY_HOST_STATE_READY);
		CHECK_EQ(r.host.name, std::string("Test PS5"));
		CHECK_EQ(r.host.running_app_titleid, std::string("PPSA00000"));
		CHECK_EQ(r.host.running_app_name, std::string("Some Game"));
	}
	CHECK(calls >= 8);
	CHECK(console.searches() >= 8);
}

TEST(probe_with_nothing_there)
{
	// Nobody answers on this machine's discovery ports
	std::atomic<bool> finished{false};
	uint64_t start = SDL_GetTicks();
	{
		HostProbe probe("127.0.0.1", 2, 10, [&](const ProbeResult &r) {
			if(r.finished)
				finished = true;
		});
		CHECK(wait_for(10000, [&] { return finished.load(); }));
		ProbeResult r = probe.result();
		CHECK_EQ(r.sent, 2);
		CHECK_EQ(r.answered, 0);
		CHECK_NEAR(r.loss(), 1.0, 1e-9);
		CHECK(!r.has_host);
		CHECK(grade_connection(r) == ConnectionGrade::None);
	}
	CHECK(SDL_GetTicks() - start < 6000);

	// A name that doesn't resolve: finished at once, nothing sent
	finished = false;
	{
		HostProbe probe("no such host.invalid", 5, 10, [&](const ProbeResult &r) {
			if(r.finished)
				finished = true;
		});
		CHECK(wait_for(10000, [&] { return finished.load(); }));
		CHECK_EQ(probe.result().sent, 0);
	}

	// One that runs until it is told to stop, stopped in the middle of waiting
	start = SDL_GetTicks();
	{
		HostProbe probe("127.0.0.1", 0, 15000, nullptr);
		SDL_Delay(50);
		CHECK(probe.result().sent >= 1);
		CHECK(!probe.result().finished);
	}
	CHECK(SDL_GetTicks() - start < 3000);
}
