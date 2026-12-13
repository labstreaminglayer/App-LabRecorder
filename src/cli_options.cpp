#include "cli_options.hpp"

#include <lslrecorder/config.hpp>
#include <lslrecorder/path_resolver.hpp>
#include <lslrecorder/recording_session.hpp>

#include <algorithm>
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
	"--sub", "--ses", "--task", "--acq", "--datatype", "--run", "--suffix"};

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

	Config cfg;
	if (has("--config")) {
		const auto file = path_from_utf8(opt["--config"]);
		if (!fs::is_regular_file(file)) throw CliUsageError("Cannot find the config file " + opt["--config"]);
		cfg = Config::load(file);
		plan.required = cfg.get_list("RequiredStreams");
		std::vector<std::string> invalid;
		plan.sync_options = parse_sync_options(cfg.get_list("OnlineSync"), &invalid);
		for (const auto &entry : invalid) plan.warnings.push_back("Invalid OnlineSync entry: " + entry);
	}

	// Where to record: -o, the legacy first argument, or a name built from a template.
	const bool generated = !has("--output") && (bids || has("--template") || has("--config"));
	if (has("--output"))
		plan.output = path_from_utf8(opt["--output"]);
	else if (!generated) {
		if (positional.empty()) throw CliUsageError("No output file given");
		plan.output = path_from_utf8(positional.front());
		positional.erase(positional.begin());
	}
	plan.queries = positional;
	if (plan.queries.empty() && plan.required.empty())
		throw CliUsageError("No streams to record: give a query or a config with RequiredStreams");
	if (!generated) return plan;

	std::string root, tpl;
	if (cfg.contains("StorageLocation")) {
		if (cfg.contains("StudyRoot") || cfg.contains("PathTemplate"))
			throw CliUsageError("StorageLocation cannot be used with StudyRoot or PathTemplate");
		const auto location = split_storage_location(cfg.get("StorageLocation"));
		root = location.root;
		tpl = location.path_template;
	}
	if (cfg.contains("StudyRoot")) root = cfg.get("StudyRoot");
	if (cfg.contains("PathTemplate")) tpl = cfg.get("PathTemplate");
	if (has("--root")) root = opt["--root"];
	if (has("--template")) tpl = opt["--template"];
	if (bids && has("--template")) throw CliUsageError("--bids and --template cannot be combined");
	bids = bids || tpl.empty(); // as in the GUI, a config without a template means BIDS

	TemplateFields fields;
	fields.participant = opt["--sub"];
	fields.session = opt["--ses"];
	fields.task = opt["--task"];
	fields.acquisition = opt["--acq"];
	fields.datatype = has("--datatype") ? opt["--datatype"] : "eeg";
	fields.run_width = cfg.get_int("BidsRunDigits", 2);
	std::optional<int> run;
	if (has("--run")) run = parse_run(opt["--run"]);

	if (bids) {
		if (fields.participant.empty() || fields.task.empty())
			throw CliUsageError("BIDS file names need --sub and --task");
		BidsOptions bo;
		bo.use_sourcedata = sourcedata && cfg.get_bool("BidsSourcedata", true);
		bo.suffix = has("--suffix") ? opt["--suffix"] : cfg.get("BidsSuffix");
		if (run != 0) fields.run = run.value_or(1); // the template has %r only if a run is set
		tpl = bids_template(fields, bo);
		for (const auto &p : validate_bids(fields, bo))
			plan.warnings.push_back("The file name is not BIDS-compliant: " + p);
	} else
		fields.number = run.value_or(1);

	const fs::path base = path_from_utf8(root);
	const auto path_for = [&](const TemplateFields &f) { return base / path_from_utf8(expand_template(tpl, f)); };
	const char *counter = bids ? "%r" : "%n";
	if (!run && tpl.find(counter) != std::string::npos)
		(bids ? fields.run : fields.number) = find_next_free_run([&](int n) {
			auto f = fields;
			(bids ? f.run : f.number) = n;
			return path_for(f);
		});
	plan.output = path_for(fields);
	return plan;
}
