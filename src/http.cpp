// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "http.h"
#include "log.h"

#include <curl/curl.h>

#include <mutex>

namespace fp {

namespace {

std::mutex g_ca_mutex;
std::string g_ca_bundle;

size_t write_cb(char *ptr, size_t size, size_t nmemb, void *user)
{
	std::string *body = (std::string *)user;
	size_t bytes = size * nmemb;
	// Nothing we talk to sends more than a few kilobytes
	if(body->size() + bytes > 8 * 1024 * 1024)
		return 0;
	body->append(ptr, bytes);
	return bytes;
}

} // namespace

void http_global_init()
{
	static std::once_flag once;
	std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

void http_set_ca_bundle(const std::string &pem)
{
	std::lock_guard<std::mutex> lock(g_ca_mutex);
	g_ca_bundle = pem;
}

HttpResponse http_request(const std::string &method, const std::string &url,
	const std::vector<std::string> &headers, const std::string &body, long timeout_seconds)
{
	http_global_init();
	HttpResponse response;
	CURL *curl = curl_easy_init();
	if(!curl)
	{
		response.error = "Could not create a network request";
		return response;
	}

	struct curl_slist *header_list = nullptr;
	for(const auto &h : headers)
		header_list = curl_slist_append(header_list, h.c_str());

	char error_buf[CURL_ERROR_SIZE] = {0};
	curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response.body);
	curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error_buf);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_seconds);
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "Farplay");
	if(method == "POST")
	{
		curl_easy_setopt(curl, CURLOPT_POST, 1L);
		curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
		curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)body.size());
	}

	std::string ca;
	{
		std::lock_guard<std::mutex> lock(g_ca_mutex);
		ca = g_ca_bundle;
	}
	if(!ca.empty())
	{
		struct curl_blob blob;
		blob.data = ca.data();
		blob.len = ca.size();
		blob.flags = CURL_BLOB_COPY;
		curl_easy_setopt(curl, CURLOPT_CAINFO_BLOB, &blob);
	}

	CURLcode res = curl_easy_perform(curl);
	if(res != CURLE_OK)
		response.error = error_buf[0] ? error_buf : curl_easy_strerror(res);
	else
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response.status);

	curl_slist_free_all(header_list);
	curl_easy_cleanup(curl);
	return response;
}

} // namespace fp
