// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <functional>

namespace fp {

// Runs a function on the main thread at its next loop iteration. Callable from any thread.
void post_to_main(std::function<void()> fn);
// Wakes the main loop without running anything (e.g. a new video frame is ready)
void wake_main();
// Main thread only: runs everything posted so far
void run_main_queue();
// SDL user event type used for the wake-up
unsigned int main_queue_event_type();

} // namespace fp
