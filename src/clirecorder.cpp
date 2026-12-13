#include "recording.h"
#include <lslrecorder/xdf_writer.hpp>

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

	std::vector<std::string> watchfor;
	std::map<std::string, int> sync_options;
	auto writer = std::make_unique<lslrecorder::XdfDataWriter>();
	try {
		writer->open(argv[1]);
	} catch (const std::exception &e) {
		std::cerr << e.what() << '\n';
		return 3;
	}
	std::cout << "Starting the recording, press Enter to quit" << std::endl;
	recording r(std::move(writer), recordstreams, watchfor, sync_options, true);
	std::cin.get();
	return 0;
}
