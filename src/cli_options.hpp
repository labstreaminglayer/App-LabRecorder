#pragma once
// LabRecorderCLI command line: what to record and where. No liblsl calls, so it is unit-testable.

#include <filesystem>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

struct CliUsageError : std::runtime_error {
	using std::runtime_error::runtime_error;
};

struct CliPlan {
	bool help = false;
	std::filesystem::path output;
	std::vector<std::string> queries;  ///< LSL queries from the command line
	std::vector<std::string> required; ///< RequiredStreams labels from the config file
	std::map<std::string, int> sync_options;
	bool watch = false;      ///< record streams that are missing at the start once they appear
	bool read_stdin = true;  ///< Enter (or end of input) stops the recording
	std::vector<std::string> warnings;
};

std::string cli_usage(const std::string &program);

/// Interprets the arguments (UTF-8, without the program name). Reads the config file and checks
/// which run numbers are taken. Throws CliUsageError.
CliPlan plan_cli(const std::vector<std::string> &args);

std::filesystem::path path_from_utf8(const std::string &s);
std::string path_to_utf8(const std::filesystem::path &p);
