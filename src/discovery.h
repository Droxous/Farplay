// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <chiaki/discoveryservice.h>

#include <array>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace fp {

struct DiscoveredHost
{
	ChiakiDiscoveryHostState state = CHIAKI_DISCOVERY_HOST_STATE_UNKNOWN;
	bool ps5 = false;
	ChiakiTarget target = CHIAKI_TARGET_PS4_UNKNOWN;
	uint16_t request_port = 0;
	std::string addr;
	std::string name;
	std::string type;
	std::string id; // MAC as 12 hex digits
	std::string system_version;
	std::string protocol_version;
	std::string running_app_name;
	std::string running_app_titleid;
	std::array<uint8_t, 6> mac{};
	bool mac_valid = false;
	// Found by pinging an address the user entered rather than by broadcast
	bool manual = false;
	// The address as it was entered, when manual
	std::string manual_host;
};

// Finds consoles on the local network and at manually entered addresses.
class Discovery
{
	public:
		// Called from a background thread whenever the list of hosts changes
		using ChangedCallback = std::function<void()>;

		explicit Discovery(ChangedCallback changed);
		~Discovery();
		Discovery(const Discovery &) = delete;
		Discovery &operator=(const Discovery &) = delete;

		void set_active(bool active);
		bool active() const { return active_; }
		// Asks every address of the local network directly, for networks and devices where
		// broadcasts don't get through (an iPhone may not send any). Runs a few sweeps.
		void scan_network(int sweeps = 3);
		bool scanning() const;
		// Addresses to ping directly, besides the broadcast
		void set_manual_hosts(const std::vector<std::string> &hosts);
		std::vector<DiscoveredHost> hosts();

		// Sends a wake-up packet. regist_key is the 16 byte zero padded key from pairing.
		static bool wakeup(const std::string &host, const char *regist_key, bool ps5);
		// Whether that is a name and not an address already
		static bool is_name(const std::string &host);
		// The address of a name, or nothing. Takes as long as the network's name servers do: up
		// to half a minute when they don't answer, so never on the main thread.
		static std::string look_up(const std::string &name);

	private:
		struct Shared;
		struct Service;
		struct Scan;
		static void hosts_cb(ChiakiDiscoveryHost *hosts, size_t hosts_count, void *user);
		std::unique_ptr<Service> make_broadcast_service();
		std::unique_ptr<Service> make_manual_service(const std::string &host);
		void rebuild_manual_services();

		std::shared_ptr<Shared> shared_;
		bool active_ = false;
		std::unique_ptr<Service> service_v4_;
		std::vector<std::string> manual_hosts_;
		std::vector<std::unique_ptr<Service>> manual_services_;
		std::unique_ptr<Scan> scan_;
};

// IPv4 address and netmask of every usable network interface (network byte order)
struct LocalNetwork
{
	uint32_t address = 0;
	uint32_t netmask = 0;
};
std::vector<LocalNetwork> local_networks();

// How a console answered when it was asked directly, a number of times
struct ProbeResult
{
	int sent = 0;
	int answered = 0;
	double average_ms = 0;
	double worst_ms = 0;
	// Average difference between the delay of one answer and the next
	double jitter_ms = 0;
	// The delay of the latest answer, -1 if the latest question got none
	double last_ms = -1;
	bool finished = false;
	// What the latest answer said about the console (state, running game)
	bool has_host = false;
	DiscoveredHost host;

	double loss() const { return sent > 0 ? 1.0 - (double)answered / (double)sent : 0.0; }
};

enum class ConnectionGrade { None, Poor, Fair, Good, Excellent };
ConnectionGrade grade_connection(const ProbeResult &result);
// Stream height a connection of that grade should carry without trouble
int suggested_resolution(ConnectionGrade grade);

// Asks one console directly, again and again: how quickly and how reliably it answers,
// and what it is running. Works whether the console is on or in rest mode.
class HostProbe
{
	public:
		// Called from a background thread after every question that was answered or given up on
		using Callback = std::function<void(const ProbeResult &)>;
		// count: how often to ask (0 = until destroyed). interval_ms: time between questions.
		HostProbe(const std::string &address, int count, int interval_ms, Callback callback);
		~HostProbe();
		HostProbe(const HostProbe &) = delete;
		HostProbe &operator=(const HostProbe &) = delete;

		ProbeResult result();

	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
};

// Host addresses (network byte order) of an IPv4 network, without the network and
// broadcast addresses and without own_address. Networks larger than max_hosts are
// cut down to the /24 around own_address. Exposed for tests.
std::vector<uint32_t> subnet_host_addresses(uint32_t own_address, uint32_t netmask, size_t max_hosts = 1022);

// Regist key (ASCII hex, zero padded) as the number the wake-up packet carries. False if malformed.
bool regist_key_to_credential(const char *regist_key, uint64_t &credential);

} // namespace fp
