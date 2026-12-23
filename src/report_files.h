// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <string>

namespace fp {

// Where stream reports are kept: a folder of the app's own. Creates it. Empty if that fails.
std::string report_folder();

// Writes a report as a text file named after the date and time, and removes the oldest
// reports beyond `keep`. Returns the file's path, empty if it couldn't be written.
std::string save_report(const std::string &folder, const std::string &text, int keep = 20);

// The newest report in the folder. False if there is none.
bool load_newest_report(const std::string &folder, std::string &text, std::string &path);

// The report of this name in the folder. False if it is gone.
bool load_report(const std::string &folder, const std::string &file, std::string &text);

// A report cut down for passing on: everything up to the second by second part, and of
// that part only the last `rows` lines.
std::string shorten_report(const std::string &text, size_t rows);

} // namespace fp
