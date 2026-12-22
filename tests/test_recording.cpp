// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// The video file writer and the recorder that feeds it. The files are read back with a
// small Matroska reader written for the purpose.

#include "test.h"

#include "mkv_writer.h"
#include "recorder.h"
#include "util.h"
#include "video_decoder.h"

#include <SDL3/SDL.h>

extern "C" {
#include <libavutil/frame.h>
}

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#ifdef __linux__
#include <csignal>
#include <sys/resource.h>
#endif

using namespace fp;

// In test_video.cpp. Empty if this FFmpeg has no software encoder for the format.
std::vector<std::vector<uint8_t>> encode_test_stream(bool hevc, int count, bool separate_header);

namespace {

typedef std::vector<uint8_t> Bytes;

// --- A reader for what the writer writes ---

struct Element
{
	uint32_t id = 0;
	uint64_t size = 0;
	size_t pos = 0;     // of the element
	size_t content = 0; // of its content
};

bool read_element(const Bytes &file, size_t pos, size_t end, Element &out)
{
	if(pos >= end)
		return false;
	int id_len = 1;
	while(id_len <= 4 && !(file[pos] & (0x80 >> (id_len - 1))))
		id_len++;
	if(id_len > 4 || pos + (size_t)id_len >= end)
		return false;
	out.id = 0;
	for(int i = 0; i < id_len; i++)
		out.id = (out.id << 8) | file[pos + (size_t)i];
	size_t p = pos + (size_t)id_len;
	int size_len = 1;
	while(size_len <= 8 && !(file[p] & (0x80 >> (size_len - 1))))
		size_len++;
	if(size_len > 8 || p + (size_t)size_len > end)
		return false;
	out.size = file[p] & (0xffu >> size_len);
	for(int i = 1; i < size_len; i++)
		out.size = (out.size << 8) | file[p + (size_t)i];
	out.pos = pos;
	out.content = p + (size_t)size_len;
	return out.content + out.size <= end;
}

std::vector<Element> children(const Bytes &file, const Element &parent)
{
	std::vector<Element> out;
	size_t pos = parent.content, end = parent.content + (size_t)parent.size;
	Element e;
	while(pos < end && read_element(file, pos, end, e))
	{
		out.push_back(e);
		pos = e.content + (size_t)e.size;
	}
	if(pos != end)
		out.clear(); // doesn't add up: let the test fail on the missing elements
	return out;
}

const Element *find(const std::vector<Element> &list, uint32_t id)
{
	for(const Element &e : list)
		if(e.id == id)
			return &e;
	return nullptr;
}

uint64_t as_uint(const Bytes &file, const Element &e)
{
	uint64_t v = 0;
	for(uint64_t i = 0; i < e.size; i++)
		v = (v << 8) | file[e.content + (size_t)i];
	return v;
}

double as_float(const Bytes &file, const Element &e)
{
	uint64_t raw = as_uint(file, e);
	double v;
	std::memcpy(&v, &raw, sizeof(v));
	return v;
}

std::string as_string(const Bytes &file, const Element &e)
{
	return std::string((const char *)file.data() + e.content, (size_t)e.size);
}

struct Block
{
	int track = 0;
	int64_t time_ms = 0;
	bool key = false;
	Bytes data;
};

struct ParsedFile
{
	bool ok = false;
	std::string doc_type;
	double duration_ms = -1;
	std::map<int, std::string> codec;          // by track
	std::map<int, Bytes> codec_private;
	int width = 0, height = 0, channels = 0;
	double rate = 0;
	std::vector<int64_t> cluster_times;
	std::vector<size_t> cluster_positions;     // from the start of the segment's content
	std::vector<Block> blocks;
	std::vector<std::pair<int64_t, size_t>> cues; // time, cluster position
	std::map<uint32_t, size_t> seek;              // element id -> position
	std::map<uint32_t, size_t> actual;            // where those elements really are
};

Bytes read_file(const std::string &path)
{
	Bytes out;
	size_t size = 0;
	void *data = SDL_LoadFile(path.c_str(), &size);
	if(data)
	{
		out.assign((uint8_t *)data, (uint8_t *)data + size);
		SDL_free(data);
	}
	return out;
}

ParsedFile parse(const Bytes &file)
{
	ParsedFile out;
	Element head, segment;
	if(!read_element(file, 0, file.size(), head) || head.id != 0x1A45DFA3)
		return out;
	const std::vector<Element> head_parts = children(file, head);
	if(const Element *e = find(head_parts, 0x4282))
		out.doc_type = as_string(file, *e);
	if(!read_element(file, head.content + (size_t)head.size, file.size(), segment) || segment.id != 0x18538067)
		return out;
	// The segment runs to the end of the file, exactly
	if(segment.content + segment.size != file.size())
		return out;
	std::vector<Element> top = children(file, segment);
	if(top.empty())
		return out;
	for(const Element &e : top)
	{
		size_t position = e.pos - segment.content;
		if(e.id == 0x114D9B74) // seek head
		{
			for(const Element &seek : children(file, e))
			{
				auto parts = children(file, seek);
				const Element *id = find(parts, 0x53AB), *where = find(parts, 0x53AC);
				if(!id || !where)
					return out;
				out.seek[(uint32_t)as_uint(file, *id)] = (size_t)as_uint(file, *where);
			}
		}
		else if(e.id == 0x1549A966) // info
		{
			out.actual[e.id] = position;
			auto parts = children(file, e);
			const Element *scale = find(parts, 0x2AD7B1), *duration = find(parts, 0x4489);
			if(!scale || as_uint(file, *scale) != 1000000 || !duration)
				return out;
			out.duration_ms = as_float(file, *duration);
		}
		else if(e.id == 0x1654AE6B) // tracks
		{
			out.actual[e.id] = position;
			for(const Element &entry : children(file, e))
			{
				auto parts = children(file, entry);
				const Element *number = find(parts, 0xD7), *codec = find(parts, 0x86), *priv = find(parts, 0x63A2);
				if(!number || !codec || !priv)
					return out;
				int track = (int)as_uint(file, *number);
				out.codec[track] = as_string(file, *codec);
				out.codec_private[track].assign(file.begin() + (ptrdiff_t)priv->content, file.begin() + (ptrdiff_t)(priv->content + priv->size));
				if(const Element *video = find(parts, 0xE0))
				{
					auto v = children(file, *video);
					if(const Element *w = find(v, 0xB0))
						out.width = (int)as_uint(file, *w);
					if(const Element *h = find(v, 0xBA))
						out.height = (int)as_uint(file, *h);
				}
				if(const Element *audio = find(parts, 0xE1))
				{
					auto a = children(file, *audio);
					if(const Element *r = find(a, 0xB5))
						out.rate = as_float(file, *r);
					if(const Element *c = find(a, 0x9F))
						out.channels = (int)as_uint(file, *c);
				}
			}
		}
		else if(e.id == 0x1F43B675) // cluster
		{
			auto parts = children(file, e);
			if(parts.empty() || parts[0].id != 0xE7)
				return out;
			int64_t cluster_time = (int64_t)as_uint(file, parts[0]);
			out.cluster_times.push_back(cluster_time);
			out.cluster_positions.push_back(position);
			for(size_t i = 1; i < parts.size(); i++)
			{
				if(parts[i].id != 0xA3 || parts[i].size < 5)
					return out;
				const uint8_t *b = file.data() + parts[i].content;
				Block block;
				block.track = b[0] & 0x7f;
				block.time_ms = cluster_time + (int16_t)((b[1] << 8) | b[2]);
				block.key = (b[3] & 0x80) != 0;
				block.data.assign(b + 4, b + parts[i].size);
				out.blocks.push_back(std::move(block));
			}
		}
		else if(e.id == 0x1C53BB6B) // cues
		{
			out.actual[e.id] = position;
			for(const Element &point : children(file, e))
			{
				auto parts = children(file, point);
				const Element *time = find(parts, 0xB3), *positions = find(parts, 0xB7);
				if(!time || !positions)
					return out;
				const auto inner = children(file, *positions);
				const Element *where = find(inner, 0xF1), *track = find(inner, 0xF7);
				if(!where || !track || as_uint(file, *track) != 1)
					return out;
				out.cues.emplace_back((int64_t)as_uint(file, *time), (size_t)as_uint(file, *where));
			}
		}
		else if(e.id != 0xEC) // unused room
			return out;
	}
	out.ok = true;
	return out;
}

// Length-prefixed units back to the form with start codes
Bytes to_annexb(const Bytes &sample)
{
	Bytes out;
	size_t pos = 0;
	while(pos + 4 <= sample.size())
	{
		size_t len = ((size_t)sample[pos] << 24) | ((size_t)sample[pos + 1] << 16) | ((size_t)sample[pos + 2] << 8) | sample[pos + 3];
		pos += 4;
		if(pos + len > sample.size())
			return Bytes();
		out.insert(out.end(), {0, 0, 0, 1});
		out.insert(out.end(), sample.begin() + (ptrdiff_t)pos, sample.begin() + (ptrdiff_t)(pos + len));
		pos += len;
	}
	return pos == sample.size() ? out : Bytes();
}

// --- Things to record ---

// Parameter sets of a real 1920x1080 stream in the High profile
const Bytes kSps = {0x67, 0x64, 0x00, 0x28, 0xac, 0xd9, 0x40, 0x78, 0x02, 0x27, 0xe5, 0xc0, 0x44, 0x00, 0x00, 0x03,
	0x00, 0x04, 0x00, 0x00, 0x03, 0x00, 0xf0, 0x3c, 0x60, 0xc6, 0x58};
const Bytes kPps = {0x68, 0xeb, 0xe3, 0xcb, 0x22, 0xc0};
// The same for HEVC, Main profile, level 4
const Bytes kHevcVps = {0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03,
	0x00, 0x00, 0x03, 0x00, 0x78, 0x95, 0x98, 0x09};
const Bytes kHevcSps = {0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03,
	0x00, 0x78, 0xa0, 0x03, 0xc0, 0x80, 0x10, 0xe5, 0x96, 0x56, 0x69, 0x24, 0xca, 0xe0, 0x10, 0x00,
	0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x01, 0xe0, 0x80};
const Bytes kHevcPps = {0x44, 0x01, 0xc1, 0x72, 0xb4, 0x62, 0x40};

void add_unit(Bytes &out, const Bytes &unit, bool short_code = false)
{
	if(!short_code)
		out.push_back(0);
	out.insert(out.end(), {0, 0, 1});
	out.insert(out.end(), unit.begin(), unit.end());
}

Bytes h264_sets()
{
	Bytes out;
	add_unit(out, kSps);
	add_unit(out, kPps);
	return out;
}

// A picture that isn't one, but has the right kind of unit around it
Bytes h264_picture(bool key, uint8_t fill, size_t size = 200)
{
	Bytes unit(size, fill);
	unit[0] = key ? 0x65 : 0x41;
	// The start of the slice's header: at the picture's first block, and of which kind
	unit[1] = key ? 0x88 : 0x98; // I, or P
	Bytes out;
	add_unit(out, {0x09, 0xf0}); // the delimiter a console puts first
	add_unit(out, unit);
	return out;
}

// What a made-up picture is filled with so it can be told from the others. Never zero:
// zeros at the end of a unit belong to the start code after it.
uint8_t picture_mark(int number)
{
	return (uint8_t)(number % 250 + 1);
}

// 10 ms of sound in the format the console uses (CELT, full band, stereo, one frame)
const Bytes kOpusPacket = {0xf4, 0xff, 0xfe};

std::string temp_file(const char *name)
{
	return pref_path() + name;
}

} // namespace

