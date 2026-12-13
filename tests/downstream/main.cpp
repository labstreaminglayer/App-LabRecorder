// Records nothing for a moment into the XDF file named on the command line.
#include <lslrecorder/path_resolver.hpp>
#include <lslrecorder/recording_session.hpp>
#include <lslrecorder/xdf_writer.hpp>

#include <filesystem>
#include <iostream>

int main(int argc, char **argv) {
	if (argc != 2) return 1;
	lslrecorder::TemplateFields f;
	f.participant = "P01";
	f.task = "rest";
	f.datatype = "eeg";
	std::cout << lslrecorder::bids_template(f, {}) << '\n';

	auto writer = std::make_unique<lslrecorder::XdfDataWriter>();
	writer->open(argv[1]);
	lslrecorder::RecordingSession session(std::move(writer), {});
	session.request_stop();
	session.wait();
	const auto size = std::filesystem::file_size(argv[1]);
	std::cout << argv[1] << ": " << size << " bytes\n";
	return session.error().empty() && size > 0 ? 0 : 1;
}
