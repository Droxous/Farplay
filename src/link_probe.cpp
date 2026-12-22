// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "link_probe.h"
#include "log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <ipexport.h>
#include <icmpapi.h>
#else
#include <arpa/inet.h>
#include <cstdio>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fp {

namespace {

// Later than this is as bad as no answer: a picture is due every 17 ms
constexpr double kRouterLateMs = 60;
constexpr double kConsoleLateMs = 120;
constexpr int kRouterTimeoutMs = 300;
constexpr int kRouterIntervalMs = 250;
constexpr int kConsoleIntervalMs = 500;

uint32_t parse_ipv4(const std::string &text)
{
	uint32_t address = 0;
	return inet_pton(AF_INET, text.c_str(), &address) == 1 ? address : 0;
}

// Most home routers have the first or the last address of their network
void add_usual_addresses(const LocalNetwork &network, uint32_t console, std::vector<uint32_t> &out)
{
	const uint32_t base = ntohl(network.address & network.netmask), last = base | ~ntohl(network.netmask);
	if(last - base < 3)
		return;
	for(uint32_t candidate : {htonl(base + 1), htonl(last - 1)})
		if(candidate != console && candidate != network.address)
			out.push_back(candidate);
}

} // namespace

#ifdef _WIN32

RouterInfo find_router(const std::string &console_address)
{
	RouterInfo info;
	const uint32_t console = parse_ipv4(console_address);
	// Without a console in one of the networks: the way out to the internet. This only
	// looks into the table of routes, nothing is sent.
	uint32_t way_out = 0;
	MIB_IPFORWARDROW route = {};
	if(GetBestRoute(htonl(0x08080808), 0, &route) == NO_ERROR)
		way_out = (uint32_t)route.dwForwardNextHop;

	ULONG size = sizeof(IP_ADAPTER_INFO);
	std::vector<uint8_t> buf(size);
	if(GetAdaptersInfo((PIP_ADAPTER_INFO)buf.data(), &size) == ERROR_BUFFER_OVERFLOW)
		buf.resize(size);
	if(GetAdaptersInfo((PIP_ADAPTER_INFO)buf.data(), &size) != NO_ERROR)
		return info;
	for(PIP_ADAPTER_INFO adapter = (PIP_ADAPTER_INFO)buf.data(); adapter; adapter = adapter->Next)
	{
		const uint32_t router = parse_ipv4(adapter->GatewayList.IpAddress.String);
		if(!router || (adapter->Type != IF_TYPE_IEEE80211 && adapter->Type != MIB_IF_TYPE_ETHERNET))
			continue;
		const uint32_t address = parse_ipv4(adapter->IpAddressList.IpAddress.String);
		const uint32_t mask = parse_ipv4(adapter->IpAddressList.IpMask.String);
		const bool has_console = console && mask && ((address ^ console) & mask) == 0;
		if(!has_console && router != way_out)
			continue;
		if(has_console || info.candidates.empty())
		{
			info.candidates.assign(1, router);
			info.medium = adapter->Type == IF_TYPE_IEEE80211 ? LinkMedium::Wifi : LinkMedium::Cable;
		}
		if(has_console)
			break;
	}
	// The console isn't asked about itself
	if(console && !info.candidates.empty() && info.candidates[0] == console)
		info.candidates.clear();
	return info;
}

struct Pinger::Impl
{
	HANDLE file = INVALID_HANDLE_VALUE;
	uint16_t number = 0;
	uint32_t token = 0;
};

Pinger::Pinger() : impl_(std::make_unique<Impl>())
{
	impl_->file = IcmpCreateFile();
	impl_->token = SDL_rand_bits();
}

Pinger::~Pinger()
{
	if(impl_->file != INVALID_HANDLE_VALUE)
		IcmpCloseHandle(impl_->file);
}

bool Pinger::ok() const
{
	return impl_->file != INVALID_HANDLE_VALUE;
}

