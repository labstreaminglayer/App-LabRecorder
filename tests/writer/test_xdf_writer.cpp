#include "check.hpp"
#include "lslrecorder/xdf_writer.hpp"

#include <cstring>
#include <fstream>
#include <iterator>

using namespace lslrecorder;
namespace fs = std::filesystem;

namespace {
struct Chunk {
	uint16_t tag;
	std::string content; // after the tag
};

template <class T> T take(const std::string &s, size_t &pos) {
	T v{};
	std::memcpy(&v, s.data() + pos, sizeof v); // little-endian host, as XDF
	pos += sizeof v;
	return v;
}

uint64_t take_varlen(const std::string &s, size_t &pos) {
	const auto bytes = take<uint8_t>(s, pos);
	if (bytes == 1) return take<uint8_t>(s, pos);
	if (bytes == 4) return take<uint32_t>(s, pos);
	return take<uint64_t>(s, pos);
}

std::vector<Chunk> read_xdf(const fs::path &path) {
	std::ifstream in(path, std::ios::binary);
	const std::string all((std::istreambuf_iterator<char>(in)), {});
	std::vector<Chunk> chunks;
	CHECK(all.starts_with("XDF:"));
	for (size_t pos = 4; pos < all.size();) {
		const auto len = take_varlen(all, pos);
		const auto tag = take<uint16_t>(all, pos);
		chunks.push_back({tag, all.substr(pos, len - 2)});
		pos += len - 2;
	}
	return chunks;
}

// Timestamps of a Samples chunk (0 = deduced) and, for 1-channel streams, its values.
template <class T>
std::vector<double> sample_timestamps(const Chunk &c, std::vector<T> *values = nullptr) {
	size_t pos = 4; // stream id
	std::vector<double> ts(take_varlen(c.content, pos));
	for (double &t : ts) {
		t = take<uint8_t>(c.content, pos) ? take<double>(c.content, pos) : 0.0;
		if constexpr (std::is_same_v<T, std::string>) {
			const auto n = take_varlen(c.content, pos);
			if (values) values->push_back(c.content.substr(pos, n));
			pos += n;
		} else {
			const T v = take<T>(c.content, pos);
			if (values) values->push_back(v);
		}
	}
	return ts;
}

template <class F> bool throws(F f) {
	try {
		f();
	} catch (const std::exception &) { return true; }
	return false;
}
} // namespace

int main() {
	const fs::path dir = fs::temp_directory_path() / u8"lslrecorder_xdf_ü"; // non-ASCII (#117)
	fs::remove_all(dir);
	fs::create_directories(dir);
	const fs::path file = dir / u8"récording.xdf";

	XdfDataWriter w;
	w.open(file);
	CHECK(throws([&] { w.open(file); }));
	w.register_stream({1, "EEG", "EEG", "src1", 1, 4.0, ChannelFormat::Float32, "<info>eeg</info>"});
	w.register_stream({2, "Markers", "Markers", "", 1, 0.0, ChannelFormat::String, "<info>m</info>"});
	CHECK(throws([&] { w.register_stream({1, "dup", "", "", 1, 0, ChannelFormat::Float32, ""}); }));

	// srate 4 Hz: 0.25 s steps are exact in binary. 10.875 is jitter; deduction resumes after it.
	const std::vector<double> ts1{10.0}, ts2{10.25, 10.5, 10.875, 11.125, 11.375};
	const std::vector<float> v1{1}, v2{2, 3, 4, 5, 6};
	w.write_samples(1, ts1, v1.data());
	w.write_samples(1, ts2, v2.data());
	const std::vector<double> mts{5.0, 6.5};
	const std::vector<std::string> marks{"start", "stöp"};
	w.write_strings(2, mts, marks);
	CHECK(throws([&] { w.write_strings(1, mts, marks); }));
	CHECK(throws([&] { w.write_samples(2, mts, v2.data()); }));
	CHECK(throws([&] { w.write_strings(2, mts, std::vector<std::string>{"one"}); }));
	CHECK(throws([&] { w.write_samples(9, ts1, v1.data()); }));
	w.write_clock_offset(1, 100.0, 0.5);
	w.checkpoint();
	w.finalize_stream(1, {10.0, 11.375, 6, {{99.5, 0.5}}, "cutoff_observed", 12.5});
	w.close();
	CHECK(throws([&] { w.checkpoint(); }));

	const auto chunks = read_xdf(file);
	std::vector<uint16_t> tags;
	for (const auto &c : chunks) tags.push_back(c.tag);
	CHECK((tags == std::vector<uint16_t>{1, 2, 2, 3, 3, 3, 4, 5, 6}));
	if (tags.size() == 9) {
		CHECK(chunks[0].content.find("<version>1.0</version>") != std::string::npos);
		CHECK_EQ(chunks[1].content.substr(4), "<info>eeg</info>");
		std::vector<float> values;
		CHECK((sample_timestamps(chunks[3], &values) == std::vector<double>{10.0}));
		CHECK((sample_timestamps(chunks[4], &values) == std::vector<double>{0, 0, 10.875, 0, 0}));
		CHECK((values == std::vector<float>{1, 2, 3, 4, 5, 6}));
		std::vector<std::string> strings;
		CHECK((sample_timestamps(chunks[5], &strings) == mts));
		CHECK(strings == marks);
		size_t pos = 4;
		CHECK_EQ(take<double>(chunks[6].content, pos), 99.5); // collection time = now - offset
		CHECK_EQ(take<double>(chunks[6].content, pos), 0.5);
		CHECK_EQ(chunks[7].content.size(), size_t(16));
		const std::string &footer = chunks[8].content;
		CHECK(footer.find("<first_timestamp>10</first_timestamp><last_timestamp>11.375<") !=
			std::string::npos);
		CHECK(footer.find("<sample_count>6</sample_count>") != std::string::npos);
		CHECK(footer.find("<offset><time>99.5</time><value>0.5</value></offset>") !=
			std::string::npos);
		CHECK(footer.find("<collection_end><reason>cutoff_observed</reason><stop_time>12.5</stop_time>"
						  "</collection_end>") != std::string::npos);
	}

	XdfDataWriter missing;
	CHECK(throws([&] { missing.open(dir / "no-such-dir" / "x.xdf"); }));

	fs::remove_all(dir);
	if (check_failures) std::cerr << check_failures << " check(s) failed\n";
	return check_failures ? 1 : 0;
}
