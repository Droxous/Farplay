// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "stream_history.h"
#include "log.h"

#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>

namespace fp {

using json = nlohmann::json;

namespace {

StreamAverage average_of(const std::vector<StreamRecord> &records, size_t end, bool home, size_t most)
{
	StreamAverage a;
	for(size_t i = end; i > 0 && a.streams < most; i--)
	{
		const StreamRecord &r = records[i - 1];
		if(r.home != home)
			continue;
		a.streams++;
		a.seconds += r.seconds;
		a.smooth += r.smooth * r.seconds;
		a.lost += r.lost * r.seconds;
		a.delay_ms += r.delay_ms * r.seconds;
		a.ping_ms += r.ping_ms * r.seconds;
	}
	if(a.seconds > 0)
		for(double *value : {&a.smooth, &a.lost, &a.delay_ms, &a.ping_ms})
			*value /= a.seconds;
	return a;
}

// Whatever the file says, within what makes sense
double number(const json &from, const char *key, double least, double most)
{
	auto it = from.find(key);
	const double value = it != from.end() && it->is_number() ? it->get<double>() : least;
	return std::isfinite(value) ? std::clamp(value, least, most) : least;
}

std::string words(const json &from, const char *key)
{
	auto it = from.find(key);
	return it != from.end() && it->is_string() ? it->get<std::string>().substr(0, 80) : std::string();
}

} // namespace

std::string duration_text(int seconds)
{
	const int minutes = (std::max(seconds, 0) + 30) / 60;
	if(minutes < 60)
		return std::to_string(std::max(minutes, 1)) + " min";
	return std::to_string(minutes / 60) + " h " + std::to_string(minutes % 60) + " min";
}

bool StreamHistory::add(const StreamRecord &record)
{
	if(record.seconds < kLeastSeconds)
		return false;
	records_.push_back(record);
	if(records_.size() > kMost)
		records_.erase(records_.begin(), records_.end() - (std::ptrdiff_t)kMost);
	return true;
}

StreamAverage StreamHistory::average(bool home) const
{
	return average_of(records_, records_.size(), home, kMost);
}

std::string StreamHistory::verdict() const
{
	if(records_.empty())
		return std::string();
	const StreamRecord &last = records_.back();
	const StreamAverage before = average_of(records_, records_.size() - 1, last.home, 5);
	// A few minutes are chance as much as anything
	if(!before.streams || before.seconds < 180 || last.seconds < 180)
		return std::string();
	const int now = (int)std::lround(last.smooth * 100), then = (int)std::lround(before.smooth * 100);
	const char *where = last.home ? "at home" : "away from home";
	char streams[48];
	if(before.streams == 1)
		SDL_strlcpy(streams, "the one before it", sizeof(streams));
	else
		SDL_snprintf(streams, sizeof(streams), "the %d before it", (int)before.streams);
	char text[200];
	if(std::abs(now - then) < 5)
		SDL_snprintf(text, sizeof(text), "The last stream %s was about as smooth as %s (%d %%, before that %d %%).", where, streams, now, then);
	else
		SDL_snprintf(text, sizeof(text), "The last stream %s was %s than %s: smooth %d %% of the time, before that %d %%.",
			where, now > then ? "smoother" : "less smooth", streams, now, then);
	return text;
}

std::string StreamHistory::to_json() const
{
	auto rounded = [](double value, double steps) { return std::round(value * steps) / steps; };
	json list = json::array();
	for(const StreamRecord &r : records_)
		list.push_back({{"when", r.when}, {"file", r.file}, {"home", r.home}, {"link", r.link}, {"seconds", r.seconds}, {"height", r.height},
			{"fps", r.fps}, {"mbit", rounded(r.mbit, 10)}, {"smooth", rounded(r.smooth, 1000)}, {"lost", rounded(r.lost, 100000)},
			{"delay_ms", rounded(r.delay_ms, 10)}, {"ping_ms", rounded(r.ping_ms, 10)}});
	return json{{"version", 1}, {"streams", list}}.dump(1, '\t', false, json::error_handler_t::replace);
}

bool StreamHistory::from_json(const std::string &text)
{
	records_.clear();
	const json root = json::parse(text, nullptr, false);
	if(!root.is_object() || !root.contains("streams") || !root["streams"].is_array())
		return false;
	for(const json &item : root["streams"])
	{
		if(!item.is_object())
			continue;
		StreamRecord r;
		r.when = words(item, "when");
		r.file = words(item, "file");
		// It becomes part of a path
		if(r.file.find_first_of("/\\:") != std::string::npos)
			r.file.clear();
		r.link = words(item, "link");
		auto home = item.find("home");
		r.home = home == item.end() || !home->is_boolean() || home->get<bool>();
		r.seconds = (int)number(item, "seconds", 0, 1e6);
		r.height = (int)number(item, "height", 0, 10000);
		r.fps = (int)number(item, "fps", 0, 1000);
		r.mbit = number(item, "mbit", 0, 1000);
		r.smooth = number(item, "smooth", 0, 1);
		r.lost = number(item, "lost", 0, 1);
		r.delay_ms = number(item, "delay_ms", 0, 10000);
		r.ping_ms = number(item, "ping_ms", 0, 10000);
		add(r);
	}
	return true;
}

bool StreamHistory::load(const std::string &path)
{
	records_.clear();
	size_t size = 0;
	void *data = SDL_LoadFile(path.c_str(), &size);
	if(!data)
		return false;
	const bool ok = from_json(std::string((const char *)data, size));
	SDL_free(data);
	if(!ok)
		LOGW("The list of past streams can't be read and starts anew");
	return ok;
}

bool StreamHistory::save(const std::string &path) const
{
	// Written next to it first, so that a crash or a full disk can't cost the list
	const std::string text = to_json(), fresh = path + ".tmp";
	if(!SDL_SaveFile(fresh.c_str(), text.data(), text.size()) || !SDL_RenamePath(fresh.c_str(), path.c_str()))
	{
		LOGW("Could not save the list of past streams: %s", SDL_GetError());
		SDL_RemovePath(fresh.c_str());
		return false;
	}
	return true;
}

} // namespace fp
