// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include "test.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <chiaki/common.h>

#include <cstring>

int main(int argc, char **argv)
{
	const char *filter = argc > 1 ? argv[1] : nullptr;
	if(!SDL_Init(0))
	{
		std::printf("SDL_Init failed: %s\n", SDL_GetError());
		return 2;
	}
	chiaki_lib_init();

	int ran = 0;
	for(const auto &c : fptest::cases())
	{
		if(filter && !std::strstr(c.name, filter))
			continue;
		int before = fptest::failures();
		std::printf("%s\n", c.name);
		std::fflush(stdout);
		c.fn();
		ran++;
		if(fptest::failures() != before)
			std::printf("  -> failed\n");
	}
	std::printf("\n%d tests, %d failed checks\n", ran, fptest::failures());
	SDL_Quit();
	return fptest::failures() ? 1 : 0;
}
