// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

namespace fp {

// e.g. "0.2.0"
const char *app_version();
// Which build this is: the beginning of the source revision's id, or "local"
const char *app_build();
// e.g. "0.2.0 (build 1a2b3c4d)"
const char *app_version_text();

} // namespace fp
