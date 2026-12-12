// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <string>
#include <vector>

namespace fp {

struct HttpResponse
{
	long status = 0;   // HTTP status, 0 if the request never completed
	std::string body;
	std::string error; // transport error, empty if a response arrived

	bool ok() const { return error.empty() && status >= 200 && status < 300; }
};

// Call once before any request (and before the streaming core makes its own)
void http_global_init();
// PEM bundle of trusted certificate authorities, for platforms with no system store curl can read
void http_set_ca_bundle(const std::string &pem);

// Blocking. method is "GET" or "POST".
HttpResponse http_request(const std::string &method, const std::string &url,
	const std::vector<std::string> &headers, const std::string &body, long timeout_seconds = 20);

} // namespace fp