double Pinger::ask(uint32_t address, int timeout_ms)
{
	if(!ok())
		return -1;
	// The system adds the header itself
	alignas(8) uint8_t reply[sizeof(ICMP_ECHO_REPLY) + sizeof(uint32_t) + 8 + 64];
	const Uint64 begin = SDL_GetTicksNS();
	const DWORD got = IcmpSendEcho(impl_->file, address, &impl_->token, sizeof(impl_->token), nullptr, reply, sizeof(reply), (DWORD)timeout_ms);
	const double ms = (double)(SDL_GetTicksNS() - begin) / 1e6;
	if(got == 0 || ((const ICMP_ECHO_REPLY *)reply)->Status != IP_SUCCESS)
		return -1;
	return ms;
}

#else

RouterInfo find_router(const std::string &console_address)
{
	RouterInfo info;
	const uint32_t console = parse_ipv4(console_address);
	const std::vector<LocalNetwork> networks = local_networks();
	const LocalNetwork *network = nullptr;
	for(const LocalNetwork &n : networks)
		if(console && ((n.address ^ console) & n.netmask) == 0)
			network = &n;

#if defined(__linux__) && !defined(__ANDROID__)
	// The table of routes: interface, destination, gateway, ... with numbers in hexadecimal
	if(FILE *file = std::fopen("/proc/net/route", "r"))
	{
		char line[256], name[64];
		std::string chosen;
		while(std::fgets(line, sizeof(line), file))
		{
			unsigned long destination = 0, gateway = 0;
			if(std::sscanf(line, "%63s %lx %lx", name, &destination, &gateway) != 3 || destination != 0 || gateway == 0)
				continue;
			const uint32_t router = (uint32_t)gateway;
			const bool has_console = network && ((router ^ network->address) & network->netmask) == 0;
			if(has_console || (!network && info.candidates.empty()))
			{
				info.candidates.assign(1, router);
				chosen = name;
			}
			if(has_console)
				break;
		}
		std::fclose(file);
		if(!chosen.empty())
		{
			struct stat st;
			info.medium = stat(("/sys/class/net/" + chosen + "/wireless").c_str(), &st) == 0 ? LinkMedium::Wifi : LinkMedium::Cable;
		}
	}
#endif
	if(info.candidates.empty())
	{
		if(!network && networks.size() == 1)
			network = &networks[0];
		if(network)
			add_usual_addresses(*network, console, info.candidates);
#if defined(__ANDROID__) || defined(SDL_PLATFORM_IOS)
		if(network)
			info.medium = LinkMedium::Wifi;
#endif
	}
	info.candidates.erase(std::remove(info.candidates.begin(), info.candidates.end(), console), info.candidates.end());
	return info;
}

struct Pinger::Impl
{
	int sock = -1;
	uint16_t number = 0;
	uint32_t token = 0;
};

Pinger::Pinger() : impl_(std::make_unique<Impl>())
{
	impl_->sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
	if(impl_->sock >= 0)
	{
		fcntl(impl_->sock, F_SETFD, FD_CLOEXEC);
		fcntl(impl_->sock, F_SETFL, fcntl(impl_->sock, F_GETFL, 0) | O_NONBLOCK);
	}
	impl_->token = SDL_rand_bits();
}

Pinger::~Pinger()
{
	if(impl_->sock >= 0)
		close(impl_->sock);
}

bool Pinger::ok() const
{
	return impl_->sock >= 0;
}