TEST(stream_units)
{
	Bytes data;
	add_unit(data, {0x09, 0xf0});
	add_unit(data, kSps, true);
	add_unit(data, {0x68, 0x01, 0x00, 0x00}); // ends in zeros, which belong to what follows
	add_unit(data, {0x65, 0x88, 0x84});
	auto units = split_annexb(data.data(), data.size());
	CHECK_EQ(units.size(), (size_t)4);
	CHECK_EQ(units[0].second, (size_t)2);
	CHECK_EQ(units[1].second, kSps.size());
	CHECK(std::memcmp(units[1].first, kSps.data(), kSps.size()) == 0);
	CHECK_EQ(units[2].second, (size_t)2);
	CHECK_EQ(units[3].second, (size_t)3);
	CHECK_EQ((int)units[3].first[0], 0x65);
	CHECK(split_annexb(nullptr, 0).empty());
	const uint8_t junk[] = {1, 2, 3, 4, 5, 0, 0};
	CHECK(split_annexb(junk, sizeof(junk)).empty());
	const uint8_t only_code[] = {0, 0, 1};
	CHECK(split_annexb(only_code, sizeof(only_code)).empty());

	CHECK(annexb_has_keyframe(data.data(), data.size(), false));
	Bytes plain = h264_picture(false, 0x11);
	CHECK(!annexb_has_keyframe(plain.data(), plain.size(), false));
	Bytes hevc;
	add_unit(hevc, {0x46, 0x01, 0x50});       // delimiter
	add_unit(hevc, {0x02, 0x01, 0xd0, 0x10}); // an ordinary picture
	CHECK(!annexb_has_keyframe(hevc.data(), hevc.size(), true));
	add_unit(hevc, {0x26, 0x01, 0xaf, 0x08}); // IDR
	CHECK(annexb_has_keyframe(hevc.data(), hevc.size(), true));
	Bytes cra;
	add_unit(cra, {0x2a, 0x01, 0xaf});
	CHECK(annexb_has_keyframe(cra.data(), cra.size(), true));

	Bytes sets;
	CHECK(annexb_extract_parameter_sets(data.data(), data.size(), false, sets));
	auto found = split_annexb(sets.data(), sets.size());
	CHECK_EQ(found.size(), (size_t)2);
	CHECK_EQ((int)(found[0].first[0] & 0x1f), 7);
	CHECK_EQ((int)(found[1].first[0] & 0x1f), 8);
	sets.clear();
	CHECK(!annexb_extract_parameter_sets(plain.data(), plain.size(), false, sets));
	CHECK(sets.empty());
}

