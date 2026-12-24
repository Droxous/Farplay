// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include "test.h"

#include "app.h"
#include "discovery.h"
#include "gamepads.h"
#include "keyboard.h"
#include "psn.h"
#include "settings.h"
#include "touch_controls.h"
#include "util.h"
#include "video_renderer.h"

#include <chiaki/controller.h>

#ifdef _WIN32
#include <winsock2.h>
#else
#include <arpa/inet.h>
#endif

#include <cmath>
#include <cstring>
#include <set>

using namespace fp;

// ---------------------------------------------------------------------------
// util
// ---------------------------------------------------------------------------

TEST(hex_round_trip)
{
	const uint8_t data[] = {0x00, 0x01, 0xab, 0xff};
	CHECK_EQ(hex_encode(data, sizeof(data)), std::string("0001abff"));
	std::vector<uint8_t> out;
	CHECK(hex_decode("0001ABff", out));
	CHECK_EQ(out, std::vector<uint8_t>(data, data + 4));
	CHECK(!hex_decode("abc", out));
	CHECK(!hex_decode("zz", out));
	CHECK(hex_decode("", out));
	CHECK(out.empty());
}

TEST(base64_round_trip)
{
	for(size_t len = 0; len < 20; len++)
	{
		std::vector<uint8_t> data(len);
		for(size_t i = 0; i < len; i++)
			data[i] = (uint8_t)(i * 37 + 250);
		std::string b64 = base64_encode(data.data(), data.size());
		CHECK_EQ(b64.size() % 4, (size_t)0);
		std::vector<uint8_t> out;
		CHECK(base64_decode(b64, out));
		CHECK_EQ(out, data);
	}
	const uint8_t hello[] = {'h', 'e', 'l', 'l', 'o'};
	CHECK_EQ(base64_encode(hello, 5), std::string("aGVsbG8="));
	std::vector<uint8_t> out;
	CHECK(!base64_decode("a$b=", out));
	CHECK(!base64_decode("aGVs\xc3\xa9G8=", out)); // an accented letter, as someone may type it
	CHECK(!base64_decode("\xff\x80", out));
}

TEST(url_helpers)
{
	CHECK_EQ(url_encode("a b&c=d/é"), std::string("a%20b%26c%3Dd%2F%C3%A9"));
	CHECK_EQ(url_decode("a%20b%26c+d"), std::string("a b&c d"));
	CHECK_EQ(url_decode(url_encode("~weird: value?#")), std::string("~weird: value?#"));
	std::string url = "https://example.com/path?first=1&code=ab%2Fcd&cid=x#fragment";
	CHECK_EQ(url_query_param(url, "code"), std::string("ab/cd"));
	CHECK_EQ(url_query_param(url, "first"), std::string("1"));
	CHECK_EQ(url_query_param(url, "cid"), std::string("x"));
	CHECK_EQ(url_query_param(url, "missing"), std::string());
	CHECK_EQ(url_query_param("https://example.com/nothing", "code"), std::string());
	// A parameter whose name merely ends in the one asked for is a different parameter
	CHECK_EQ(url_query_param("https://example.com/?xcode=1&code=2", "code"), std::string("2"));
}

TEST(string_helpers)
{
	CHECK_EQ(trim("  \t hi there \r\n"), std::string("hi there"));
	CHECK_EQ(trim("   "), std::string());
	CHECK_EQ(to_lower("PS5-Wohnzimmer"), std::string("ps5-wohnzimmer"));
	CHECK(starts_with("https://x", "https://"));
	CHECK(!starts_with("http", "https://"));
	CHECK(contains_ci("Living Room PS5", "room ps"));
	CHECK(!contains_ci("Living Room", "bedroom"));
	const uint8_t mac[6] = {0x00, 0x1f, 0xa7, 0x0b, 0xcd, 0xef};
	CHECK_EQ(format_mac(mac), std::string("00:1f:a7:0b:cd:ef"));
}

TEST(local_addresses)
{
	CHECK(is_local_address("192.168.1.20"));
	CHECK(is_local_address("10.0.0.5"));
	CHECK(is_local_address("172.16.0.1"));
	CHECK(is_local_address("172.31.255.254"));
	CHECK(!is_local_address("172.32.0.1"));
	CHECK(!is_local_address("8.8.8.8"));
	CHECK(!is_local_address("192.168.1"));
	CHECK(!is_local_address("192.168.1.2.3"));
	CHECK(!is_local_address("my-ps5.example.com"));
	CHECK(is_local_address("fe80::1"));
	CHECK(is_local_address("fd12:3456::1"));
	CHECK(!is_local_address("2001:db8::1"));
}

// ---------------------------------------------------------------------------
// settings
// ---------------------------------------------------------------------------

static RegisteredHost sample_host()
{
	RegisteredHost h;
	h.target = CHIAKI_TARGET_PS5_1;
	h.nickname = "Wohnzimmer \"PS5\" \xE2\x9C\x93";
	h.mac = {0x00, 0x1f, 0xa7, 0x01, 0x02, 0x03};
	std::memcpy(h.regist_key.data(), "1a2b3c4d", 8);
	for(size_t i = 0; i < h.rp_key.size(); i++)
		h.rp_key[i] = (uint8_t)(0xf0 + i);
	h.rp_key_type = 2;
	h.login_pin = "1234";
	h.last_address = "192.168.1.50";
	h.duid = "0000000700410080aabbccdd";
	return h;
}

TEST(settings_round_trip)
{
	Settings s;
	s.psn_account_id = "AQIDBAUGBwg=";
	s.psn_online_id = "player_one";
	s.psn_access_token = "access";
	s.psn_refresh_token = "refresh";
	s.psn_token_expiry = 1234567890123LL;
	s.video_local.resolution = 720;
	s.video_local.fps = 30;
	s.video_local.bitrate = 12345;
	s.video_local.codec = CHIAKI_CODEC_H265_HDR;
	s.video_remote.resolution = 540;
	s.video_remote.codec = CHIAKI_CODEC_H264;
	s.hardware_decoding = false;
	s.vsync = false;
	s.fullscreen = true;
	s.aspect = AspectMode::Zoom;
	s.smoothness_local = Smoothness::Quickest;
	s.smoothness_remote = Smoothness::Smoothest;
	s.stats = StatsView::Full;
	s.volume = 40;
	s.start_mic_unmuted = true;
	s.mic_noise_reduction = false;
	s.fast_input = false;
	s.audio_out_device = "Speakers (USB)";
	s.haptics = HapticsMode::RumbleOnly;
	s.rumble_strength = 60;
	s.adaptive_triggers = false;
	s.device_motion = false;
	s.mouse_mode = MouseMode::Camera;
	s.mouse_sensitivity = 150;
	s.auto_reconnect = false;
	s.swap_cross_circle = true;
	s.stick_deadzone = 12;
	s.key_map.clear();
	s.key_map[SDL_SCANCODE_SPACE] = PadInput::Cross;
	s.key_map[SDL_SCANCODE_W] = PadInput::LeftStickUp;
	s.touch_controls = TouchControlsMode::Always;
	s.touch_opacity = 80;
	s.touch_scale = 120;
	s.swap_sticks = true;
	s.pad_map[(int)PadSource::PaddleLeft1] = (int)PadInput::L3;
	s.pad_map[(int)PadSource::Guide] = kPadTargetNone;
	s.pad_map[(int)PadSource::North] = kPadTargetMic;
	TouchPlacement moved;
	moved.dx = 0.125f;
	moved.dy = -0.25f;
	moved.scale = 1.5f;
	s.touch_layout["lstick"] = moved;
	TouchPlacement gone;
	gone.hidden = true;
	s.touch_layout["l3"] = gone;
	s.touch_layout["ps"] = TouchPlacement(); // nothing changed: not worth storing
	s.console_keyboard = true;
	s.connect_on_start = "Living Room PS5";
	s.disconnect_action = DisconnectAction::Sleep;
	s.wake_on_connect = false;
	s.window_width = 1600;
	s.window_height = 900;
	s.registered_hosts.push_back(sample_host());
	RegisteredHost ps4 = sample_host();
	ps4.target = CHIAKI_TARGET_PS4_10;
	ps4.mac[5] = 0x99;
	ps4.nickname = "PS4";
	s.registered_hosts.push_back(ps4);
	s.manual_hosts.push_back({"ps5.example.net", "001fa7010203"});
	s.manual_hosts.push_back({"10.8.0.2", ""});

	Settings r;
	CHECK(r.from_json(s.to_json()));
	CHECK_EQ(r.psn_account_id, s.psn_account_id);
	CHECK_EQ(r.psn_online_id, s.psn_online_id);
	CHECK_EQ(r.psn_access_token, s.psn_access_token);
	CHECK_EQ(r.psn_refresh_token, s.psn_refresh_token);
	CHECK_EQ(r.psn_token_expiry, s.psn_token_expiry);
	CHECK_EQ(r.video_local.resolution, 720);
	CHECK_EQ(r.video_local.fps, 30);
	CHECK_EQ(r.video_local.bitrate, 12345);
	CHECK_EQ((int)r.video_local.codec, (int)CHIAKI_CODEC_H265_HDR);
	CHECK_EQ(r.video_remote.resolution, 540);
	CHECK_EQ((int)r.video_remote.codec, (int)CHIAKI_CODEC_H264);
	CHECK_EQ(r.hardware_decoding, false);
	CHECK_EQ(r.vsync, false);
	CHECK_EQ(r.fullscreen, true);
	CHECK_EQ((int)r.aspect, (int)AspectMode::Zoom);
	CHECK_EQ((int)r.smoothness_local, (int)Smoothness::Quickest);
	CHECK_EQ((int)r.smoothness_remote, (int)Smoothness::Smoothest);
	CHECK(r.stats == StatsView::Full);
	CHECK_EQ(r.volume, 40);
	CHECK_EQ(r.start_mic_unmuted, true);
	CHECK_EQ(r.mic_noise_reduction, false);
	CHECK_EQ(r.fast_input, false);
	CHECK_EQ(r.audio_out_device, s.audio_out_device);
	CHECK_EQ((int)r.haptics, (int)HapticsMode::RumbleOnly);
	CHECK_EQ(r.rumble_strength, 60);
	CHECK_EQ(r.adaptive_triggers, false);
	CHECK_EQ(r.device_motion, false);
	CHECK(r.mouse_mode == MouseMode::Camera);
	CHECK_EQ(r.mouse_sensitivity, 150);
	CHECK_EQ(r.auto_reconnect, false);
	CHECK_EQ(r.swap_cross_circle, true);
	CHECK_EQ(r.stick_deadzone, 12);
	CHECK(r.key_map == s.key_map);
	CHECK_EQ((int)r.touch_controls, (int)TouchControlsMode::Always);
	CHECK_EQ(r.touch_opacity, 80);
	CHECK_EQ(r.touch_scale, 120);
	CHECK_EQ(r.swap_sticks, true);
	CHECK(r.pad_map == s.pad_map);
	CHECK_EQ(r.touch_layout.size(), (size_t)2);
	CHECK_NEAR(r.touch_layout["lstick"].dx, 0.125f, 1e-6);
	CHECK_NEAR(r.touch_layout["lstick"].dy, -0.25f, 1e-6);
	CHECK_NEAR(r.touch_layout["lstick"].scale, 1.5f, 1e-6);
	CHECK(!r.touch_layout["lstick"].hidden);
	CHECK(r.touch_layout["l3"].hidden);
	CHECK_EQ(r.console_keyboard, true);
	CHECK_EQ(r.connect_on_start, std::string("Living Room PS5"));
	CHECK_EQ((int)r.disconnect_action, (int)DisconnectAction::Sleep);
	CHECK_EQ(r.wake_on_connect, false);
	CHECK_EQ(r.window_width, 1600);
	CHECK_EQ(r.window_height, 900);
	CHECK_EQ(r.registered_hosts.size(), (size_t)2);
	if(r.registered_hosts.size() == 2)
	{
		const RegisteredHost &a = r.registered_hosts[0], &b = s.registered_hosts[0];
		CHECK_EQ((int)a.target, (int)b.target);
		CHECK_EQ(a.nickname, b.nickname);
		CHECK(a.mac == b.mac);
		CHECK(a.regist_key == b.regist_key);
		CHECK(a.rp_key == b.rp_key);
		CHECK_EQ(a.rp_key_type, b.rp_key_type);
		CHECK_EQ(a.login_pin, b.login_pin);
		CHECK_EQ(a.last_address, b.last_address);
		CHECK_EQ(a.duid, b.duid);
		CHECK(a.is_ps5());
		CHECK(!r.registered_hosts[1].is_ps5());
	}
	CHECK_EQ(r.manual_hosts.size(), (size_t)2);
	if(r.manual_hosts.size() == 2)
	{
		CHECK_EQ(r.manual_hosts[0].address, std::string("ps5.example.net"));
		CHECK_EQ(r.manual_hosts[0].mac_hex, std::string("001fa7010203"));
		CHECK_EQ(r.manual_hosts[1].address, std::string("10.8.0.2"));
	}
}

