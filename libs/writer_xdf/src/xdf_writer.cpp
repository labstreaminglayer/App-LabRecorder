#include "lslrecorder/xdf_writer.hpp"

#include "xdfwriter.h"

#include <limits>
#include <sstream>
#include <stdexcept>

namespace lslrecorder {

XdfDataWriter::XdfDataWriter() = default;
XdfDataWriter::~XdfDataWriter() = default;

void XdfDataWriter::open(const std::filesystem::path &path) {
	if (file_) throw std::logic_error("The XDF file is already open");
	file_ = std::make_unique<XDFWriter>(path);
}

void XdfDataWriter::register_stream(const StreamDescriptor &desc) {
	{
		std::lock_guard<std::mutex> lock(streams_mut_);
		// NaN never equals a timestamp, so the first sample always keeps its own.
		if (!streams_.try_emplace(desc.id, Stream{desc, std::numeric_limits<double>::quiet_NaN()})
				 .second)
			throw std::logic_error("Stream " + desc.name + " was registered twice");
	}
	file_->write_stream_header(desc.id, desc.raw_xml);
}

XdfDataWriter::Stream &XdfDataWriter::stream(StreamId id) {
	std::lock_guard<std::mutex> lock(streams_mut_);
	const auto it = streams_.find(id);
	if (it == streams_.end()) throw std::logic_error("Unregistered stream id");
	return it->second;
}

// XDF stores 0 for a timestamp that equals the previous one + 1/srate.
std::vector<double> XdfDataWriter::deduce(Stream &s, std::span<const double> timestamps) {
	const double interval = s.desc.nominal_srate ? 1.0 / s.desc.nominal_srate : 0.0;
	std::vector<double> out(timestamps.begin(), timestamps.end());
	for (double &ts : out) {
		const bool deducible = s.last_timestamp + interval == ts;
		s.last_timestamp = ts; // the real timestamp, so deduction never drifts (#149)
		if (deducible) ts = 0;
	}
	return out;
}

void XdfDataWriter::write_samples(
	StreamId id, std::span<const double> timestamps, const void *data) {
	Stream &s = stream(id);
	const auto ts = deduce(s, timestamps);
	const auto n = static_cast<uint32_t>(ts.size());
	const uint32_t ch = s.desc.channel_count;
	switch (s.desc.format) {
	case ChannelFormat::Int8: file_->write_data_chunk(id, ts, static_cast<const char *>(data), n, ch); break;
	case ChannelFormat::Int16: file_->write_data_chunk(id, ts, static_cast<const int16_t *>(data), n, ch); break;
	case ChannelFormat::Int32: file_->write_data_chunk(id, ts, static_cast<const int32_t *>(data), n, ch); break;
	case ChannelFormat::Float32: file_->write_data_chunk(id, ts, static_cast<const float *>(data), n, ch); break;
	case ChannelFormat::Double64: file_->write_data_chunk(id, ts, static_cast<const double *>(data), n, ch); break;
	case ChannelFormat::String: throw std::invalid_argument("Use write_strings for string stream " + s.desc.name);
	}
}

void XdfDataWriter::write_strings(
	StreamId id, std::span<const double> timestamps, std::span<const std::string> data) {
	Stream &s = stream(id);
	if (s.desc.format != ChannelFormat::String)
		throw std::invalid_argument("Stream " + s.desc.name + " is not a string stream");
	if (data.size() != timestamps.size() * s.desc.channel_count)
		throw std::invalid_argument("Timestamp / value count mismatch in stream " + s.desc.name);
	const auto ts = deduce(s, timestamps);
	file_->write_data_chunk(id, ts, data.data(), static_cast<uint32_t>(ts.size()), s.desc.channel_count);
}

void XdfDataWriter::write_clock_offset(StreamId id, double local_now, double offset) {
	file_->write_stream_offset(id, local_now, offset);
}

void XdfDataWriter::checkpoint() {
	file_->write_boundary_chunk();
	file_->flush();
}

void XdfDataWriter::finalize_stream(StreamId id, const StreamSummary &summary) {
	std::ostringstream footer;
	footer.precision(16);
	footer << "<?xml version=\"1.0\"?><info><first_timestamp>" << summary.first_timestamp
		   << "</first_timestamp><last_timestamp>" << summary.last_timestamp
		   << "</last_timestamp><sample_count>" << summary.sample_count
		   << "</sample_count>";
	if (!summary.stop_reason.empty() || summary.stop_time) {
		footer << "<collection_end><reason>" << summary.stop_reason << "</reason>";
		if (summary.stop_time) footer << "<stop_time>" << *summary.stop_time << "</stop_time>";
		footer << "</collection_end>";
	}
	footer << "<clock_offsets>";
	for (const auto &o : summary.clock_offsets)
		footer << "<offset><time>" << o.collection_time << "</time><value>" << o.offset
			   << "</value></offset>";
	footer << "</clock_offsets></info>";
	file_->write_stream_footer(id, footer.str());
}

// The XDFWriter object stays alive, so a straggling thread gets an exception, not a dangling pointer.
void XdfDataWriter::close() {
	if (file_) file_->close();
}

} // namespace lslrecorder