TEST(decoder_configuration_records)
{
	Bytes sets = h264_sets();
	Bytes avcc = make_avcc(sets.data(), sets.size());
	Bytes expected = {1, 0x64, 0x00, 0x28, 0xff, 0xe1, 0x00, (uint8_t)kSps.size()};
	expected.insert(expected.end(), kSps.begin(), kSps.end());
	expected.insert(expected.end(), {1, 0x00, (uint8_t)kPps.size()});
	expected.insert(expected.end(), kPps.begin(), kPps.end());
	expected.insert(expected.end(), {0xfd, 0xf8, 0xf8, 0x00}); // 4:2:0, 8 bits
	CHECK(avcc == expected);
	// Baseline and Main have no extension
	Bytes main_sets;
	add_unit(main_sets, {0x67, 0x4d, 0x40, 0x1f, 0x96, 0x54, 0x05, 0x01, 0xed, 0x80});
	add_unit(main_sets, kPps);
	Bytes main_avcc = make_avcc(main_sets.data(), main_sets.size());
	CHECK_EQ(main_avcc.size(), (size_t)(8 + 10 + 3 + kPps.size()));
	CHECK_EQ((int)main_avcc[1], 0x4d);
	// Not enough to go on
	Bytes only_sps;
	add_unit(only_sps, kSps);
	CHECK(make_avcc(only_sps.data(), only_sps.size()).empty());
	CHECK(make_avcc(nullptr, 0).empty());
	CHECK(make_hvcc(sets.data(), sets.size()).empty());

	Bytes hevc;
	add_unit(hevc, kHevcVps);
	add_unit(hevc, kHevcSps);
	add_unit(hevc, kHevcPps);
	Bytes hvcc = make_hvcc(hevc.data(), hevc.size());
	Bytes head = {1, 0x01, 0x60, 0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78,
		0xf0, 0x00, 0xfc, 0xfd, 0xf8, 0xf8, 0x00, 0x00, 0x0f, 3};
	CHECK(hvcc.size() > head.size());
	CHECK(Bytes(hvcc.begin(), hvcc.begin() + (ptrdiff_t)std::min(head.size(), hvcc.size())) == head);
	// Then the three sets, each as a list of one
	size_t pos = head.size();
	const Bytes *lists[] = {&kHevcVps, &kHevcSps, &kHevcPps};
	const uint8_t types[] = {0xa0, 0xa1, 0xa2};
	for(int i = 0; i < 3; i++)
	{
		CHECK(pos + 5 + lists[i]->size() <= hvcc.size());
		if(pos + 5 + lists[i]->size() > hvcc.size())
			return;
		CHECK_EQ((int)hvcc[pos], (int)types[i]);
		CHECK_EQ((int)hvcc[pos + 2], 1);
		CHECK_EQ((size_t)((hvcc[pos + 3] << 8) | hvcc[pos + 4]), lists[i]->size());
		CHECK(std::memcmp(hvcc.data() + pos + 5, lists[i]->data(), lists[i]->size()) == 0);
		pos += 5 + lists[i]->size();
	}
	CHECK_EQ(pos, hvcc.size());
	// Cut short: no record rather than a wrong one or a crash
	for(size_t cut = 0; cut < hevc.size(); cut += 3)
		make_hvcc(hevc.data(), cut);
	Bytes no_pps;
	add_unit(no_pps, kHevcVps);
	add_unit(no_pps, kHevcSps);
	CHECK(make_hvcc(no_pps.data(), no_pps.size()).empty());
}

