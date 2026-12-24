// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// Sharpening, button help and motion aiming, profiles, automatic quality, shortcuts.

#include "test.h"

#include "input_assist.h"
#include "noise_reducer.h"
#include "settings.h"
#include "sharpen.h"
#include "audio.h"
#include "stream_tuning.h"
#include "shortcuts.h"
#include "touch_controls.h"
#include "updates.h"

#include <SDL3/SDL.h>

#include <chiaki/controller.h>
#include <chiaki/sock.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <cstring>
#include <string>
#include <vector>

using namespace fp;

TEST(sharpen_leaves_flat_areas_alone)
{
	const int w = 32, h = 16;
	std::vector<uint8_t> src((size_t)w * h, 120), dst((size_t)w * h, 0);
	sharpen_plane8(src.data(), w, dst.data(), w, w, h, 100);
	CHECK(src == dst);
}

TEST(sharpen_raises_contrast_at_edges)
{
	// Dark on the left, bright on the right
	const int w = 16, h = 8;
	std::vector<uint8_t> src((size_t)w * h), dst((size_t)w * h);
	for(int y = 0; y < h; y++)
		for(int x = 0; x < w; x++)
			src[(size_t)y * w + x] = x < 8 ? 80 : 160;
	sharpen_plane8(src.data(), w, dst.data(), w, w, h, 100);
	const uint8_t *row = dst.data() + 3 * w;
	// The samples next to the edge move apart, the ones further away stay
	CHECK(row[7] < 80);
	CHECK(row[8] > 160);
	CHECK_EQ((int)row[4], 80);
	CHECK_EQ((int)row[12], 160);
	// Half the strength, half the change
	std::vector<uint8_t> half((size_t)w * h);
	sharpen_plane8(src.data(), w, half.data(), w, w, h, 50);
	CHECK(half[3 * w + 7] > row[7]);
	CHECK(half[3 * w + 7] < 80);
	// Borders are copied
	CHECK_EQ((int)dst[0], 80);
	CHECK_EQ((int)dst[(size_t)w * h - 1], 160);
}

TEST(sharpen_stays_in_range_and_limits_halos)
{
	const int w = 8, h = 8;
	std::vector<uint8_t> src((size_t)w * h), dst((size_t)w * h);
	for(int y = 0; y < h; y++)
		for(int x = 0; x < w; x++)
			src[(size_t)y * w + x] = ((x + y) % 2) ? 255 : 0; // the hardest pattern there is
	sharpen_plane8(src.data(), w, dst.data(), w, w, h, 100);
	CHECK(src == dst); // already at the ends of the range: nowhere to go
	// A single bright sample on grey may not shoot up without bound
	std::fill(src.begin(), src.end(), (uint8_t)100);
	src[3 * w + 3] = 200;
	sharpen_plane8(src.data(), w, dst.data(), w, w, h, 100);
	CHECK(dst[3 * w + 3] > 200);
	CHECK(dst[3 * w + 3] <= 232); // 200 plus an eighth of the range
	// Strength 0 copies, even with different strides
	std::vector<uint8_t> wide((size_t)(w + 5) * h, 7);
	sharpen_plane8(src.data(), w, wide.data(), w + 5, w, h, 0);
	CHECK_EQ((int)wide[3 * (w + 5) + 3], 200);
	CHECK_EQ((int)wide[w], 7); // padding untouched
}

TEST(sharpen_16_bit)
{
	const int w = 16, h = 8;
	std::vector<uint16_t> src((size_t)w * h), dst((size_t)w * h);
	for(int y = 0; y < h; y++)
		for(int x = 0; x < w; x++)
			src[(size_t)y * w + x] = x < 8 ? 300 : 700;
	sharpen_plane16(src.data(), w * 2, dst.data(), w * 2, w, h, 100, 1023);
	CHECK(dst[3 * w + 7] < 300);
	CHECK(dst[3 * w + 8] > 700);
	CHECK(dst[3 * w + 8] <= 1023);
	// Values near the top don't wrap around
	for(auto &v : src)
		v = 1000;
	src[3 * w + 3] = 1023;
	sharpen_plane16(src.data(), w * 2, dst.data(), w * 2, w, h, 100, 1023);
	CHECK_EQ((int)dst[3 * w + 3], 1023);
}

namespace {

ChiakiControllerState idle()
{
	ChiakiControllerState s;
	chiaki_controller_state_set_idle(&s);
	return s;
}

ControlSet assist_set()
{
	ControlSet c;
	c.key_map = Settings::default_key_map();
	return c;
}

} // namespace

TEST(assist_press_once_to_hold)
{
	ControlSet c = assist_set();
	c.hold_buttons = {(int)PadInput::L3, (int)PadInput::L2};
	InputAssist assist;
	assist.configure(c);

	ChiakiControllerState s = idle();
	assist.apply(s, 0);
	CHECK_EQ(s.buttons, 0u);
	// Press: held from now on
	s = idle();
	s.buttons = CHIAKI_CONTROLLER_BUTTON_L3;
	assist.apply(s, 10);
	CHECK(s.buttons & CHIAKI_CONTROLLER_BUTTON_L3);
	// Released: still held
	s = idle();
	assist.apply(s, 20);
	CHECK(s.buttons & CHIAKI_CONTROLLER_BUTTON_L3);
	// Other buttons pass through unchanged meanwhile
	s = idle();
	s.buttons = CHIAKI_CONTROLLER_BUTTON_CROSS;
	assist.apply(s, 30);
	CHECK(s.buttons & CHIAKI_CONTROLLER_BUTTON_CROSS);
	CHECK(s.buttons & CHIAKI_CONTROLLER_BUTTON_L3);
	// Second press lets go, and stays let go while the button is still down
	s = idle();
	s.buttons = CHIAKI_CONTROLLER_BUTTON_L3;
	assist.apply(s, 40);
	CHECK(!(s.buttons & CHIAKI_CONTROLLER_BUTTON_L3));
	s = idle();
	s.buttons = CHIAKI_CONTROLLER_BUTTON_L3;
	assist.apply(s, 50);
	CHECK(!(s.buttons & CHIAKI_CONTROLLER_BUTTON_L3));

	// A trigger: a pull holds it all the way down
	s = idle();
	s.l2_state = 0xc0;
	assist.apply(s, 60);
	CHECK_EQ((int)s.l2_state, 0xff);
	s = idle();
	assist.apply(s, 70);
	CHECK_EQ((int)s.l2_state, 0xff);
	CHECK(!assist.time_dependent());
	// The menu opened: nothing stays held behind it
	assist.reset();
	s = idle();
	assist.apply(s, 80);
	CHECK_EQ((int)s.l2_state, 0);
}

