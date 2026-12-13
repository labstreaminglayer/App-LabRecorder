#pragma once
// LabRecorderCLI command line: what to record and where. No liblsl calls, so it is unit-testable.

#include <lslrecorder/path_resolver.hpp>

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

struct CliUsageError : std::runtime_error {
	using std::runtime_error::runtime_error;
};

/// How to name recordings built from a template, relative to `root`.
struct CliNaming {
	std::string root;
	bool bids = true;
	std::string tpl; ///< non-BIDS template
	lslrecorder::TemplateFields fields;
	lslrecorder::BidsOptions bids_options;
	std::optional<int> run; ///< run (%r) or number (%n); unset: the first unused, from 1
};

struct CliPlan {
	bool help = false;
	std::filesystem::path output; ///< empty in remote control mode
	std::optional<CliNaming> naming;  ///< unless the file was named on the command line
	std::vector<std::string> queries;  ///< LSL queries from the command line
	std::vector<std::string> required; ///< RequiredStreams labels from the config file
	std::map<std::string, int> sync_options;
	bool watch = false;      ///< record streams that are missing at the start once they appear
	bool read_stdin = true;  ///< Enter (or end of input) stops the recording
	bool rcs = false; ///< wait for remote control commands instead of recording at once
	uint16_t rcs_port = 22345;
	std::vector<std::string> warnings;
};

std::string cli_usage(const std::string &program);

/// Interprets the arguments (UTF-8, without the program name). Reads the config file and checks
/// which run numbers are taken. Throws CliUsageError.
CliPlan plan_cli(const std::vector<std::string> &args);

/// The file to record to next. Adds BIDS problems to `warnings`; throws CliUsageError if a BIDS
/// name has no participant or task.
std::filesystem::path next_output(const CliNaming &naming, std::vector<std::string> &warnings);

/// Applies the options of a remote `filename {option:value} ...` command, as the GUI does.
/// Without a run option, the run is again the first unused one.
void apply_filename_options(
	CliNaming &naming, const std::vector<std::pair<std::string, std::string>> &options);

std::filesystem::path path_from_utf8(const std::string &s);
std::string path_to_utf8(const std::filesystem::path &p);
