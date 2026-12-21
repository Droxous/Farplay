// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "psn.h"
#include "http.h"
#include "log.h"
#include "util.h"

// holepunch.h uses INET6_ADDRSTRLEN without including what defines it
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
#include <arpa/inet.h>
#endif
#include <chiaki/remote/holepunch.h>

#include <nlohmann/json.hpp>

#include <cstring>

using nlohmann::json;

namespace fp::psn {

namespace {

// Public identifiers of Sony's own Remote Play client, as used by every third party client
const char *const kClientId = "ba495a24-818c-472b-b12d-ff231c1b5745";
const char *const kClientSecret = "mvaiZkRsAsI1IBkY";
const char *const kRedirectUri = "https://remoteplay.dl.playstation.net/remoteplay/redirect";
const char *const kTokenUrl = "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/token";
const char *const kScope = "psn:clientapp referenceDataService:countryConfig.read pushNotification:webSocket.desktop.connect sessionManager:remotePlaySession.system.update";

std::string basic_auth_header()
{
	std::string credentials = std::string(kClientId) + ":" + kClientSecret;
	return "Authorization: Basic " + base64_encode((const uint8_t *)credentials.data(), credentials.size());
}

std::string describe_failure(const HttpResponse &response)
{
	if(!response.error.empty())
		return "Could not reach PlayStation Network: " + response.error;
	json j = json::parse(response.body, nullptr, false);
	if(j.is_object())
	{
		std::string description;
		if(j.contains("error_description") && j["error_description"].is_string())
			description = j["error_description"].get<std::string>();
		if(description.empty() && j.contains("error") && j["error"].is_string())
			description = j["error"].get<std::string>();
		if(!description.empty())
			return "PlayStation Network refused the request: " + description;
	}
	return "PlayStation Network answered with an error (HTTP " + std::to_string(response.status) + ")";
}

TokenResult parse_token_response(const HttpResponse &response)
{
	TokenResult result;
	if(!response.ok())
	{
		result.error = describe_failure(response);
		result.unauthorized = response.error.empty() && (response.status == 400 || response.status == 401);
		return result;
	}
	json j = json::parse(response.body, nullptr, false);
	if(!j.is_object() || !j.contains("access_token") || !j["access_token"].is_string())
	{
		result.error = "PlayStation Network sent an answer that could not be understood";
		return result;
	}
	result.access_token = j["access_token"].get<std::string>();
	if(j.contains("refresh_token") && j["refresh_token"].is_string())
		result.refresh_token = j["refresh_token"].get<std::string>();
	if(j.contains("expires_in") && j["expires_in"].is_number())
		result.expires_in = j["expires_in"].get<int64_t>();
	result.ok = true;
	return result;
}

TokenResult request_token(const std::string &grant)
{
	std::string body = grant + "&scope=" + url_encode(kScope) + "&redirect_uri=" + url_encode(kRedirectUri) + "&";
	HttpResponse response = http_request("POST", kTokenUrl,
		{basic_auth_header(), "Content-Type: application/x-www-form-urlencoded"}, body);
	return parse_token_response(response);
}

} // namespace

std::string account_id_from_user_id(const std::string &user_id)
{
	if(user_id.empty() || user_id.size() > 20)
		return {};
	uint64_t value = 0;
	for(char c : user_id)
	{
		if(c < '0' || c > '9')
			return {};
		uint64_t next = value * 10 + (uint64_t)(c - '0');
		if(next < value)
			return {};
		value = next;
	}
	uint8_t bytes[8];
	for(int i = 0; i < 8; i++)
		bytes[i] = (uint8_t)(value >> (8 * i));
	return base64_encode(bytes, sizeof(bytes));
}

std::string login_url()
{
	char duid[CHIAKI_DUID_STR_SIZE] = {0};
	size_t duid_size = sizeof(duid);
	if(chiaki_holepunch_generate_client_device_uid(duid, &duid_size) != CHIAKI_ERR_SUCCESS)
		duid[0] = '\0';
	std::string url = "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/authorize"
		"?service_entity=urn:service-entity:psn&response_type=code&client_id=";
	url += kClientId;
	url += "&redirect_uri=";
	url += kRedirectUri;
	url += "&scope=";
	url += url_encode(kScope);
	url += "&request_locale=en_US&ui=pr&service_logo=ps&layout_type=popup&smcid=remoteplay&prompt=always&PlatformPrivacyWs1=minimal&";
	if(duid[0])
	{
		url += "duid=";
		url += duid;
		url += "&";
	}
	return url;
}

std::string code_from_redirect(const std::string &url)
{
	std::string trimmed = trim(url);
	if(!starts_with(trimmed, kRedirectUri))
		return {};
	return url_query_param(trimmed, "code");
}

bool is_redirect_url(const std::string &url)
{
	return !code_from_redirect(url).empty();
}

TokenResult sign_in(const std::string &code)
{
	TokenResult result = request_token("grant_type=authorization_code&code=" + url_encode(code));
	if(!result.ok)
	{
		// A code only works once and expires within minutes; say so rather than "invalid_grant"
		if(result.unauthorized)
			result.error += "\nThe sign-in link may have expired or been used already. Sign in again to get a new one.";
		return result;
	}

	HttpResponse info = http_request("GET", std::string(kTokenUrl) + "/" + result.access_token,
		{basic_auth_header(), "Content-Type: application/json"}, "");
	if(!info.ok())
	{
		result.ok = false;
		result.error = describe_failure(info);
		return result;
	}
	json j = json::parse(info.body, nullptr, false);
	std::string user_id;
	if(j.is_object() && j.contains("user_id"))
	{
		if(j["user_id"].is_string())
			user_id = j["user_id"].get<std::string>();
		else if(j["user_id"].is_number_unsigned())
			user_id = std::to_string(j["user_id"].get<uint64_t>());
	}
	result.account_id_b64 = account_id_from_user_id(user_id);
	if(result.account_id_b64.empty())
	{
		result.ok = false;
		result.error = "PlayStation Network did not return an account ID";
		return result;
	}
	if(j.contains("online_id") && j["online_id"].is_string())
		result.online_id = j["online_id"].get<std::string>();
	return result;
}

TokenResult refresh(const std::string &refresh_token)
{
	return request_token("grant_type=refresh_token&refresh_token=" + url_encode(refresh_token));
}

bool list_devices(const std::string &access_token, std::vector<Device> &out, std::string &error)
{
	out.clear();
	bool any_ok = false;
	for(ChiakiHolepunchConsoleType type : {CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5, CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS4})
	{
		ChiakiHolepunchDeviceInfo *devices = nullptr;
		size_t count = 0;
		ChiakiErrorCode err = chiaki_holepunch_list_devices(access_token.c_str(), type, &devices, &count, app_log());
		if(err != CHIAKI_ERR_SUCCESS)
		{
			error = std::string("Could not get the list of consoles from PlayStation Network: ") + chiaki_error_string(err);
			continue;
		}
		any_ok = true;
		for(size_t i = 0; i < count; i++)
		{
			Device d;
			d.name = std::string(devices[i].device_name, strnlen(devices[i].device_name, sizeof(devices[i].device_name)));
			d.duid = hex_encode(devices[i].device_uid, sizeof(devices[i].device_uid));
			d.ps5 = type == CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5;
			d.remoteplay_enabled = devices[i].remoteplay_enabled;
			out.push_back(d);
		}
		if(devices)
			chiaki_holepunch_free_device_list(&devices);
	}
	if(any_ok)
		error.clear();
	return any_ok;
}

} // namespace fp::psn
