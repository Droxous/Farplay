// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace fp {

// How one stream went, in a line. Like the reports, these stay on the device and name
// neither the user nor the console nor the network.
struct StreamRecord
{
	std::string when;   // "2026-12-22 22:20"
	std::string file;   // name of its report, which may be gone by now
	bool home = true;   // or over the internet
	std::string link;   // how this device was connected: "Wi-Fi", "cable", empty = not known
	int seconds = 0;
	int height = 0;     // of the picture
	int fps = 0;
	double mbit = 0;    // video data a second, on average
	double smooth = 0;  // share of the seconds without a hold-up, 0..1
	double lost = 0;    // share of the console's pictures that didn't make it here, 0..1
	double delay_ms = 0; // from a picture's arrival to the display
	double ping_ms = 0;
};

// Several streams taken together, longer ones counting for more
struct StreamAverage
{
	size_t streams = 0;
	int seconds = 0;
	double smooth = 0, lost = 0, delay_ms = 0, ping_ms = 0;
};

class StreamHistory
{
	public:
		static constexpr size_t kMost = 200;
		// A stream shorter than this says nothing
		static constexpr int kLeastSeconds = 60;

		// False if there is no such file or it can't be read; the list is empty then. A damaged
		// file is kept under another name, and one that can't be opened is not written to.
		bool load(const std::string &path);
		bool save(const std::string &path) const;
		// The newest goes last. False if the stream was too short to be kept.
		bool add(const StreamRecord &record);
		void clear() { records_.clear(); }
		const std::vector<StreamRecord> &records() const { return records_; }

		StreamAverage average(bool home) const;
		// How the newest stream compares with the ones before it from the same place, as a
		// sentence. Empty when there is nothing to compare or nothing to be said for certain.
		std::string verdict() const;

		std::string to_json() const;
		bool from_json(const std::string &text);

	private:
		std::vector<StreamRecord> records_;
		bool locked_ = false;
};

// "2026-12-22 22:20" as "Today 22:20", "Yesterday 22:20" or "Tue 22 Dec, 22:20". now has the
// same form. Anything else comes back as it is.
std::string friendly_date(const std::string &when, const std::string &now);

// "4 min", "1 h 12 min"
std::string duration_text(int seconds);

} // namespace fp
