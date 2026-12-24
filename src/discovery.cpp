// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "discovery.h"
#include "log.h"
#include "util.h"

#include <chiaki/session.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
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
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#endif

namespace fp {

namespace {

constexpr uint64_t kPingMs = 500;
constexpr size_t kHostsMax = 16;
constexpr uint64_t kDropPings = 3;

} // namespace

std::vector<LocalNetwork> local_networks()
{
	std::vector<LocalNetwork> out;
	auto add = [&out](uint32_t address, uint32_t netmask) {
		if(address == 0 || netmask == 0)
			return;
		for(const auto &n : out)
			if(n.address == address)
				return;
		out.push_back({address, netmask});
	};
#ifdef _WIN32
	ULONG size = sizeof(IP_ADAPTER_INFO);
	std::vector<uint8_t> buf(size);
	if(GetAdaptersInfo((PIP_ADAPTER_INFO)buf.data(), &size) == ERROR_BUFFER_OVERFLOW)
		buf.resize(size);
	if(GetAdaptersInfo((PIP_ADAPTER_INFO)buf.data(), &size) != NO_ERROR)
		return out;
	for(PIP_ADAPTER_INFO adapter = (PIP_ADAPTER_INFO)buf.data(); adapter; adapter = adapter->Next)
	{
		if(adapter->Type != IF_TYPE_IEEE80211 && adapter->Type != MIB_IF_TYPE_ETHERNET)
			continue;
		for(IP_ADDR_STRING *str = &adapter->IpAddressList; str; str = str->Next)
		{
			uint32_t address = 0, mask = 0;
			if(inet_pton(AF_INET, str->IpAddress.String, &address) != 1 || address == 0)
				continue;
			if(inet_pton(AF_INET, str->IpMask.String, &mask) != 1)
				continue;
			add(address, mask);
		}
	}
#else
	struct ifaddrs *addrs = nullptr;
	if(getifaddrs(&addrs) != 0)
		return out;
	for(struct ifaddrs *cur = addrs; cur; cur = cur->ifa_next)
	{
		if(!cur->ifa_addr || cur->ifa_addr->sa_family != AF_INET || !cur->ifa_netmask)
			continue;
		if((cur->ifa_flags & (IFF_UP | IFF_RUNNING | IFF_LOOPBACK | IFF_BROADCAST)) != (IFF_UP | IFF_RUNNING | IFF_BROADCAST))
			continue;
		add(((struct sockaddr_in *)cur->ifa_addr)->sin_addr.s_addr, ((struct sockaddr_in *)cur->ifa_netmask)->sin_addr.s_addr);
	}
	freeifaddrs(addrs);
#endif
	return out;
}

namespace {

// IPv4 broadcast address of every usable network interface (network byte order)
std::vector<uint32_t> broadcast_addresses()
{
	std::vector<uint32_t> out;
	for(const auto &n : local_networks())
	{
		uint32_t b = n.address | ~n.netmask;
		if(std::find(out.begin(), out.end(), b) == out.end())
			out.push_back(b);
	}
	return out;
}

// On Windows a UDP socket reports "connection reset" the next time it is read after
// something it sent was answered with "port unreachable", which is what every computer
// that isn't a console answers. The streaming core's receive loop ends at the first
// error, so a single such answer would stop discovery for good. Don't have them reported.
void ignore_unreachable_answers(chiaki_socket_t sock)
{
#ifdef _WIN32
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#ifndef SIO_UDP_NETRESET
#define SIO_UDP_NETRESET _WSAIOW(IOC_VENDOR, 15)
#endif
	BOOL report = FALSE;
	DWORD returned = 0;
	WSAIoctl(sock, SIO_UDP_CONNRESET, &report, sizeof(report), nullptr, 0, &returned, nullptr, nullptr);
	WSAIoctl(sock, SIO_UDP_NETRESET, &report, sizeof(report), nullptr, 0, &returned, nullptr, nullptr);
#else
	(void)sock;
#endif
}

DiscoveredHost convert_host(const ChiakiDiscoveryHost *h, bool manual, const std::string &manual_host)
{
	DiscoveredHost o;
	o.state = h->state;
	o.ps5 = chiaki_discovery_host_is_ps5((ChiakiDiscoveryHost *)h);
	// The core reads the version without looking whether there is one. Anything on the
	// network can answer, and not all that does is a console.
	o.target = h->system_version ? chiaki_discovery_host_system_version_target((ChiakiDiscoveryHost *)h)
		: o.ps5 ? CHIAKI_TARGET_PS5_UNKNOWN : CHIAKI_TARGET_PS4_UNKNOWN;
	o.request_port = h->host_request_port;
	auto str = [](const char *s) { return s ? std::string(s) : std::string(); };
	o.addr = str(h->host_addr);
	o.name = str(h->host_name);
	o.type = str(h->host_type);
	o.id = str(h->host_id);
	o.system_version = str(h->system_version);
	o.protocol_version = str(h->device_discovery_protocol_version);
	o.running_app_name = str(h->running_app_name);
	o.running_app_titleid = str(h->running_app_titleid);
	std::vector<uint8_t> mac;
	if(hex_decode(o.id, mac) && mac.size() == 6)
	{
		std::copy(mac.begin(), mac.end(), o.mac.begin());
		o.mac_valid = true;
	}
	o.manual = manual;
	o.manual_host = manual_host;
	// The core has no room for the sender's address when that is an IPv6 one
	if(manual && manual_host.find(':') != std::string::npos)
		o.addr = manual_host;
	return o;
}

// Looking up a name can take many seconds when nobody answers, and can't be interrupted
bool needs_lookup(const std::string &host)
{
	uint8_t address[sizeof(struct in6_addr)];
	return inet_pton(AF_INET, host.c_str(), address) != 1 && host.find(':') == std::string::npos;
}

} // namespace

// What a service's thread needs from the Discovery it belongs to. It outlives it when the
// thread is still looking up a name.
struct Discovery::Shared
{
	std::mutex mutex; // guards the hosts stored in the services
	ChangedCallback changed;
	std::mutex changed_mutex;