TEST(settings_tolerates_bad_input)
{
	Settings s;
	CHECK(!s.from_json("this is not json"));
	CHECK(!s.from_json(""));
	// Unknown and missing fields leave defaults alone
	Settings d;
	CHECK(s.from_json("{\"something_new\": 5}"));
	CHECK_EQ(s.volume, d.volume);
	CHECK_EQ(s.video_local.resolution, d.video_local.resolution);
	CHECK(s.key_map == Settings::default_key_map());
	// Wrong types and out of range values must not crash or poison the settings
	CHECK(s.from_json("{\"volume\": \"loud\", \"registered_hosts\": [{\"mac\": \"zz\"}, 7], \"video\": 3, \"key_map\": [1,2]}") || true);
	CHECK(s.volume >= 0 && s.volume <= 100);
	CHECK(s.registered_hosts.empty());
	Settings wild;
	CHECK(wild.from_json("{\"volume\": 100000, \"stick_deadzone\": -50, \"touch_opacity\": 9999, \"touch_scale\": 0, \"rumble_strength\": -1}") || true);
	CHECK(wild.volume >= 0 && wild.volume <= 100);
	CHECK(wild.stick_deadzone >= 0 && wild.stick_deadzone <= 100);
	CHECK(wild.touch_opacity >= 0 && wild.touch_opacity <= 100);
	CHECK(wild.touch_scale > 0);
	CHECK(wild.rumble_strength >= 0 && wild.rumble_strength <= 100);
}

TEST(settings_registered_hosts)
{
	Settings s;
	RegisteredHost h = sample_host();
	s.upsert_registered(h);
	CHECK_EQ(s.registered_hosts.size(), (size_t)1);
	h.nickname = "Renamed";
	s.upsert_registered(h);
	CHECK_EQ(s.registered_hosts.size(), (size_t)1);
	CHECK(s.find_registered(h.mac.data()) != nullptr);
	CHECK_EQ(s.find_registered(h.mac.data())->nickname, std::string("Renamed"));
	CHECK(s.find_registered_by_nickname("Renamed") != nullptr);
	CHECK(s.find_registered_by_duid(h.duid) != nullptr);
	CHECK(s.find_registered_by_duid("") == nullptr);
	const uint8_t other[6] = {1, 2, 3, 4, 5, 6};
	CHECK(s.find_registered(other) == nullptr);
	s.remove_registered(h.mac.data());
	CHECK(s.registered_hosts.empty());
	CHECK_EQ(sample_host().mac_string(), std::string("00:1f:a7:01:02:03"));
}

TEST(settings_take_over_the_one_smoothness_there_was)
{
	auto with = [](const char *key, int value) {
		std::string text = Settings().to_json();
		const size_t at = text.find("\"smoothness_away\"");
		CHECK(at != std::string::npos);
		const size_t end = text.find_first_of(",}", at);
		text.replace(at, end - at, "\"" + std::string(key) + "\": " + std::to_string(value));
		const size_t home = text.find("\"smoothness_home\"");
		text.erase(home, text.find(',', home) + 1 - home);
		Settings s;
		CHECK(s.from_json(text));
		return s;
	};
	const Settings smoothest = with("smoothness", 2);
	CHECK_EQ((int)smoothest.smoothness_local, (int)Smoothness::Auto);
	CHECK_EQ((int)smoothest.smoothness_remote, (int)Smoothness::Smoothest);
	const Settings quickest = with("smoothness", 0);
	CHECK_EQ((int)quickest.smoothness_local, (int)Smoothness::Quickest);
	CHECK_EQ((int)quickest.smoothness_remote, (int)Smoothness::Quickest);
	CHECK_EQ((int)with("smoothness", 77).smoothness_remote, (int)Smoothness::Auto);
}

TEST(settings_file_round_trip)
{
	Settings s;
	s.volume = 33;
	s.registered_hosts.push_back(sample_host());
	std::string path = pref_path() + "farplay-test-settings.json";
	CHECK(s.save(path));
	Settings r;
	CHECK(r.load(path));
	CHECK_EQ(r.volume, 33);
	CHECK_EQ(r.registered_hosts.size(), (size_t)1);
	SDL_RemovePath(path.c_str());
	Settings missing;
	CHECK(!missing.load(path));
}

namespace {

bool write_text(const std::string &path, const std::string &text)
{
	return SDL_SaveFile(path.c_str(), text.data(), text.size());
}

} // namespace

TEST(settings_recover_from_a_damaged_file)
{
	const std::string path = pref_path() + "farplay-test-recover.json";
	const std::string others[] = {".tmp", ".bak", ".damaged", ".old"};
	auto clean = [&] {
		SDL_RemovePath(path.c_str());
		for(const std::string &other : others)
			SDL_RemovePath((path + other).c_str());
	};
	clean();
	using Result = Settings::LoadResult;
	{
		Settings s;
		CHECK(s.load_or_recover(path) == Result::Missing);
		s.volume = 41;
		s.registered_hosts.push_back(sample_host());
		CHECK(s.save(path));
		CHECK(!SDL_GetPathInfo((path + ".tmp").c_str(), nullptr));
	}
	{
		// A start with a good file keeps a copy of it
		Settings s;
		CHECK(s.load_or_recover(path) == Result::Loaded);
		CHECK_EQ(s.volume, 41);
	}
	// Half a file, as a power cut can leave it: the copy is used, the damaged one kept
	CHECK(write_text(path, "{ \"volume\": 7, \"regis"));
	{
		Settings s;
		CHECK(s.load_or_recover(path) == Result::Recovered);
		CHECK_EQ(s.volume, 41);
		CHECK_EQ(s.registered_hosts.size(), (size_t)1);
		CHECK(SDL_GetPathInfo((path + ".damaged").c_str(), nullptr));
		// A second start before anything was saved is not a "first start"
		CHECK(s.save(path));
	}
	// A save that was written but never got to its place is newer than the copy
	{
		Settings newer;
		newer.volume = 55;
		CHECK(newer.save(path + ".tmp"));
		CHECK(write_text(path, std::string(100, '\0')));
		Settings s;
		CHECK(s.load_or_recover(path) == Result::Recovered);
		CHECK_EQ(s.volume, 55);
	}
	clean();
	CHECK(write_text(path, "not json"));
	{
		Settings s;
		CHECK(s.load_or_recover(path) == Result::Damaged);
		CHECK(s.registered_hosts.empty());
	}
	clean();
	// A folder in its place can't be read: nothing may be written over it
	CHECK(SDL_CreateDirectory(path.c_str()));
	{
		Settings s;
		CHECK(s.load_or_recover(path) == Result::Locked);
	}
	SDL_RemovePath(path.c_str());
	// Nowhere to write to: an error, and nothing left behind
	Settings s;
	CHECK(!s.save(pref_path() + "no-such-folder/x/settings.json"));
}

TEST(settings_survive_text_that_is_not_text)
{
	// A console's name comes from the network
	Settings s;
	s.volume = 12;
	RegisteredHost host = sample_host();
	host.nickname = "PS5 \xff\xfe\xc3";
	s.registered_hosts.push_back(host);
	std::string text = s.to_json();
	Settings r;
	CHECK(r.from_json(text));
	CHECK_EQ(r.volume, 12);
	CHECK_EQ(r.registered_hosts.size(), (size_t)1);
}

TEST(video_profiles)
{
	VideoSettings v;
	for(int res : {360, 540, 720, 1080})
	{
		v.resolution = res;
		v.bitrate = 0;
		ChiakiConnectVideoProfile p = v.to_profile(true);
		CHECK_EQ((int)p.height, res);
		CHECK(p.width > p.height);
		CHECK(p.bitrate > 0);
		CHECK_EQ((int)p.bitrate, v.default_bitrate());
		CHECK_EQ((int)p.max_fps, 60);
	}
	v.resolution = 1080;
	v.bitrate = 20000;
	v.fps = 30;
	v.codec = CHIAKI_CODEC_H265;
	ChiakiConnectVideoProfile p = v.to_profile(true);
	CHECK_EQ((int)p.bitrate, 20000);
	CHECK_EQ((int)p.max_fps, 30);
	CHECK_EQ((int)p.codec, (int)CHIAKI_CODEC_H265);
	// A PS4 only ever sends H.264
	CHECK_EQ((int)v.to_profile(false).codec, (int)CHIAKI_CODEC_H264);
}

TEST(pad_input_names)
{
	std::set<std::string> ids;
	for(int i = 0; i < (int)PadInput::Count; i++)
	{
		CHECK(std::strlen(pad_input_name((PadInput)i)) > 0);
		ids.insert(pad_input_id((PadInput)i));
	}
	CHECK_EQ(ids.size(), (size_t)PadInput::Count);
}

// ---------------------------------------------------------------------------
// PSN
// ---------------------------------------------------------------------------