double Pinger::ask(uint32_t address, int timeout_ms)
{
	if(!ok())
		return -1;
	const std::vector<uint8_t> packet = question(++impl_->number, impl_->token);
	struct sockaddr_in to = {};
	to.sin_family = AF_INET;
	to.sin_addr.s_addr = address;
	const Uint64 begin = SDL_GetTicksNS();
	const Uint64 until = begin + (Uint64)timeout_ms * SDL_NS_PER_MS;
	// Not even getting it out (no network just now) means waiting all the same, or the
	// question would be repeated without a pause
	const bool sent = sendto(impl_->sock, packet.data(), packet.size(), 0, (struct sockaddr *)&to, sizeof(to)) == (ssize_t)packet.size();
	for(;;)
	{
		const Uint64 now = SDL_GetTicksNS();
		if(now >= until)
			return -1;
		struct pollfd waiting = {impl_->sock, POLLIN, 0};
		const int left_ms = (int)((until - now + SDL_NS_PER_MS - 1) / SDL_NS_PER_MS);
		if(!sent)
		{
			SDL_Delay((Uint32)left_ms);
			return -1;
		}
		if(poll(&waiting, 1, left_ms) <= 0)
			continue;
		uint8_t buf[256];
		const ssize_t got = recv(impl_->sock, buf, sizeof(buf), 0);
		if(got > 0 && is_answer(buf, (size_t)got, impl_->number, impl_->token))
			return (double)(SDL_GetTicksNS() - begin) / 1e6;
		if(got < 0)
			SDL_Delay(1); // an error report that came in; don't spin on it
	}
}

#endif

std::vector<uint8_t> Pinger::question(uint16_t number, uint32_t token)
{
	// An ICMP echo request: type, code, checksum, identifier, sequence number, then our token
	std::vector<uint8_t> out = {8, 0, 0, 0, (uint8_t)(token >> 8), (uint8_t)token, (uint8_t)(number >> 8), (uint8_t)number,
		(uint8_t)(token >> 24), (uint8_t)(token >> 16), (uint8_t)(token >> 8), (uint8_t)token};
	uint32_t sum = 0;
	for(size_t i = 0; i + 1 < out.size(); i += 2)
		sum += (uint32_t)out[i] << 8 | out[i + 1];
	while(sum >> 16)
		sum = (sum & 0xffff) + (sum >> 16);
	sum = ~sum & 0xffff;
	out[2] = (uint8_t)(sum >> 8);
	out[3] = (uint8_t)sum;
	return out;
}

bool Pinger::is_answer(const uint8_t *data, size_t size, uint16_t number, uint32_t token)
{
	// Some systems leave the IP header in front
	if(size >= 20 && data[0] >> 4 == 4)
	{
		const size_t header = (size_t)(data[0] & 15) * 4;
		if(header < 20 || header > size)
			return false;
		data += header;
		size -= header;
	}
	if(size < 12 || data[0] != 0 || data[1] != 0)
		return false;
	// Not the identifier: Linux puts its own there
	const uint32_t back = (uint32_t)data[8] << 24 | (uint32_t)data[9] << 16 | (uint32_t)data[10] << 8 | data[11];
	return (uint16_t)(data[6] << 8 | data[7]) == number && back == token;
}

struct RouterProbe::Impl
{
	std::string console_address;
	int count = 0;
	int interval_ms = 0;
	Callback callback;

	std::mutex mutex;
	std::condition_variable cv;
	bool stop = false;
	ProbeResult result;
	LinkMedium medium = LinkMedium::Unknown;
	double total_ms = 0;
	double jitter_total_ms = 0;
	double last_ms = -1;
	std::thread thread;

	bool stopped()
	{
		std::lock_guard<std::mutex> lock(mutex);
		return stop;
	}

	void run()
	{
		uint32_t router = 0;
		Pinger pinger;
		if(pinger.ok())
		{
			const RouterInfo info = find_router(console_address);
			{
				std::lock_guard<std::mutex> lock(mutex);
				medium = info.medium;
			}
			// Some routers don't answer to this at all; those can't be asked
			for(size_t i = 0; i < info.candidates.size() * 3 && !router; i++)
			{
				if(stopped())
					return;
				const uint32_t candidate = info.candidates[i % info.candidates.size()];
				if(pinger.ask(candidate, kRouterTimeoutMs) >= 0)
					router = candidate;
			}
		}
		if(!router)
			LOGI("Weak link finder: no router that answers was found");
		for(int n = 0; router && (count <= 0 || n < count); n++)
		{
			const auto asked = std::chrono::steady_clock::now();
			const double ms = pinger.ask(router, kRouterTimeoutMs);
			{
				std::lock_guard<std::mutex> lock(mutex);
				if(stop)
					return;
				note(ms);
			}
			if(callback)
				callback(ms);
			std::unique_lock<std::mutex> lock(mutex);
			if(cv.wait_until(lock, asked + std::chrono::milliseconds(interval_ms), [this] { return stop; }))
				return;
		}
		std::lock_guard<std::mutex> lock(mutex);
		result.finished = true;
	}

