// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <string>

namespace fp {

// Crash reports: when the app stops because of a fault of its own, it writes down what
// happened, where, and the last lines of the log, as a text file on this device. The next
// start shows it. Nothing is sent anywhere.

// Where they are kept: a folder of the app's own. Creates it. Empty if that fails.
std::string crash_folder();

// From here on a crash writes a report into the folder. To be called once, early.
void crash_init(const std::string &folder);

// Remembers a line of the log for a report. Callable from any thread.
void crash_note(const char *line);

// What a log line looks like in a report: without network addresses, long codes and the
// name of the user's own folder. Empty if nothing of it is worth keeping.
std::string crash_redact(const std::string &line);

// The report of a crash nobody has been told about yet: gives it its final name, which has
// the date in it, and removes the oldest ones. False if there is none.
bool take_new_crash(const std::string &folder, std::string &text, std::string &path);
// The newest report that was already taken. False if there is none.
bool load_newest_crash(const std::string &folder, std::string &text, std::string &path);

// Crashes on purpose, to see that the above works. kind: "memory", "exception", "abort" or
// "thread". Returns if there is no such kind.
void crash_on_purpose(const std::string &kind);

} // namespace fp