TEST(psn_redirect_parsing)
{
	const std::string good = "https://remoteplay.dl.playstation.net/remoteplay/redirect?code=AbC123&cid=000";
	CHECK(psn::is_redirect_url(good));
	CHECK_EQ(psn::code_from_redirect(good), std::string("AbC123"));
	CHECK_EQ(psn::code_from_redirect("  " + good + "\n"), std::string("AbC123"));
	CHECK(!psn::is_redirect_url("https://remoteplay.dl.playstation.net/remoteplay/redirect"));
	CHECK(!psn::is_redirect_url("https://evil.example/redirect?code=AbC123"));
	CHECK(!psn::is_redirect_url("some text copied from elsewhere"));
	CHECK(!psn::is_redirect_url(""));
	std::string url = psn::login_url();
	CHECK(starts_with(url, "https://"));
	CHECK(url.find("redirect_uri=") != std::string::npos);
	CHECK(url.find("response_type=code") != std::string::npos);
}

TEST(psn_account_id)
{
	// 0x0807060504030201 little endian is the bytes 01..08
	CHECK_EQ(psn::account_id_from_user_id("578437695752307201"), std::string("AQIDBAUGBwg="));
	CHECK_EQ(psn::account_id_from_user_id("0"), std::string("AAAAAAAAAAA="));
	CHECK_EQ(psn::account_id_from_user_id(""), std::string());
	CHECK_EQ(psn::account_id_from_user_id("12a4"), std::string());
	CHECK_EQ(psn::account_id_from_user_id("-5"), std::string());
	CHECK_EQ(psn::account_id_from_user_id("99999999999999999999999"), std::string());
	// One more than fits into 64 bits
	CHECK_EQ(psn::account_id_from_user_id("18446744073709551616"), std::string());
	CHECK(!psn::account_id_from_user_id("18446744073709551615").empty());
}

// ---------------------------------------------------------------------------
// discovery helpers
// ---------------------------------------------------------------------------

static uint32_t ip(const char *s)
{
	return inet_addr(s);
}

TEST(subnet_hosts)
{
	auto hosts = subnet_host_addresses(ip("192.168.1.20"), ip("255.255.255.0"));
	CHECK_EQ(hosts.size(), (size_t)253);
	std::set<uint32_t> set(hosts.begin(), hosts.end());
	CHECK_EQ(set.size(), hosts.size());
	CHECK(set.count(ip("192.168.1.1")) == 1);
	CHECK(set.count(ip("192.168.1.254")) == 1);
	CHECK(set.count(ip("192.168.1.20")) == 0);  // ourselves
	CHECK(set.count(ip("192.168.1.0")) == 0);   // network
	CHECK(set.count(ip("192.168.1.255")) == 0); // broadcast

	hosts = subnet_host_addresses(ip("10.0.0.2"), ip("255.255.255.252"));
	CHECK_EQ(hosts.size(), (size_t)1);
	if(!hosts.empty())
		CHECK_EQ(hosts[0], ip("10.0.0.1"));

	// /22 still gets a full sweep
	hosts = subnet_host_addresses(ip("192.168.4.7"), ip("255.255.252.0"));
	CHECK_EQ(hosts.size(), (size_t)1021);

	// A /8 is far too big: only our own /24 corner of it
	hosts = subnet_host_addresses(ip("10.20.30.40"), ip("255.0.0.0"));
	CHECK_EQ(hosts.size(), (size_t)253);
	set = std::set<uint32_t>(hosts.begin(), hosts.end());
	CHECK(set.count(ip("10.20.30.1")) == 1);
	CHECK(set.count(ip("10.20.31.1")) == 0);

	CHECK(subnet_host_addresses(ip("10.0.0.1"), ip("255.255.255.255")).empty());
	CHECK(subnet_host_addresses(ip("10.0.0.1"), ip("0.0.0.0")).empty());
	CHECK(subnet_host_addresses(ip("10.0.0.1"), ip("255.255.255.254")).empty());
}

TEST(wakeup_credential)
{
	char key[CHIAKI_SESSION_AUTH_SIZE] = {0};
	uint64_t credential = 0;
	std::memcpy(key, "1a2b3c4d", 8);
	CHECK(regist_key_to_credential(key, credential));
	CHECK_EQ(credential, (uint64_t)0x1a2b3c4d);
	std::memset(key, 0, sizeof(key));
	std::memcpy(key, "FFFFFFFF", 8);
	CHECK(regist_key_to_credential(key, credential));
	CHECK_EQ(credential, (uint64_t)0xffffffff);
	std::memset(key, 0, sizeof(key));
	std::memcpy(key, "12", 2);
	CHECK(regist_key_to_credential(key, credential));
	CHECK_EQ(credential, (uint64_t)0x12);
	std::memset(key, 0, sizeof(key));
	CHECK(!regist_key_to_credential(key, credential));
	std::memcpy(key, "12g4", 4);
	CHECK(!regist_key_to_credential(key, credential));
	std::memcpy(key, "123456789", 9);
	CHECK(!regist_key_to_credential(key, credential));
	// A key that fills the whole buffer has no terminator to rely on
	std::memset(key, 'a', sizeof(key));
	CHECK(!regist_key_to_credential(key, credential));
}

// ---------------------------------------------------------------------------
// home screen list
// ---------------------------------------------------------------------------

static DiscoveredHost found(const char *name, const char *addr, uint8_t last_mac_byte, ChiakiDiscoveryHostState state, bool ps5 = true)
{
	DiscoveredHost h;
	h.name = name;
	h.addr = addr;
	h.state = state;
	h.ps5 = ps5;
	h.target = ps5 ? CHIAKI_TARGET_PS5_1 : CHIAKI_TARGET_PS4_10;
	h.mac = {0x00, 0x1f, 0xa7, 0x01, 0x02, last_mac_byte};
	h.mac_valid = true;
	return h;
}

TEST(merge_discovered_and_registered)
{
	Settings s;
	RegisteredHost r = sample_host(); // mac ...:03
	r.nickname = "Old name";
	s.registered_hosts.push_back(r);
	RegisteredHost off = sample_host();
	off.mac[5] = 0x44;
	off.nickname = "Bedroom";
	off.duid.clear();
	s.registered_hosts.push_back(off);

	std::vector<DiscoveredHost> d;
	d.push_back(found("Stranger", "192.168.1.60", 0x05, CHIAKI_DISCOVERY_HOST_STATE_STANDBY));
	d.push_back(found("Living room", "192.168.1.50", 0x03, CHIAKI_DISCOVERY_HOST_STATE_READY));

	auto list = merge_consoles(d, s, {});
	CHECK_EQ(list.size(), (size_t)3);
	if(list.size() != 3)
		return;
	// On first, then asleep, then the ones that were not seen
	CHECK_EQ(list[0].name, std::string("Living room"));
	CHECK(list[0].ready());
	CHECK(list[0].registered);
	CHECK_EQ(list[0].address, std::string("192.168.1.50"));
	CHECK_EQ(list[0].duid, r.duid);
	CHECK_EQ(list[1].name, std::string("Stranger"));
	CHECK(list[1].standby());
	CHECK(!list[1].registered);
	CHECK_EQ(list[2].name, std::string("Bedroom"));
	CHECK(!list[2].discovered);
	CHECK(list[2].registered);
	CHECK(list[2].address.empty());

	std::set<std::string> keys;
	for(const auto &e : list)
		keys.insert(e.key());
	CHECK_EQ(keys.size(), list.size());
}

TEST(merge_duplicates_and_manual)
{
	Settings s;
	s.manual_hosts.push_back({"ps5.example.net", ""});
	s.manual_hosts.push_back({"10.9.9.9", ""});

	std::vector<DiscoveredHost> d;
	// The same console answers the typed-in name (asleep, stale) and the broadcast (awake)
	DiscoveredHost manual = found("PS5", "203.0.113.7", 0x03, CHIAKI_DISCOVERY_HOST_STATE_STANDBY);
	manual.manual = true;
	manual.manual_host = "ps5.example.net";
	d.push_back(manual);
	d.push_back(found("PS5", "192.168.1.50", 0x03, CHIAKI_DISCOVERY_HOST_STATE_READY));

	auto list = merge_consoles(d, s, {});
	CHECK_EQ(list.size(), (size_t)2);
	if(list.size() != 2)
		return;
	CHECK(list[0].ready());
	CHECK_EQ(list[0].address, std::string("192.168.1.50"));
	CHECK(list[0].manual);
	CHECK_EQ(list[0].manual_address, std::string("ps5.example.net"));
	// The address that did not answer still gets an entry, so it can be removed or retried
	CHECK_EQ(list[1].name, std::string("10.9.9.9"));
	CHECK(list[1].manual);
	CHECK(!list[1].discovered);
	CHECK_EQ(list[1].address, std::string("10.9.9.9"));
}

TEST(merge_psn_devices)
{
	Settings s;
	RegisteredHost r = sample_host();
	r.nickname = "Living room";
	r.duid = "aa11";
	s.registered_hosts.push_back(r);
	RegisteredHost named = sample_host();
	named.mac[5] = 0x77;
	named.nickname = "Den";
	named.duid.clear();
	s.registered_hosts.push_back(named);

	std::vector<psn::Device> devices;
	devices.push_back({"Renamed on PSN", "aa11", true, true});
	devices.push_back({"Den", "bb22", true, true});
	devices.push_back({"Friend's place", "cc33", true, true});
	devices.push_back({"Remote play off", "dd44", true, false});

	auto list = merge_consoles({}, s, devices);
	CHECK_EQ(list.size(), (size_t)3);
	int psn_count = 0;
	for(const auto &e : list)
	{
		CHECK(e.psn);
		CHECK(e.remote_only());
		psn_count++;
		if(e.duid == "aa11")
			CHECK(e.registered);
		if(e.duid == "bb22")
		{
			// Matched by name, and now remembered by id
			CHECK(e.registered);
			CHECK_EQ(e.name, std::string("Den"));
		}
		if(e.duid == "cc33")
			CHECK(!e.registered);
		CHECK(e.duid != "dd44");
	}
	CHECK_EQ(psn_count, 3);
}

TEST(quit_reasons)
{
	for(int r = 0; r <= (int)CHIAKI_QUIT_REASON_PSN_REGIST_FAILED; r++)
	{
		std::string text = describe_quit_reason((ChiakiQuitReason)r, "", false);
		if(r == CHIAKI_QUIT_REASON_STOPPED)
			continue;
		CHECK(!text.empty());
	}
	CHECK(quit_reason_is_retryable(CHIAKI_QUIT_REASON_SESSION_REQUEST_CONNECTION_REFUSED));
	CHECK(!quit_reason_is_retryable(CHIAKI_QUIT_REASON_STOPPED));
	CHECK(!quit_reason_is_retryable(CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_IN_USE));
	CHECK(!quit_reason_is_retryable(CHIAKI_QUIT_REASON_STREAM_CONNECTION_REMOTE_SHUTDOWN));
	std::string detail = describe_quit_reason(CHIAKI_QUIT_REASON_STREAM_CONNECTION_REMOTE_DISCONNECTED, "Server shutting down", false);
	CHECK(detail.find("Server shutting down") != std::string::npos);
}

// ---------------------------------------------------------------------------
// input
// ---------------------------------------------------------------------------