	void note(double ms)
	{
		result.sent++;
		result.last_ms = ms;
		if(ms < 0)
			return;
		result.answered++;
		total_ms += ms;
		result.average_ms = total_ms / result.answered;
		result.worst_ms = std::max(result.worst_ms, ms);
		if(last_ms >= 0)
		{
			jitter_total_ms += std::fabs(ms - last_ms);
			result.jitter_ms = jitter_total_ms / (result.answered - 1);
		}
		last_ms = ms;
	}
};

RouterProbe::RouterProbe(const std::string &console_address, int count, int interval_ms, Callback callback)
	: impl_(std::make_unique<Impl>())
{
	impl_->console_address = console_address;
	impl_->count = count;
	impl_->interval_ms = std::max(10, interval_ms);
	impl_->callback = std::move(callback);
	Impl *raw = impl_.get();
	try
	{
		impl_->thread = std::thread([raw] { raw->run(); });
	}
	catch(const std::system_error &)
	{
		impl_->result.finished = true;
	}
}

RouterProbe::~RouterProbe()
{
	{
		std::lock_guard<std::mutex> lock(impl_->mutex);
		impl_->stop = true;
	}
	impl_->cv.notify_all();
	if(impl_->thread.joinable())
		impl_->thread.join();
}

ProbeResult RouterProbe::result()
{
	std::lock_guard<std::mutex> lock(impl_->mutex);
	return impl_->result;
}

LinkMedium RouterProbe::medium()
{
	std::lock_guard<std::mutex> lock(impl_->mutex);
	return impl_->medium;
}

void LinkWatch::second(bool trouble, const LinkSecond &answers)
{
	std::move(last_ + 1, last_ + kSpan, last_);
	last_[kSpan - 1] = {trouble, answers};
	if(known_ < kSpan && ++known_ < kSpan)
		return;
	// The second in the middle can be judged now. Around a troubled one the answers may be
	// missing a little earlier, or be given up on up to a second later.
	bool any_trouble = false;
	for(const Entry &e : last_)
		any_trouble |= e.trouble;
	const bool middle = last_[2].trouble;
	if(any_trouble && !middle)
		return; // neither one nor the other
	int router_asked = 0, router_bad = 0, console_asked = 0, console_bad = 0;
	for(int i = 1; i < kSpan; i++)
	{
		router_asked += last_[i].answers.router_asked;
		router_bad += last_[i].answers.router_bad;
		console_asked += last_[i].answers.console_asked;
		console_bad += last_[i].answers.console_bad;
	}
	auto count = [](Tally &tally, int asked, int bad) {
		if(!asked)
			return;
		tally.windows++;
		if(bad)
			tally.hit++;
	};
	count(middle ? router_trouble_ : router_calm_, router_asked, router_bad);
	count(middle ? console_trouble_ : console_calm_, console_asked, console_bad);
}

bool LinkWatch::affected(const Tally &trouble, const Tally &calm)
{
	// Missing answers in at least half of the troubled seconds, and clearly more often than
	// when all was well
	return trouble.hit >= 2 && trouble.share() >= 0.5 && trouble.share() >= 2.0 * calm.share();
}

