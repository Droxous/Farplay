// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "mkv_writer.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstring>

namespace fp {

namespace {

// --- H.264 / HEVC ---

enum
{
	kH264Idr = 5,
	kH264Sps = 7,
	kH264Pps = 8,
	kHevcIrapFirst = 16,
	kHevcIrapLast = 23,
	kHevcVps = 32,
	kHevcSps = 33,
	kHevcPps = 34,
};

int nal_type(const uint8_t *nal, size_t size, bool hevc)
{
	if(size == 0)
		return -1;
	return hevc ? (nal[0] >> 1) & 0x3f : nal[0] & 0x1f;
}

// A unit's payload without the bytes that were put in to keep start codes from
// appearing inside it
std::vector<uint8_t> unescape(const uint8_t *data, size_t size)
{
	std::vector<uint8_t> out;
	out.reserve(size);
	int zeros = 0;
	for(size_t i = 0; i < size; i++)
	{
		if(zeros >= 2 && data[i] == 3)
		{
			zeros = 0;
			continue;
		}
		zeros = data[i] == 0 ? zeros + 1 : 0;
		out.push_back(data[i]);
	}
	return out;
}

class BitReader
{
	public:
		BitReader(const uint8_t *data, size_t size) : data_(data), bits_(size * 8) {}
		bool ok() const { return ok_; }
		uint32_t bits(int count)
		{
			uint32_t value = 0;
			for(int i = 0; i < count; i++)
			{
				if(pos_ >= bits_)
				{
					ok_ = false;
					return 0;
				}
				value = (value << 1) | ((data_[pos_ / 8] >> (7 - pos_ % 8)) & 1u);
				pos_++;
			}
			return value;
		}
		void skip(size_t count)
		{
			if(pos_ + count > bits_)
				ok_ = false;
			pos_ += count;
		}
		// Unsigned Exp-Golomb number
		uint32_t ue()
		{
			int zeros = 0;
			while(ok_ && bits(1) == 0)
			{
				if(++zeros > 31)
				{
					ok_ = false;
					return 0;
				}
			}
			if(!ok_)
				return 0;
			return (1u << zeros) - 1 + (zeros ? bits(zeros) : 0);
		}