	void notify()
	{
		std::lock_guard<std::mutex> lock(changed_mutex);
		if(changed)
			changed();
	}
};

struct Discovery::Service
{
	std::shared_ptr<Shared> shared;
	bool manual = false;
	bool running = false;
	std::string manual_host;
	ChiakiDiscoveryService service{};
	std::vector<DiscoveredHost> hosts; // guarded by shared->mutex

	// Ending a service waits for its thread. While that is looking up a name, this happens
	// in the background instead of holding up the whole app.
	static void end(std::unique_ptr<Service> service)
	{
		if(!service || !service->manual || !needs_lookup(service->manual_host))
			return;
		Service *raw = service.release();
		try
		{
			std::thread([raw] { delete raw; }).detach();
		}
		catch(const std::system_error &)
		{
			delete raw;
		}
	}

	~Service()
	{
		if(running)
			chiaki_discovery_service_fini(&service);
	}
};

// Sweeps the local network by asking each address on it directly.
struct Discovery::Scan
{
	static constexpr int kTickMs = 1000;
	static constexpr int kTicksPerSweep = 4;
	static constexpr int kDropTicks = 4;

	struct Entry
	{
		DiscoveredHost host;
		uint32_t address = 0;
		int last_tick = 0;
	};

	Discovery *owner = nullptr;
	ChiakiDiscovery discovery{};
	ChiakiDiscoveryThread thread{};
	bool discovery_ok = false;
	bool thread_ok = false;
	std::thread sender;
	std::mutex wait_mutex;
	std::condition_variable wait_cv;
	bool stop = false;                // guarded by wait_mutex
	std::atomic<int> sweeps_left{0};
	std::atomic<int> tick{0};
	std::vector<Entry> entries;       // guarded by owner->shared_->mutex

	~Scan()
	{
		{
			std::lock_guard<std::mutex> lock(wait_mutex);
			stop = true;
		}
		wait_cv.notify_all();
		if(sender.joinable())
			sender.join();
		if(thread_ok)
			chiaki_discovery_thread_stop(&thread);
		if(discovery_ok)
			chiaki_discovery_fini(&discovery);
	}

