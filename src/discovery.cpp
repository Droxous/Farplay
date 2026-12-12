// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "discovery.h"
#include "log.h"
#include "util.h"

#include <chiaki/session.h>

#include <algorithm>
#include <cstring>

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

// IPv4 broadcast address of every usable network interface (network byte order)
std::vector<uint32_t> broadcast_addresses()
{
	std::vector<uint32_t> out;
	auto add = [&out](uint32_t addr) {
		if(addr != 0 && std::find(out.begin(), out.end(), addr) == out.end())
			out.push_back(addr);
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
			add(address | ~mask);
		}
	}
#else
	struct ifaddrs *addrs = nullptr;
	if(getifaddrs(&addrs) != 0)
		return out;
	for(struct ifaddrs *cur = addrs; cur; cur = cur->ifa_next)
	{
		if(!cur->ifa_addr || cur->ifa_addr->sa_family != AF_INET)
			continue;
		if((cur->ifa_flags & (IFF_UP | IFF_RUNNING | IFF_LOOPBACK | IFF_BROADCAST)) != (IFF_UP | IFF_RUNNING | IFF_BROADCAST))
			continue;
		if(!cur->ifa_broadaddr)
			continue;
		add(((struct sockaddr_in *)cur->ifa_broadaddr)->sin_addr.s_addr);
	}
	freeifaddrs(addrs);
#endif
	return out;
}

DiscoveredHost convert_host(const ChiakiDiscoveryHost *h, bool manual, const std::string &manual_host)
{
	DiscoveredHost o;
	o.state = h->state;
	o.ps5 = chiaki_discovery_host_is_ps5((ChiakiDiscoveryHost *)h);
	o.target = chiaki_discovery_host_system_version_target((ChiakiDiscoveryHost *)h);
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
	return o;
}

} // namespace

struct Discovery::Service
{
	Discovery *owner = nullptr;
	bool manual = false;
	bool running = false;
	std::string manual_host;
	ChiakiDiscoveryService service{};
	std::vector<DiscoveredHost> hosts; // guarded by owner->mutex_

	~Service()
	{
		if(running)
			chiaki_discovery_service_fini(&service);
	}
};

Discovery::Discovery(ChangedCallback changed) : changed_(std::move(changed)) {}

Discovery::~Discovery()
{
	set_active(false);
}

void Discovery::hosts_cb(ChiakiDiscoveryHost *hosts, size_t hosts_count, void *user)
{
	Service *service = (Service *)user;
	std::vector<DiscoveredHost> list;
	list.reserve(hosts_count);
	for(size_t i = 0; i < hosts_count; i++)
		list.push_back(convert_host(hosts + i, service->manual, service->manual_host));
	{
		std::lock_guard<std::mutex> lock(service->owner->mutex_);
		service->hosts = std::move(list);
	}
	if(service->owner->changed_)
		service->owner->changed_();
}

std::unique_ptr<Discovery::Service> Discovery::make_broadcast_service(bool ipv6)
{
	auto service = std::make_unique<Service>();
	service->owner = this;

	ChiakiDiscoveryServiceOptions options = {};
	options.ping_ms = kPingMs;
	options.hosts_max = kHostsMax;
	options.host_drop_pings = kDropPings;
	options.cb = hosts_cb;
	options.cb_user = service.get();

	struct sockaddr_storage addr = {};
	std::vector<struct sockaddr_storage> broadcasts;
	if(ipv6)
	{
		struct sockaddr_in6 in6 = {};
		in6.sin6_family = AF_INET6;
		inet_pton(AF_INET6, "FF02::1", &in6.sin6_addr);
		memcpy(&addr, &in6, sizeof(in6));
		options.send_addr_size = sizeof(in6);
	}
	else
	{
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
	}
	options.send_addr = &addr;

	ChiakiErrorCode err = chiaki_discovery_service_init(&service->service, &options, app_log());
	if(err != CHIAKI_ERR_SUCCESS)
	{
		// IPv6 is routinely unavailable, so that isn't worth a warning
		if(!ipv6)
			LOGE("Could not start console discovery: %s", chiaki_error_string(err));
		return nullptr;
	}
	service->running = true;
	return service;
}

std::unique_ptr<Discovery::Service> Discovery::make_manual_service(const std::string &host)
{
	auto service = std::make_unique<Service>();
	service->owner = this;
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

	ChiakiErrorCode err = chiaki_discovery_service_init(&service->service, &options, app_log());
	if(err != CHIAKI_ERR_SUCCESS)
	{
		LOGW("Could not start discovery for %s: %s", host.c_str(), chiaki_error_string(err));
		return nullptr;
	}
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
		service_v4_ = make_broadcast_service(false);
		service_v6_ = make_broadcast_service(true);
		rebuild_manual_services();
	}
	else
	{
		// Stopping a service joins its thread, whose callback takes mutex_, so never hold it here
		service_v4_.reset();
		service_v6_.reset();
		manual_services_.clear();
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
	}
	manual_services_.clear(); // joins the dropped ones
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
	std::lock_guard<std::mutex> lock(mutex_);
	auto add = [&out](const DiscoveredHost &h) {
		for(auto &existing : out)
		{
			bool same = existing.addr == h.addr || (existing.mac_valid && h.mac_valid && existing.mac == h.mac);
			if(same)
				return;
		}
		out.push_back(h);
	};
	if(service_v4_)
		for(const auto &h : service_v4_->hosts)
			add(h);
	if(service_v6_)
		for(const auto &h : service_v6_->hosts)
			add(h);
	for(const auto &s : manual_services_)
		for(const auto &h : s->hosts)
			add(h);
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
