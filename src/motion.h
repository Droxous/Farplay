// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <chiaki/controller.h>
#include <chiaki/orientation.h>

#include <cstdint>

namespace fp {

// Turns gyroscope and accelerometer samples into the motion fields of a controller state.
// Gyro in rad/s, acceleration in g, axes as on a DualSense: +X right, +Y up, +Z towards the player.
class MotionTracker
{
	public:
		MotionTracker() { reset_all(); }

		void reset_all()
		{
			chiaki_orientation_tracker_init(&tracker_);
			chiaki_accel_new_zero_set_inactive(&accel_zero_, false);
			chiaki_accel_new_zero_set_inactive(&real_accel_, true);
			last_timestamp_us_ = 0;
			active_ = false;
		}

		void accel(float x, float y, float z, uint32_t timestamp_us, ChiakiControllerState &state)
		{
			start_over_after_gap(timestamp_us);
			chiaki_accel_new_zero_set_active(&real_accel_, x, y, z, true);
			chiaki_orientation_tracker_update(&tracker_, state.gyro_x, state.gyro_y, state.gyro_z,
				x, y, z, &accel_zero_, false, timestamp_us);
			finish(timestamp_us, state);
		}

		void gyro(float x, float y, float z, uint32_t timestamp_us, ChiakiControllerState &state)
		{
			start_over_after_gap(timestamp_us);
			chiaki_orientation_tracker_update(&tracker_, x, y, z,
				state.accel_x, state.accel_y, state.accel_z, &accel_zero_, true, timestamp_us);
			finish(timestamp_us, state);
		}

		// The console asked to re-centre: the current pose becomes the neutral one
		void recenter(ChiakiControllerState &state)
		{
			chiaki_accel_new_zero_set_active(&accel_zero_, real_accel_.accel_x, real_accel_.accel_y, real_accel_.accel_z, false);
			chiaki_orientation_tracker_init(&tracker_);
			chiaki_orientation_tracker_update(&tracker_, state.gyro_x, state.gyro_y, state.gyro_z,
				real_accel_.accel_x, real_accel_.accel_y, real_accel_.accel_z, &accel_zero_, false, last_timestamp_us_);
			chiaki_orientation_tracker_apply_to_controller_state(&tracker_, &state);
		}

		bool active() const { return active_; }

	private:
		// While another window is in front nothing is reported. Taking the last movement to have
		// gone on for all that time would leave the controller pointing anywhere.
		void start_over_after_gap(uint32_t timestamp_us)
		{
			if(last_timestamp_us_ && timestamp_us - last_timestamp_us_ > 1000u * 1000u)
				tracker_.sample_index = 0;
		}

		void finish(uint32_t timestamp_us, ChiakiControllerState &state)
		{
			last_timestamp_us_ = timestamp_us;
			active_ = true;
			chiaki_orientation_tracker_apply_to_controller_state(&tracker_, &state);
		}

		ChiakiOrientationTracker tracker_;
		ChiakiAccelNewZero accel_zero_;
		ChiakiAccelNewZero real_accel_;
		uint32_t last_timestamp_us_ = 0;
		bool active_ = false;
};

} // namespace fp