	static void host_cb(ChiakiDiscoveryHost *host, void *user)
	{
		Scan *scan = (Scan *)user;
		DiscoveredHost h = convert_host(host, false, std::string());
		uint32_t address = 0;
		if(h.addr.empty() || inet_pton(AF_INET, h.addr.c_str(), &address) != 1)
			return;
		bool changed = false;
		{
			std::lock_guard<std::mutex> lock(scan->owner->shared_->mutex);
			auto it = std::find_if(scan->entries.begin(), scan->entries.end(), [&](const Entry &e) { return e.address == address; });
			if(it == scan->entries.end())
			{
				scan->entries.push_back({h, address, scan->tick.load()});
				changed = true;
			}
			else
			{
				changed = it->host.state != h.state || it->host.name != h.name || it->host.running_app_name != h.running_app_name;
				it->host = h;
				it->last_tick = scan->tick.load();
			}
		}
		if(changed)
			scan->owner->shared_->notify();
	}

	void send_to(uint32_t address)
	{
		static const struct { uint16_t port; const char *version; } kinds[] = {
			{CHIAKI_DISCOVERY_PORT_PS5, CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS5},
			{CHIAKI_DISCOVERY_PORT_PS4, CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS4},
		};
		for(const auto &kind : kinds)
		{
			ChiakiDiscoveryPacket packet = {};
			packet.cmd = CHIAKI_DISCOVERY_CMD_SRCH;
			packet.protocol_version = (char *)kind.version;
			char buf[256];
			int len = chiaki_discovery_packet_fmt(buf, sizeof(buf), &packet);
			if(len <= 0 || (size_t)len >= sizeof(buf))
				continue;
			struct sockaddr_in to = {};
			to.sin_family = AF_INET;
			to.sin_addr.s_addr = address;
			to.sin_port = htons(kind.port);
			// Failures are expected (addresses nobody has) and not worth a log line each
			sendto(discovery.socket, buf, (size_t)len + 1, 0, (struct sockaddr *)&to, sizeof(to));
		}
	}

	void run()
	{
		for(;;)
		{
			int now = ++tick;
			std::vector<uint32_t> targets;
			bool dropped = false;
			{
				std::lock_guard<std::mutex> lock(owner->shared_->mutex);
				size_t before = entries.size();
				entries.erase(std::remove_if(entries.begin(), entries.end(),
					[now](const Entry &e) { return now - e.last_tick > kDropTicks; }), entries.end());
				dropped = entries.size() != before;
				for(const auto &e : entries)
					targets.push_back(e.address);
			}
			if(dropped)
				owner->shared_->notify();

			bool sweep = sweeps_left > 0 && (now - 1) % kTicksPerSweep == 0;
			if(sweep)
			{
				sweeps_left--;
				for(const auto &n : local_networks())
				{
					if(!is_local_address_v4(n.address))
						continue;
					for(uint32_t a : subnet_host_addresses(n.address, n.netmask))
						if(std::find(targets.begin(), targets.end(), a) == targets.end())
							targets.push_back(a);
				}
			}
			size_t sent = 0;
			for(uint32_t a : targets)
			{
				send_to(a);
				// Spread a sweep out a little rather than sending it in one burst
				if(++sent % 16 == 0)
				{
					std::unique_lock<std::mutex> lock(wait_mutex);
					if(wait_cv.wait_for(lock, std::chrono::milliseconds(4), [this] { return stop; }))
						return;
				}
			}
			std::unique_lock<std::mutex> lock(wait_mutex);
			if(wait_cv.wait_for(lock, std::chrono::milliseconds(kTickMs), [this] { return stop; }))
				return;
		}
	}

