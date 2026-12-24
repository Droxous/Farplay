// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fp {

std::string hex_encode(const uint8_t *data, size_t size);
// Fails on odd length or non-hex characters
bool hex_decode(const std::string &hex, std::vector<uint8_t> &out);

std::string base64_encode(const uint8_t *data, size_t size);
bool base64_decode(const std::string &b64, std::vector<uint8_t> &out);

std::string url_encode(const std::string &s);
std::string url_decode(const std::string &s);
// Value of a query parameter in a URL, or empty
std::string url_query_param(const std::string &url, const std::string &name);

// Without the line breaks; an empty last line is left out
std::vector<std::string> split_lines(const std::string &text);
std::string trim(const std::string &s);
std::string to_lower(std::string s);
bool starts_with(const std::string &s, const std::string &prefix);
bool contains_ci(const std::string &haystack, const std::string &needle);

// "aa:bb:cc:dd:ee:ff"
std::string format_mac(const uint8_t mac[6]);

// Private (RFC 1918 / unique local / link local) address literal
bool is_local_address(const std::string &host);

// Writable per-user directory for settings and logs, with trailing separator
const std::string &pref_path();

uint64_t now_ms();
// Seconds since the Unix epoch
int64_t unix_time();

bool is_mobile_platform();
// Now, as "2026-12-22 22:20"
std::string local_time_text();
// The system is moving or resizing one of the app's windows, or has its menu open (Windows
// runs a loop of its own for that and calls the app's from inside of it)
bool system_moves_window();

} // namespace fp
