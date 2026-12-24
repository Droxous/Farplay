// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "settings.h"

#include <chiaki/regist.h>

#include <functional>
#include <string>

namespace fp {

// Pairs this device with a console using the PIN shown in the console's
// Settings > System > Remote Play > Link Device screen.
class Registration
{
	public:
		enum class Result { Success, Failed, Canceled, NoPage, WrongCode, WrongAccount };
		// Called from a background thread
		using Callback = std::function<void(Result, const RegisteredHost &)>;

		struct Params
		{
			std::string host; // address, or the broadcast address when broadcast is set
			bool broadcast = false;
			ChiakiTarget target = CHIAKI_TARGET_PS5_1;
			std::string account_id_b64; // PSN account id, base64 of 8 bytes
			std::string online_id;      // only for PS4 firmware below 7.0
			uint32_t pin = 0;
			std::string login_pin; // remembered with the console, not sent
		};

		Registration() = default;
		~Registration();
		Registration(const Registration &) = delete;
		Registration &operator=(const Registration &) = delete;

		// error is set when this returns false
		bool start(const Params &params, Callback cb, std::string &error);
		void cancel();
		bool running() const { return running_; }

	private:
		static void regist_cb(ChiakiRegistEvent *event, void *user);
		static void log_cb(ChiakiLogLevel level, const char *text, void *user);
		void finish();

		ChiakiRegist regist_{};
		ChiakiLog log_{};
		Result why_ = Result::Failed; // the core's thread only, once that runs
		bool running_ = false;
		Params params_;
		Callback cb_;
};

} // namespace fp