	static bool is_local_address_v4(uint32_t address)
	{
		char text[INET_ADDRSTRLEN] = {0};
		if(!inet_ntop(AF_INET, &address, text, sizeof(text)))
			return false;
		return is_local_address(text);
	}
};

std::vector<uint32_t> subnet_host_addresses(uint32_t own_address, uint32_t netmask, size_t max_hosts)
{
	std::vector<uint32_t> out;
	uint32_t own = ntohl(own_address);
	uint32_t mask = ntohl(netmask);
	if(mask == 0xffffffffu || mask == 0)
		return out;
	uint32_t host_bits = ~mask;
	// Too big to sweep: stay in our own corner of it
	if((size_t)host_bits - 1 > max_hosts)
	{
		mask = 0xffffff00u;
		host_bits = 0xffu;
	}
	uint32_t network = own & mask;
	for(uint32_t h = 1; h < host_bits; h++)
	{
		uint32_t a = network | h;
		if(a != own)
			out.push_back(htonl(a));
	}
	return out;
}

Discovery::Discovery(ChangedCallback changed) : shared_(std::make_shared<Shared>())
{
	shared_->changed = std::move(changed);
}

void Discovery::scan_network(int sweeps)
{
	if(!active_)
		return;
	if(scan_)
	{
		scan_->sweeps_left = sweeps;
		return;
	}
	auto scan = std::make_unique<Scan>();
	scan->owner = this;
	if(chiaki_discovery_init(&scan->discovery, quiet_log(), AF_INET) != CHIAKI_ERR_SUCCESS)
		return;
	scan->discovery_ok = true;
	ignore_unreachable_answers(scan->discovery.socket);
	if(chiaki_discovery_thread_start(&scan->thread, &scan->discovery, Scan::host_cb, scan.get()) != CHIAKI_ERR_SUCCESS)
		return;
	scan->thread_ok = true;
	scan->sweeps_left = sweeps;
	Scan *raw = scan.get();
	scan->sender = std::thread([raw] { raw->run(); });
	scan_ = std::move(scan);
}

bool Discovery::scanning() const
{
	return scan_ && scan_->sweeps_left > 0;
}

Discovery::~Discovery()
{
	set_active(false);
	// A service that is still ending has nobody to tell any more
	std::lock_guard<std::mutex> lock(shared_->changed_mutex);
	shared_->changed = nullptr;
}

void Discovery::hosts_cb(ChiakiDiscoveryHost *hosts, size_t hosts_count, void *user)
{
	Service *service = (Service *)user;
	std::vector<DiscoveredHost> list;
	list.reserve(hosts_count);
	for(size_t i = 0; i < hosts_count; i++)
		list.push_back(convert_host(hosts + i, service->manual, service->manual_host));
	{
		std::lock_guard<std::mutex> lock(service->shared->mutex);
		service->hosts = std::move(list);
	}
	service->shared->notify();
}

std::unique_ptr<Discovery::Service> Discovery::make_broadcast_service()
{
	auto service = std::make_unique<Service>();
	service->shared = shared_;

	ChiakiDiscoveryServiceOptions options = {};
	options.ping_ms = kPingMs;
	options.hosts_max = kHostsMax;
	options.host_drop_pings = kDropPings;
	options.cb = hosts_cb;
	options.cb_user = service.get();

	struct sockaddr_storage addr = {};
	std::vector<struct sockaddr_storage> broadcasts;
	struct sockaddr_in in = {};
	in.sin_family = AF_INET;
	in.sin_addr.s_addr = 0xffffffff; // 255.255.255.255
	memcpy(&addr, &in, sizeof(in));
	options.send_addr_size = sizeof(in);
	// The limited broadcast only leaves through one interface on some systems, so also
	// send to the directed broadcast address of each one
	for(uint32_t b : broadcast_addresses())
	{
		struct sockaddr_in bin = {};
		bin.sin_family = AF_INET;
		bin.sin_addr.s_addr = b;
		struct sockaddr_storage storage = {};
		memcpy(&storage, &bin, sizeof(bin));
		broadcasts.push_back(storage);
	}
	if(!broadcasts.empty())
	{
		options.broadcast_addrs = broadcasts.data();
		options.broadcast_num = broadcasts.size();
	}
	options.send_addr = &addr;

	ChiakiErrorCode err = chiaki_discovery_service_init(&service->service, &options, quiet_log());
	if(err != CHIAKI_ERR_SUCCESS)
	{
		LOGE("Could not start console discovery: %s", chiaki_error_string(err));
		return nullptr;
	}
	ignore_unreachable_answers(service->service.discovery.socket);
	service->running = true;
	return service;
}

std::unique_ptr<Discovery::Service> Discovery::make_manual_service(const std::string &host)
{
	auto service = std::make_unique<Service>();
	service->shared = shared_;
	service->manual = true;
	service->manual_host = host;

	ChiakiDiscoveryServiceOptions options = {};
	options.ping_ms = kPingMs;
	options.ping_initial_ms = kPingMs;
	options.hosts_max = 1;
	options.host_drop_pings = kDropPings;
	options.cb = hosts_cb;
	options.cb_user = service.get();
	std::string host_copy = host;
	options.send_host = host_copy.data();
	struct sockaddr_storage addr = {};
	if(host.find(':') != std::string::npos)
	{
		addr.ss_family = AF_INET6;
		options.send_addr_size = sizeof(struct sockaddr_in6);
	}
	else
	{
		addr.ss_family = AF_INET;
		options.send_addr_size = sizeof(struct sockaddr_in);
	}
	options.send_addr = &addr;

	ChiakiErrorCode err = chiaki_discovery_service_init(&service->service, &options, quiet_log());
	if(err != CHIAKI_ERR_SUCCESS)
	{
		LOGW("Could not start discovery for %s: %s", host.c_str(), chiaki_error_string(err));
		return nullptr;
	}
	ignore_unreachable_answers(service->service.discovery.socket);
	service->running = true;
	return service;
}

void Discovery::set_active(bool active)
{
	if(active == active_)
		return;
	active_ = active;
	if(active)
	{
		// Not over IPv6: the streaming core has no room for the address of whoever answers
		// there, so nothing could be connected to
		service_v4_ = make_broadcast_service();
		rebuild_manual_services();
	}
	else
	{
		// Stopping a service joins its thread, whose callback takes the mutex, so never hold it here
		service_v4_.reset();
		for(auto &s : manual_services_)
			Service::end(std::move(s));
		manual_services_.clear();
		scan_.reset();
	}
}

void Discovery::set_manual_hosts(const std::vector<std::string> &hosts)
{
	std::vector<std::string> unique;
	for(const auto &h : hosts)
	{
		std::string t = trim(h);
		if(!t.empty() && std::find(unique.begin(), unique.end(), t) == unique.end())
			unique.push_back(t);
	}
	if(unique == manual_hosts_)
		return;
	manual_hosts_ = unique;
	if(active_)
		rebuild_manual_services();
}

void Discovery::rebuild_manual_services()
{
	// Drop services whose address is gone, keep the ones that are still wanted
	std::vector<std::unique_ptr<Service>> keep;
	for(auto &s : manual_services_)
	{
		if(std::find(manual_hosts_.begin(), manual_hosts_.end(), s->manual_host) != manual_hosts_.end())
			keep.push_back(std::move(s));
		else
			Service::end(std::move(s));
	}
	manual_services_.clear();
	manual_services_ = std::move(keep);
	for(const auto &host : manual_hosts_)
	{
		bool exists = std::any_of(manual_services_.begin(), manual_services_.end(),
			[&](const std::unique_ptr<Service> &s) { return s->manual_host == host; });
		if(exists)
			continue;
		if(auto s = make_manual_service(host))
			manual_services_.push_back(std::move(s));
	}
}

std::vector<DiscoveredHost> Discovery::hosts()
{
	std::vector<DiscoveredHost> out;
	std::lock_guard<std::mutex> lock(shared_->mutex);
	auto add = [&out](const DiscoveredHost &h) {
		for(auto &existing : out)
		{
			// The same console may answer the broadcast and at an address that was typed in.
			// Both answers are kept (the home screen merges them), so that it knows which
			// typed-in address belongs to which console.
			if(existing.addr == h.addr && existing.manual_host == h.manual_host)
				return;
		}
		out.push_back(h);
	};
	if(service_v4_)
		for(const auto &h : service_v4_->hosts)
			add(h);
	for(const auto &s : manual_services_)
		for(const auto &h : s->hosts)
			add(h);
	if(scan_)
		for(const auto &e : scan_->entries)
			add(e.host);
	return out;
}

bool regist_key_to_credential(const char *regist_key, uint64_t &credential)
{
	size_t len = 0;
	while(len < CHIAKI_SESSION_AUTH_SIZE && regist_key[len])
		len++;
	if(len == 0 || len > 8)
		return false;
	uint64_t value = 0;
	for(size_t i = 0; i < len; i++)
	{
		char c = regist_key[i];
		int digit;
		if(c >= '0' && c <= '9')
			digit = c - '0';
		else if(c >= 'a' && c <= 'f')
			digit = c - 'a' + 10;
		else if(c >= 'A' && c <= 'F')
			digit = c - 'A' + 10;
		else
			return false;
		value = (value << 4) | (uint64_t)digit;
	}
	credential = value;
	return true;
}

// ---------------------------------------------------------------------------
// HostProbe
// ---------------------------------------------------------------------------

ConnectionGrade grade_connection(const ProbeResult &r)
{
	if(r.answered <= 0)
		return ConnectionGrade::None;
	double loss = r.loss();
	if(loss > 0.10 || r.average_ms > 80 || r.jitter_ms > 30)
		return ConnectionGrade::Poor;
	if(loss > 0.02 || r.average_ms > 30 || r.jitter_ms > 10)
		return ConnectionGrade::Fair;
	if(r.average_ms > 10 || r.jitter_ms > 4)
		return ConnectionGrade::Good;
	return ConnectionGrade::Excellent;
}

int suggested_resolution(ConnectionGrade grade)
{
	switch(grade)
	{
		case ConnectionGrade::Excellent:
		case ConnectionGrade::Good:
			return 1080;
		case ConnectionGrade::Fair:
			return 720;
		default:
			return 540;
	}
}

struct HostProbe::Impl
{
	// An answer later than this counts as none
	static constexpr int kAnswerTimeoutMs = 1000;