TEST(assist_rapid_fire)
{
	ControlSet c = assist_set();
	c.turbo_buttons = {(int)PadInput::Square};
	c.turbo_rate = 10; // on for 50 ms, off for 50 ms
	InputAssist assist;
	assist.configure(c);
	CHECK(!assist.time_dependent());

	int presses = 0;
	bool was = false;
	for(uint64_t t = 1000; t < 2000; t += 5)
	{
		ChiakiControllerState s = idle();
		s.buttons = CHIAKI_CONTROLLER_BUTTON_BOX | CHIAKI_CONTROLLER_BUTTON_CROSS;
		assist.apply(s, t);
		bool down = (s.buttons & CHIAKI_CONTROLLER_BUTTON_BOX) != 0;
		if(t == 1000)
			CHECK(down); // the first press is immediate
		if(down && !was)
			presses++;
		was = down;
		CHECK(s.buttons & CHIAKI_CONTROLLER_BUTTON_CROSS);
		CHECK(assist.time_dependent());
	}
	CHECK_EQ(presses, 10);
	// Released: off at once
	ChiakiControllerState s = idle();
	assist.apply(s, 2000);
	CHECK_EQ(s.buttons, 0u);
	CHECK(!assist.time_dependent());
}

TEST(assist_hold_and_rapid_fire_together)
{
	// One press starts firing, the next stops it
	ControlSet c = assist_set();
	c.hold_buttons = {(int)PadInput::R2};
	c.turbo_buttons = {(int)PadInput::R2};
	c.turbo_rate = 5;
	InputAssist assist;
	assist.configure(c);
	ChiakiControllerState s = idle();
	s.r2_state = 0xff;
	assist.apply(s, 0);
	CHECK_EQ((int)s.r2_state, 0xff);
	s = idle();
	assist.apply(s, 110); // second half of the 200 ms period
	CHECK_EQ((int)s.r2_state, 0);
	s = idle();
	assist.apply(s, 210);
	CHECK_EQ((int)s.r2_state, 0xff);
	CHECK(assist.time_dependent());
	s = idle();
	s.r2_state = 0xff;
	assist.apply(s, 300);
	CHECK_EQ((int)s.r2_state, 0);
	CHECK(!assist.time_dependent());
}

TEST(gyro_aiming)
{
	float x, y;
	// At rest, and with the tremble of a steady hand: nothing
	InputAssist::gyro_to_stick(0, 0, 100, false, false, x, y);
	CHECK_EQ(x, 0.0f);
	CHECK_EQ(y, 0.0f);
	InputAssist::gyro_to_stick(0.02f, -0.03f, 100, false, false, x, y);
	CHECK_EQ(x, 0.0f);
	CHECK_EQ(y, 0.0f);
	// Turning the controller to the left turns the camera left
	InputAssist::gyro_to_stick(0, 1.0f, 100, false, false, x, y);
	CHECK(x < -0.3f);
	CHECK_NEAR(y, 0.0, 1e-6);
	// Tilting it back looks up
	InputAssist::gyro_to_stick(1.0f, 0, 100, false, false, x, y);
	CHECK(y < -0.3f);
	CHECK_NEAR(x, 0.0, 1e-6);
	// Reversed
	InputAssist::gyro_to_stick(1.0f, 1.0f, 100, true, true, x, y);
	CHECK(x > 0.2f);
	CHECK(y > 0.2f);
	// No jump where the movement starts, faster is further, and never past the stick's end
	InputAssist::gyro_to_stick(0, -0.051f, 100, false, false, x, y);
	CHECK(x > 0 && x < 0.01f);
	float slow, fast;
	InputAssist::gyro_to_stick(0, -0.5f, 100, false, false, slow, y);
	InputAssist::gyro_to_stick(0, -1.5f, 100, false, false, fast, y);
	CHECK(fast > slow);
	CHECK(slow > 0.22f);
	InputAssist::gyro_to_stick(0, -50.0f, 400, false, false, x, y);
	CHECK_NEAR(x, 1.0, 1e-6);
	// More sensitive is further
	float more;
	InputAssist::gyro_to_stick(0, -0.5f, 200, false, false, more, y);
	CHECK(more > slow);

	// In use: only while L2 is held, added to the stick, clamped
	ControlSet c = assist_set();
	c.gyro_aim = GyroAim::WhileL2;
	InputAssist assist;
	assist.configure(c);
	ChiakiControllerState s = idle();
	s.gyro_y = -1.0f;
	assist.apply(s, 0);
	CHECK_EQ((int)s.right_x, 0);
	s.l2_state = 0x80;
	assist.apply(s, 0);
	CHECK(s.right_x > 8000);
	s = idle();
	s.l2_state = 0xff;
	s.gyro_y = -50.0f;
	s.right_x = 30000;
	assist.apply(s, 0);
	CHECK_EQ((int)s.right_x, 32767);
	c.gyro_aim = GyroAim::Always;
	assist.configure(c);
	s = idle();
	s.gyro_x = -1.0f;
	assist.apply(s, 0);
	CHECK(s.right_y > 8000);
}

TEST(profiles_switching)
{
	Settings s;
	s.swap_sticks = false;
	s.stick_deadzone = 5;
	CHECK(s.active_profile.empty());
	CHECK(!s.activate_profile("nothing"));
	CHECK(s.add_profile("  Racing  ", "PPSA01234", "Some Racer"));
	CHECK_EQ(s.active_profile, std::string("Racing"));
	CHECK(!s.add_profile("racing"));  // taken, whatever the capitals
	CHECK(!s.add_profile("   "));
	// The new profile starts as a copy; changes now go to it
	CHECK_EQ(s.stick_deadzone, 5);
	s.swap_sticks = true;
	s.stick_deadzone = 12;
	s.pad_map[(int)PadSource::PaddleLeft1] = (int)PadInput::Cross;
	s.hold_buttons = {(int)PadInput::R2};
	s.gyro_aim = GyroAim::Always;
	TouchPlacement moved;
	moved.dx = 0.1f;
	s.touch_layout["dpad"] = moved;

	// Back to the standard controls: as they were
	CHECK(s.activate_profile(""));
	CHECK(s.active_profile.empty());
	CHECK(!s.swap_sticks);
	CHECK_EQ(s.stick_deadzone, 5);
	CHECK(s.pad_map.empty());
	CHECK(s.hold_buttons.empty());
	CHECK(s.gyro_aim == GyroAim::Off);
	CHECK(s.touch_layout.empty());
	// A change to the standard controls doesn't reach the profile
	s.stick_deadzone = 7;
	CHECK(s.activate_profile("RACING"));
	CHECK_EQ(s.active_profile, std::string("Racing"));
	CHECK(s.swap_sticks);
	CHECK_EQ(s.stick_deadzone, 12);
	CHECK_EQ(s.pad_map[(int)PadSource::PaddleLeft1], (int)PadInput::Cross);
	CHECK_EQ(s.hold_buttons.count((int)PadInput::R2), (size_t)1);
	CHECK_NEAR(s.touch_layout["dpad"].dx, 0.1, 1e-6);

	// Found by the game it belongs to
	const GameProfile *p = s.find_profile_for_title("PPSA01234");
	CHECK(p && p->name == "Racing");
	CHECK(s.find_profile_for_title("PPSA09999") == nullptr);
	CHECK(s.find_profile_for_title("") == nullptr);

	// A second profile, made while the first is in use, copies the first
	CHECK(s.add_profile("Shooter"));
	CHECK(s.swap_sticks);
	s.swap_sticks = false;
	CHECK(s.activate_profile("Racing"));
	CHECK(s.swap_sticks);
	CHECK(s.activate_profile("Shooter"));
	CHECK(!s.swap_sticks);

	// Deleting the one in use falls back to the standard controls
	s.remove_profile("Shooter");
	CHECK(s.active_profile.empty());
	CHECK_EQ(s.stick_deadzone, 7);
	CHECK_EQ(s.profiles.size(), (size_t)1);
	s.remove_profile("Racing");
	CHECK(s.profiles.empty());
	CHECK_EQ(s.stick_deadzone, 7);
}