TEST(video_file_structure)
{
	std::string path = temp_file("farplay-test-structure.mkv");
	MkvWriter writer;
	MkvWriter::Video video;
	video.width = 1920;
	video.height = 1080;
	MkvWriter::Audio audio;
	audio.present = true;
	std::string error;
	// Without parameter sets there is nothing to say about the video
	CHECK(!writer.open(path, video, audio, error));
	CHECK(!error.empty());
	CHECK(!writer.is_open());
	video.parameter_sets = h264_sets();
	CHECK(writer.open(path, video, audio, error));
	CHECK(writer.is_open());

	// Five seconds at 50 pictures a second, a full picture every 1.5 s, sound every 10 ms
	int pictures = 0, keys = 0, sounds = 0;
	size_t biggest = 0;
	for(int t = 0; t < 5000; t += 10)
	{
		if(t % 20 == 0)
		{
			bool key = t % 1500 == 0;
			Bytes picture = h264_picture(key, (uint8_t)(pictures + 1), key ? 3000 : 150 + (size_t)(pictures % 7) * 40);
			biggest = std::max(biggest, picture.size());
			CHECK(writer.write_video(picture.data(), picture.size(), t, key));
			pictures++;
			keys += key ? 1 : 0;
		}
		CHECK(writer.write_audio(kOpusPacket.data(), kOpusPacket.size(), t + 3));
		sounds++;
	}
	CHECK(writer.close());
	CHECK(!writer.is_open());
	CHECK(!writer.close());

	Bytes file = read_file(path);
	CHECK_EQ((uint64_t)file.size(), writer.bytes_written());
	ParsedFile parsed = parse(file);
	CHECK(parsed.ok);
	if(!parsed.ok)
		return;
	CHECK_EQ(parsed.doc_type, std::string("matroska"));
	CHECK_EQ(parsed.codec[1], std::string("V_MPEG4/ISO/AVC"));
	CHECK_EQ(parsed.codec[2], std::string("A_OPUS"));
	Bytes sets = h264_sets();
	CHECK(parsed.codec_private[1] == make_avcc(sets.data(), sets.size()));
	CHECK_EQ(parsed.codec_private[2].size(), (size_t)19);
	CHECK(std::memcmp(parsed.codec_private[2].data(), "OpusHead", 8) == 0);
	CHECK_EQ((int)parsed.codec_private[2][9], 2);
	CHECK_EQ(parsed.width, 1920);
	CHECK_EQ(parsed.height, 1080);
	CHECK_EQ(parsed.channels, 2);
	CHECK_NEAR(parsed.rate, 48000.0, 0.01);
	CHECK_NEAR(parsed.duration_ms, 4993.0, 0.01);
	// The table at the start says where everything is
	CHECK_EQ(parsed.seek.size(), (size_t)3);
	for(const auto &[id, position] : parsed.seek)
	{
		CHECK(parsed.actual.count(id) == 1);
		CHECK_EQ(parsed.actual[id], position);
	}

	// Every picture and every sound is there, in order, with its time
	int found_pictures = 0, found_keys = 0, found_sounds = 0;
	int64_t last_video = -1, last_audio = -1;
	for(const Block &b : parsed.blocks)
	{
		if(b.track == 1)
		{
			CHECK_EQ(b.time_ms, (int64_t)found_pictures * 20);
			CHECK(b.time_ms > last_video);
			last_video = b.time_ms;
			CHECK_EQ(b.key, b.time_ms % 1500 == 0);
			// Start codes became lengths: the delimiter (2 bytes), then the picture
			Bytes back = to_annexb(b.data);
			auto units = split_annexb(back.data(), back.size());
			CHECK_EQ(units.size(), (size_t)2);
			if(units.size() == 2)
			{
				CHECK_EQ(units[0].second, (size_t)2);
				CHECK_EQ((int)units[1].first[0], b.key ? 0x65 : 0x41);
				CHECK_EQ((int)units[1].first[2], (int)(uint8_t)(found_pictures + 1));
				CHECK_EQ(units[1].second, b.key ? (size_t)3000 : 150 + (size_t)(found_pictures % 7) * 40);
			}
			found_pictures++;
			found_keys += b.key ? 1 : 0;
		}
		else
		{
			CHECK_EQ(b.track, 2);
			CHECK_EQ(b.time_ms, (int64_t)found_sounds * 10 + 3);
			CHECK(b.time_ms > last_audio);
			last_audio = b.time_ms;
			CHECK(b.key);
			CHECK(b.data == kOpusPacket);
			found_sounds++;
		}
	}
	CHECK_EQ(found_pictures, pictures);
	CHECK_EQ(found_keys, keys);
	CHECK_EQ(found_sounds, sounds);
	CHECK_EQ(keys, 4);

	// A new cluster at every full picture and at least every two seconds; the index names the former
	CHECK(parsed.cluster_times.size() >= 4);
	for(size_t i = 1; i < parsed.cluster_times.size(); i++)
	{
		CHECK(parsed.cluster_times[i] > parsed.cluster_times[i - 1]);
		CHECK(parsed.cluster_times[i] - parsed.cluster_times[i - 1] <= 2000);
	}
	CHECK_EQ(parsed.cues.size(), (size_t)4);
	for(size_t i = 0; i < parsed.cues.size(); i++)
	{
		CHECK_EQ(parsed.cues[i].first, (int64_t)i * 1500);
		bool points_at_cluster = false;
		for(size_t c = 0; c < parsed.cluster_times.size(); c++)
			if(parsed.cluster_positions[c] == parsed.cues[i].second && parsed.cluster_times[c] == parsed.cues[i].first)
				points_at_cluster = true;
		CHECK(points_at_cluster);
	}
	SDL_RemovePath(path.c_str());

	// Somewhere that can't be written: an error, no crash
	MkvWriter nowhere;
	CHECK(!nowhere.open(temp_file("no-such-folder/x/y.mkv"), video, audio, error));
	CHECK(!nowhere.write_video(sets.data(), sets.size(), 0, true));
	CHECK(!nowhere.close());
}