	std::string address;
	int count = 0;
	int interval_ms = 100;
	Callback callback;
	std::mutex callback_mutex; // held while it runs, so that it can be taken away

	ChiakiDiscovery discovery{};
	ChiakiDiscoveryThread thread{};
	bool discovery_ok = false;
	bool thread_ok = false;
	std::thread sender;

	std::mutex mutex;
	std::condition_variable cv;
	bool stop = false;
	bool awaiting = false;
	uint64_t sent_ns = 0;
	double total_ms = 0;
	double last_ms = -1;
	double jitter_total_ms = 0;
	int jitter_count = 0;
	ProbeResult result;

	~Impl()
	{
		{
			std::lock_guard<std::mutex> lock(mutex);
			stop = true;
		}
		cv.notify_all();
		if(sender.joinable())
			sender.join();
		if(thread_ok)
			chiaki_discovery_thread_stop(&thread);
		if(discovery_ok)
			chiaki_discovery_fini(&discovery);
	}

	static void host_cb(ChiakiDiscoveryHost *host, void *user)
	{
		Impl *self = (Impl *)user;
		uint64_t now = SDL_GetTicksNS();
		DiscoveredHost h = convert_host(host, true, self->address);
		{
			std::lock_guard<std::mutex> lock(self->mutex);
			self->result.host = h;
			self->result.has_host = true;
			if(!self->awaiting)
				return; // the second answer to one question, or one that came too late
			self->awaiting = false;
			double ms = (double)(now - self->sent_ns) / 1e6;
			self->result.answered++;
			self->total_ms += ms;
			self->result.average_ms = self->total_ms / self->result.answered;
			self->result.worst_ms = std::max(self->result.worst_ms, ms);
			if(self->last_ms >= 0)
			{
				self->jitter_total_ms += std::fabs(ms - self->last_ms);
				self->jitter_count++;
				self->result.jitter_ms = self->jitter_total_ms / self->jitter_count;
			}
			self->last_ms = ms;
		}
		self->cv.notify_all();
	}