WeakLink LinkWatch::verdict() const
{
	// Trouble that comes every few seconds leaves few calm ones to compare with. Whoever
	// answered all through it needs no comparison.
	constexpr int kTroubledSeconds = 3, kCalmSeconds = 6;
	auto known = [](const Tally &trouble, const Tally &calm) {
		return trouble.windows >= kTroubledSeconds && (calm.windows >= kCalmSeconds || (trouble.windows >= 10 && trouble.share() <= 0.1));
	};
	const bool router = known(router_trouble_, router_calm_), console = known(console_trouble_, console_calm_);
	if(!router)
		return WeakLink::Unknown; // whether the console alone fell silent can't be told
	if(affected(router_trouble_, router_calm_))
		return WeakLink::ThisSide;
	// A router that often doesn't answer anyway says nothing by not answering
	if(router_calm_.share() > 0.4)
		return WeakLink::Unknown;
	if(!home_)
		return WeakLink::BeyondRouter;
	if(!console)
		return WeakLink::Unknown;
	if(affected(console_trouble_, console_calm_))
		return WeakLink::ConsoleSide;
	return console_calm_.share() > 0.4 ? WeakLink::Unknown : WeakLink::Neither;
}

std::string weak_link_label(WeakLink link, LinkMedium medium)
{
	switch(link)
	{
		case WeakLink::ThisSide: return medium == LinkMedium::Wifi ? "this device's Wi-Fi" : "between this device and the router";
		case WeakLink::ConsoleSide: return "between the router and the console";
		case WeakLink::BeyondRouter: return "beyond your router";
		default: return std::string();
	}
}

std::string weak_link_text(WeakLink link, LinkMedium medium)
{
	switch(link)
	{
		case WeakLink::ThisSide:
			if(medium == LinkMedium::Wifi)
				return "The weak link is this device's Wi-Fi: when the stream had trouble, the router didn't answer this device in time either. "
					"A cable here, being closer to the router, or its 5 GHz band helps; changing something at the console would not.";
			if(medium == LinkMedium::Cable)
				return "The weak link is between this device and the router, although it is connected by cable: when the stream had trouble, "
					"the router didn't answer in time either. The cable, a powerline adapter or a repeater on the way, or the router itself is worth a look.";
			return "The weak link is between this device and the router: when the stream had trouble, the router didn't answer in time either. "
				"A cable here instead of Wi-Fi, or being closer to the router, helps; changing something at the console would not.";
		case WeakLink::ConsoleSide:
			return "The weak link is between the router and the console: when the stream had trouble, the console didn't answer in time but the router did. "
				"A network cable for the console is what helps; changing something at this device would not.";
		case WeakLink::BeyondRouter:
			return "The weak link is beyond the router here: when the stream had trouble, the router still answered. "
				"That leaves the internet connection here, the way in between, and the network at home with the console on it.";
		case WeakLink::Neither:
			return "When the stream had trouble, both the router and the console still answered in time. So neither connection dropped out: "
				"the stream was more than the network could carry at that moment, which a lower bitrate helps against, or the console was busy.";
		default:
			return std::string();
	}
}

LinkProbe::LinkProbe(const std::string &console_address, HostCallback on_host)
{
	if(!console_address.empty())
		console_ = std::make_unique<HostProbe>(console_address, 0, kConsoleIntervalMs, [this, on_host = std::move(on_host)](const ProbeResult &result) {
			{
				std::lock_guard<std::mutex> lock(mutex_);
				counted_.console_asked++;
				if(result.last_ms < 0 || result.last_ms > kConsoleLateMs)
					counted_.console_bad++;
			}
			if(on_host && result.has_host && result.last_ms >= 0)
				on_host(result.host);
		});
	router_ = std::make_unique<RouterProbe>(console_address, 0, kRouterIntervalMs, [this](double ms) {
		std::lock_guard<std::mutex> lock(mutex_);
		counted_.router_asked++;
		if(ms < 0 || ms > kRouterLateMs)
			counted_.router_bad++;
		if(counted_.router_ms.size() < 100)
			counted_.router_ms.push_back((float)ms);
	});
}

LinkProbe::~LinkProbe()
{
	// Before the counters they write to
	router_.reset();
	console_.reset();
}

LinkSecond LinkProbe::take()
{
	std::lock_guard<std::mutex> lock(mutex_);
	LinkSecond out = counted_;
	counted_ = LinkSecond();
	return out;
}

} // namespace fp
