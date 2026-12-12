// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <string>
#include <vector>

namespace fp {

// Whether shortcuts that start Farplay with arguments can be made on this system
bool shortcuts_supported();
// Puts a shortcut on the desktop (on Linux also into the applications menu) that starts
// Farplay with the given arguments. created says where it went.
bool create_shortcut(const std::string &name, const std::vector<std::string> &arguments, const std::string &description,
	std::string &created, std::string &error);

// --- exposed for tests ---
// A name that every file system accepts as a file name
std::string shortcut_file_name(const std::string &name);
// Arguments as one string the way Windows programs take them apart again
std::string windows_argument_string(const std::vector<std::string> &arguments);
// The text of a Linux desktop entry
std::string desktop_entry_text(const std::string &name, const std::string &executable, const std::vector<std::string> &arguments,
	const std::string &comment, const std::string &icon);

} // namespace fp