TEST(profiles_saved_and_loaded)
{
	Settings s;
	s.stick_deadzone = 3;
	s.key_map[4] = PadInput::Cross;
	CHECK(s.add_profile("Racing", "PPSA01234", "Some Racer"));
	s.stick_deadzone = 15;
	s.turbo_buttons = {(int)PadInput::Square, (int)PadInput::R1};
	s.turbo_rate = 14;
	s.gyro_aim = GyroAim::WhileL2;
	s.gyro_sensitivity = 150;
	s.gyro_invert_y = true;
	s.pad_map[(int)PadSource::PaddleRight1] = kPadTargetReplay;
	s.pad_map[(int)PadSource::PaddleRight2] = kPadTargetScreenshot;
	CHECK(s.add_profile("Other"));
	s.stick_deadzone = 20;
	CHECK(s.activate_profile("Racing"));
	s.mouse_mode = MouseMode::Camera; // changed after switching back: must be what is saved
	s.auto_profiles = false;
	s.sharpen = 40;
	s.upscale = true;
	s.bad_connection = BadConnection::Lower;
	s.hdr_output = true;
	s.direct_video = true;
	s.stream_reports = false;
	s.update_check = false;
	s.update_checked = 1766000000;
	s.update_version = "9.0.0";
	s.mini_width = 500;
	s.mini_x = -300;
	s.mini_y = 40;
	s.auto_quality = true;
	s.auto_step_local = 2;
	s.replay_seconds = 30;
	s.record_audio = false;

	Settings loaded;
	CHECK(loaded.from_json(s.to_json()));
	CHECK_EQ(loaded.active_profile, std::string("Racing"));
	CHECK_EQ(loaded.profiles.size(), (size_t)2);
	CHECK(!loaded.auto_profiles);
	CHECK_EQ(loaded.stick_deadzone, 15);
	CHECK(loaded.mouse_mode == MouseMode::Camera);
	CHECK_EQ(loaded.turbo_rate, 14);
	CHECK_EQ(loaded.turbo_buttons.size(), (size_t)2);
	CHECK(loaded.gyro_aim == GyroAim::WhileL2);
	CHECK_EQ(loaded.gyro_sensitivity, 150);
	CHECK(loaded.gyro_invert_y && !loaded.gyro_invert_x);
	CHECK_EQ(loaded.pad_map[(int)PadSource::PaddleRight1], kPadTargetReplay);
	CHECK_EQ(loaded.resolved_pad_map()[(int)PadSource::PaddleRight2], kPadTargetScreenshot);
	CHECK(loaded.profiles[0].controls == loaded.controls());
	CHECK_EQ(loaded.profiles[0].title_id, std::string("PPSA01234"));
	CHECK_EQ(loaded.profiles[0].title_name, std::string("Some Racer"));
	CHECK_EQ(loaded.profiles[1].controls.stick_deadzone, 20);
	CHECK_EQ(loaded.sharpen, 40);
	CHECK(loaded.upscale);
	CHECK(loaded.bad_connection == BadConnection::Lower);
	CHECK(loaded.hdr_output);
	CHECK(loaded.direct_video);
	CHECK(!loaded.stream_reports);
	CHECK(!loaded.update_check);
	CHECK(loaded.update_checked == 1766000000);
	CHECK_EQ(loaded.update_version, std::string("9.0.0"));
	CHECK_EQ(loaded.mini_width, 500);
	CHECK_EQ(loaded.mini_x, -300);
	CHECK_EQ(loaded.mini_y, 40);
	CHECK(loaded.auto_quality);
	CHECK_EQ(loaded.auto_step_local, 2);
	CHECK_EQ(loaded.replay_seconds, 30);
	CHECK(!loaded.record_audio);
	// The standard controls came along and are what they were
	CHECK(loaded.activate_profile(""));
	CHECK_EQ(loaded.stick_deadzone, 3);
	CHECK(loaded.mouse_mode == MouseMode::Touchpad);
	CHECK(loaded.turbo_buttons.empty());
	CHECK(loaded.key_map.count(4) == 1);
	// And the whole thing survives a second round
	Settings again;
	CHECK(again.from_json(loaded.to_json()));
	CHECK(again.active_profile.empty());
	CHECK_EQ(again.profiles.size(), (size_t)2);
	CHECK_EQ(again.profiles[0].controls.stick_deadzone, 15);
	CHECK(again.profiles[0].controls.mouse_mode == MouseMode::Camera);
}

