// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

namespace fp {

// What the system can do for a running stream: this app's threads go ahead of background
// work, and on Windows the Wi-Fi adapter stops looking for other networks (which holds up
// everything else for a moment each time), the app isn't slowed down to save power and
// the desktop is drawn with priority.
//
// Both are called from the main thread. Everything is undone by stream_tuning_end(),
// and nothing here is required: where something isn't available it is left out.
void stream_tuning_begin();
void stream_tuning_end();

// For the threads the stream arrives on: call from them, as often as convenient
void stream_thread_raise_priority();

} // namespace fp
