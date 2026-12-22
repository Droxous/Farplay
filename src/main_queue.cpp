// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "main_queue.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <mutex>
#include <vector>

namespace fp {

namespace {

// Never destroyed: something asked of the network may still answer while the app is ending
struct Queue
{
	std::mutex mutex;
	std::vector<std::function<void()>> tasks;
};
Queue &g_queue = *new Queue();
std::atomic<bool> g_wake_pending{false};

} // namespace

unsigned int main_queue_event_type()
{
	static Uint32 type = SDL_RegisterEvents(1);
	return type;
}

void wake_main()
{
	// One pending wake-up is enough; don't flood the event queue at video frame rate
	if(g_wake_pending.exchange(true))
		return;
	SDL_Event event;
	SDL_zero(event);
	event.type = main_queue_event_type();
	if(!SDL_PushEvent(&event))
		g_wake_pending = false;
}

void post_to_main(std::function<void()> fn)
{
	{
		std::lock_guard<std::mutex> lock(g_queue.mutex);
		g_queue.tasks.push_back(std::move(fn));
	}
	wake_main();
}

void run_main_queue()
{
	g_wake_pending = false;
	std::vector<std::function<void()>> tasks;
	{
		std::lock_guard<std::mutex> lock(g_queue.mutex);
		tasks.swap(g_queue.tasks);
	}
	for(auto &task : tasks)
		task();
}

} // namespace fp