TEST(settings_without_the_new_sections)
{
	// A file written by an earlier version
	Settings s;
	CHECK(s.from_json(R"({"version":1,"controller":{"stick_deadzone":9,"swap_sticks":true,"mouse_touchpad":false},
		"touch":{"mode":1,"opacity":70,"scale":120,"layout":{"dpad":{"dx":0.2}}},
		"video":{"show_stats":true}})"));
	CHECK_EQ(s.stick_deadzone, 9);
	CHECK(s.swap_sticks);
	CHECK(s.mouse_mode == MouseMode::Off);
	CHECK(s.touch_controls == TouchControlsMode::Always);
	CHECK_EQ(s.touch_opacity, 70);
	CHECK_EQ(s.touch_scale, 120);
	CHECK_NEAR(s.touch_layout["dpad"].dx, 0.2, 1e-6);
	CHECK(s.profiles.empty());
	CHECK(s.active_profile.empty());
	CHECK(s.auto_profiles);
	CHECK_EQ(s.sharpen, 0);
	CHECK(!s.auto_quality);
	CHECK_EQ(s.replay_seconds, 0);
	CHECK(s.gyro_aim == GyroAim::Off);
	CHECK(s.key_map == Settings::default_key_map());
	// Nonsense is put right rather than believed
	CHECK(s.from_json(R"({"video":{"sharpen":900,"auto_step_local":17},"recording":{"replay_seconds":7},
		"controller":{"turbo_rate":500,"gyro_sensitivity":-3,"hold_buttons":["cross","ls_up","bogus",5]},
		"profiles":{"active":"gone","list":[{"name":""},{"name":"A"},{"name":"a"},7]}})"));
	CHECK_EQ(s.sharpen, 100);
	CHECK_EQ(s.auto_step_local, kQualityStepMax);
	CHECK_EQ(s.replay_seconds, 0);
	CHECK_EQ(s.turbo_rate, 20);
	CHECK_EQ(s.gyro_sensitivity, 10);
	CHECK_EQ(s.hold_buttons.size(), (size_t)1); // stick directions aren't buttons
	CHECK_EQ(s.profiles.size(), (size_t)1);
	CHECK(s.active_profile.empty());
}

TEST(streams_over_the_internet_start_smaller)
{
	// The upload of the connection at home is usually the narrowest part of the way
	Settings fresh;
	CHECK_EQ(fresh.video_local.resolution, 1080);
	CHECK_EQ(fresh.video_local.bitrate, 0);
	CHECK_EQ(fresh.video_remote.resolution, 720);
	CHECK_EQ(fresh.video_remote.bitrate, 0);
	CHECK_EQ(fresh.video_remote.automatic_bitrate(false, 0), 8000);
	CHECK_EQ(fresh.video_remote.fps, 60);
	CHECK(fresh.video_remote == VideoSettings::internet_default());

	// Settings saved before that, never changed from what they started as: moved once
	// (codec 1 is H.265)
	Settings old;
	CHECK(old.from_json(R"({"version":1,"video":{"local":{"resolution":1080,"fps":60,"bitrate":0,"codec":1},
		"remote":{"resolution":1080,"fps":60,"bitrate":0,"codec":1}}})"));
	CHECK_EQ(old.video_remote.resolution, 720);
	CHECK_EQ(old.video_remote.bitrate, 0);
	CHECK_EQ(old.video_local.resolution, 1080);
	CHECK_EQ(old.video_local.bitrate, 0);

	// Chosen by hand: left alone
	Settings chosen;
	CHECK(chosen.from_json(R"({"version":1,"video":{"remote":{"resolution":1080,"fps":60,"bitrate":20000}}})"));
	CHECK_EQ(chosen.video_remote.resolution, 1080);
	CHECK_EQ(chosen.video_remote.bitrate, 20000);
	Settings small;
	CHECK(small.from_json(R"({"version":1,"video":{"remote":{"resolution":540,"fps":30,"bitrate":0}}})"));
	CHECK_EQ(small.video_remote.resolution, 540);
	CHECK_EQ(small.video_remote.fps, 30);

	// The 8 Mbit/s that came with 720p for a while: automatic now, which starts with the same
	Settings between;
	CHECK(between.from_json(R"({"version":2,"video":{"remote":{"resolution":720,"fps":60,"bitrate":8000,"codec":1}}})"));
	CHECK_EQ(between.video_remote.bitrate, 0);
	// From here on 8 Mbit/s is a choice
	between.video_remote.bitrate = 8000;
	Settings kept;
	CHECK(kept.from_json(between.to_json()));
	CHECK_EQ(kept.video_remote.bitrate, 8000);

	// And once saved again, 1080p there is a choice like any other
	Settings again;
	again.video_remote = VideoSettings();
	std::string saved = again.to_json();
	CHECK(saved.find("\"version\": 2") != std::string::npos || saved.find("\"version\":2") != std::string::npos);
	Settings loaded;
	CHECK(loaded.from_json(saved));
	CHECK_EQ(loaded.video_remote.resolution, 1080);
	CHECK_EQ(loaded.video_remote.bitrate, 0);
}

TEST(automatic_bitrate_follows_the_connection)
{
	VideoSettings v; // 1080p
	CHECK_EQ(v.automatic_bitrate(true, 0), 15000);
	CHECK_EQ(v.automatic_bitrate(true, 22000), 22000);
	CHECK_EQ(v.automatic_bitrate(true, 90000), 30000);
	CHECK_EQ(v.automatic_bitrate(true, 100), 5000);
	CHECK_EQ(v.automatic_bitrate(false, 0), 12000);
	CHECK_EQ(v.automatic_bitrate(false, 90000), 20000);

	v.bitrate = 15000;
	CHECK_EQ(next_automatic_bitrate(v, true, 0.2, 600, 14000), 11300);  // struggled
	CHECK_EQ(next_automatic_bitrate(v, true, 0.2, 30, 14000), 15000);   // too short to say
	CHECK_EQ(next_automatic_bitrate(v, true, 0.0, 600, 14000), 18000);  // steady
	CHECK_EQ(next_automatic_bitrate(v, true, 0.0, 200, 14000), 15000);  // not long enough
	CHECK_EQ(next_automatic_bitrate(v, true, 0.0, 600, 5000), 15000);   // the limit wasn't reached
	CHECK_EQ(next_automatic_bitrate(v, true, 0.02, 600, 14000), 15000); // neither good nor bad
	// Hold-ups keep it from going up, and take back what was added, but not more than that
	CHECK_EQ(next_automatic_bitrate(v, true, 0.0, 600, 14000, 0.05), 18000);
	CHECK_EQ(next_automatic_bitrate(v, true, 0.0, 600, 14000, 0.2), 15000);
	CHECK_EQ(next_automatic_bitrate(v, true, 0.0, 600, 14000, 0.5), 15000);
	CHECK_EQ(next_automatic_bitrate(v, true, 0.2, 600, 14000, 0.5), 11300);
	v.bitrate = 21000;
	CHECK_EQ(next_automatic_bitrate(v, true, 0.0, 600, 20000, 0.5), 16800);
	CHECK_EQ(next_automatic_bitrate(v, true, 0.0, 30, 20000, 0.5), 21000);
	v.bitrate = 17000;
	CHECK_EQ(next_automatic_bitrate(v, true, 0.0, 600, 16000, 0.5), 15000);
	v.bitrate = 9000;
	CHECK_EQ(next_automatic_bitrate(v, true, 0.0, 600, 8000, 0.5), 9000);
	v.bitrate = 15000;
	// It settles at the ends instead of running away
	for(int i = 0; i < 20; i++)
		v.bitrate = next_automatic_bitrate(v, true, 0.0, 600, 99000);
	CHECK_EQ(v.bitrate, 30000);
	for(int i = 0; i < 20; i++)
		v.bitrate = next_automatic_bitrate(v, true, 0.5, 600, 99000);
	CHECK_EQ(v.bitrate, 5000);

	Settings s;
	s.learned_bitrate_local.of(1080) = 21000;
	s.learned_bitrate_remote.of(720) = 6000;
	Settings loaded;
	CHECK(loaded.from_json(s.to_json()));
	CHECK_EQ(loaded.learned_bitrate_local.of(1080), 21000);
	CHECK_EQ(loaded.learned_bitrate_remote.of(720), 6000);
	// What 720p can do says nothing about 1080p
	VideoSettings high, low;
	low.resolution = 720;
	CHECK_EQ(high.automatic_bitrate(false, loaded.learned_bitrate_remote), 12000);
	CHECK_EQ(low.automatic_bitrate(false, loaded.learned_bitrate_remote), 6000);
	CHECK(loaded.from_json(R"({"version":2,"video":{"learned_bitrate_local":[1,-5,"x",99999999],"learned_bitrate_remote":7}})"));
	CHECK_EQ(loaded.learned_bitrate_local.of(360), 1);
	CHECK_EQ(loaded.learned_bitrate_local.of(540), 0);
	CHECK_EQ(loaded.learned_bitrate_local.of(1080), 99999);
}

