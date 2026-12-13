#include "cli_options.hpp"

#include <lslrecorder/config.hpp>
#include <lslrecorder/path_resolver.hpp>
#include <lslrecorder/recording_session.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <optional>

namespace fs = std::filesystem;
using namespace lslrecorder;

fs::path path_from_utf8(const std::string &s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string path_to_utf8(const fs::path &p) {
	const auto s = p.u8string();
	return {s.begin(), s.end()};
}

std::string cli_usage(const std::string &program) {
	const std::string p = program;
	return "Usage: " + p + " [options] outputfile \"query\" [\"query2\" ...]\n"
		"       " + p + " [options] -o outputfile \"query\" ...\n"
		"       " + p + " [options] --bids --sub LABEL --task LABEL \"query\" ...\n"
		"       " + p + " -c LabRecorder.cfg [options] [\"query\" ...]\n"
		"       " + p + " --rcs [options] [\"query\" ...]\n"
		"\n"
		"Records the LSL streams matching each query, e.g. \"type='EEG'\". Wrap each query in\n"
		"double quotes and its string values in single quotes. A query that matches no stream\n"
		"is an error (exit code 2) unless --watch is given.\n"
		"Stop with Enter, Ctrl+C or SIGTERM; press it again to stop waiting for late data.\n"
		"\n"
		"Options:\n"
		"  -c, --config FILE  LabRecorder config: RequiredStreams, OnlineSync, StudyRoot,\n"
		"                     PathTemplate or StorageLocation, BidsSourcedata, BidsSuffix,\n"
		"                     BidsRunDigits. Without a path template, files are named for BIDS.\n"
		"  -o, --output FILE  record to FILE (then every positional argument is a query)\n"
		"  --watch            start even if a stream is missing and record it once it appears\n"
		"  --no-stdin         ignore standard input; stop only with Ctrl+C or SIGTERM\n"
		"  --rcs              do not record yet: wait for remote control commands (select,\n"
		"                     filename, start, stop, update) as the GUI does, on port\n"
		"                     --rcs-port N (default: the config's RCSPort, else 22345).\n"
		"                     Queries and RequiredStreams are the initial selection.\n"
		"                     Enter or Ctrl+C stops any recording and quits.\n"
		"\n"
		"File naming, relative to the study root:\n"
		"  --root DIR         study root (default: the config's, else the current folder)\n"
		"  --bids             BIDS name: [sourcedata/]sub-<sub>[/ses-<ses>]/<datatype>/...\n"
		"  --template TPL     name with placeholders %p %s %b %a %m %n %r %datetime %date %time\n"
		"  --sub, --ses, --task, --acq, --datatype LABEL\n"
		"                     BIDS entities (%p %s %b %a %m); --sub and --task are required for\n"
		"                     BIDS names. The datatype defaults to eeg.\n"
		"  --run N            run (%r) or experiment number (%n); default: the first unused,\n"
		"                     counting from 1. --run 0 leaves the run out of BIDS names.\n"
		"  --suffix LABEL     BIDS suffix (default: the datatype)\n"
		"  --no-sourcedata    do not put BIDS files under sourcedata/\n"
		"\n"
		"Exit codes: 1 usage, 2 stream not found, 3 file cannot be written, 4 recording incomplete.\n";
}

namespace {
const char *const value_options[] = {"-c", "--config", "-o", "--output", "--root", "--template",
	"--sub", "--ses", "--task", "--acq", "--datatype", "--run", "--suffix", "--rcs-port"};

int parse_run(const std::string &s) {
	size_t used = 0;
	int run = -1;
	try {
		run = std::stoi(s, &used);
	} catch (const std::exception &) {}
	if (used != s.size() || run < 0) throw CliUsageError("--run needs a number of 0 or more");
	return run;
}
} // namespace

CliPlan plan_cli(const std::vector<std::string> &args) {
	CliPlan plan;
	std::map<std::string, std::string> opt;
	bool bids = false, sourcedata = true;
	std::vector<std::string> positional;
	for (size_t i = 0; i < args.size(); ++i) {
		std::string a = args[i];
		if (a == "-h" || a == "--help") {
			plan.help = true;
			return plan;
		} else if (a == "--watch")
			plan.watch = true;
		else if (a == "--no-stdin")
			plan.read_stdin = false;
		else if (a == "--bids")
			bids = true;
		else if (a == "--no-sourcedata")
			sourcedata = false;
		else if (a == "--rcs")
			plan.rcs = true;
		else if (a.size() > 1 && a[0] == '-') {
			std::string value;
			if (const auto eq = a.find('='); eq != std::string::npos) {
				value = a.substr(eq + 1);
				a.resize(eq);
			} else if (i + 1 < args.size())
				value = args[++i];
			else
				throw CliUsageError(a + " needs a value");
			if (std::find(std::begin(value_options), std::end(value_options), a) == std::end(value_options))
				throw CliUsageError("Unknown option " + a);
			if (a == "-c") a = "--config";
			if (a == "-o") a = "--output";
			opt[a] = value;
		} else
			positional.push_back(a);
	}
	const auto has = [&](const char *key) { return opt.count(key) > 0; };
	plan.rcs = plan.rcs || has("--rcs-port");

	Config cfg;
	if (has("--config")) {
		const auto file = path_from_utf8(opt["--config"]);
		if (!fs::is_regular_file(file)) throw CliUsageError("Cannot find the config file " + opt["--config"]);
		cfg = Config::load(file);
		plan.required = cfg.get_list("RequiredStreams");
		std::vector<std::string> invalid;
		plan.sync_options = parse_sync_options(cfg.get_list("OnlineSync"), &invalid);
		for (const auto &entry : invalid) plan.warnings.push_back("Invalid OnlineSync entry: " + entry);
		plan.rcs_port = uint16_t(cfg.get_int("RCSPort", plan.rcs_port));
	}
	if (has("--rcs-port")) {
		const int port = std::atoi(opt["--rcs-port"].c_str());
		if (port < 1 || port > 65535) throw CliUsageError("--rcs-port needs a port number");
		plan.rcs_port = uint16_t(port);
	}

	// Where to record: -o, the legacy first argument, or a name built from a template.
	const bool generated = !has("--output") && (bids || has("--template") || has("--config") || plan.rcs);
	if (has("--output"))
		plan.output = path_from_utf8(opt["--output"]);
	else if (!generated) {
		if (positional.empty()) throw CliUsageError("No output file given");
		plan.output = path_from_utf8(positional.front());
		positional.erase(positional.begin());
	}
	plan.queries = positional;
	if (plan.queries.empty() && plan.required.empty() && !plan.rcs)
		throw CliUsageError("No streams to record: give a query or a config with RequiredStreams");
	if (!generated) return plan;

	CliNaming n;
	if (cfg.contains("StorageLocation")) {
		if (cfg.contains("StudyRoot") || cfg.contains("PathTemplate"))
			throw CliUsageError("StorageLocation cannot be used with StudyRoot or PathTemplate");
		const auto location = split_storage_location(cfg.get("StorageLocation"));
		n.root = location.root;
		n.tpl = location.path_template;
	}
	if (cfg.contains("StudyRoot")) n.root = cfg.get("StudyRoot");
	if (cfg.contains("PathTemplate")) n.tpl = cfg.get("PathTemplate");
	if (has("--root")) n.root = opt["--root"];
	if (has("--template")) n.tpl = opt["--template"];
	if (bids && has("--template")) throw CliUsageError("--bids and --template cannot be combined");
	n.bids = bids || n.tpl.empty(); // as in the GUI, a config without a template means BIDS

	n.fields.participant = opt["--sub"];
	n.fields.session = opt["--ses"];
	n.fields.task = opt["--task"];
	n.fields.acquisition = opt["--acq"];
	n.fields.datatype = has("--datatype") ? opt["--datatype"] : "eeg";
	n.fields.run_width = cfg.get_int("BidsRunDigits", 2);
	n.bids_options.use_sourcedata = sourcedata && cfg.get_bool("BidsSourcedata", true);
	n.bids_options.suffix = has("--suffix") ? opt["--suffix"] : cfg.get("BidsSuffix");
	if (has("--run")) n.run = parse_run(opt["--run"]);
	if (!plan.rcs) plan.output = next_output(n, plan.warnings); // remotely, names are made at start
	plan.naming = n;
	return plan;
}

fs::path next_output(const CliNaming &n, std::vector<std::string> &warnings) {
	TemplateFields fields = n.fields;
	std::string tpl = n.tpl;
	if (n.bids) {
		if (fields.participant.empty() || fields.task.empty())
			throw CliUsageError("BIDS file names need a participant (--sub) and a task (--task)");
		if (n.run != 0) fields.run = n.run.value_or(1); // the template has %r only if a run is set
		tpl = bids_template(fields, n.bids_options);
		for (const auto &p : validate_bids(fields, n.bids_options))
			warnings.push_back("The file name is not BIDS-compliant: " + p);
	} else
		fields.number = n.run.value_or(1);

	const fs::path base = path_from_utf8(n.root);
	const auto path_for = [&](const TemplateFields &f) { return base / path_from_utf8(expand_template(tpl, f)); };
	if (!n.run && tpl.find(n.bids ? "%r" : "%n") != std::string::npos)
		(n.bids ? fields.run : fields.number) = find_next_free_run([&](int run) {
			auto f = fields;
			(n.bids ? f.run : f.number) = run;
			return path_for(f);
		});
	return path_for(fields);
}

void apply_filename_options(
	CliNaming &n, const std::vector<std::pair<std::string, std::string>> &options) {
	n.run.reset();
	for (const auto &[option, value] : options) {
		if (option == "root") n.root = value;
		else if (option == "template") {
			n.bids = false;
			n.tpl = value;
		} else if (option == "task") n.fields.task = value;
		else if (option == "run") n.run = std::max(0, std::atoi(value.c_str()));
		else if (option == "participant") n.fields.participant = value;
		else if (option == "session") n.fields.session = value;
		else if (option == "acquisition") n.fields.acquisition = value;
		else if (option == "suffix") n.bids_options.suffix = value;
		else if (option == "modality") {
			n.fields.datatype = value;
			for (auto &c : n.fields.datatype) c = char(std::tolower(static_cast<unsigned char>(c)));
		}
	}
}