	void finish()
	{
		ProbeResult copy;
		{
			std::lock_guard<std::mutex> lock(mutex);
			result.finished = true;
			copy = result;
		}
		report(copy);
	}

	void report(const ProbeResult &r)
	{
		std::lock_guard<std::mutex> lock(callback_mutex);
		if(callback)
			callback(r);
	}

	void run()
	{
		struct addrinfo hints = {};
		hints.ai_family = AF_INET;
		hints.ai_socktype = SOCK_DGRAM;
		struct addrinfo *found = nullptr;
		struct sockaddr_in to = {};
		if(getaddrinfo(address.c_str(), nullptr, &hints, &found) != 0 || !found)
		{
			finish();
			return;
		}
		std::memcpy(&to, found->ai_addr, std::min((size_t)found->ai_addrlen, sizeof(to)));
		freeaddrinfo(found);

		static const struct { uint16_t port; const char *version; } kinds[] = {
			{CHIAKI_DISCOVERY_PORT_PS5, CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS5},
			{CHIAKI_DISCOVERY_PORT_PS4, CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS4},
		};
		for(int n = 0; count <= 0 || n < count; n++)
		{
			{
				std::lock_guard<std::mutex> lock(mutex);
				if(stop)
					return;
				awaiting = true;
				sent_ns = SDL_GetTicksNS();
				result.sent++;
			}
			for(const auto &kind : kinds)
			{
				ChiakiDiscoveryPacket packet = {};
				packet.cmd = CHIAKI_DISCOVERY_CMD_SRCH;
				packet.protocol_version = (char *)kind.version;
				char buf[256];
				int len = chiaki_discovery_packet_fmt(buf, sizeof(buf), &packet);
				if(len <= 0 || (size_t)len >= sizeof(buf))
					continue;
				to.sin_port = htons(kind.port);
				sendto(discovery.socket, buf, (size_t)len + 1, 0, (struct sockaddr *)&to, sizeof(to));
			}
			ProbeResult copy;
			{
				std::unique_lock<std::mutex> lock(mutex);
				auto asked = std::chrono::steady_clock::now();
				cv.wait_for(lock, std::chrono::milliseconds(kAnswerTimeoutMs), [this] { return stop || !awaiting; });
				if(stop)
					return;
				result.last_ms = awaiting ? -1 : last_ms;
				awaiting = false;
				copy = result;
				lock.unlock();
				report(copy);
				lock.lock();
				// The rest of the interval, counted from the question
				cv.wait_until(lock, asked + std::chrono::milliseconds(interval_ms), [this] { return stop; });
				if(stop)
					return;
			}
		}
		finish();
	}
};

HostProbe::HostProbe(const std::string &address, int count, int interval_ms, Callback callback)
	: impl_(std::make_unique<Impl>())
{
	impl_->address = address;
	impl_->count = count;
	impl_->interval_ms = std::max(10, interval_ms);
	impl_->callback = std::move(callback);
	// Whoever asked has to hear about it, but only after having got this object
	Impl *raw = impl_.get();
	auto give_up = [raw] { raw->sender = std::thread([raw] { raw->finish(); }); };
	if(chiaki_discovery_init(&impl_->discovery, app_log(), AF_INET) != CHIAKI_ERR_SUCCESS)
	{
		give_up();
		return;
	}
	impl_->discovery_ok = true;
	ignore_unreachable_answers(impl_->discovery.socket);
	if(chiaki_discovery_thread_start(&impl_->thread, &impl_->discovery, Impl::host_cb, impl_.get()) != CHIAKI_ERR_SUCCESS)
	{
		give_up();
		return;
	}
	impl_->thread_ok = true;
	impl_->sender = std::thread([raw] { raw->run(); });
}

HostProbe::~HostProbe()
{
	if(!needs_lookup(impl_->address))
		return;
	// The thread may be stuck looking up the name: it ends in the background, and has
	// nobody to report to from here on
	{
		std::lock_guard<std::mutex> lock(impl_->callback_mutex);
		impl_->callback = nullptr;
	}
	Impl *raw = impl_.release();
	try
	{
		std::thread([raw] { delete raw; }).detach();
	}
	catch(const std::system_error &)
	{
		delete raw;
	}
}

ProbeResult HostProbe::result()
{
	std::lock_guard<std::mutex> lock(impl_->mutex);
	return impl_->result;
}

bool Discovery::is_name(const std::string &host)
{
	return !host.empty() && needs_lookup(host);
}

std::string Discovery::look_up(const std::string &name)
{
	struct addrinfo hints = {};
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_DGRAM;
	struct addrinfo *found = nullptr;
	if(getaddrinfo(name.c_str(), nullptr, &hints, &found) != 0 || !found)
		return std::string();
	struct sockaddr_in at = {};
	std::memcpy(&at, found->ai_addr, std::min((size_t)found->ai_addrlen, sizeof(at)));
	freeaddrinfo(found);
	char text[INET_ADDRSTRLEN] = "";
	inet_ntop(AF_INET, &at.sin_addr, text, sizeof(text));
	return text;
}

bool Discovery::wakeup(const std::string &host, const char *regist_key, bool ps5)
{
	uint64_t credential = 0;
	if(!regist_key_to_credential(regist_key, credential))
	{
		LOGE("Can't wake the console: the pairing key is malformed");
		return false;
	}
	ChiakiErrorCode err = chiaki_discovery_wakeup(app_log(), nullptr, host.c_str(), credential, ps5);
	if(err != CHIAKI_ERR_SUCCESS)
	{
		LOGE("Sending the wake-up packet to %s failed: %s", host.c_str(), chiaki_error_string(err));
		return false;
	}
	return true;
}

} // namespace fp