TEST(video_file_long_gaps_and_no_sound)
{
	// Times far apart (a stream that stalled) must not overflow a block's 16-bit time,
	// and a file without a sound track has none
	std::string path = temp_file("farplay-test-gaps.mkv");
	MkvWriter writer;
	MkvWriter::Video video;
	video.hevc = true;
	video.width = 1280;
	video.height = 720;
	add_unit(video.parameter_sets, kHevcVps);
	add_unit(video.parameter_sets, kHevcSps);
	add_unit(video.parameter_sets, kHevcPps);
	std::string error;
	CHECK(writer.open(path, video, MkvWriter::Audio(), error));
	const int64_t times[] = {0, 16, 33, 40000, 40016, 75000, 75001, 200000};
	Bytes picture;
	add_unit(picture, {0x26, 0x01, 0xaf, 0x08, 0x40});
	Bytes ordinary;
	add_unit(ordinary, {0x02, 0x01, 0xd0, 0x10, 0x20});
	for(size_t i = 0; i < sizeof(times) / sizeof(times[0]); i++)
		CHECK(writer.write_video(i == 0 ? picture.data() : ordinary.data(), i == 0 ? picture.size() : ordinary.size(), times[i], i == 0));
	CHECK(!writer.write_audio(kOpusPacket.data(), kOpusPacket.size(), 5));
	// A sample with nothing in it is left out
	const uint8_t nothing[] = {9, 9, 9};
	CHECK(writer.write_video(nothing, sizeof(nothing), 200001, false));
	CHECK(writer.close());
	ParsedFile parsed = parse(read_file(path));
	CHECK(parsed.ok);
	CHECK_EQ(parsed.codec.size(), (size_t)1);
	CHECK_EQ(parsed.codec[1], std::string("V_MPEGH/ISO/HEVC"));
	CHECK_EQ(parsed.blocks.size(), sizeof(times) / sizeof(times[0]));
	for(size_t i = 0; i < parsed.blocks.size() && i < sizeof(times) / sizeof(times[0]); i++)
		CHECK_EQ(parsed.blocks[i].time_ms, times[i]);
	CHECK_EQ(parsed.cues.size(), (size_t)1);
	CHECK_NEAR(parsed.duration_ms, 200001.0, 0.01);
	SDL_RemovePath(path.c_str());
}

TEST(opus_packet_lengths)
{
	const uint8_t celt_10[] = {0xf4, 1, 2};
	CHECK_NEAR(opus_packet_ms(celt_10, 3), 10.0, 1e-9);
	const uint8_t celt_20[] = {0xfc, 1, 2};
	CHECK_NEAR(opus_packet_ms(celt_20, 3), 20.0, 1e-9);
	const uint8_t celt_2_5_twice[] = {0xe1, 1, 2};
	CHECK_NEAR(opus_packet_ms(celt_2_5_twice, 3), 5.0, 1e-9);
	const uint8_t silk_60[] = {0x18, 1};
	CHECK_NEAR(opus_packet_ms(silk_60, 2), 60.0, 1e-9);
	const uint8_t hybrid_20[] = {0x68, 1};
	CHECK_NEAR(opus_packet_ms(hybrid_20, 2), 20.0, 1e-9);
	const uint8_t many[] = {0xf7, 0x04, 1, 2, 3, 4};
	CHECK_NEAR(opus_packet_ms(many, 6), 40.0, 1e-9);
	CHECK_NEAR(opus_packet_ms(many, 1), 0.0, 1e-9);
	CHECK_NEAR(opus_packet_ms(nullptr, 0), 0.0, 1e-9);
}

namespace {

// Feeds a recorder the way a session does, with a clock the test moves
struct Feed
{
	StreamRecorder recorder;
	int64_t now = 0;
	int pictures = 0;

	Feed()
	{
		recorder.set_clock([this] { return now; });
		StreamRecorder::Config config;
		config.width = 1920;
		config.height = 1080;
		config.fps = 50;
		recorder.configure(config);
		Bytes sets = h264_sets();
		recorder.on_video(sets.data(), sets.size(), 0); // a console sends these first, by themselves
	}

	// One picture and the sound that goes with it (20 ms)
	void step(bool key)
	{
		Bytes picture = h264_picture(key, picture_mark(++pictures), key ? 1000 : 120);
		recorder.on_video(picture.data(), picture.size(), 0);
		recorder.on_audio(kOpusPacket.data(), kOpusPacket.size());
		now += 10;
		recorder.on_audio(kOpusPacket.data(), kOpusPacket.size());
		now += 10;
	}

	void run_ms(int ms, int key_every_ms = 0)
	{
		for(int t = 0; t < ms; t += 20)
			step(key_every_ms > 0 && (now % key_every_ms) == 0);
	}

	bool wait_finished(StreamRecorder::Finished &out)
	{
		for(int i = 0; i < 500; i++)
		{
			if(recorder.poll_finished(out))
				return true;
			SDL_Delay(10);
		}
		return false;
	}
};

} // namespace

TEST(recording_has_places_to_jump_to)
{
	// Without instant replay the recording has to ask for them itself
	std::string path = temp_file("farplay-test-jump.mkv");
	Feed feed;
	std::string error;
	CHECK(feed.recorder.start_recording(path, error));
	feed.step(true);
	int asked = 0;
	for(int t = 0; t < 60000; t += 20)
	{
		// A console that does as it is asked
		bool key = feed.recorder.wants_keyframe((uint64_t)feed.now + 5000);
		asked += key;
		feed.step(key);
	}
	CHECK(asked >= 5 && asked <= 6);
	feed.recorder.stop_recording();
	StreamRecorder::Finished finished;
	CHECK(feed.wait_finished(finished));
	CHECK(finished.ok);
	ParsedFile parsed = parse(read_file(path));
	CHECK(parsed.ok);
	CHECK_EQ((int)parsed.cues.size(), asked + 1);
	SDL_RemovePath(path.c_str());
	// Nothing is recorded any more: nothing is asked for either
	CHECK(!feed.recorder.wants_keyframe((uint64_t)feed.now + 60000));
}

TEST(recording_follows_a_change_of_the_picture_size)
{
	std::string path = temp_file("farplay-test-resize.mkv");
	Feed feed;
	std::string error;
	CHECK(feed.recorder.start_recording(path, error));
	feed.step(true);
	feed.run_ms(200);
	// The console sends the new parameter sets by themselves, then a full picture
	Bytes sets = h264_sets();
	auto units = split_annexb(sets.data(), sets.size());
	Bytes changed;
	for(const auto &[nal, len] : units)
	{
		Bytes unit(nal, nal + len);
		unit.back() ^= 0x10;
		add_unit(changed, unit);
	}
	feed.recorder.on_video(changed.data(), changed.size(), 0);
	feed.step(true);
	feed.run_ms(200);
	feed.recorder.stop_recording();
	StreamRecorder::Finished finished;
	CHECK(feed.wait_finished(finished));
	CHECK(finished.ok);
	ParsedFile parsed = parse(read_file(path));
	std::vector<Bytes> seen;
	for(const Block &b : parsed.blocks)
		if(b.track == 1 && b.key)
		{
			Bytes back = to_annexb(b.data);
			auto inside = split_annexb(back.data(), back.size());
			for(const auto &[nal, len] : inside)
				if((nal[0] & 0x1f) == 7)
					seen.push_back(Bytes(nal, nal + len));
		}
	CHECK_EQ(seen.size(), (size_t)2);
	if(seen.size() == 2)
		CHECK(seen[0] != seen[1]);
	SDL_RemovePath(path.c_str());
}