TEST(automatic_bitrate_goes_back_when_less_data_didnt_help)
{
	VideoSettings v = VideoSettings::internet_default(); // 720p
	LearnedBitrates learned;
	double carries = 99999; // kbit/s
	auto stream = [&](double unstable, double seconds = 1200) {
		v.bitrate = v.automatic_bitrate(false, learned);
		learned.of(720) = next_automatic_bitrate(v, false, unstable, seconds, std::min(v.bitrate * 0.9, carries), 0, &learned.fall(720));
		return learned.of(720);
	};
	// A Wi-Fi that drops out now and then does so at any bitrate
	CHECK_EQ(stream(0.09), 6000);
	CHECK_EQ(stream(0.08), 4500);
	CHECK_EQ(stream(0.12, 100), 3400); // too short to tell
	CHECK_EQ(stream(0.09), 8000);
	CHECK_EQ(stream(0.10), 8000); // and there it stays
	Settings s;
	s.learned_bitrate_remote = learned;
	Settings loaded;
	CHECK(loaded.from_json(s.to_json()));
	CHECK(loaded.learned_bitrate_remote.falls == learned.falls);
	CHECK(loaded.learned_bitrate_remote.fall(720).useless);
	CHECK_EQ(stream(0.02), 8000);
	CHECK_EQ(stream(0.09), 8000);
	CHECK_EQ(stream(0.40), 6000); // much worse than that is something else
	CHECK_EQ(stream(0.02), 6000); // and there it helps
	CHECK_EQ(stream(0.0), 7200);

	// An upload that is too small: less data does help, so it goes down as always
	learned = LearnedBitrates();
	CHECK_EQ(stream(0.96), 6000);
	CHECK_EQ(stream(0.60), 4500);
	CHECK_EQ(stream(0.16), 3400);
	CHECK_EQ(stream(0.17), 3333);
	CHECK_EQ(stream(0.17), 3333);
	// Also when a game that is rarely busy makes the trouble look the same at every step
	learned = LearnedBitrates();
	carries = 3500;
	CHECK_EQ(stream(0.15), 6000);
	CHECK_EQ(stream(0.15), 4500);
	CHECK_EQ(stream(0.15), 3400);
	CHECK_EQ(stream(0.02), 3400);
	carries = 99999;

	// Taken down by a version that didn't remember where it began: tried once more from there
	Settings old;
	CHECK(old.from_json(R"({"version":2,"video":{"learned_bitrate_local":[0,0,0,20000],"learned_bitrate_remote":[0,0,3333,0]}})"));
	CHECK_EQ(old.learned_bitrate_local.fall(1080).from, 0); // it had gone up there
	learned = old.learned_bitrate_remote;
	CHECK_EQ(stream(0.02), 3333); // all is well as it is
	learned = old.learned_bitrate_remote;
	CHECK_EQ(stream(0.09), 8000);
	CHECK(loaded.from_json(old.to_json()));
	CHECK_EQ(loaded.learned_bitrate_remote.fall(720).from, 8000);
	learned = LearnedBitrates();
	learned.of(720) = 3333;
	old.learned_bitrate_remote = learned;
	CHECK(loaded.from_json(old.to_json())); // from now on it is written down that there is nothing to it
	CHECK_EQ(loaded.learned_bitrate_remote.fall(720).from, 0);

	CHECK(loaded.from_json(R"({"version":2,"video":{"bitrate_fall_local":[1,[1,2],[1,2,"x"],[8000,-5,1]],"bitrate_fall_remote":7}})"));
	CHECK_EQ(loaded.learned_bitrate_local.fall(1080).from, 8000);
	CHECK_EQ(loaded.learned_bitrate_local.fall(1080).unstable, 0);
	CHECK_EQ(loaded.learned_bitrate_local.fall(720).from, 0);
}

TEST(direct_video_starts_from_its_default_once)
{
	Settings s;
	CHECK_EQ(s.direct_video, Settings::direct_video_default());
	// Files from before don't say whether "off" was a choice
	CHECK(s.from_json(R"({"version":2,"video":{"direct_video":false}})"));
	CHECK_EQ(s.direct_video, Settings::direct_video_default());
	// Whoever had it on keeps it
	Settings on;
	CHECK(on.from_json(R"({"version":2,"video":{"direct_video":true}})"));
	CHECK(on.direct_video);
	// From now on it is what was chosen, either way
	for(bool choice : {true, false})
	{
		Settings chosen, loaded;
		chosen.direct_video = choice;
		CHECK(loaded.from_json(chosen.to_json()));
		CHECK_EQ(loaded.direct_video, choice);
	}
}

