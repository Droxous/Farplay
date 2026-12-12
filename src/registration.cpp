// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "registration.h"
#include "log.h"
#include "util.h"

#include <cstring>

namespace fp {

Registration::~Registration()
{
	finish();
}

void Registration::finish()
{
	if(!running_)
		return;
	chiaki_regist_stop(&regist_);
	chiaki_regist_fini(&regist_);
	running_ = false;
}

bool Registration::start(const Params &params, Callback cb, std::string &error)
{
	finish();
	params_ = params;
	cb_ = std::move(cb);

	ChiakiRegistInfo info = {};
	info.target = params_.target;
	info.host = params_.host.c_str();
	info.broadcast = params_.broadcast;
	info.pin = params_.pin;
	info.console_pin = 0;
	info.holepunch_info = nullptr;
	// Only PS4 firmware below 7.0 identifies the user by name; everything newer wants the
	// account ID and ignores the name
	std::vector<uint8_t> account_id;
	bool have_account_id = base64_decode(params_.account_id_b64, account_id) && account_id.size() == CHIAKI_PSN_ACCOUNT_ID_SIZE;
	if(have_account_id)
		memcpy(info.psn_account_id, account_id.data(), CHIAKI_PSN_ACCOUNT_ID_SIZE);
	if(params_.target == CHIAKI_TARGET_PS4_8)
	{
		if(params_.online_id.empty())
		{
			error = "This PS4's system software is older than 7.0 and needs your PSN online ID (your user name). Sign in to PSN first.";
			return false;
		}
		info.psn_online_id = params_.online_id.c_str();
	}
	else
	{
		if(!have_account_id)
		{
			error = "The PSN account ID is not valid. Sign in to PSN again.";
			return false;
		}
		info.psn_online_id = nullptr;
	}

	ChiakiErrorCode err = chiaki_regist_start(&regist_, app_log(), &info, regist_cb, this);
	if(err != CHIAKI_ERR_SUCCESS)
	{
		error = std::string("Could not start pairing: ") + chiaki_error_string(err);
		return false;
	}
	running_ = true;
	return true;
}

void Registration::cancel()
{
	if(running_)
		chiaki_regist_stop(&regist_);
}

void Registration::regist_cb(ChiakiRegistEvent *event, void *user)
{
	Registration *self = (Registration *)user;
	RegisteredHost host;
	Result result = Result::Failed;
	switch(event->type)
	{
		case CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS:
			if(event->registered_host)
			{
				const ChiakiRegisteredHost *r = event->registered_host;
				host.target = r->target;
				host.nickname = std::string(r->server_nickname, strnlen(r->server_nickname, sizeof(r->server_nickname)));
				memcpy(host.mac.data(), r->server_mac, 6);
				memcpy(host.regist_key.data(), r->rp_regist_key, host.regist_key.size());
				memcpy(host.rp_key.data(), r->rp_key, host.rp_key.size());
				host.rp_key_type = r->rp_key_type;
				host.login_pin = self->params_.login_pin;
				if(!self->params_.broadcast)
					host.last_address = self->params_.host;
				result = Result::Success;
			}
			break;
		case CHIAKI_REGIST_EVENT_TYPE_FINISHED_CANCELED:
			result = Result::Canceled;
			break;
		default:
			break;
	}
	if(self->cb_)
		self->cb_(result, host);
}

} // namespace fp
