// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <chiaki/log.h>

#include <string>
#include <vector>

namespace fp {

// One log shared by the app and the streaming core. Thread-safe.
ChiakiLog *app_log();
// The same log for something that goes on all the time and, without a network, fails several
// times a second: a line that was there within the last minute is only counted
ChiakiLog *quiet_log();
void log_init(const std::string &file_path);
void log_shutdown();
void log_set_verbose(bool verbose);
// Most recent lines, oldest first
std::vector<std::string> log_tail(size_t max_lines);
std::string log_file_path();

} // namespace fp

#define LOGD(...) CHIAKI_LOGD(::fp::app_log(), __VA_ARGS__)
#define LOGV(...) CHIAKI_LOGV(::fp::app_log(), __VA_ARGS__)
#define LOGI(...) CHIAKI_LOGI(::fp::app_log(), __VA_ARGS__)
#define LOGW(...) CHIAKI_LOGW(::fp::app_log(), __VA_ARGS__)
#define LOGE(...) CHIAKI_LOGE(::fp::app_log(), __VA_ARGS__)
