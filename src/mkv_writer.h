// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct SDL_IOStream;

namespace fp {

// --- Pieces of an H.264 / HEVC stream as a console sends it (start codes between units) ---

// The units of a sample, without their start codes
std::vector<std::pair<const uint8_t *, size_t>> split_annexb(const uint8_t *data, size_t size);
// Whether a sample holds a picture that can be decoded without the ones before it
bool annexb_has_keyframe(const uint8_t *data, size_t size, bool hevc);
// Appends the parameter sets found in a sample (with start codes) to out; false if there are none
bool annexb_extract_parameter_sets(const uint8_t *data, size_t size, bool hevc, std::vector<uint8_t> &out);
// Decoder configuration records as video files store them, built from parameter sets.
// Empty if the sets needed are missing.
std::vector<uint8_t> make_avcc(const uint8_t *parameter_sets, size_t size);
std::vector<uint8_t> make_hvcc(const uint8_t *parameter_sets, size_t size);

// Writes a Matroska (.mkv) file holding the console's video as it was received (H.264 or
// HEVC, not re-encoded) and optionally its sound (Opus). Not thread safe.
class MkvWriter
{
	public:
		struct Video
		{
			bool hevc = false;
			int width = 0;
			int height = 0;
			// Parameter sets with start codes
			std::vector<uint8_t> parameter_sets;
		};
		struct Audio
		{
			bool present = false;
			int channels = 2;
			int rate = 48000;
		};

		MkvWriter() = default;
		~MkvWriter();
		MkvWriter(const MkvWriter &) = delete;
		MkvWriter &operator=(const MkvWriter &) = delete;

		bool open(const std::string &path, const Video &video, const Audio &audio, std::string &error);
		bool is_open() const { return io_ != nullptr; }
		// One picture, with start codes. Times are milliseconds from the start of the file
		// and must not go backwards within video or within sound.
		bool write_video(const uint8_t *data, size_t size, int64_t time_ms, bool keyframe);
		bool write_audio(const uint8_t *data, size_t size, int64_t time_ms);
		// Completes the file (length, index). False if anything could not be written; what
		// made it to the disk until then can still be played.
		bool close();
		uint64_t bytes_written() const { return written_; }

	private:
		bool write(const std::vector<uint8_t> &bytes);
		bool write_block(int track, const uint8_t *data, size_t size, int64_t time_ms, bool keyframe, bool convert);
		bool flush_cluster();

		SDL_IOStream *io_ = nullptr;
		std::string path_;
		bool failed_ = false;
		bool has_audio_ = false;
		uint64_t written_ = 0;
		uint64_t segment_start_ = 0;  // file position of the segment's content
		uint64_t seek_head_pos_ = 0;
		uint64_t seek_head_size_ = 0;
		uint64_t duration_pos_ = 0;
		uint64_t info_pos_ = 0;
		uint64_t tracks_pos_ = 0;
		std::vector<uint8_t> cluster_;      // blocks of the cluster being collected
		int64_t cluster_time_ = -1;
		bool cluster_starts_with_key_ = false;
		int64_t last_time_ = 0;
		struct Cue
		{
			int64_t time_ms;
			uint64_t position; // of the cluster, from the segment's content
		};
		std::vector<Cue> cues_;
		std::vector<uint8_t> scratch_;
};

} // namespace fp