TEST(radial_deadzone)
{
	int16_t x = 2000, y = -1500;
	apply_radial_deadzone(x, y, 0.0f);
	CHECK_EQ(x, (int16_t)2000);
	CHECK_EQ(y, (int16_t)-1500);

	apply_radial_deadzone(x, y, 0.1f); // magnitude ~0.076: inside
	CHECK_EQ(x, (int16_t)0);
	CHECK_EQ(y, (int16_t)0);

	x = 32767;
	y = 0;
	apply_radial_deadzone(x, y, 0.2f);
	CHECK(x >= 32766);
	CHECK_EQ(y, (int16_t)0);

	x = -32768;
	y = -32768; // the corner of a square gate, and the one value that doesn't negate
	apply_radial_deadzone(x, y, 0.2f);
	CHECK(x <= -23000 && x >= -32767);
	CHECK(y <= -23000 && y >= -32767);

	// Just outside the dead zone the stick starts from zero, without a jump
	x = (int16_t)(32767 * 0.21f);
	y = 0;
	apply_radial_deadzone(x, y, 0.2f);
	CHECK(x > 0 && x < 1000);

	// Direction is kept
	x = 20000;
	y = 10000;
	apply_radial_deadzone(x, y, 0.15f);
	CHECK_NEAR((double)x / (double)y, 2.0, 0.01);
}

TEST(keyboard_mapping)
{
	ChiakiControllerState state;
	chiaki_controller_state_set_idle(&state);
	KeyboardInput::apply(state, PadInput::Cross, true);
	KeyboardInput::apply(state, PadInput::DpadLeft, true);
	CHECK(state.buttons & CHIAKI_CONTROLLER_BUTTON_CROSS);
	CHECK(state.buttons & CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT);
	KeyboardInput::apply(state, PadInput::Cross, false);
	CHECK(!(state.buttons & CHIAKI_CONTROLLER_BUTTON_CROSS));
	CHECK(state.buttons & CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT);

	KeyboardInput::apply(state, PadInput::L2, true);
	CHECK_EQ((int)state.l2_state, 0xff);
	KeyboardInput::apply(state, PadInput::L2, false);
	CHECK_EQ((int)state.l2_state, 0);

	// Up is negative on a DualSense stick
	KeyboardInput::apply(state, PadInput::LeftStickUp, true);
	CHECK(state.left_y < -30000);
	// Rolling to the opposite key and letting go of the first must not centre the stick
	KeyboardInput::apply(state, PadInput::LeftStickDown, true);
	CHECK(state.left_y > 30000);
	KeyboardInput::apply(state, PadInput::LeftStickUp, false);
	CHECK(state.left_y > 30000);
	KeyboardInput::apply(state, PadInput::LeftStickDown, false);
	CHECK_EQ((int)state.left_y, 0);
	KeyboardInput::apply(state, PadInput::RightStickRight, true);
	CHECK(state.right_x > 30000);
	CHECK_EQ((int)state.left_x, 0);
}

TEST(keyboard_events)
{
	KeyboardInput kb;
	std::map<int, PadInput> map;
	map[SDL_SCANCODE_SPACE] = PadInput::Cross;
	kb.set_key_map(map);
	SDL_FRect video{0, 0, 1280, 720};
	SDL_Event e{};
	e.type = SDL_EVENT_KEY_DOWN;
	e.key.scancode = SDL_SCANCODE_SPACE;
	e.key.down = true;
	CHECK(kb.handle_event(e, video));
	CHECK(kb.state().buttons & CHIAKI_CONTROLLER_BUTTON_CROSS);
	e.key.repeat = true;
	CHECK(!kb.handle_event(e, video));
	e.key.repeat = false;
	e.key.scancode = SDL_SCANCODE_F9; // not bound
	CHECK(!kb.handle_event(e, video));
	e.type = SDL_EVENT_KEY_UP;
	e.key.scancode = SDL_SCANCODE_SPACE;
	e.key.down = false;
	CHECK(kb.handle_event(e, video));
	CHECK_EQ(kb.state().buttons, (uint32_t)0);

	// Holding a key and losing focus must not leave the button stuck
	e.type = SDL_EVENT_KEY_DOWN;
	e.key.down = true;
	kb.handle_event(e, video);
	CHECK(kb.state().buttons != 0);
	kb.reset();
	CHECK_EQ(kb.state().buttons, (uint32_t)0);
}

TEST(keyboard_keys_that_overlap)
{
	KeyboardInput kb;
	std::map<int, PadInput> map;
	map[SDL_SCANCODE_A] = PadInput::LeftStickLeft;
	map[SDL_SCANCODE_D] = PadInput::LeftStickRight;
	map[SDL_SCANCODE_SPACE] = PadInput::Cross;
	map[SDL_SCANCODE_RETURN] = PadInput::Cross;
	kb.set_key_map(map);
	SDL_FRect video{0, 0, 1280, 720};
	auto key = [&](SDL_Scancode code, bool down) {
		SDL_Event e{};
		e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
		e.key.scancode = code;
		e.key.down = down;
		return kb.handle_event(e, video);
	};
	// Running left, tapping right, still running left
	key(SDL_SCANCODE_A, true);
	CHECK(kb.state().left_x < -30000);
	key(SDL_SCANCODE_D, true);
	CHECK(kb.state().left_x > 30000);
	key(SDL_SCANCODE_D, false);
	CHECK(kb.state().left_x < -30000);
	key(SDL_SCANCODE_A, false);
	CHECK_EQ(kb.state().left_x, (int16_t)0);

	// Two keys for one button: it is held until both are let go
	key(SDL_SCANCODE_SPACE, true);
	key(SDL_SCANCODE_RETURN, true);
	key(SDL_SCANCODE_SPACE, false);
	CHECK_EQ(kb.state().buttons, (uint32_t)CHIAKI_CONTROLLER_BUTTON_CROSS);
	key(SDL_SCANCODE_RETURN, false);
	CHECK_EQ(kb.state().buttons, (uint32_t)0);

	// The assignment changes while a key is held, as a profile does it
	key(SDL_SCANCODE_SPACE, true);
	std::map<int, PadInput> other = map;
	other[SDL_SCANCODE_SPACE] = PadInput::Circle;
	kb.set_key_map(other);
	CHECK_EQ(kb.state().buttons, (uint32_t)CHIAKI_CONTROLLER_BUTTON_MOON);
	other.erase(SDL_SCANCODE_SPACE);
	kb.set_key_map(other);
	CHECK_EQ(kb.state().buttons, (uint32_t)0);
	CHECK(!key(SDL_SCANCODE_SPACE, false));

	// A key and a mouse button for the same trigger
	other[SDL_SCANCODE_E] = PadInput::R2;
	kb.set_key_map(other);
	kb.set_mouse_mode(MouseMode::Camera);
	SDL_Event click{};
	click.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
	click.button.button = SDL_BUTTON_LEFT;
	click.button.down = true;
	key(SDL_SCANCODE_E, true);
	kb.handle_event(click, video);
	click.type = SDL_EVENT_MOUSE_BUTTON_UP;
	click.button.down = false;
	kb.handle_event(click, video);
	CHECK_EQ((int)kb.state().r2_state, 0xff);
	key(SDL_SCANCODE_E, false);
	CHECK_EQ((int)kb.state().r2_state, 0);
}

TEST(mouse_to_stick)
{
	float x = 1, y = 1;
	// No movement, or no time: the stick is centred
	KeyboardInput::mouse_to_stick(0, 0, 8, 100, x, y);
	CHECK_EQ(x, 0.0f);
	CHECK_EQ(y, 0.0f);
	KeyboardInput::mouse_to_stick(5, 5, 0, 100, x, y);
	CHECK_EQ(x, 0.0f);
	CHECK_EQ(y, 0.0f);

	// The slowest movement already clears a game's dead zone, in the right direction
	KeyboardInput::mouse_to_stick(1, 0, 16, 100, x, y);
	CHECK(x > 0.22f && x < 0.3f);
	CHECK_EQ(y, 0.0f);
	KeyboardInput::mouse_to_stick(0, -1, 16, 100, x, y);
	CHECK(y < -0.22f && y > -0.3f);

	// Faster is further, up to the edge and never beyond
	float slow, fast, unused;
	KeyboardInput::mouse_to_stick(4, 0, 8, 100, slow, unused);
	KeyboardInput::mouse_to_stick(12, 0, 8, 100, fast, unused);
	CHECK(fast > slow);
	KeyboardInput::mouse_to_stick(-500, 0, 8, 100, x, y);
	CHECK_NEAR(x, -1.0f, 1e-6);
	KeyboardInput::mouse_to_stick(300, 400, 8, 100, x, y);
	CHECK_NEAR(std::sqrt(x * x + y * y), 1.0f, 1e-5);
	CHECK_NEAR(x / y, 0.75f, 1e-5);

	// The speed setting scales it
	float half, twice;
	KeyboardInput::mouse_to_stick(6, 0, 8, 50, half, unused);
	KeyboardInput::mouse_to_stick(6, 0, 8, 200, twice, unused);
	CHECK(half < twice);
}

