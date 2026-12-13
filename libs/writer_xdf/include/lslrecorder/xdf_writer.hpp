#pragma once
// XDF backend for IDataWriter (LSLRecorder::xdf). Pure C++20, no Qt.

#include "lslrecorder/data_writer.hpp"

#include <map>
#include <memory>
#include <mutex>

class XDFWriter;

namespace lslrecorder {

class XdfDataWriter final : public IDataWriter {
public:
	static constexpr const char *extension = ".xdf";

	XdfDataWriter();
	~XdfDataWriter() override;

	void open(const std::filesystem::path &path) override;
	void register_stream(const StreamDescriptor &desc) override;
	void write_samples(StreamId id, std::span<const double> timestamps, const void *data) override;
	void write_strings(StreamId id, std::span<const double> timestamps,
		std::span<const std::string> data) override;
	void write_clock_offset(StreamId id, double local_now, double offset) override;
	void checkpoint() override;
	void finalize_stream(StreamId id, const StreamSummary &summary) override;
	void close() override;

private:
	struct Stream {
		StreamDescriptor desc;
		double last_timestamp; ///< for deducing timestamps of regularly sampled streams
	};
	Stream &stream(StreamId id);
	std::vector<double> deduce(Stream &s, std::span<const double> timestamps);

	std::unique_ptr<XDFWriter> file_;
	std::map<StreamId, Stream> streams_; // node-based: references stay valid while inserting
	std::mutex streams_mut_;
};

} // namespace lslrecorder
