// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "updates.h"
#include "http.h"

#include <nlohmann/json.hpp>

#include <array>

namespace fp {

const char *const kReleasesPage = "https://github.com/Droxous/Farplay/releases/latest";

namespace {

bool parse_version(const std::string &text, std::array<int, 3> &out)
{
	out = {0, 0, 0};
	size_t at = !text.empty() && (text[0] == 'v' || text[0] == 'V') ? 1 : 0;
	for(size_t part = 0; part < out.size(); part++)
	{
		size_t digits = 0;
		while(at < text.size() && text[at] >= '0' && text[at] <= '9')
		{
			if(++digits > 6)
				return false;
			out[part] = out[part] * 10 + (text[at++] - '0');
		}
		if(!digits)
			return false;
		if(at == text.size())
			return true;
		if(text[at++] != '.')
			return false;
	}
	return false;
}

} // namespace

bool version_is_newer(const std::string &candidate, const std::string &current)
{
	std::array<int, 3> a, b;
	return parse_version(candidate, a) && parse_version(current, b) && a > b;
}

UpdateCheck read_release_answer(long status, const std::string &body, const std::string &current)
{
	UpdateCheck out;
	if(status == 404)
	{
		out.state = UpdateCheck::State::NothingPublished;
		return out;
	}
	if(status != 200)
	{
		out.error = "GitHub answered with " + std::to_string(status) + ".";
		return out;
	}
	const nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
	const auto tag = j.is_object() ? j.find("tag_name") : j.end();
	std::array<int, 3> parsed;
	if(!j.is_object() || tag == j.end() || !tag->is_string() || !parse_version(tag->get<std::string>(), parsed))
	{
		out.error = "GitHub's answer made no sense.";
		return out;
	}
	out.version = std::to_string(parsed[0]) + "." + std::to_string(parsed[1]) + "." + std::to_string(parsed[2]);
	out.state = version_is_newer(out.version, current) ? UpdateCheck::State::Newer : UpdateCheck::State::Current;
	return out;
}

UpdateCheck check_for_update(const std::string &current)
{
	const HttpResponse r = http_request("GET", "https://api.github.com/repos/Droxous/Farplay/releases/latest",
		{"Accept: application/vnd.github+json"}, "", 10);
	if(!r.error.empty())
	{
		UpdateCheck out;
		out.error = r.error;
		return out;
	}
	return read_release_answer(r.status, r.body, current);
}

} // namespace fp