#ifdef __linux__
// The duration element while it hasn't been filled in
static const uint8_t kDurationZero[] = {0x44, 0x89, 0x88, 0, 0, 0, 0, 0, 0, 0, 0};

TEST(recording_until_the_disk_is_full)
{
	// No file may grow beyond a megabyte: to the writer that is a full disk
	std::string path = temp_file("farplay-test-full.mkv");
	struct rlimit before;
	getrlimit(RLIMIT_FSIZE, &before);
	auto handler = signal(SIGXFSZ, SIG_IGN);
	struct rlimit small = before;
	small.rlim_cur = 1024 * 1024;
	setrlimit(RLIMIT_FSIZE, &small);
	StreamRecorder::Finished finished;
	{
		Feed feed;
		std::string error;
		CHECK(feed.recorder.start_recording(path, error));
		for(int i = 0; i < 3000 && feed.recorder.recording(); i++)
		{
			Bytes picture = h264_picture(i % 50 == 0, 1, 2000);
			feed.recorder.on_video(picture.data(), picture.size(), 0);
			feed.now += 20;
			if(i % 100 == 0)
				SDL_Delay(5);
		}
		feed.recorder.stop_recording();
		CHECK(feed.wait_finished(finished));
	}
	setrlimit(RLIMIT_FSIZE, &before);
	signal(SIGXFSZ, handler);
	CHECK(!finished.ok);
	CHECK(finished.partial);
	// What was written until then is an ordinary file, with a length
	Bytes file = read_file(path);
	CHECK(file.size() > 500 * 1024);
	CHECK(file.size() <= 1024 * 1024);
	CHECK(std::search(file.begin(), file.end(), std::begin(kDurationZero), std::end(kDurationZero)) == file.end());
	SDL_RemovePath(path.c_str());
}
#endif

TEST(recording_starts_at_a_full_picture)
{
	std::string path = temp_file("farplay-test-recording.mkv");
	Feed feed;
	CHECK(!feed.recorder.recording());
	feed.step(true);
	feed.run_ms(1000);
	// Nothing asked for while nothing needs it
	CHECK(!feed.recorder.wants_keyframe(5000));

	std::string error;
	CHECK(feed.recorder.start_recording(path, error));
	CHECK(feed.recorder.recording());
	CHECK(!feed.recorder.start_recording(path, error));
	// The console has to be asked for a picture to start with, and asked again if none comes
	CHECK(feed.recorder.wants_keyframe(6000));
	CHECK(!feed.recorder.wants_keyframe(6100));
	feed.run_ms(400);
	CHECK_EQ(feed.recorder.recording_ms(), (uint64_t)0);
	CHECK(!feed.recorder.wants_keyframe(6900));
	CHECK(feed.recorder.wants_keyframe(7000));
	// There it is
	int first = feed.pictures + 1;
	feed.step(true);
	CHECK(!feed.recorder.wants_keyframe(9000));
	feed.run_ms(2000);
	CHECK(!feed.recorder.wants_keyframe(11000));
	CHECK_NEAR((double)feed.recorder.recording_ms(), 2000.0, 30.0);
	feed.recorder.stop_recording();
	CHECK(!feed.recorder.recording());
	int last = feed.pictures;
	feed.run_ms(200); // what comes after the stop isn't in the file

	StreamRecorder::Finished finished;
	CHECK(feed.wait_finished(finished));
	CHECK(finished.ok);
	CHECK(!finished.replay);
	CHECK_EQ(finished.path, path);
	CHECK_NEAR(finished.seconds, 2.0, 0.05);
	CHECK(!feed.recorder.poll_finished(finished));

	ParsedFile parsed = parse(read_file(path));
	CHECK(parsed.ok);
	if(!parsed.ok)
		return;
	Bytes sets = h264_sets();
	CHECK(parsed.codec_private[1] == make_avcc(sets.data(), sets.size()));
	CHECK_EQ(parsed.width, 1920);
	int pictures = 0, sounds = 0;
	int64_t previous = -1;
	for(const Block &b : parsed.blocks)
	{
		if(b.track == 2)
		{
			sounds++;
			continue;
		}
		Bytes back = to_annexb(b.data);
		auto units = split_annexb(back.data(), back.size());
		// The full one brings its parameter sets along
		CHECK_EQ(units.size(), (size_t)(pictures == 0 ? 4 : 2));
		if(units.size() < 2)
			continue;
		// The first picture in the file is the full one, at time zero; none is missing after it
		CHECK_EQ((int)units.back().first[2], (int)picture_mark(first + pictures));
		CHECK_EQ(b.key, pictures == 0);
		if(pictures == 0)
			CHECK_EQ(b.time_ms, (int64_t)0);
		else
			CHECK_NEAR((double)(b.time_ms - previous), 20.0, 1.5);
		previous = b.time_ms;
		pictures++;
	}
	CHECK_EQ(pictures, last - first + 1);
	CHECK_NEAR((double)sounds, (double)pictures * 2, 2.0);
	CHECK_EQ(parsed.cues.size(), (size_t)1);
	SDL_RemovePath(path.c_str());

	// Stopped before a full picture came: no file is left behind
	CHECK(feed.recorder.start_recording(path, error));
	feed.run_ms(200);
	feed.recorder.stop_recording();
	CHECK(feed.wait_finished(finished));
	CHECK(!finished.ok);
	CHECK(!SDL_GetPathInfo(path.c_str(), nullptr));
	// And the recorder is ready for the next one
	CHECK(feed.recorder.start_recording(path, error));
	feed.step(true);
	feed.run_ms(100);
	feed.recorder.finish_all();
	CHECK(feed.recorder.poll_finished(finished));
	CHECK(finished.ok);
	CHECK(SDL_GetPathInfo(path.c_str(), nullptr));
	SDL_RemovePath(path.c_str());
}