TEST(mouse_camera)
{
	KeyboardInput kb;
	std::map<int, PadInput> map;
	map[SDL_SCANCODE_L] = PadInput::RightStickRight;
	kb.set_key_map(map);
	kb.set_mouse_mode(MouseMode::Camera);
	SDL_FRect video{0, 0, 1280, 720};

	auto move = [&](float dx, float dy) {
		SDL_Event e{};
		e.type = SDL_EVENT_MOUSE_MOTION;
		e.motion.xrel = dx;
		e.motion.yrel = dy;
		// Movement alone changes nothing until the next tick
		CHECK(!kb.handle_event(e, video));
	};
	Uint64 now = 1000;
	CHECK(!kb.tick(now));
	CHECK_EQ((int)kb.state().right_x, 0);

	// Moving right and up tilts the right stick right and up, and nothing else
	bool changed = false;
	for(int i = 0; i < 6; i++)
	{
		move(10, -5);
		now += 8;
		changed = kb.tick(now) || changed;
	}
	CHECK(changed);
	CHECK(kb.state().right_x > 8000);
	CHECK(kb.state().right_y < -4000);
	CHECK_EQ((int)kb.state().left_x, 0);
	CHECK_EQ(kb.state().buttons, (uint32_t)0);
	CHECK_EQ(kb.state().touches[0].id, (int8_t)-1);

	// When the mouse stops, the stick comes back to the centre within a moment
	for(int i = 0; i < 8; i++)
	{
		now += 8;
		kb.tick(now);
	}
	CHECK_EQ((int)kb.state().right_x, 0);
	CHECK_EQ((int)kb.state().right_y, 0);
	now += 8;
	CHECK(!kb.tick(now));

	// With the mouse at rest, the keys bound to the right stick keep working
	SDL_Event key{};
	key.type = SDL_EVENT_KEY_DOWN;
	key.key.scancode = SDL_SCANCODE_L;
	key.key.down = true;
	CHECK(kb.handle_event(key, video));
	for(int i = 0; i < 4; i++)
	{
		now += 8;
		CHECK(!kb.tick(now));
	}
	CHECK(kb.state().right_x > 30000);
	key.type = SDL_EVENT_KEY_UP;
	key.key.down = false;
	kb.handle_event(key, video);

	// Movement from before a long pause is not replayed
	move(200, 0);
	now += 500;
	kb.tick(now);
	CHECK_EQ((int)kb.state().right_x, 0);

	// Buttons: fire, aim, click of the stick
	SDL_Event b{};
	b.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
	b.button.down = true;
	b.button.button = SDL_BUTTON_LEFT;
	CHECK(kb.handle_event(b, video));
	CHECK_EQ((int)kb.state().r2_state, 0xff);
	b.button.button = SDL_BUTTON_RIGHT;
	CHECK(kb.handle_event(b, video));
	CHECK_EQ((int)kb.state().l2_state, 0xff);
	b.button.button = SDL_BUTTON_MIDDLE;
	CHECK(kb.handle_event(b, video));
	CHECK(kb.state().buttons & CHIAKI_CONTROLLER_BUTTON_R3);
	// No touch is started in this mode
	CHECK_EQ(kb.state().touches[0].id, (int8_t)-1);
	b.type = SDL_EVENT_MOUSE_BUTTON_UP;
	b.button.down = false;
	b.button.button = SDL_BUTTON_LEFT;
	CHECK(kb.handle_event(b, video));
	CHECK_EQ((int)kb.state().r2_state, 0);

	// Changing the mode lets go of whatever the mouse was holding
	move(50, 0);
	now += 8;
	kb.tick(now);
	CHECK(kb.state().right_x != 0);
	kb.set_mouse_mode(MouseMode::Touchpad);
	CHECK_EQ((int)kb.state().l2_state, 0);
	CHECK_EQ((int)kb.state().right_x, 0);
	CHECK(!(kb.state().buttons & CHIAKI_CONTROLLER_BUTTON_R3));
	now += 8;
	CHECK(!kb.tick(now));

	// A touch emulated as a mouse is never taken for one
	kb.set_mouse_mode(MouseMode::Camera);
	SDL_Event t{};
	t.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
	t.button.which = SDL_TOUCH_MOUSEID;
	t.button.down = true;
	t.button.button = SDL_BUTTON_LEFT;
	CHECK(!kb.handle_event(t, video));
	CHECK_EQ((int)kb.state().r2_state, 0);

	// And with the mouse not used at all, nothing reacts
	kb.set_mouse_mode(MouseMode::Off);
	b.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
	b.button.down = true;
	CHECK(!kb.handle_event(b, video));
	CHECK_EQ((int)kb.state().r2_state, 0);
}

TEST(settings_mouse_migration)
{
	// Settings written before the mouse had modes
	Settings s;
	CHECK(s.from_json("{\"controller\": {\"mouse_touchpad\": false}}"));
	CHECK(s.mouse_mode == MouseMode::Off);
	Settings on;
	CHECK(on.from_json("{\"controller\": {\"mouse_touchpad\": true}}"));
	CHECK(on.mouse_mode == MouseMode::Touchpad);
	// A newer choice wins over the old switch
	Settings both;
	CHECK(both.from_json("{\"controller\": {\"mouse_touchpad\": false, \"mouse_mode\": 1}}"));
	CHECK(both.mouse_mode == MouseMode::Camera);
	std::string json = Settings().to_json();
	CHECK(json.find("mouse_mode") != std::string::npos);
	CHECK(json.find("mouse_touchpad") == std::string::npos);
	// Out of range values fall back or are clamped
	Settings wild;
	std::string edited = json;
	size_t at = edited.find("\"mouse_sensitivity\"");
	CHECK(at != std::string::npos);
	if(at != std::string::npos)
	{
		size_t colon = edited.find(':', at);
		size_t end = edited.find_first_of(",}\n", colon);
		edited.replace(colon + 1, end - colon - 1, " 100000");
		CHECK(wild.from_json(edited));
		CHECK_EQ(wild.mouse_sensitivity, 400);
	}
	at = json.find("\"mouse_mode\"");
	if(at != std::string::npos)
	{
		edited = json;
		size_t colon = edited.find(':', at);
		size_t end = edited.find_first_of(",}\n", colon);
		edited.replace(colon + 1, end - colon - 1, " 17");
		Settings bad;
		CHECK(bad.from_json(edited));
		CHECK(bad.mouse_mode == MouseMode::Touchpad);
	}
}

TEST(gamepad_battery_unknown_without_gamepads)
{
	Gamepads pads;
	CHECK_EQ(pads.battery_percent(), -1);
}