TEST(room_for_arriving_stream_data)
{
	chiaki_socket_t sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	CHECK(!CHIAKI_SOCKET_IS_INVALID(sock));
	if(CHIAKI_SOCKET_IS_INVALID(sock))
		return;
	// As little as the system offers by itself, whatever that is
	int before = stream_receive_buffer((uintptr_t)sock, 1);
	CHECK(before > 0);
	int after = stream_receive_buffer((uintptr_t)sock, 2 * 1024 * 1024);
	std::printf("    %d KB by itself, %d KB when asked for 2048\n", before / 1024, after / 1024);
	CHECK(after >= before);
	// Never smaller again
	CHECK(stream_receive_buffer((uintptr_t)sock, 4096) >= after);
	CHIAKI_SOCKET_CLOSE(sock);
	// Not a socket at all: says so instead of pretending
	CHECK_EQ(stream_receive_buffer((uintptr_t)-1, 1024), 0);
}

TEST(automatic_quality_steps)
{
	VideoSettings v;
	v.resolution = 1080;
	v.bitrate = 0;
	CHECK_EQ(v.stepped_down(0).resolution, 1080);
	CHECK_EQ(v.stepped_down(1).resolution, 720);
	CHECK_EQ(v.stepped_down(2).resolution, 540);
	CHECK_EQ(v.stepped_down(3).resolution, 360);
	CHECK_EQ(v.stepped_down(9).resolution, 360);
	CHECK_EQ(v.stepped_down(-2).resolution, 1080);
	CHECK_EQ(v.stepped_down(1).bitrate, 0); // automatic stays automatic
	v.bitrate = 30000;
	CHECK_EQ(v.stepped_down(1).bitrate, 10000); // not more than the lower resolution's own
	CHECK_EQ(v.stepped_down(0).bitrate, 30000);
	v.bitrate = 4000;
	CHECK_EQ(v.stepped_down(1).bitrate, 4000);
	v.resolution = 540;
	CHECK_EQ(v.stepped_down(1).resolution, 360);
	CHECK_EQ(v.stepped_down(2).resolution, 360);
	v.resolution = 360;
	CHECK_EQ(v.stepped_down(1).resolution, 360);
	CHECK_EQ(v.stepped_down(1).fps, v.fps);

	// Down after a stream that struggled, but not on the evidence of a few seconds
	CHECK_EQ(next_quality_step(0, 0.20, 600), 1);
	CHECK_EQ(next_quality_step(0, 0.20, 30), 0);
	CHECK_EQ(next_quality_step(kQualityStepMax, 0.5, 600), kQualityStepMax);
	// Up again only after a long clean one
	CHECK_EQ(next_quality_step(2, 0.0, 600), 1);
	CHECK_EQ(next_quality_step(2, 0.0, 120), 2);
	CHECK_EQ(next_quality_step(0, 0.0, 6000), 0);
	// In between: stay
	CHECK_EQ(next_quality_step(1, 0.02, 6000), 1);
	CHECK_EQ(next_quality_step(-5, 0.02, 6000), 0);
}

namespace {

// Every group on screen, and no two on top of each other
void check_touch_layout(TouchControls &touch, float width, float height, const char *what)
{
	std::vector<std::pair<std::string, SDL_FRect>> boxes;
	for(const auto &g : TouchControls::groups())
	{
		SDL_FRect box;
		CHECK(touch.group_bounds(g.id, box));
		bool inside = box.x >= -0.5f && box.y >= -0.5f && box.x + box.w <= width + 0.5f && box.y + box.h <= height + 0.5f;
		if(!inside)
			std::printf("    %s is partly off screen (%s, %.0fx%.0f)\n", g.id, what, width, height);
		CHECK(inside);
		boxes.emplace_back(g.id, box);
	}
	CHECK(boxes.size() >= 14);
	for(size_t a = 0; a < boxes.size(); a++)
	{
		for(size_t b = a + 1; b < boxes.size(); b++)
		{
			const SDL_FRect &p = boxes[a].second, &q = boxes[b].second;
			float overlap_w = std::min(p.x + p.w, q.x + q.w) - std::max(p.x, q.x);
			float overlap_h = std::min(p.y + p.h, q.y + q.h) - std::max(p.y, q.y);
			bool overlapping = overlap_w > 0.5f && overlap_h > 0.5f;
			if(overlapping)
				std::printf("    %s and %s overlap by %.0f x %.0f (%s, %.0fx%.0f)\n", boxes[a].first.c_str(),
					boxes[b].first.c_str(), overlap_w, overlap_h, what, width, height);
			CHECK(!overlapping);
		}
	}
}

// Phones in landscape (with a notch and home bar), a 16:10 tablet, iPads, a small window
const float kTouchScreens[][6] = {
	{844, 390, 47, 0, 47, 21}, {932, 430, 59, 0, 59, 21}, {1280, 720, 0, 0, 0, 0}, {1280, 800, 0, 0, 0, 0},
	{1024, 768, 0, 0, 0, 20}, {2732, 2048, 0, 0, 0, 20}, {640, 360, 0, 0, 0, 0}, {2400, 1080, 80, 0, 0, 0},
};

} // namespace

TEST(touch_layout_fits_every_screen)
{
	for(const auto &screen : kTouchScreens)
	{
		TouchControls touch;
		touch.set_visible(true);
		touch.layout(screen[0], screen[1], screen[2], screen[3], screen[4], screen[5]);
		check_touch_layout(touch, screen[0], screen[1], "standard");
	}
}

TEST(one_handed_touch_layouts)
{
	for(const auto &screen : kTouchScreens)
	{
		for(int hand = 0; hand < 2; hand++)
		{
			bool right = hand == 0;
			const float width = screen[0], height = screen[1];
			TouchControls touch;
			touch.set_visible(true);
			touch.layout(width, height, screen[2], screen[3], screen[4], screen[5]);
			auto placements = touch.one_handed_placements(right);
			CHECK(!placements.empty());
			touch.set_placements(placements);
			touch.layout(width, height, screen[2], screen[3], screen[4], screen[5]);
			check_touch_layout(touch, width, height, right ? "right hand" : "left hand");
			// Everything a hand needs while playing is on its side of the screen
			float middle = screen[2] + (width - screen[2] - screen[4]) / 2;
			const char *needed[] = {"l1", "l2", "r1", "r2", "dpad", "lstick", "rstick", "face", "l3", "r3"};
			for(const char *group : needed)
			{
				SDL_FRect box;
				CHECK(touch.group_bounds(group, box));
				float centre = box.x + box.w / 2;
				bool wrong = right ? centre <= middle : centre >= middle;
				if(wrong)
					std::printf("    %s is on the wrong side: %.0f of %.0f (%s hand)\n", group, centre, width, right ? "right" : "left");
				CHECK(!wrong);
			}
		}
	}
}