TEST(recorded_times_follow_a_console_that_sends_fewer_pictures)
{
	// 50 a second were asked for. Whatever really comes, pictures and sound keep together.
	for(int every_ms : {20, 22, 25, 33, 40})
	{
		std::string path = temp_file("farplay-test-rate.mkv");
		Feed feed;
		std::string error;
		CHECK(feed.recorder.start_recording(path, error));
		std::vector<int64_t> arrivals;
		int64_t next_picture = 0;
		for(feed.now = 0; feed.now < 12000; feed.now++)
		{
			if(feed.now >= next_picture)
			{
				const bool key = arrivals.empty();
				Bytes picture = h264_picture(key, picture_mark(++feed.pictures), key ? 1000 : 120);
				feed.recorder.on_video(picture.data(), picture.size(), 0);
				arrivals.push_back(feed.now);
				next_picture += every_ms;
			}
			if(feed.now % 10 == 0)
				feed.recorder.on_audio(kOpusPacket.data(), kOpusPacket.size());
		}
		feed.recorder.stop_recording();
		StreamRecorder::Finished finished;
		CHECK(feed.wait_finished(finished));
		CHECK(finished.ok);
		ParsedFile parsed = parse(read_file(path));
		CHECK(parsed.ok);
		size_t n = 0;
		int64_t previous = -1;
		double worst_step = 0, worst_late = 0;
		for(const Block &b : parsed.blocks)
		{
			if(b.track == 2 || n >= arrivals.size())
				continue;
			// After the first seconds it has found its pace
			if(n * (size_t)every_ms > 5000)
			{
				worst_step = std::max(worst_step, std::fabs((double)(b.time_ms - previous - every_ms)));
				worst_late = std::max(worst_late, std::fabs((double)(b.time_ms - arrivals[n])));
			}
			previous = b.time_ms;
			n++;
		}
		CHECK_EQ(n, arrivals.size());
		CHECK(worst_step <= 2);
		CHECK(worst_late <= 6);
		SDL_RemovePath(path.c_str());
	}
}

TEST(recorded_times_follow_a_sudden_change_of_the_rate)
{
	const int plans[][3] = {{20, 40, 20}, {20, 60, 20}, {40, 20, 33}, {20, 24, 20}};
	for(const auto &plan : plans)
		for(int jitter : {0, 12})
		{
			std::string path = temp_file("farplay-test-rates.mkv");
			Feed feed;
			std::string error;
			CHECK(feed.recorder.start_recording(path, error));
			std::vector<int64_t> arrivals;
			int64_t next_picture = 0;
			for(feed.now = 0; feed.now < 12000; feed.now++)
			{
				if(feed.now >= next_picture + (int64_t)(arrivals.size() * 7 % (size_t)(jitter + 1)))
				{
					const bool key = arrivals.empty();
					Bytes picture = h264_picture(key, picture_mark(++feed.pictures), key ? 1000 : 120);
					feed.recorder.on_video(picture.data(), picture.size(), 0);
					arrivals.push_back(feed.now);
					next_picture += plan[feed.now / 4000];
				}
			}
			feed.recorder.stop_recording();
			StreamRecorder::Finished finished;
			CHECK(feed.wait_finished(finished));
			ParsedFile parsed = parse(read_file(path));
			CHECK(parsed.ok);
			size_t n = 0;
			int far_off = 0;
			int64_t last = -1;
			double worst = 0;
			for(const Block &b : parsed.blocks)
			{
				if(b.track == 2 || n >= arrivals.size())
					continue;
				const double off = std::fabs((double)(b.time_ms - arrivals[n]));
				worst = std::max(worst, off);
				far_off += off > 45;
				CHECK(b.time_ms > last);
				last = b.time_ms;
				n++;
			}
			// Behind or ahead by an amount one could notice for a few pictures at most
			CHECK(worst <= 130);
			CHECK(far_off <= 20);
			if(worst > 130 || far_off > 20)
				std::printf("    %d %d %d jitter %d: worst %.0f ms, %d far off\n", plan[0], plan[1], plan[2], jitter, worst, far_off);
			SDL_RemovePath(path.c_str());
		}
}

TEST(instant_replay_keeps_the_last_seconds)
{
	std::string path = temp_file("farplay-test-replay.mkv");
	Feed feed;
	std::string error;
	// Turned off: nothing kept, nothing asked for
	feed.step(true);
	feed.run_ms(1000);
	CHECK(!feed.recorder.save_replay(path, error));
	CHECK(!error.empty());
	CHECK(!feed.recorder.wants_keyframe(100000));
	CHECK_NEAR(feed.recorder.replay_available_seconds(), 0.0, 1e-9);

	feed.recorder.set_replay_seconds(15);
	CHECK_EQ(feed.recorder.replay_seconds(), 15);
	// Nothing that could start a file has arrived since it was turned on
	feed.run_ms(1000);
	CHECK(!feed.recorder.save_replay(path, error));
	// Full pictures only come when asked for: after ten seconds without one, ask, but not all the time
	feed.run_ms(8500);
	uint64_t ticks = 200000;
	CHECK(feed.recorder.wants_keyframe(ticks));
	CHECK(!feed.recorder.wants_keyframe(ticks + 1000));
	CHECK(feed.recorder.wants_keyframe(ticks + 3000));
	feed.step(true);
	CHECK(!feed.recorder.wants_keyframe(ticks + 9000));

	// A minute of stream with a full picture every ten seconds
	feed.run_ms(60000, 10000);
	double available = feed.recorder.replay_available_seconds();
	// At least what was asked for, and not much more than that plus one gap between full pictures
	CHECK(available >= 15.0);
	CHECK(available <= 15.0 + 10.5);

	int newest = feed.pictures;
	CHECK(feed.recorder.save_replay(path, error));
	StreamRecorder::Finished finished;
	CHECK(feed.wait_finished(finished));
	CHECK(finished.ok);
	CHECK(finished.replay);
	CHECK(finished.seconds >= 15.0 && finished.seconds <= 25.5);
	// The stream goes on and what is kept isn't used up by saving it
	feed.run_ms(1000);
	CHECK(feed.recorder.replay_available_seconds() >= 15.0);

	ParsedFile parsed = parse(read_file(path));
	CHECK(parsed.ok);
	if(!parsed.ok)
		return;
	int pictures = 0, sounds = 0, last_number = -1;
	int64_t last_time = 0;
	for(const Block &b : parsed.blocks)
	{
		CHECK(b.time_ms >= 0);
		if(b.track == 2)
		{
			sounds++;
			continue;
		}
		Bytes back = to_annexb(b.data);
		auto units = split_annexb(back.data(), back.size());
		if(units.size() < 2)
			continue;
		if(pictures == 0)
		{
			CHECK(b.key);
			CHECK_EQ(b.time_ms, (int64_t)0);
		}
		last_number = units.back().first[2];
		last_time = b.time_ms;
		pictures++;
	}
	// Ends with the newest picture there was when it was saved
	CHECK_EQ(last_number, (int)picture_mark(newest));
	CHECK_NEAR((double)last_time / 1000.0, finished.seconds, 0.03);
	CHECK_NEAR((double)pictures, finished.seconds * 50.0, 3.0);
	CHECK_NEAR((double)sounds, (double)pictures * 2, 3.0);
	CHECK(parsed.cues.size() >= 2);
	CHECK_NEAR(parsed.duration_ms / 1000.0, finished.seconds, 0.05);
	SDL_RemovePath(path.c_str());

	// Turned off again: memory given back
	feed.recorder.set_replay_seconds(0);
	CHECK_NEAR(feed.recorder.replay_available_seconds(), 0.0, 1e-9);
	CHECK(!feed.recorder.save_replay(path, error));
}