	private:
		const uint8_t *data_;
		size_t bits_;
		size_t pos_ = 0;
		bool ok_ = true;
};

void put_be16(std::vector<uint8_t> &out, uint32_t v)
{
	out.push_back((uint8_t)(v >> 8));
	out.push_back((uint8_t)v);
}

void put_be32(std::vector<uint8_t> &out, uint32_t v)
{
	out.push_back((uint8_t)(v >> 24));
	out.push_back((uint8_t)(v >> 16));
	out.push_back((uint8_t)(v >> 8));
	out.push_back((uint8_t)v);
}

// --- EBML ---

void put_id(std::vector<uint8_t> &out, uint32_t id)
{
	if(id > 0xffffff)
		out.push_back((uint8_t)(id >> 24));
	if(id > 0xffff)
		out.push_back((uint8_t)(id >> 16));
	if(id > 0xff)
		out.push_back((uint8_t)(id >> 8));
	out.push_back((uint8_t)id);
}

// A size in as few bytes as it needs
void put_size(std::vector<uint8_t> &out, uint64_t size)
{
	int bytes = 1;
	while(bytes < 8 && size >= (1ull << (7 * bytes)) - 1)
		bytes++;
	for(int i = bytes - 1; i >= 0; i--)
	{
		uint8_t b = (uint8_t)(size >> (8 * i));
		if(i == bytes - 1)
			b |= (uint8_t)(0x80 >> (bytes - 1));
		out.push_back(b);
	}
}

// A size in exactly 8 bytes, for sizes filled in afterwards
void put_size8(std::vector<uint8_t> &out, uint64_t size)
{
	out.push_back(0x01);
	for(int i = 6; i >= 0; i--)
		out.push_back((uint8_t)(size >> (8 * i)));
}

void put_uint(std::vector<uint8_t> &out, uint32_t id, uint64_t value)
{
	int bytes = 1;
	while(bytes < 8 && (value >> (8 * bytes)) != 0)
		bytes++;
	put_id(out, id);
	put_size(out, (uint64_t)bytes);
	for(int i = bytes - 1; i >= 0; i--)
		out.push_back((uint8_t)(value >> (8 * i)));
}

// Always 8 bytes of value, so it can be overwritten in place
void put_uint8(std::vector<uint8_t> &out, uint32_t id, uint64_t value)
{
	put_id(out, id);
	put_size(out, 8);
	for(int i = 7; i >= 0; i--)
		out.push_back((uint8_t)(value >> (8 * i)));
}

void put_float(std::vector<uint8_t> &out, uint32_t id, double value)
{
	uint64_t raw;
	std::memcpy(&raw, &value, sizeof(raw));
	put_id(out, id);
	put_size(out, 8);
	for(int i = 7; i >= 0; i--)
		out.push_back((uint8_t)(raw >> (8 * i)));
}

void put_string(std::vector<uint8_t> &out, uint32_t id, const char *text)
{
	size_t len = std::strlen(text);
	put_id(out, id);
	put_size(out, len);
	out.insert(out.end(), text, text + len);
}

void put_binary(std::vector<uint8_t> &out, uint32_t id, const std::vector<uint8_t> &data)
{
	put_id(out, id);
	put_size(out, data.size());
	out.insert(out.end(), data.begin(), data.end());
}

void put_master(std::vector<uint8_t> &out, uint32_t id, const std::vector<uint8_t> &content)
{
	put_binary(out, id, content);
}

enum : uint32_t
{
	kEbml = 0x1A45DFA3,
	kSegment = 0x18538067,
	kSeekHead = 0x114D9B74,
	kSeek = 0x4DBB,
	kSeekId = 0x53AB,
	kSeekPosition = 0x53AC,
	kVoid = 0xEC,
	kInfo = 0x1549A966,
	kTimestampScale = 0x2AD7B1,
	kMuxingApp = 0x4D80,
	kWritingApp = 0x5741,
	kDuration = 0x4489,
	kTracks = 0x1654AE6B,
	kTrackEntry = 0xAE,
	kTrackNumber = 0xD7,
	kTrackUid = 0x73C5,
	kTrackType = 0x83,
	kFlagLacing = 0x9C,
	kCodecId = 0x86,
	kCodecPrivate = 0x63A2,
	kCodecDelay = 0x56AA,
	kSeekPreRoll = 0x56BB,
	kVideo = 0xE0,
	kPixelWidth = 0xB0,
	kPixelHeight = 0xBA,
	kAudio = 0xE1,
	kSamplingFrequency = 0xB5,
	kChannels = 0x9F,
	kCluster = 0x1F43B675,
	kTimestamp = 0xE7,
	kSimpleBlock = 0xA3,
	kCues = 0x1C53BB6B,
	kCuePoint = 0xBB,
	kCueTime = 0xB3,
	kCueTrackPositions = 0xB7,
	kCueTrack = 0xF7,
	kCueClusterPosition = 0xF1,
};

constexpr int kVideoTrack = 1;
constexpr int kAudioTrack = 2;
// Room kept at the start of the file for the table that says where things are
constexpr uint64_t kSeekHeadRoom = 96;
// A cluster is closed at the next picture after this long, and before block times run out of range
constexpr int64_t kClusterMs = 2000;
constexpr size_t kClusterBytes = 8 * 1024 * 1024;

std::vector<uint8_t> seek_entry(uint32_t id, uint64_t position)
{
	std::vector<uint8_t> id_bytes, entry;
	put_id(id_bytes, id);
	put_binary(entry, kSeekId, id_bytes);
	put_uint8(entry, kSeekPosition, position);
	std::vector<uint8_t> out;
	put_master(out, kSeek, entry);
	return out;
}

} // namespace

std::vector<std::pair<const uint8_t *, size_t>> split_annexb(const uint8_t *data, size_t size)
{
	std::vector<std::pair<const uint8_t *, size_t>> out;
	if(!data)
		return out;
	// Positions right after each 00 00 01
	size_t start = SIZE_MAX;
	size_t i = 0;
	while(i + 3 <= size)
	{
		if(data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)
		{
			if(start != SIZE_MAX)
			{
				// Zeros before a start code belong to it (00 00 00 01), not to the unit before
				size_t end = i;
				while(end > start && data[end - 1] == 0)
					end--;
				if(end > start)
					out.emplace_back(data + start, end - start);
			}
			start = i + 3;
			i += 3;
		}
		else
			i++;
	}
	if(start != SIZE_MAX && start < size)
	{
		size_t end = size;
		while(end > start && data[end - 1] == 0)
			end--;
		if(end > start)
			out.emplace_back(data + start, end - start);
	}
	return out;
}

bool annexb_has_keyframe(const uint8_t *data, size_t size, bool hevc)
{
	for(const auto &[nal, len] : split_annexb(data, size))
	{
		int type = nal_type(nal, len, hevc);
		if(hevc ? (type >= kHevcIrapFirst && type <= kHevcIrapLast) : type == kH264Idr)
			return true;
	}
	return false;
}

bool annexb_extract_parameter_sets(const uint8_t *data, size_t size, bool hevc, std::vector<uint8_t> &out)
{
	bool found = false;
	for(const auto &[nal, len] : split_annexb(data, size))
	{
		int type = nal_type(nal, len, hevc);
		bool wanted = hevc ? (type == kHevcVps || type == kHevcSps || type == kHevcPps) : (type == kH264Sps || type == kH264Pps);
		if(!wanted)
			continue;
		static const uint8_t start_code[] = {0, 0, 0, 1};
		out.insert(out.end(), start_code, start_code + 4);
		out.insert(out.end(), nal, nal + len);
		found = true;
	}
	return found;
}

std::vector<uint8_t> make_avcc(const uint8_t *parameter_sets, size_t size)
{
	std::pair<const uint8_t *, size_t> sps{nullptr, 0}, pps{nullptr, 0};
	for(const auto &unit : split_annexb(parameter_sets, size))
	{
		int type = nal_type(unit.first, unit.second, false);
		// The last of each: a console that changes its stream sends new ones
		if(type == kH264Sps)
			sps = unit;
		else if(type == kH264Pps)
			pps = unit;
	}
	std::vector<uint8_t> out;
	if(!sps.first || !pps.first || sps.second < 4 || sps.second > 0xffff || pps.second > 0xffff)
		return out;
	out.push_back(1);            // version
	out.push_back(sps.first[1]); // profile
	out.push_back(sps.first[2]); // compatibility
	out.push_back(sps.first[3]); // level
	out.push_back(0xff);         // unit lengths take 4 bytes
	out.push_back(0xe1);         // one sequence parameter set
	put_be16(out, (uint32_t)sps.second);
	out.insert(out.end(), sps.first, sps.first + sps.second);
	out.push_back(1);            // one picture parameter set
	put_be16(out, (uint32_t)pps.second);
	out.insert(out.end(), pps.first, pps.first + pps.second);
	uint8_t profile = sps.first[1];
	if(profile == 100 || profile == 110 || profile == 122 || profile == 144)
	{
		// The high profiles' records also say how the picture is sampled
		std::vector<uint8_t> rbsp = unescape(sps.first + 4, sps.second - 4);
		BitReader r(rbsp.data(), rbsp.size());
		r.ue(); // sequence parameter set id
		uint32_t chroma_format = r.ue();
		if(chroma_format == 3)
			r.skip(1);
		uint32_t bit_depth_luma_minus8 = r.ue();
		uint32_t bit_depth_chroma_minus8 = r.ue();
		if(!r.ok() || chroma_format > 3 || bit_depth_luma_minus8 > 6 || bit_depth_chroma_minus8 > 6)
		{
			chroma_format = 1;
			bit_depth_luma_minus8 = bit_depth_chroma_minus8 = 0;
		}
		out.push_back((uint8_t)(0xfc | chroma_format));
		out.push_back((uint8_t)(0xf8 | bit_depth_luma_minus8));
		out.push_back((uint8_t)(0xf8 | bit_depth_chroma_minus8));
		out.push_back(0); // no extensions
	}
	return out;
}

std::vector<uint8_t> make_hvcc(const uint8_t *parameter_sets, size_t size)
{
	std::pair<const uint8_t *, size_t> vps{nullptr, 0}, sps{nullptr, 0}, pps{nullptr, 0};
	for(const auto &unit : split_annexb(parameter_sets, size))
	{
		int type = nal_type(unit.first, unit.second, true);
		if(type == kHevcVps)
			vps = unit;
		else if(type == kHevcSps)
			sps = unit;
		else if(type == kHevcPps)
			pps = unit;
	}
	std::vector<uint8_t> out;
	if(!vps.first || !sps.first || !pps.first || sps.second < 16 || vps.second > 0xffff || sps.second > 0xffff || pps.second > 0xffff)
		return out;

	// What the record repeats from the sequence parameter set
	std::vector<uint8_t> rbsp = unescape(sps.first + 2, sps.second - 2);
	BitReader r(rbsp.data(), rbsp.size());
	r.skip(4); // video parameter set id
	uint32_t max_sub_layers_minus1 = r.bits(3);
	uint32_t temporal_id_nesting = r.bits(1);
	uint8_t profile_byte = (uint8_t)r.bits(8); // profile space, tier, profile
	uint32_t compatibility = r.bits(32);
	uint8_t constraints[6];
	for(uint8_t &c : constraints)
		c = (uint8_t)r.bits(8);
	uint8_t level = (uint8_t)r.bits(8);
	bool sub_profile[8] = {}, sub_level[8] = {};
	for(uint32_t i = 0; i < max_sub_layers_minus1; i++)
	{
		sub_profile[i] = r.bits(1) != 0;
		sub_level[i] = r.bits(1) != 0;
	}
	if(max_sub_layers_minus1 > 0)
		r.skip(2 * (8 - max_sub_layers_minus1));
	for(uint32_t i = 0; i < max_sub_layers_minus1; i++)
	{
		if(sub_profile[i])
			r.skip(88);
		if(sub_level[i])
			r.skip(8);
	}
	r.ue(); // sequence parameter set id
	uint32_t chroma_format = r.ue();
	if(chroma_format == 3)
		r.skip(1);
	r.ue(); // width
	r.ue(); // height
	if(r.bits(1)) // conformance window
	{
		r.ue();
		r.ue();
		r.ue();
		r.ue();
	}
	uint32_t bit_depth_luma_minus8 = r.ue();
	uint32_t bit_depth_chroma_minus8 = r.ue();
	if(!r.ok() || chroma_format > 3 || bit_depth_luma_minus8 > 8 || bit_depth_chroma_minus8 > 8)
	{
		// Players read these from the parameter sets themselves; the usual values do for the record
		chroma_format = 1;
		bit_depth_luma_minus8 = bit_depth_chroma_minus8 = 0;
	}

	out.push_back(1); // version
	out.push_back(profile_byte);
	put_be32(out, compatibility);
	out.insert(out.end(), constraints, constraints + 6);
	out.push_back(level);
	put_be16(out, 0xf000); // no minimum spatial segmentation
	out.push_back(0xfc);   // parallelism: unknown
	out.push_back((uint8_t)(0xfc | chroma_format));
	out.push_back((uint8_t)(0xf8 | bit_depth_luma_minus8));
	out.push_back((uint8_t)(0xf8 | bit_depth_chroma_minus8));
	put_be16(out, 0); // average frame rate: unspecified
	// frame rate not constant (2 bits), temporal layers, nesting, unit lengths take 4 bytes
	out.push_back((uint8_t)((((max_sub_layers_minus1 + 1) & 7) << 3) | (temporal_id_nesting << 2) | 3));
	out.push_back(3); // three lists follow
	const struct { int type; std::pair<const uint8_t *, size_t> unit; } lists[] = {{kHevcVps, vps}, {kHevcSps, sps}, {kHevcPps, pps}};
	for(const auto &list : lists)
	{
		out.push_back((uint8_t)(0x80 | list.type)); // complete
		put_be16(out, 1);
		put_be16(out, (uint32_t)list.unit.second);
		out.insert(out.end(), list.unit.first, list.unit.first + list.unit.second);
	}
	return out;
}

MkvWriter::~MkvWriter()
{
	close();
}

bool MkvWriter::write(const std::vector<uint8_t> &bytes)
{
	if(!io_ || failed_)
		return false;
	if(!bytes.empty() && SDL_WriteIO(io_, bytes.data(), bytes.size()) != bytes.size())
	{
		failed_ = true;
		return false;
	}
	written_ += bytes.size();
	return true;
}

bool MkvWriter::open(const std::string &path, const Video &video, const Audio &audio, std::string &error)
{
	close();
	std::vector<uint8_t> codec_private = video.hevc
		? make_hvcc(video.parameter_sets.data(), video.parameter_sets.size())
		: make_avcc(video.parameter_sets.data(), video.parameter_sets.size());
	if(codec_private.empty())
	{
		error = "the video's format isn't known yet";
		return false;
	}
	io_ = SDL_IOFromFile(path.c_str(), "wb");
	if(!io_)
	{
		error = SDL_GetError();
		return false;
	}
	path_ = path;
	failed_ = false;
	written_ = 0;
	has_audio_ = audio.present;
	cluster_.clear();
	cluster_time_ = -1;
	last_time_ = 0;
	cues_.clear();

	std::vector<uint8_t> head, content;
	put_uint(content, 0x4286, 1); // EBML version
	put_uint(content, 0x42F7, 1); // version needed to read
	put_uint(content, 0x42F2, 4); // longest id
	put_uint(content, 0x42F3, 8); // longest size
	put_string(content, 0x4282, "matroska");
	put_uint(content, 0x4287, 4); // Matroska version
	put_uint(content, 0x4285, 2); // version needed to read
	put_master(head, kEbml, content);

	// The segment's size is filled in when the file is complete. Until then it says
	// "unknown", which players accept: a recording cut short by a crash still plays.
	put_id(head, kSegment);
	head.insert(head.end(), {0x01, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff});
	segment_start_ = head.size();

	// Room for the table of contents
	seek_head_pos_ = head.size();
	seek_head_size_ = kSeekHeadRoom;
	put_id(head, kVoid);
	put_size8(head, kSeekHeadRoom - 9);
	head.resize(head.size() + (size_t)(kSeekHeadRoom - 9), 0);

	info_pos_ = head.size();
	content.clear();
	put_uint(content, kTimestampScale, 1000000); // times are in milliseconds
	put_string(content, kMuxingApp, "Farplay");
	put_string(content, kWritingApp, "Farplay");
	size_t duration_at = content.size();
	put_float(content, kDuration, 0.0);
	size_t before = head.size();
	put_master(head, kInfo, content);
	// id (2 bytes) and size (1 byte) of the duration come before its value
	duration_pos_ = before + (head.size() - before - content.size()) + duration_at + 3;

	tracks_pos_ = head.size();
	std::vector<uint8_t> tracks, entry, sub;
	put_uint(entry, kTrackNumber, kVideoTrack);
	put_uint(entry, kTrackUid, 1);
	put_uint(entry, kTrackType, 1);
	put_uint(entry, kFlagLacing, 0);
	put_string(entry, kCodecId, video.hevc ? "V_MPEGH/ISO/HEVC" : "V_MPEG4/ISO/AVC");
	put_binary(entry, kCodecPrivate, codec_private);
	put_uint(sub, kPixelWidth, (uint64_t)std::max(1, video.width));
	put_uint(sub, kPixelHeight, (uint64_t)std::max(1, video.height));
	put_master(entry, kVideo, sub);
	put_master(tracks, kTrackEntry, entry);
	if(audio.present)
	{
		entry.clear();
		sub.clear();
		// The header an Opus stream starts with
		std::vector<uint8_t> opus_head = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, (uint8_t)audio.channels, 0, 0};
		for(int i = 0; i < 4; i++)
			opus_head.push_back((uint8_t)((uint32_t)audio.rate >> (8 * i)));
		opus_head.insert(opus_head.end(), {0, 0, 0}); // no gain, plain mono or stereo
		put_uint(entry, kTrackNumber, kAudioTrack);
		put_uint(entry, kTrackUid, 2);
		put_uint(entry, kTrackType, 2);
		put_uint(entry, kFlagLacing, 0);
		put_string(entry, kCodecId, "A_OPUS");
		put_binary(entry, kCodecPrivate, opus_head);
		put_uint(entry, kCodecDelay, 0);
		put_uint(entry, kSeekPreRoll, 80000000); // 80 ms, as Opus asks for
		put_float(sub, kSamplingFrequency, (double)audio.rate);
		put_uint(sub, kChannels, (uint64_t)audio.channels);
		put_master(entry, kAudio, sub);
		put_master(tracks, kTrackEntry, entry);
	}
	put_master(head, kTracks, tracks);