TEST(shortcut_texts)
{
	CHECK_EQ(shortcut_file_name("Play on Living Room PS5"), std::string("Play on Living Room PS5"));
	CHECK_EQ(shortcut_file_name("a/b\\c:d*e?f\"g<h>i|j"), std::string("a b c d e f g h i j"));
	CHECK_EQ(shortcut_file_name("  ..name.. "), std::string("name"));
	CHECK_EQ(shortcut_file_name("\x01\x02"), std::string("Farplay"));
	CHECK(shortcut_file_name(std::string(300, 'x')).size() <= 80);
	// Cut between characters, not inside one
	std::string cut = shortcut_file_name(std::string(79, 'x') + "\xc3\xa9\xc3\xa9");
	CHECK(cut == std::string(79, 'x') || cut == std::string(79, 'x') + "\xc3\xa9");

	// Windows: quotes only where needed, backslashes doubled only before a quote
	CHECK_EQ(windows_argument_string({"--connect", "PS5"}), std::string("--connect PS5"));
	CHECK_EQ(windows_argument_string({"--connect", "Living Room PS5"}), std::string("--connect \"Living Room PS5\""));
	CHECK_EQ(windows_argument_string({"say \"hi\""}), std::string("\"say \\\"hi\\\"\""));
	CHECK_EQ(windows_argument_string({"C:\\dir with space\\"}), std::string("\"C:\\dir with space\\\\\""));
	CHECK_EQ(windows_argument_string({"a\\b"}), std::string("a\\b"));
	CHECK_EQ(windows_argument_string({""}), std::string("\"\""));

	// Linux desktop entry
	std::string entry = desktop_entry_text("Play on Dad's PS5", "/opt/Far play/Farplay.AppImage", {"--connect", "Dad's $PS5 100%"},
		"Connect", "farplay");
	CHECK(entry.find("[Desktop Entry]\n") == 0);
	CHECK(entry.find("Name=Play on Dad's PS5\n") != std::string::npos);
	// Quoted, the dollar sign escaped (and that backslash doubled for the file format), the percent sign doubled
	CHECK(entry.find("Exec=\"/opt/Far play/Farplay.AppImage\" --connect \"Dad's \\\\$PS5 100%%\"\n") != std::string::npos);
	CHECK(entry.find("Icon=farplay\n") != std::string::npos);
	CHECK(entry.find("Terminal=false\n") != std::string::npos);
	std::string plain = desktop_entry_text("Wake PS5", "/usr/bin/Farplay", {"--wake", "PS5"}, "", "");
	CHECK(plain.find("Exec=/usr/bin/Farplay --wake PS5\n") != std::string::npos);
	CHECK(plain.find("Icon=") == std::string::npos);
	CHECK(plain.find("Comment=") == std::string::npos);
}

#if defined(SDL_PLATFORM_LINUX) && !defined(SDL_PLATFORM_ANDROID)
#include "util.h"

