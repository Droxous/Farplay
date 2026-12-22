// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <atomic>
#include <functional>
#include <thread>

namespace fp {

// Holds everything still that has to do with controllers. It is the lock SDL itself holds
// while it reads them and reports what they did, so whatever happens in answer to such a
// report already has it: with a lock of our own the two could wait for each other forever.
// The same thread may take it more than once.
class InputLock
{
	public:
		InputLock();
		~InputLock();
		InputLock(const InputLock &) = delete;
		InputLock &operator=(const InputLock &) = delete;
};

// Reads the controllers on a thread of its own while a stream runs. The main thread spends
// much of its time waiting for the display to take a picture; what is pressed meanwhile
// would only be noticed, and sent, once that is over.
class InputThread
{
	public:
		// Where controllers can be read from any thread: Windows and Linux. Elsewhere the
		// system hands their input to the main thread.
		static bool supported();

		~InputThread();
		// tick: called after every reading, on the thread
		void start(std::function<void()> tick);
		// Returns when the thread has ended. Not to be called with the InputLock held.
		void stop();
		bool running() const { return thread_.joinable(); }

	private:
		std::thread thread_;
		std::atomic<bool> stop_{false};
};

} // namespace fp