	if(!write(head))
	{
		error = SDL_GetError();
		SDL_CloseIO(io_);
		io_ = nullptr;
		return false;
	}
	return true;
}

bool MkvWriter::flush_cluster()
{
	if(cluster_.empty() || cluster_time_ < 0)
		return true;
	std::vector<uint8_t> out;
	std::vector<uint8_t> time;
	put_uint(time, kTimestamp, (uint64_t)cluster_time_);
	put_id(out, kCluster);
	put_size(out, time.size() + cluster_.size());
	out.insert(out.end(), time.begin(), time.end());
	if(cluster_starts_with_key_)
		cues_.push_back({cluster_time_, written_ - segment_start_});
	out.insert(out.end(), cluster_.begin(), cluster_.end());
	bool ok = write(out);
	cluster_.clear();
	cluster_time_ = -1;
	cluster_starts_with_key_ = false;
	return ok;
}

bool MkvWriter::write_block(int track, const uint8_t *data, size_t size, int64_t time_ms, bool keyframe, bool convert)
{
	if(!io_ || failed_ || !data || size == 0)
		return false;
	time_ms = std::max<int64_t>(0, time_ms);
	last_time_ = std::max(last_time_, time_ms);

	const uint8_t *payload = data;
	size_t payload_size = size;
	if(convert)
	{
		// Start codes become lengths
		scratch_.clear();
		for(const auto &[nal, len] : split_annexb(data, size))
		{
			put_be32(scratch_, (uint32_t)len);
			scratch_.insert(scratch_.end(), nal, nal + len);
		}
		if(scratch_.empty())
			return true; // nothing a player could use
		payload = scratch_.data();
		payload_size = scratch_.size();
	}

	bool video = track == kVideoTrack;
	// A new cluster at every picture that stands by itself (so players can jump there),
	// and before the current one gets long
	if(cluster_time_ >= 0 && ((video && keyframe) || time_ms - cluster_time_ >= kClusterMs
		|| time_ms - cluster_time_ < -kClusterMs || cluster_.size() >= kClusterBytes))
	{
		if(!flush_cluster())
			return false;
	}
	if(cluster_time_ < 0)
	{
		cluster_time_ = time_ms;
		cluster_starts_with_key_ = video && keyframe;
	}
	put_id(cluster_, kSimpleBlock);
	put_size(cluster_, payload_size + 4);
	cluster_.push_back((uint8_t)(0x80 | track));
	int64_t relative = time_ms - cluster_time_;
	cluster_.push_back((uint8_t)(relative >> 8));
	cluster_.push_back((uint8_t)relative);
	cluster_.push_back(keyframe ? 0x80 : 0x00);
	cluster_.insert(cluster_.end(), payload, payload + payload_size);
	return true;
}