TEST(shortcut_files_on_linux)
{
	// In a home folder made for the test, so nothing lands on a real desktop
	std::string home = pref_path() + "shortcut-test-home";
	SDL_CreateDirectory((home + "/Desktop").c_str());
	const char *names[] = {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_DESKTOP_DIR", "APPIMAGE"};
	std::string saved[5];
	bool had[5];
	for(int i = 0; i < 5; i++)
	{
		const char *value = SDL_getenv(names[i]);
		had[i] = value != nullptr;
		saved[i] = value ? value : "";
	}
	SDL_setenv_unsafe("HOME", home.c_str(), 1);
	SDL_setenv_unsafe("XDG_DATA_HOME", (home + "/data").c_str(), 1);
	SDL_setenv_unsafe("XDG_CONFIG_HOME", (home + "/config").c_str(), 1);
	SDL_setenv_unsafe("XDG_DESKTOP_DIR", (home + "/Desktop").c_str(), 1);
	SDL_setenv_unsafe("APPIMAGE", "/opt/Far play/Farplay.AppImage", 1);

	CHECK(shortcuts_supported());
	std::string created, error;
	bool ok = create_shortcut("Play on Living Room PS5", {"--connect", "Living Room PS5"}, "Connect to the console", created, error);
	CHECK(ok);
	if(!ok)
		std::printf("    %s\n", error.c_str());
	std::string menu_file = home + "/data/applications/farplay-Play-on-Living-Room-PS5.desktop";
	size_t size = 0;
	char *text = (char *)SDL_LoadFile(menu_file.c_str(), &size);
	CHECK(text != nullptr);
	if(text)
	{
		std::string entry(text, size);
		SDL_free(text);
		CHECK(entry.find("Name=Play on Living Room PS5\n") != std::string::npos);
		CHECK(entry.find("Exec=\"/opt/Far play/Farplay.AppImage\" --connect \"Living Room PS5\"\n") != std::string::npos);
		CHECK(entry.find("Icon=farplay\n") != std::string::npos);
	}
	SDL_PathInfo info;
	CHECK(SDL_GetPathInfo((home + "/data/icons/hicolor/256x256/apps/farplay.png").c_str(), &info) && info.size > 1000);
	// Where the desktop is depends on the system; if a file was put there, it is the same entry
	if(created != menu_file)
	{
		CHECK(created.find(home) == 0);
		CHECK(SDL_GetPathInfo(created.c_str(), &info) && info.size == size);
	}

	for(int i = 0; i < 5; i++)
	{
		if(had[i])
			SDL_setenv_unsafe(names[i], saved[i].c_str(), 1);
		else
			SDL_unsetenv_unsafe(names[i]);
	}
	// Tidy up
	int count = 0;
	std::function<void(const std::string &)> remove_all = [&](const std::string &dir) {
		char **entries = SDL_GlobDirectory(dir.c_str(), nullptr, 0, &count);
		std::vector<std::string> list;
		for(int i = 0; entries && i < count; i++)
			list.push_back(entries[i]);
		SDL_free(entries);
		for(const std::string &e : list)
		{
			std::string path = dir + "/" + e;
			SDL_PathInfo pi;
			if(SDL_GetPathInfo(path.c_str(), &pi) && pi.type == SDL_PATHTYPE_DIRECTORY)
				remove_all(path);
			SDL_RemovePath(path.c_str());
		}
	};
	remove_all(home);
	SDL_RemovePath(home.c_str());
}
#endif

TEST(sound_moves_to_another_device_while_playing)
{
	SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
	CHECK(SDL_InitSubSystem(SDL_INIT_AUDIO));
	std::vector<std::string> names = audio_playback_device_names();
	{
		AudioOutput out;
		// Before a stream has said what its sound is like there is nothing to move
		out.set_device("Headset");
		out.devices_changed();
		CHECK(!out.is_open());
		// A chosen device that isn't connected: the default plays, and goes on doing so
		CHECK(out.open("Headset", 2, 48000));
		out.set_volume(0.5f);
		std::vector<int16_t> block(960, 100);
		out.push(block.data(), 480);
		CHECK(out.queued_ms() > 0);
		out.devices_changed();
		CHECK(out.queued_ms() > 0); // still the same one: nothing was interrupted
		CHECK(!names.empty());
		if(!names.empty())
		{
			out.set_device(names[0]);
			CHECK(out.is_open());
			CHECK_EQ(out.queued_ms(), 0); // opened anew
			CHECK_EQ(out.channels(), 2);
			CHECK_EQ(out.rate(), 48000);
			out.push(block.data(), 480);
			out.devices_changed();
			CHECK(out.queued_ms() > 0);
		}
		out.close();
	}
	{
		MicInput mic;
		CHECK(!mic.usable(""));
		CHECK(mic.open("Desk microphone", 2, 48000, 480, [](int16_t *, size_t) {}));
		CHECK(mic.usable("Desk microphone"));
		CHECK(!mic.usable("")); // another one was chosen: it has to be opened again
		mic.close();
		CHECK(!mic.usable("Desk microphone"));
	}
	SDL_QuitSubSystem(SDL_INIT_AUDIO);
	SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
}

namespace {

// Something like a voice: a buzz of about 120 Hz with the resonances of a vowel, in
// syllables. amplitude 0 = silence.
std::vector<float> like_a_voice(size_t samples, float amplitude)
{
	std::vector<float> out(samples, 0.0f);
	double phase = 0;
	for(size_t i = 0; i < samples; i++)
	{
		const double t = (double)i / 48000.0;
		const double pitch = 120.0 + 15.0 * std::sin(2 * SDL_PI_D * 0.7 * t);
		phase += pitch / 48000.0;
		const double syllable = std::max(0.0, std::sin(2 * SDL_PI_D * 3.0 * t));
		double sum = 0;
		for(int n = 1; n * pitch < 4000; n++)
		{
			const double f = n * pitch;
			double gain = 0.02;
			for(double formant : {600.0, 1100.0, 2500.0})
				gain += 1.0 / (1.0 + std::pow((f - formant) / 90.0, 2.0));
			sum += gain * std::sin(2 * SDL_PI_D * n * phase);
		}
		out[i] = (float)(amplitude * syllable * sum / 6.0);
	}
	return out;
}

struct Levels
{
	double before = 0, after = 0;
	double change_db() const { return 20.0 * std::log10((after + 1e-9) / (before + 1e-9)); }
};

// Runs mono sound through the noise reducer as the microphone would, and compares how
// loud the second half is before and after
Levels reduce(const std::vector<float> &sound)
{
	NoiseReducer reducer;
	double before = 0, after = 0;
	size_t counted = 0;
	for(size_t at = 0; at + 480 <= sound.size(); at += 480)
	{
		int16_t block[480 * 2];
		for(size_t i = 0; i < 480; i++)
			block[i * 2] = block[i * 2 + 1] = (int16_t)std::clamp(sound[at + i], -32768.0f, 32767.0f);
		int16_t original[480 * 2];
		memcpy(original, block, sizeof(block));
		reducer.process(block, 480, 2);
		for(size_t i = 0; i < 480; i++)
			CHECK_EQ(block[i * 2], block[i * 2 + 1]);
		if(at < sound.size() / 2)
			continue;
		for(size_t i = 0; i < 480; i++)
		{
			before += (double)original[i * 2] * original[i * 2];
			after += (double)block[i * 2] * block[i * 2];
		}
		counted += 480;
	}
	return {std::sqrt(before / (double)counted), std::sqrt(after / (double)counted)};
}

} // namespace

TEST(microphone_noise_is_reduced_and_a_voice_kept)
{
	const size_t samples = 48000 * 4;
	uint32_t random = 1;
	auto noise = [&random] {
		random = random * 1664525u + 1013904223u;
		return (float)((int32_t)random) / 2147483648.0f;
	};
	// A fan: noise with more of the low tones
	std::vector<float> fan(samples);
	float low = 0;
	for(float &s : fan)
	{
		low += 0.15f * (noise() - low);
		s = low * 6000.0f;
	}
	std::vector<float> voice = like_a_voice(samples, 9000.0f);
	std::vector<float> both(samples);
	for(size_t i = 0; i < samples; i++)
		both[i] = voice[i] + fan[i] * 0.3f;

	const Levels fan_only = reduce(fan), voice_only = reduce(voice), mixed = reduce(both);
	std::printf("    fan %.1f dB, voice %.1f dB, voice with the fan behind it %.1f dB\n",
		fan_only.change_db(), voice_only.change_db(), mixed.change_db());
	CHECK(fan_only.before > 200);
	CHECK(fan_only.change_db() < -15.0);
	CHECK(voice_only.before > 500);
	CHECK(voice_only.change_db() > -3.0);
	CHECK(voice_only.change_db() < 1.0);
	CHECK(mixed.change_db() > -4.0);

	// A block of any other size can't be worked on and stays as it is
	NoiseReducer reducer;
	int16_t odd[100];
	std::fill(odd, odd + 100, (int16_t)77);
	reducer.process(odd, 50, 2);
	CHECK(std::all_of(odd, odd + 100, [](int16_t s) { return s == 77; }));
}

TEST(new_versions)
{
	CHECK(version_is_newer("v0.3.0", "0.2.0"));
	CHECK(version_is_newer("0.10.0", "0.9.9"));
	CHECK(version_is_newer("1.0", "0.9.9"));
	CHECK(!version_is_newer("0.2.0", "0.2.0"));
	CHECK(!version_is_newer("0.1.9", "0.2.0"));
	for(const char *odd : {"", "v", "abc", "1.2.3.4", "1.2.3-beta", "1..2", "1.2.", "99999999999.0.0", "-1.0.0"})
		CHECK(!version_is_newer(odd, "0.2.0"));

	UpdateCheck r = read_release_answer(200, R"({"tag_name":"v0.3.0","html_url":"https://example.org/x"})", "0.2.0");
	CHECK(r.state == UpdateCheck::State::Newer);
	CHECK_EQ(r.version, std::string("0.3.0"));
	CHECK(read_release_answer(200, R"({"tag_name":"v0.2.0"})", "0.2.0").state == UpdateCheck::State::Current);
	CHECK(read_release_answer(404, "", "0.2.0").state == UpdateCheck::State::NothingPublished);
	CHECK(read_release_answer(403, "{}", "0.2.0").state == UpdateCheck::State::Failed);
	for(const char *odd : {"", "[]", "nonsense", "{}", R"({"tag_name":5})", R"({"tag_name":"nightly"})"})
		CHECK(read_release_answer(200, odd, "0.2.0").state == UpdateCheck::State::Failed);
}