TEST(device_motion_remap)
{
	const SDL_DisplayOrientation orientations[] = {
		SDL_ORIENTATION_PORTRAIT, SDL_ORIENTATION_PORTRAIT_FLIPPED,
		SDL_ORIENTATION_LANDSCAPE, SDL_ORIENTATION_LANDSCAPE_FLIPPED};
	for(SDL_DisplayOrientation o : orientations)
	{
		// A device lying flat on a table, screen up, measures +1 g on its z axis whichever
		// way it is turned; a controller lying flat measures that on its y axis
		const float flat[3] = {0, 0, 1};
		float out[3];
		DeviceMotion::remap(o, flat, out);
		CHECK_NEAR(out[0], 0, 1e-6);
		CHECK_NEAR(out[1], 1, 1e-6);
		CHECK_NEAR(out[2], 0, 1e-6);

		// A rotation of the axes: lengths are kept and handedness is not flipped
		const float ex[3] = {1, 0, 0}, ey[3] = {0, 1, 0}, ez[3] = {0, 0, 1};
		float a[3], b[3], c[3];
		DeviceMotion::remap(o, ex, a);
		DeviceMotion::remap(o, ey, b);
		DeviceMotion::remap(o, ez, c);
		float cross[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
		for(int i = 0; i < 3; i++)
			CHECK_NEAR(cross[i], c[i], 1e-6);
	}
	// Held upright in landscape (device +x pointing up), gravity reads along the picture's
	// up axis, which is where a controller held with its face to the player reads it
	const float upright_landscape[3] = {1, 0, 0};
	float out[3];
	DeviceMotion::remap(SDL_ORIENTATION_LANDSCAPE, upright_landscape, out);
	CHECK_NEAR(out[1], 0, 1e-6);
	CHECK_NEAR(std::fabs(out[2]), 1, 1e-6);

	// Some tablets are naturally held sideways, and their sensors count from there: held
	// that way, up is their y axis. The game has to see the same as from a phone.
	const float upright_tablet[3] = {0, 1, 0};
	float phone[3], tablet[3];
	DeviceMotion::remap(SDL_ORIENTATION_LANDSCAPE, upright_landscape, phone);
	DeviceMotion::remap(SDL_ORIENTATION_LANDSCAPE, upright_tablet, tablet, SDL_ORIENTATION_LANDSCAPE);
	for(int i = 0; i < 3; i++)
		CHECK_NEAR(tablet[i], phone[i], 1e-6);
	// The same the other way round (half a turn)
	const float phone_flipped[3] = {-1, 0, 0}, tablet_flipped[3] = {0, -1, 0};
	DeviceMotion::remap(SDL_ORIENTATION_LANDSCAPE_FLIPPED, phone_flipped, phone);
	DeviceMotion::remap(SDL_ORIENTATION_LANDSCAPE_FLIPPED, tablet_flipped, tablet, SDL_ORIENTATION_LANDSCAPE);
	for(int i = 0; i < 3; i++)
		CHECK_NEAR(tablet[i], phone[i], 1e-6);
}

TEST(pad_map_resolution)
{
	Settings s;
	auto map = s.resolved_pad_map();
	CHECK_EQ(map[(int)PadSource::South], (int)PadInput::Cross);
	CHECK_EQ(map[(int)PadSource::East], (int)PadInput::Circle);
	CHECK_EQ(map[(int)PadSource::LeftTrigger], (int)PadInput::L2);
	CHECK_EQ(map[(int)PadSource::Back], (int)PadInput::Create);
	CHECK_EQ(map[(int)PadSource::PaddleLeft2], kPadTargetNone);
	CHECK_EQ(map[(int)PadSource::Misc], kPadTargetMic);
	// Every source has a name and an id of its own
	std::set<std::string> ids;
	for(int i = 0; i < (int)PadSource::Count; i++)
	{
		CHECK(*pad_source_name((PadSource)i) != 0);
		ids.insert(pad_source_id((PadSource)i));
	}
	CHECK_EQ(ids.size(), (size_t)PadSource::Count);

	s.swap_cross_circle = true;
	map = s.resolved_pad_map();
	CHECK_EQ(map[(int)PadSource::South], (int)PadInput::Circle);
	CHECK_EQ(map[(int)PadSource::East], (int)PadInput::Cross);
	// What was chosen by hand wins over the switch
	s.pad_map[(int)PadSource::South] = (int)PadInput::Triangle;
	s.pad_map[(int)PadSource::PaddleRight1] = (int)PadInput::R3;
	s.pad_map[(int)PadSource::Guide] = kPadTargetNone;
	// Nonsense is left out: a stick direction is no button, and there is no such source
	s.pad_map[(int)PadSource::West] = (int)PadInput::LeftStickUp;
	s.pad_map[(int)PadSource::North] = 999;
	s.pad_map[500] = (int)PadInput::Cross;
	s.pad_map[-3] = (int)PadInput::Cross;
	map = s.resolved_pad_map();
	CHECK_EQ(map[(int)PadSource::South], (int)PadInput::Triangle);
	CHECK_EQ(map[(int)PadSource::East], (int)PadInput::Cross);
	CHECK_EQ(map[(int)PadSource::PaddleRight1], (int)PadInput::R3);
	CHECK_EQ(map[(int)PadSource::Guide], kPadTargetNone);
	CHECK_EQ(map[(int)PadSource::West], (int)PadInput::Square);
	CHECK_EQ(map[(int)PadSource::North], (int)PadInput::Triangle);

	// Unknown names in a settings file are skipped, known ones kept
	Settings loaded;
	CHECK(loaded.from_json("{\"controller\": {\"pad_map\": {\"south\": \"circle\", \"warp\": \"cross\", \"east\": \"hyperdrive\", "
		"\"guide\": \"none\", \"misc\": 7, \"back\": \"ls_up\", \"paddle_left1\": \"mic\"}}}"));
	CHECK_EQ(loaded.pad_map.size(), (size_t)3);
	CHECK_EQ(loaded.pad_map[(int)PadSource::South], (int)PadInput::Circle);
	CHECK_EQ(loaded.pad_map[(int)PadSource::Guide], kPadTargetNone);
	CHECK_EQ(loaded.pad_map[(int)PadSource::PaddleLeft1], kPadTargetMic);

	// Buttons have a controller bit, triggers and stick directions don't
	CHECK_EQ(pad_input_button(PadInput::Cross), (uint32_t)CHIAKI_CONTROLLER_BUTTON_CROSS);
	CHECK_EQ(pad_input_button(PadInput::Create), (uint32_t)CHIAKI_CONTROLLER_BUTTON_SHARE);
	CHECK_EQ(pad_input_button(PadInput::L2), (uint32_t)0);
	CHECK_EQ(pad_input_button(PadInput::RightStickUp), (uint32_t)0);
	std::set<uint32_t> bits;
	for(int i = 0; i < kPadInputButtonCount; i++)
		if(uint32_t bit = pad_input_button((PadInput)i))
			bits.insert(bit);
	CHECK_EQ(bits.size(), (size_t)kPadInputButtonCount - 2);
	CHECK_EQ(pad_source_from_sdl(SDL_GAMEPAD_BUTTON_SOUTH), (int)PadSource::South);
	CHECK_EQ(pad_source_from_sdl(SDL_GAMEPAD_BUTTON_LEFT_PADDLE2), (int)PadSource::PaddleLeft2);
	CHECK_EQ(pad_source_from_sdl(SDL_GAMEPAD_BUTTON_MISC6), -1);
}

// A controller that exists only in software, for driving Gamepads the way a real one would
struct VirtualPad
{
	SDL_JoystickID id = 0;
	SDL_Joystick *joystick = nullptr;
	bool ok = false;

	// The reports a DualSense was sent, oldest first
	std::vector<DualSenseEffects> effects;

	static bool SDLCALL on_effect(void *user, const void *data, int size)
	{
		if(size == (int)sizeof(DualSenseEffects))
		{
			DualSenseEffects e;
			std::memcpy(&e, data, sizeof(e));
			((VirtualPad *)user)->effects.push_back(e);
		}
		return true;
	}

	// How often a plain controller was told to vibrate, and how strongly last
	int rumbles = 0;
	Uint16 rumble_low = 0;

	static bool SDLCALL on_rumble(void *user, Uint16 low, Uint16)
	{
		((VirtualPad *)user)->rumbles++;
		((VirtualPad *)user)->rumble_low = low;
		return true;
	}

	explicit VirtualPad(bool dualsense = false, bool sensors = false)
	{
		if(!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
			return;
		SDL_VirtualJoystickDesc desc;
		SDL_INIT_INTERFACE(&desc);
		desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
		desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
		desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
		desc.name = "Farplay test controller";
		if(dualsense)
		{
			desc.vendor_id = 0x054c;
			desc.product_id = 0x0ce6;
			desc.userdata = this;
			desc.SendEffect = on_effect;
		}
		else
		{
			desc.userdata = this;
			desc.Rumble = on_rumble;
		}
		static const SDL_VirtualJoystickSensorDesc both[2] = {{SDL_SENSOR_GYRO, 250}, {SDL_SENSOR_ACCEL, 250}};
		if(sensors)
		{
			desc.nsensors = 2;
			desc.sensors = both;
		}
		id = SDL_AttachVirtualJoystick(&desc);
		if(!id)
			return;
		joystick = SDL_OpenJoystick(id);
		ok = joystick != nullptr && SDL_IsGamepad(id);
	}
	~VirtualPad()
	{
		if(joystick)
			SDL_CloseJoystick(joystick);
		if(id)
			SDL_DetachVirtualJoystick(id);
		SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
	}
	// Pulls the plug, and lets the controllers hear about it
	void unplug(Gamepads &pads)
	{
		SDL_CloseJoystick(joystick);
		joystick = nullptr;
		SDL_DetachVirtualJoystick(id);
		id = 0;
		pump(pads);
	}
	void turn(float speed, Uint64 at_ns)
	{
		const float gyro[3] = {0, speed, 0}, accel[3] = {0, 9.81f, 0};
		SDL_SendJoystickVirtualSensorData(joystick, SDL_SENSOR_GYRO, at_ns, gyro, 3);
		SDL_SendJoystickVirtualSensorData(joystick, SDL_SENSOR_ACCEL, at_ns, accel, 3);
	}
	// Hands everything that happened to the controllers on
	void pump(Gamepads &pads)
	{
		SDL_UpdateJoysticks();
		SDL_UpdateGamepads();
		SDL_Event e;
		while(SDL_PollEvent(&e))
			pads.handle_event(e);
	}
	void button(Gamepads &pads, SDL_GamepadButton b, bool down)
	{
		SDL_SetJoystickVirtualButton(joystick, b, down);
		pump(pads);
	}
	void axis(Gamepads &pads, SDL_GamepadAxis a, Sint16 value)
	{
		SDL_SetJoystickVirtualAxis(joystick, a, value);
		pump(pads);
	}
	// pull: 0 = released, 1 = all the way. A trigger's own axis runs over the whole range.
	void trigger(Gamepads &pads, SDL_GamepadAxis a, float pull)
	{
		axis(pads, a, (Sint16)(-32768.0f + pull * 65535.0f));
	}
};

TEST(trigger_resistance_follows_the_settings)
{
	// Background events: the tests have no window the controller could belong to
	SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
	Gamepads pads;
	auto pad = std::make_unique<VirtualPad>(true);
	CHECK(pad->ok);
	if(!pad->ok)
		return;
	pad->pump(pads);
	CHECK(pads.has_dualsense());
	pads.set_streaming(true);
	const uint8_t left[10] = {1, 2, 3}, right[10] = {9, 8, 7};
	auto last_triggers = [&](int &l, int &r) {
		l = r = -1;
		for(const DualSenseEffects &e : pad->effects)
			if(e.enable_bits1 & 0x0c)
			{
				l = e.left_trigger_effect[0];
				r = e.right_trigger_effect[0];
			}
	};
	int l, r;
	pads.set_trigger_effects(0x21, left, 0x25, right);
	last_triggers(l, r);
	CHECK_EQ(l, 0x21);
	CHECK_EQ(r, 0x25);

	// Turned off in the settings: the triggers go slack at once, and stay that way
	Gamepads::Options options;
	options.adaptive_triggers = false;
	pads.set_options(options);
	last_triggers(l, r);
	CHECK_EQ(l, 0x05);
	CHECK_EQ(r, 0x05);
	size_t sent = pad->effects.size();
	pads.set_trigger_effects(0x26, left, 0x26, right);
	CHECK_EQ(pad->effects.size(), sent);
	// Back on: what the game wants by now
	options.adaptive_triggers = true;
	pads.set_options(options);
	last_triggers(l, r);
	CHECK_EQ(l, 0x26);
	// Something else changed: nothing is sent
	sent = pad->effects.size();
	options.stick_deadzone = 10;
	pads.set_options(options);
	CHECK_EQ(pad->effects.size(), sent);

	// The same for the console's own setting
	pads.set_console_triggers(false);
	last_triggers(l, r);
	CHECK_EQ(l, 0x05);
	pads.set_console_triggers(true);
	last_triggers(l, r);
	CHECK_EQ(l, 0x26);

	// A controller that was gone for a moment gets it all back
	pads.set_mic_led(true);
	pad->unplug(pads);
	CHECK_EQ(pads.count(), 0);
	{
		VirtualPad again(true);
		CHECK(again.ok);
		again.pump(pads);
		CHECK_EQ(pads.count(), 1);
		bool triggers = false, light = false;
		for(const DualSenseEffects &e : again.effects)
		{
			triggers = triggers || ((e.enable_bits1 & 0x0c) && e.left_trigger_effect[0] == 0x26 && e.right_trigger_effect[1] == 9);
			light = light || ((e.enable_bits2 & 0x01) && e.mic_light_mode == 1);
		}
		CHECK(triggers);
		CHECK(light);
		// After the stream nothing of it is left
		pads.set_streaming(false);
		again.effects.clear();
		pads.set_streaming(true);
		CHECK(again.effects.empty());
		pads.set_streaming(false);
	}
}

// A DualSense that charges on the table next to the controller somebody plays with
TEST(gamepad_in_hand_is_the_one_that_counts)
{
	VirtualPad table(true, true), hand(false, true);
	if(!table.ok || !hand.ok)
	{
		std::printf("    skipped: no virtual controller on this system (%s)\n", SDL_GetError());
		return;
	}
	Gamepads pads;
	table.pump(pads);
	CHECK_EQ(pads.count(), 2);
	pads.set_streaming(true);
	auto turn_both = [&] {
		static Uint64 at = 1000000000;
		for(int i = 0; i < 50; i++, at += 4000000)
		{
			table.turn(0.001f, at);
			hand.turn(2.0f, at);
			table.pump(pads);
		}
	};
	hand.button(pads, SDL_GAMEPAD_BUTTON_SOUTH, true);
	hand.button(pads, SDL_GAMEPAD_BUTTON_SOUTH, false);
	turn_both();
	CHECK_NEAR(pads.state().gyro_y, 2.0f, 0.01);
	// It can't play the console's haptics, so it has to vibrate, although a DualSense is there
	CHECK(pads.plays_without_haptics());
	table.effects.clear();
	pads.rumble(200, 200, true);
	CHECK(hand.rumbles > 0);
	CHECK(hand.rumble_low > 20000);
	CHECK(table.effects.empty());

	// Now the other one is picked up
	table.axis(pads, SDL_GAMEPAD_AXIS_LEFTX, 300); // a stick that isn't quite in the middle says nothing
	CHECK(pads.plays_without_haptics());
	table.axis(pads, SDL_GAMEPAD_AXIS_LEFTX, 20000);
	CHECK(!pads.plays_without_haptics());
	turn_both();
	CHECK_NEAR(pads.state().gyro_y, 0.001f, 0.01);
	pads.set_streaming(false);
}

TEST(gamepad_effects_end_with_the_stream)
{
	VirtualPad pad(true), plain;
	if(!pad.ok || !plain.ok)
	{
		std::printf("    skipped: no virtual controller on this system (%s)\n", SDL_GetError());
		return;
	}
	Gamepads pads;
	pad.pump(pads);
	pads.set_streaming(true);
	pads.set_dualsense_intensity(0xff);
	pads.set_rumble_scale(0);
	pads.rumble(200, 180);
	pads.set_mic_led(false);
	pads.set_mic_led(true);
	pads.set_streaming(false);
	CHECK(!pad.effects.empty());
	int light = -1, mute = -1;
	for(const DualSenseEffects &e : pad.effects)
		if((e.enable_bits2 & 0x03) == 0x03)
		{
			light = e.mic_light_mode;
			mute = e.audio_mute_bits;
		}
	CHECK_EQ(light, 0);
	CHECK_EQ(mute, 0);
	CHECK_EQ((int)pad.effects.back().rumble_left, 0);
	CHECK((pad.effects.back().enable_bits2 & 0x40) != 0);
	CHECK_EQ((int)pad.effects.back().unknown1[4], 0);
	// The next one starts afresh: its lights don't bring the last vibration back
	pads.set_streaming(true);
	pad.effects.clear();
	pads.set_led(1, 2, 3);
	for(const DualSenseEffects &e : pad.effects)
		CHECK_EQ((int)e.rumble_left + e.rumble_right, 0);
	plain.rumbles = 0;
	pads.rumble(255, 255);
	CHECK(plain.rumbles > 0);
	CHECK(plain.rumble_low > 60000);
	pads.set_streaming(false);
}

TEST(gamepad_remapping)
{
	VirtualPad pad;
	if(!pad.ok)
	{
		std::printf("    skipped: no virtual controller on this system (%s)\n", SDL_GetError());
		return;
	}
	Gamepads pads;
	pad.pump(pads);
	if(pads.count() == 0)
	{
		// The controller was there before the Gamepads object listened
		SDL_Event added{};
		added.type = SDL_EVENT_GAMEPAD_ADDED;
		added.gdevice.which = pad.id;
		pads.handle_event(added);
	}
	CHECK_EQ(pads.count(), 1);
	if(pads.count() != 1)
		return;

	// As it comes
	pad.trigger(pads, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0);
	pad.trigger(pads, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0);
	CHECK_EQ((int)pads.state().l2_state, 0);
	CHECK_EQ((int)pads.state().r2_state, 0);
	pad.button(pads, SDL_GAMEPAD_BUTTON_SOUTH, true);
	CHECK_EQ(pads.state().buttons, (uint32_t)CHIAKI_CONTROLLER_BUTTON_CROSS);
	pad.button(pads, SDL_GAMEPAD_BUTTON_SOUTH, false);
	CHECK_EQ(pads.state().buttons, (uint32_t)0);
	pad.trigger(pads, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 1);
	CHECK_EQ((int)pads.state().r2_state, 0xff);
	pad.trigger(pads, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0.5f);
	CHECK(pads.state().r2_state > 0x70 && pads.state().r2_state < 0x90);
	pad.trigger(pads, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0);
	CHECK_EQ((int)pads.state().r2_state, 0);
	// A paddle does nothing until it is given a job
	pad.button(pads, SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, true);
	CHECK_EQ(pads.state().buttons, (uint32_t)0);

	Settings s;
	s.pad_map[(int)PadSource::PaddleLeft1] = (int)PadInput::L3;
	s.pad_map[(int)PadSource::South] = (int)PadInput::Circle;
	s.pad_map[(int)PadSource::East] = (int)PadInput::Circle;
	s.pad_map[(int)PadSource::West] = (int)PadInput::R2;
	s.pad_map[(int)PadSource::LeftTrigger] = (int)PadInput::L1;
	s.pad_map[(int)PadSource::Guide] = kPadTargetNone;
	Gamepads::Options options;
	options.map = s.resolved_pad_map();
	pads.set_options(options);
	// The paddle is still held: it takes up its new job at once
	CHECK_EQ(pads.state().buttons, (uint32_t)CHIAKI_CONTROLLER_BUTTON_L3);
	pad.button(pads, SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, false);
	CHECK_EQ(pads.state().buttons, (uint32_t)0);

	// Two buttons with the same job: it stays pressed until both are let go
	pad.button(pads, SDL_GAMEPAD_BUTTON_SOUTH, true);
	pad.button(pads, SDL_GAMEPAD_BUTTON_EAST, true);
	CHECK_EQ(pads.state().buttons, (uint32_t)CHIAKI_CONTROLLER_BUTTON_MOON);
	pad.button(pads, SDL_GAMEPAD_BUTTON_SOUTH, false);
	CHECK_EQ(pads.state().buttons, (uint32_t)CHIAKI_CONTROLLER_BUTTON_MOON);
	pad.button(pads, SDL_GAMEPAD_BUTTON_EAST, false);
	CHECK_EQ(pads.state().buttons, (uint32_t)0);

	// A button as a trigger pulls it all the way; a trigger as a button needs a real pull
	pad.button(pads, SDL_GAMEPAD_BUTTON_WEST, true);
	CHECK_EQ((int)pads.state().r2_state, 0xff);
	CHECK_EQ(pads.state().buttons, (uint32_t)0);
	pad.button(pads, SDL_GAMEPAD_BUTTON_WEST, false);
	CHECK_EQ((int)pads.state().r2_state, 0);
	pad.trigger(pads, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0.1f);
	CHECK_EQ(pads.state().buttons, (uint32_t)0);
	CHECK_EQ((int)pads.state().l2_state, 0);
	pad.trigger(pads, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0.9f);
	CHECK_EQ(pads.state().buttons, (uint32_t)CHIAKI_CONTROLLER_BUTTON_L1);
	CHECK_EQ((int)pads.state().l2_state, 0);
	pad.trigger(pads, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0);
	CHECK_EQ(pads.state().buttons, (uint32_t)0);

	// Switched off
	pad.button(pads, SDL_GAMEPAD_BUTTON_GUIDE, true);
	CHECK_EQ(pads.state().buttons, (uint32_t)0);
	pad.button(pads, SDL_GAMEPAD_BUTTON_GUIDE, false);

	// Sticks: as they are, then swapped
	pad.axis(pads, SDL_GAMEPAD_AXIS_LEFTX, 20000);
	pad.axis(pads, SDL_GAMEPAD_AXIS_RIGHTY, -10000);
	CHECK_EQ((int)pads.state().left_x, 20000);
	CHECK_EQ((int)pads.state().right_y, -10000);
	options.swap_sticks = true;
	pads.set_options(options);
	CHECK_EQ((int)pads.state().right_x, 20000);
	CHECK_EQ((int)pads.state().left_y, -10000);
	CHECK_EQ((int)pads.state().left_x, 0);
	CHECK_EQ((int)pads.state().right_y, 0);

	// Starting a stream forgets what was held before it
	pad.button(pads, SDL_GAMEPAD_BUTTON_NORTH, true);
	CHECK(pads.state().buttons != 0);
	pads.set_streaming(true);
	CHECK_EQ(pads.state().buttons, (uint32_t)0);
	pads.set_streaming(false);
}

TEST(touch_controls_arranging)
{
	const float w = 1280, h = 720;
	TouchControls plain;
	plain.set_visible(true);
	plain.layout(w, h, 40, 0, 40, 20);

	// Every control belongs to a group that has a name, and every group has controls
	for(const auto &c : plain.controls())
		CHECK(*TouchControls::group_name(c.group) != 0);
	for(const auto &g : TouchControls::groups())
	{
		SDL_FRect box;
		CHECK(plain.group_bounds(g.id, box));
		CHECK(box.w > 0 && box.h > 0);
	}
	SDL_FRect nothing;
	CHECK(!plain.group_bounds("no-such-group", nothing));

	// Without changes, and with changes that make no sense, the layout is the usual one
	TouchControls tc;
	tc.set_visible(true);
	std::map<std::string, TouchPlacement> junk;
	junk["no-such-group"].dx = 0.3f;
	junk["ps"] = TouchPlacement();
	tc.set_placements(junk);
	CHECK(tc.placements().empty());
	tc.layout(w, h, 40, 0, 40, 20);
	CHECK_EQ(tc.controls().size(), plain.controls().size());
	for(size_t i = 0; i < tc.controls().size() && i < plain.controls().size(); i++)
	{
		CHECK_NEAR(tc.controls()[i].x, plain.controls()[i].x, 1e-3);
		CHECK_NEAR(tc.controls()[i].y, plain.controls()[i].y, 1e-3);
		CHECK_NEAR(tc.controls()[i].w, plain.controls()[i].w, 1e-3);
	}

	// Moving: the group follows the finger, the others stay
	SDL_FRect before, after, other_before, other_after;
	tc.group_bounds("lstick", before);
	tc.group_bounds("dpad", other_before);
	tc.move_group("lstick", 100, -50);
	tc.group_bounds("lstick", after);
	tc.group_bounds("dpad", other_after);
	CHECK_NEAR(after.x - before.x, 100, 0.01);
	CHECK_NEAR(after.y - before.y, -50, 0.01);
	CHECK_NEAR(after.w, before.w, 0.01);
	CHECK_NEAR(other_after.x, other_before.x, 1e-3);
	CHECK_EQ(tc.placements().size(), (size_t)1);
	CHECK(std::string(tc.group_at(after.x + after.w / 2, after.y + after.h / 2)) == "lstick");
	CHECK(tc.group_at(before.x + 2, before.y + before.h - 2) == nullptr);
	// The four face buttons move as one
	SDL_FRect face_before, face_after;
	tc.group_bounds("face", face_before);
	tc.move_group("face", -30, 0);
	tc.group_bounds("face", face_after);
	CHECK_NEAR(face_after.x - face_before.x, -30, 0.01);
	CHECK_NEAR(face_after.w, face_before.w, 0.01);

	// Not past the edge of the screen, and coming back needs no extra distance
	tc.move_group("lstick", -5000, 5000);
	tc.group_bounds("lstick", after);
	CHECK_NEAR(after.x, 0, 0.01);
	CHECK_NEAR(after.y + after.h, h, 0.01);
	tc.move_group("lstick", 10, -10);
	tc.group_bounds("lstick", after);
	CHECK_NEAR(after.x, 10, 0.01);
	CHECK_NEAR(after.y + after.h, h - 10, 0.01);

	// Resizing keeps the centre, stays within limits, and steps back to exactly the usual size
	tc.set_placements({});
	tc.group_bounds("dpad", before);
	tc.scale_group("dpad", 1.1f);
	tc.group_bounds("dpad", after);
	CHECK_NEAR(after.w, before.w * 1.1f, 0.01);
	CHECK_NEAR(after.x + after.w / 2, before.x + before.w / 2, 0.01);
	CHECK_NEAR(after.y + after.h / 2, before.y + before.h / 2, 0.01);
	tc.scale_group("dpad", 1.0f / 1.1f);
	CHECK(tc.placements().empty());
	for(int i = 0; i < 40; i++)
		tc.scale_group("dpad", 1.1f);
	CHECK_NEAR(tc.placements().at("dpad").scale, kTouchScaleMax, 1e-6);
	for(int i = 0; i < 80; i++)
		tc.scale_group("dpad", 1.0f / 1.1f);
	CHECK_NEAR(tc.placements().at("dpad").scale, kTouchScaleMin, 1e-6);
	tc.scale_group("dpad", 0);
	tc.scale_group("no-such-group", 2);
	CHECK_EQ(tc.placements().size(), (size_t)1);

	// Hidden: not there while playing, but still there to be picked up while arranging
	tc.set_placements({});
	int cross = -1;
	for(size_t i = 0; i < tc.controls().size(); i++)
		if(tc.controls()[i].button == CHIAKI_CONTROLLER_BUTTON_CROSS && tc.controls()[i].kind == TouchControls::Kind::Button)
			cross = (int)i;
	CHECK(cross >= 0);
	if(cross < 0)
		return;
	float cx = tc.controls()[(size_t)cross].x, cy = tc.controls()[(size_t)cross].y;
	CHECK_EQ(tc.hit_test(cx, cy), cross);
	tc.set_group_hidden("face", true);
	CHECK(tc.group_hidden("face"));
	CHECK_EQ(tc.hit_test(cx, cy), -1);
	SDL_FRect video{0, 0, w, h};
	SDL_Event down{};
	down.type = SDL_EVENT_FINGER_DOWN;
	down.tfinger.fingerID = 7;
	down.tfinger.x = cx / w;
	down.tfinger.y = cy / h;
	tc.handle_event(down, video);
	// The touch falls through to the touchpad instead of pressing the button
	CHECK_EQ(tc.state().buttons, (uint32_t)0);
	CHECK(tc.state().touches[0].id >= 0 || tc.state().touches[1].id >= 0);
	tc.reset();
	tc.set_editing(true);
	CHECK_EQ(tc.hit_test(cx, cy), cross);
	CHECK(std::string(tc.group_at(cx, cy)) == "face");
	tc.set_editing(false);
	tc.set_group_hidden("face", false);
	CHECK(tc.placements().empty());
	// The way into the menu can't be hidden, not even by a settings file
	tc.set_group_hidden("menu", true);
	CHECK(!tc.group_hidden("menu"));
	std::map<std::string, TouchPlacement> sneaky;
	sneaky["menu"].hidden = true;
	sneaky["menu"].dx = 0.1f;
	tc.set_placements(sneaky);
	CHECK(!tc.group_hidden("menu"));

	// A layout made on one screen still fits on a much smaller one
	std::map<std::string, TouchPlacement> distant;
	distant["rstick"].dx = 0.9f;
	distant["rstick"].dy = 0.9f;
	distant["rstick"].scale = 2.0f;
	distant["l1"].dx = -0.9f;
	distant["l1"].dy = -0.9f;
	tc.set_placements(distant);
	const float sizes[][2] = {{640, 360}, {390, 844}, {2732, 2048}};
	for(const auto &size : sizes)
	{
		tc.layout(size[0], size[1], 0, 0, 0, 0);
		for(const auto &g : TouchControls::groups())
		{
			SDL_FRect box;
			CHECK(tc.group_bounds(g.id, box));
			CHECK(box.x >= -0.01f && box.y >= -0.01f);
			CHECK(box.x + box.w <= size[0] + 0.01f && box.y + box.h <= size[1] + 0.01f);
		}
	}

	// Bad values in a settings file are dropped or limited
	Settings loaded;
	CHECK(loaded.from_json("{\"touch\": {\"layout\": {\"dpad\": {\"dx\": 55, \"dy\": \"up\", \"scale\": 900, \"hidden\": true}, "
		"\"lstick\": 4, \"face\": {\"dx\": 0.25}}}}"));
	CHECK_EQ(loaded.touch_layout.size(), (size_t)2);
	CHECK_NEAR(loaded.touch_layout["dpad"].dx, 0, 1e-6);
	CHECK_NEAR(loaded.touch_layout["dpad"].scale, 1.0f, 1e-6);
	CHECK(loaded.touch_layout["dpad"].hidden);
	CHECK_NEAR(loaded.touch_layout["face"].dx, 0.25f, 1e-6);
}

TEST(touch_controls_layout)
{
	const float sizes[][2] = {{844, 390}, {1280, 720}, {2732, 2048}, {640, 360}};
	for(const auto &size : sizes)
	{
		const float width = size[0], height = size[1];
		TouchControls tc;
		tc.set_visible(true);
		tc.layout(width, height, 47, 0, 47, 21);
		const auto &controls = tc.controls();
		CHECK(controls.size() >= 15);
		for(size_t i = 0; i < controls.size(); i++)
		{
			const auto &c = controls[i];
			// Everything is on screen and the centre of each control belongs to that control
			CHECK(c.x > 0 && c.x < width);
			CHECK(c.y > 0 && c.y < height);
			CHECK_EQ(tc.hit_test(c.x, c.y), (int)i);
		}
		// The middle of the screen is free for the touchpad
		CHECK_EQ(tc.hit_test(width / 2, height / 2), -1);
	}
}

static SDL_Event finger(Uint32 type, SDL_FingerID id, float x, float y)
{
	SDL_Event e{};
	e.type = type;
	e.tfinger.fingerID = id;
	e.tfinger.x = x;
	e.tfinger.y = y;
	return e;
}

TEST(fingers_that_play_dont_open_the_menu)
{
	TouchControls touch;
	touch.layout(1000, 500);
	const TouchControls::Control *stick = nullptr;
	for(const auto &c : touch.controls())
		if(c.kind == TouchControls::Kind::Stick && !c.right_stick)
			stick = &c;
	CHECK(stick != nullptr);
	if(!stick)
		return;
	const float x = stick->x / 1000, y = stick->y / 500;
	// Nothing to hold while the controls aren't there
	CHECK(!touch.occupied_by(1, x, y));
	touch.set_visible(true);
	CHECK(touch.occupied_by(1, x, y));
	CHECK(!touch.occupied_by(1, 0.5f, 0.45f));
	SDL_Event e{};
	e.type = SDL_EVENT_FINGER_DOWN;
	e.tfinger.fingerID = 1;
	e.tfinger.x = x;
	e.tfinger.y = y;
	touch.handle_event(e, SDL_FRect{0, 0, 1000, 500});
	// A thumb that wanders off the stick still holds it; another finger there doesn't
	CHECK(touch.occupied_by(1, 0.5f, 0.45f));
	CHECK(!touch.occupied_by(2, 0.5f, 0.45f));
}

TEST(touch_controls_input)
{
	const float w = 1280, h = 720;
	TouchControls tc;
	tc.set_visible(true);
	tc.layout(w, h);
	SDL_FRect video{0, 0, w, h};

	int cross = -1, stick = -1, l2 = -1;
	for(size_t i = 0; i < tc.controls().size(); i++)
	{
		const auto &c = tc.controls()[i];
		if(c.kind == TouchControls::Kind::Button && c.button == CHIAKI_CONTROLLER_BUTTON_CROSS)
			cross = (int)i;
		if(c.kind == TouchControls::Kind::Stick && !c.right_stick)
			stick = (int)i;
		if(c.kind == TouchControls::Kind::Trigger && c.button == CHIAKI_CONTROLLER_ANALOG_BUTTON_L2)
			l2 = (int)i;
	}
	CHECK(cross >= 0);
	CHECK(stick >= 0);
	CHECK(l2 >= 0);
	if(cross < 0 || stick < 0 || l2 < 0)
		return;

	const auto &cc = tc.controls()[(size_t)cross];
	CHECK(tc.handle_event(finger(SDL_EVENT_FINGER_DOWN, 1, cc.x / w, cc.y / h), video));
	CHECK(tc.state().buttons & CHIAKI_CONTROLLER_BUTTON_CROSS);

	// A second finger pushes the left stick to the right while cross stays held
	const auto &sc = tc.controls()[(size_t)stick];
	tc.handle_event(finger(SDL_EVENT_FINGER_DOWN, 2, sc.x / w, sc.y / h), video);
	CHECK_EQ((int)tc.state().left_x, 0);
	tc.handle_event(finger(SDL_EVENT_FINGER_MOTION, 2, (sc.x + sc.w * 3) / w, sc.y / h), video);
	CHECK(tc.state().left_x > 30000);
	CHECK(std::abs((int)tc.state().left_y) < 2000);
	CHECK(tc.state().buttons & CHIAKI_CONTROLLER_BUTTON_CROSS);

	const auto &lc = tc.controls()[(size_t)l2];
	tc.handle_event(finger(SDL_EVENT_FINGER_DOWN, 3, lc.x / w, lc.y / h), video);
	CHECK_EQ((int)tc.state().l2_state, 0xff);

	tc.handle_event(finger(SDL_EVENT_FINGER_UP, 1, cc.x / w, cc.y / h), video);
	CHECK(!(tc.state().buttons & CHIAKI_CONTROLLER_BUTTON_CROSS));
	tc.handle_event(finger(SDL_EVENT_FINGER_UP, 2, 0.9f, 0.9f), video);
	CHECK_EQ((int)tc.state().left_x, 0);
	tc.handle_event(finger(SDL_EVENT_FINGER_UP, 3, lc.x / w, lc.y / h), video);
	CHECK_EQ((int)tc.state().l2_state, 0);

	// A touch on the picture is a touch on the console's touchpad
	tc.handle_event(finger(SDL_EVENT_FINGER_DOWN, 4, 0.5f, 0.5f), video);
	int active = 0;
	for(const auto &t : tc.state().touches)
		if(t.id >= 0)
			active++;
	CHECK_EQ(active, 1);
	tc.handle_event(finger(SDL_EVENT_FINGER_UP, 4, 0.5f, 0.5f), video);
	active = 0;
	for(const auto &t : tc.state().touches)
		if(t.id >= 0)
			active++;
	CHECK_EQ(active, 0);

	// Everything lets go when the controls are reset (app goes to the background)
	tc.handle_event(finger(SDL_EVENT_FINGER_DOWN, 5, cc.x / w, cc.y / h), video);
	tc.reset();
	CHECK_EQ(tc.state().buttons, (uint32_t)0);
}

// ---------------------------------------------------------------------------
// video
// ---------------------------------------------------------------------------

TEST(video_layout)
{
	SDL_FRect src, dst;
	// 16:9 picture on a 4:3 screen
	SDL_FRect area{0, 0, 1024, 768};
	VideoRenderer::layout(1920, 1080, area, AspectMode::Fit, src, dst);
	CHECK_NEAR(src.w, 1920, 0.01);
	CHECK_NEAR(src.h, 1080, 0.01);
	CHECK_NEAR(dst.w, 1024, 0.01);
	CHECK_NEAR(dst.h, 576, 0.01);
	CHECK_NEAR(dst.y, 96, 0.01);

	VideoRenderer::layout(1920, 1080, area, AspectMode::Zoom, src, dst);
	CHECK_NEAR(dst.w, 1024, 0.01);
	CHECK_NEAR(dst.h, 768, 0.01);
	CHECK_NEAR(src.h, 1080, 0.01);
	CHECK_NEAR(src.w, 1440, 0.01);
	CHECK_NEAR(src.x, 240, 0.01);

	VideoRenderer::layout(1920, 1080, area, AspectMode::Stretch, src, dst);
	CHECK_NEAR(src.w, 1920, 0.01);
	CHECK_NEAR(dst.w, 1024, 0.01);
	CHECK_NEAR(dst.h, 768, 0.01);

	// A phone's wide screen: bars left and right, offset by the area's origin
	SDL_FRect phone{10, 20, 2340, 1080};
	VideoRenderer::layout(1920, 1080, phone, AspectMode::Fit, src, dst);
	CHECK_NEAR(dst.h, 1080, 0.01);
	CHECK_NEAR(dst.w, 1920, 0.01);
	CHECK_NEAR(dst.x, 10 + 210, 0.01);
	CHECK_NEAR(dst.y, 20, 0.01);
	VideoRenderer::layout(1920, 1080, phone, AspectMode::Zoom, src, dst);
	CHECK_NEAR(src.w, 1920, 0.01);
	CHECK(src.h < 1080);
	CHECK_NEAR(src.y + src.h / 2, 540, 0.01);

	// Nothing sensible to do without a picture, but it must not divide by zero
	VideoRenderer::layout(0, 0, area, AspectMode::Fit, src, dst);
	CHECK(dst.w == area.w && dst.h == area.h);
}