bool MkvWriter::write_video(const uint8_t *data, size_t size, int64_t time_ms, bool keyframe)
{
	return write_block(kVideoTrack, data, size, time_ms, keyframe, true);
}

bool MkvWriter::write_audio(const uint8_t *data, size_t size, int64_t time_ms)
{
	if(!has_audio_)
		return false;
	return write_block(kAudioTrack, data, size, time_ms, true, false);
}

bool MkvWriter::close()
{
	if(!io_)
		return false;
	bool ok = flush_cluster();

	uint64_t cues_pos = written_;
	if(ok && !cues_.empty())
	{
		std::vector<uint8_t> cues, point, positions, out;
		for(const Cue &cue : cues_)
		{
			point.clear();
			positions.clear();
			put_uint(point, kCueTime, (uint64_t)cue.time_ms);
			put_uint(positions, kCueTrack, kVideoTrack);
			put_uint(positions, kCueClusterPosition, cue.position);
			put_master(point, kCueTrackPositions, positions);
			put_master(cues, kCuePoint, point);
		}
		put_master(out, kCues, cues);
		ok = write(out);
	}
	uint64_t end = written_;
	bool complete = ok && !failed_;
	if(complete && !SDL_FlushIO(io_))
		complete = false;
	if(!complete)
	{
		// The disk is full, usually. Length and duration go where there is room for them
		// already, so the part that was written becomes an ordinary file all the same.
		SDL_CloseIO(io_);
		io_ = SDL_IOFromFile(path_.c_str(), "r+b");
		Sint64 size = io_ ? SDL_GetIOSize(io_) : -1;
		if(size < (Sint64)segment_start_)
		{
			if(io_)
				SDL_CloseIO(io_);
			io_ = nullptr;
			return false;
		}
		end = std::min(end, (uint64_t)size);
		cues_.clear();
	}
	ok = true;

	auto patch = [&](uint64_t position, const std::vector<uint8_t> &bytes) {
		if(SDL_SeekIO(io_, (Sint64)position, SDL_IO_SEEK_SET) < 0 || SDL_WriteIO(io_, bytes.data(), bytes.size()) != bytes.size())
			ok = false;
	};
	{
		std::vector<uint8_t> bytes;
		put_size8(bytes, end - segment_start_);
		patch(segment_start_ - 8, bytes);

		bytes.clear();
		double duration = (double)last_time_;
		uint64_t raw;
		std::memcpy(&raw, &duration, sizeof(raw));
		for(int i = 7; i >= 0; i--)
			bytes.push_back((uint8_t)(raw >> (8 * i)));
		patch(duration_pos_, bytes);

		// The table of contents, and what is left of its room marked as unused
		std::vector<uint8_t> seeks, seek_head;
		auto add = [&](uint32_t id, uint64_t position) {
			std::vector<uint8_t> entry = seek_entry(id, position - segment_start_);
			seeks.insert(seeks.end(), entry.begin(), entry.end());
		};
		add(kInfo, info_pos_);
		add(kTracks, tracks_pos_);
		if(!cues_.empty())
			add(kCues, cues_pos);
		put_master(seek_head, kSeekHead, seeks);
		if(seek_head.size() + 9 <= seek_head_size_)
		{
			uint64_t rest = seek_head_size_ - seek_head.size();
			put_id(seek_head, kVoid);
			put_size8(seek_head, rest - 9);
			patch(seek_head_pos_, seek_head);
		}
	}
	if(!SDL_CloseIO(io_))
		ok = false;
	io_ = nullptr;
	return ok && complete;
}

} // namespace fp
