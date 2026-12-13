#pragma once
// File-format-neutral interface between the recording engine and a file writer (XDF, NWB, ...).
// Pure C++20, no Qt.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace lslrecorder {

using StreamId = uint32_t;

enum class ChannelFormat { Int8, Int16, Int32, Float32, Double64, String };

struct StreamDescriptor {
	StreamId id = 0;
	std::string name;
	std::string type;
	std::string source_id;
	uint32_t channel_count = 0;
	double nominal_srate = 0.0; ///< 0 for irregular streams
	ChannelFormat format = ChannelFormat::Float32;
	std::string raw_xml; ///< full LSL stream_info XML, for lossless provenance
};

struct ClockOffsetSample {
	double collection_time = 0.0; ///< remote-clock instant (local time - offset)
	double offset = 0.0;          ///< local clock - remote clock
};

struct StreamSummary {
	double first_timestamp = 0.0; ///< source clock
	double last_timestamp = 0.0;  ///< source clock
	uint64_t sample_count = 0;
	std::vector<ClockOffsetSample> clock_offsets;
	std::string stop_reason;         ///< why collection ended, e.g. "cutoff_observed"; empty if unknown
	std::optional<double> stop_time; ///< recorder-clock (lsl::local_clock) time Stop was requested
};

/// Methods after open() may be called concurrently from different streams' threads; calls for one
/// stream come from one thread. Errors are reported by throwing.
class IDataWriter {
public:
	virtual ~IDataWriter() = default;

	virtual void open(const std::filesystem::path &path) = 0;
	virtual void register_stream(const StreamDescriptor &desc) = 0;

	/// `data` holds timestamps.size() samples x channel_count values of the registered format,
	/// interleaved. Timestamps are the raw source timestamps; writers never receive deduced ones.
	virtual void write_samples(
		StreamId id, std::span<const double> timestamps, const void *data) = 0;
	virtual void write_strings(
		StreamId id, std::span<const double> timestamps, std::span<const std::string> data) = 0;

	/// One clock offset measurement, taken at local time `local_now`.
	virtual void write_clock_offset(StreamId id, double local_now, double offset) = 0;
	/// Called periodically: make the data written so far recoverable (e.g. after a crash).
	virtual void checkpoint() = 0;
	virtual void finalize_stream(StreamId id, const StreamSummary &summary) = 0;
	virtual void close() = 0;
};

} // namespace lslrecorder
