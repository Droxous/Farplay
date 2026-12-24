// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <cstdint>
#include <string>
#include <vector>

// PlayStation Network sign-in. Needed for the account ID that pairing requires,
// and for connecting to a console over the internet.
namespace fp::psn {

// Page to open in a browser. After signing in the browser lands on a blank
// "redirect" page whose address carries the code we need.
std::string login_url();

// Whether a pasted address is the redirect page and carries a code
bool is_redirect_url(const std::string &url);
std::string code_from_redirect(const std::string &url);

struct TokenResult
{
	bool ok = false;
	// The refresh token was rejected: the user has to sign in again
	bool unauthorized = false;
	std::string error;
	std::string access_token;
	std::string refresh_token;
	int64_t expires_in = 0; // seconds
	std::string account_id_b64;
	std::string online_id;
};

// Blocking. Trades the code from the redirect page for tokens and looks up the account.
TokenResult sign_in(const std::string &code);
// Blocking. Gets a fresh access token.
TokenResult refresh(const std::string &refresh_token);

struct Device
{
	std::string name;
	std::string duid; // hex
	bool ps5 = true;
	bool remoteplay_enabled = false;
};

// Blocking. Consoles linked to the account that can be reached over the internet, which
// only a PS5 can. refused: PlayStation Network answered, but not with a list.
bool list_devices(const std::string &access_token, std::vector<Device> &out, std::string &error, bool &refused);

// 8 byte little endian account id as base64, from PSN's decimal user id. Empty if not a number.
std::string account_id_from_user_id(const std::string &user_id);

} // namespace fp::psn
