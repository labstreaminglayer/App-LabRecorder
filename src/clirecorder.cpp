#include <lslrecorder/recording_session.hpp>
#include <lslrecorder/xdf_writer.hpp>

#include <cstdlib>
#include <iostream>

int main(int argc, char **argv) {
	if (argc < 3 || (argc == 2 && std::string(argv[1]) == "-h")) {
		std::cout << "Usage: " << argv[0] << " outputfile.xdf \"searchstr\" [\"searchstr2\" ...]\n\n"
				  << "searchstr can be anything accepted by lsl_resolve_bypred\n";
		std::cout << "Wrap each search expression in double quotes and its string values in single quotes.\n";
		std::cout << "Examples:\n\t" << argv[0]
				  << " foo.xdf \"type='EEG' and (hostname='LabPC1' or hostname='LabPC2')\"\n\t"
				  << argv[0] << " foo.xdf \"name='Tobii' and type='Eyetracker'\"\n";
		return 1;
	}

	std::vector<lsl::stream_info> infos = lsl::resolve_streams(), recordstreams;

	for (int i = 2; i < argc; ++i) {
		bool matched = false;
		for (const auto &info : infos) {
			if (info.matches_query(argv[i])) {
				std::cout << "Found " << info.name() << '@' << info.hostname();
				std::cout << " matching '" << argv[i] << "'\n";
				matched = true;
				recordstreams.emplace_back(info);
			}
		}
		if (!matched) {
			std::cout << '"' << argv[i] << "\" matched no stream!\n";
			return 2;
		}
	}

	auto writer = std::make_unique<lslrecorder::XdfDataWriter>();
	try {
		writer->open(argv[1]);
	} catch (const std::exception &e) {
		std::cerr << e.what() << '\n';
		return 3;
	}
	std::cout << "Starting the recording, press Enter to quit" << std::endl;
	lslrecorder::RecordingSession session(std::move(writer), recordstreams);
	std::cin.get();
	session.request_stop();

	// Streams catch up to the stop time first. If one makes no progress, end collection; if even
	// that does not finish the file, give up without running destructors a stuck worker may block.
	const auto stall = std::chrono::seconds(5);
	bool finishing = false;
	while (!session.wait_for(std::chrono::milliseconds(100))) {
		const auto idle = session.status().idle;
		if (!finishing && idle >= stall) {
			std::cerr << "No progress for " << stall.count() << " s; finishing the file now.\n";
			session.finish_now();
			finishing = true;
		} else if (finishing && idle >= 2 * stall) {
			std::cerr << "The recording could not be finalized and may be incomplete: " << argv[1]
					  << std::endl;
			std::_Exit(3);
		}
	}
	for (const auto &s : session.status().streams)
		if (s.ended_early)
			std::cerr << "Warning: " << s.name << " may be missing data from before the stop ("
					  << s.end_reason << ").\n";
	if (const auto error = session.error(); !error.empty()) {
		std::cerr << "The recording is incomplete: " << error << std::endl;
		return 4;
	}
	return 0;
}
