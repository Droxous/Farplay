// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "version.h"

#ifndef FARPLAY_VERSION
#define FARPLAY_VERSION "dev"
#endif
#ifndef FARPLAY_BUILD
#define FARPLAY_BUILD "local"
#endif

namespace fp {

const char *app_version()
{
	return FARPLAY_VERSION;
}

const char *app_build()
{
	return FARPLAY_BUILD;
}

const char *app_version_text()
{
	return FARPLAY_VERSION " (build " FARPLAY_BUILD ")";
}

} // namespace fp
