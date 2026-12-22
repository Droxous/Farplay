// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <string>

namespace fp {

// Where people get Farplay
extern const char *const kReleasesPage;

// Whether candidate ("v1.2.0" or "1.2") is a later version than current. Anything that
// isn't a plain version, a trial version such as "1.2-beta" included, never is.
bool version_is_newer(const std::string &candidate, const std::string &current);

struct UpdateCheck
{
	enum class State { Failed, NothingPublished, Current, Newer };
	State state = State::Failed;
	std::string version; // the one published, for Current and Newer
	std::string error;   // for Failed
};
// What GitHub's answer about the latest release means
UpdateCheck read_release_answer(long status, const std::string &body, const std::string &current);
// Asks GitHub. Blocking. Sends nothing but the question.
UpdateCheck check_for_update(const std::string &current);

} // namespace fp