TEST(replay_without_full_pictures_stays_bounded)
{
	// A console that never answers the request: memory use has to stop growing anyway
	Feed feed;
	feed.recorder.set_replay_seconds(15);
	feed.run_ms(180000);
	CHECK_NEAR(feed.recorder.replay_available_seconds(), 0.0, 1e-9);
	std::string error;
	CHECK(!feed.recorder.save_replay(temp_file("farplay-test-never.mkv"), error));
	// Then one arrives after all
	feed.step(true);
	feed.run_ms(3000);
	CHECK_NEAR(feed.recorder.replay_available_seconds(), 3.0, 0.1);
}

namespace {

// Records a real stream and plays the file back through the decoder
void record_and_decode(bool hevc)
{
	const int count = 12;
	auto first = encode_test_stream(hevc, count, true);
	if(first.empty())
	{
		std::printf("    skipped: this FFmpeg has no software %s encoder\n", hevc ? "HEVC" : "H.264");
		return;
	}
	CHECK_EQ(first.size(), (size_t)count + 1);
	// A second run of the encoder gives a second full picture mid-stream
	auto second = encode_test_stream(hevc, count, true);

	std::string path = temp_file(hevc ? "farplay-test-real-hevc.mkv" : "farplay-test-real-h264.mkv");
	StreamRecorder recorder;
	int64_t now = 0;
	recorder.set_clock([&now] { return now; });
	StreamRecorder::Config config;
	config.hevc = hevc;
	config.width = 640;
	config.height = 360;
	config.fps = 60;
	recorder.configure(config);
	// The header first, then pictures; the recording starts in the middle of the first run
	recorder.on_video(first[0].data(), first[0].size(), 0);
	std::string error;
	for(int i = 1; i <= count; i++)
	{
		if(i == 5)
			CHECK(recorder.start_recording(path, error));
		recorder.on_video(first[(size_t)i].data(), first[(size_t)i].size(), 0);
		recorder.on_audio(kOpusPacket.data(), kOpusPacket.size());
		now += 17;
	}
	CHECK_EQ(recorder.recording_ms(), (uint64_t)0);
	for(int i = 1; i <= count; i++)
	{
		recorder.on_video(second[(size_t)i].data(), second[(size_t)i].size(), 0);
		recorder.on_audio(kOpusPacket.data(), kOpusPacket.size());
		now += 17;
	}
	recorder.finish_all();
	StreamRecorder::Finished finished;
	CHECK(recorder.poll_finished(finished));
	CHECK(finished.ok);

	ParsedFile parsed = parse(read_file(path));
	CHECK(parsed.ok);
	if(!parsed.ok)
		return;
	CHECK_EQ(parsed.width, 640);
	CHECK_EQ(parsed.height, 360);
	CHECK(!parsed.codec_private[1].empty());

	// What a player does: the parameter sets from the record, then each sample
	VideoDecoder decoder;
	VideoDecoder::Config dc;
	dc.codec = hevc ? CHIAKI_CODEC_H265 : CHIAKI_CODEC_H264;
	dc.hardware = false;
	dc.width = 640;
	dc.height = 360;
	CHECK(decoder.init(dc, error));
	CHECK(decoder.push_sample(first[0].data(), first[0].size()) || true);
	AVFrame *none = decoder.take_frame();
	av_frame_free(&none);
	int decoded = 0, video_blocks = 0;
	for(const Block &b : parsed.blocks)
	{
		if(b.track != 1)
			continue;
		video_blocks++;
		Bytes sample = to_annexb(b.data);
		CHECK(!sample.empty());
		decoder.push_sample(sample.data(), sample.size());
		AVFrame *frame = decoder.take_frame();
		if(frame)
		{
			decoded++;
			CHECK_EQ(frame->width, 640);
			int luma = frame->data[0][frame->linesize[0] * 180 + 320];
			// The second run's pictures, in order, starting with its first
			CHECK_NEAR(luma, 60 + (decoded - 1) * 12, 6);
			av_frame_free(&frame);
		}
	}
	CHECK_EQ(video_blocks, count);
	CHECK_EQ(decoded, count);
	CHECK_EQ(decoder.stats().decode_errors, (uint64_t)0);
	decoder.shutdown();
	// Left in place when asked, to look at with other programs
	if(!SDL_getenv("FARPLAY_KEEP_TEST_FILES"))
		SDL_RemovePath(path.c_str());
	else
		std::printf("    kept %s\n", path.c_str());
}

} // namespace

TEST(recorded_h264_plays_back)
{
	record_and_decode(false);
}

TEST(recorded_hevc_plays_back)
{
	record_and_decode(true);
}
