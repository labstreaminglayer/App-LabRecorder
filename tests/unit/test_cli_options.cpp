#include "check.hpp"
#include "cli_options.hpp"

#include <lslrecorder/config.hpp>

#include <fstream>
#include <lsl_cpp.h>
#include <random>

namespace fs = std::filesystem;
using Args = std::vector<std::string>;

static bool throws(const Args &args) {
	try {
		plan_cli(args);
	} catch (const CliUsageError &) { return true; }
	return false;
}

static std::string out(const Args &args) { return plan_cli(args).output.generic_string(); }

int main() {
	const fs::path tmp = fs::temp_directory_path() / ("cli-options-" + std::to_string(std::random_device{}()));
	fs::create_directories(tmp);
	const std::string root = tmp.generic_string();

	// Legacy form: output file, then queries.
	auto plan = plan_cli({"out.xdf", "type='EEG'", "name='Markers'"});
	CHECK_EQ(plan.output.generic_string(), std::string("out.xdf"));
	CHECK_EQ(plan.queries.size(), 2u);
	CHECK(plan.read_stdin && !plan.watch && !plan.help);
	CHECK(throws({}));
	CHECK(throws({"out.xdf"})); // nothing to record
	CHECK(plan_cli({"-h"}).help);

	plan = plan_cli({"--watch", "--no-stdin", "-o", "a.xdf", "q1", "q2"});
	CHECK(plan.watch && !plan.read_stdin);
	CHECK_EQ(plan.output.generic_string(), std::string("a.xdf"));
	CHECK_EQ(plan.queries.size(), 2u);
	CHECK(throws({"--bogus", "x", "a.xdf", "q"}));
	CHECK(throws({"a.xdf", "q", "-o"})); // missing value

	// Non-ASCII names survive as UTF-8.
	CHECK_EQ(path_to_utf8(plan_cli({"-o", "r\xC3\xAB" "c \xC3\xBC.xdf", "q"}).output),
		std::string("r\xC3\xAB" "c \xC3\xBC.xdf"));

	// BIDS names; the run defaults to the first unused one.
	CHECK(throws({"--bids", "--task", "rest", "q"}));
	const Args bids = {"--bids", "--root=" + root, "--sub", "P01", "--task", "rest", "q"};
	const std::string first = root + "/sourcedata/sub-P01/eeg/sub-P01_task-rest_run-01_eeg.xdf";
	CHECK_EQ(out(bids), first);
	fs::create_directories(fs::path(first).parent_path());
	std::ofstream(first).put('x');
	CHECK_EQ(out(bids), root + "/sourcedata/sub-P01/eeg/sub-P01_task-rest_run-02_eeg.xdf");
	auto with = [&](Args extra) {
		Args a = bids;
		a.insert(a.begin(), extra.begin(), extra.end());
		return a;
	};
	CHECK_EQ(out(with({"--run", "0"})), root + "/sourcedata/sub-P01/eeg/sub-P01_task-rest_eeg.xdf");
	CHECK_EQ(out(with({"--run", "3", "--ses", "S1", "--datatype", "beh", "--suffix", "physio",
				 "--no-sourcedata"})),
		root + "/sub-P01/ses-S1/beh/sub-P01_ses-S1_task-rest_run-03_physio.xdf");
	CHECK(throws(with({"--run", "x"})));
	CHECK(throws(with({"--template", "x.xdf"})));
	CHECK(plan_cli({"--bids", "--root", root, "--sub", "P_01", "--task", "rest", "q"}).warnings.size() == 1);

	// Templates count %n up past existing files.
	const Args legacy = {"--root", root, "--template", "exp%n/%p_%b.xdf", "--sub", "P1", "--task", "T", "q"};
	CHECK_EQ(out(legacy), root + "/exp001/P1_T.xdf");
	fs::create_directories(tmp / "exp001");
	std::ofstream(tmp / "exp001/P1_T.xdf").put('x');
	CHECK_EQ(out(legacy), root + "/exp002/P1_T.xdf");

	// Config files.
	CHECK(throws({"-c", root + "/missing.cfg", "q"}));
	const auto cfg_path = tmp / "LabRecorder.cfg";
	lslrecorder::Config cfg;
	cfg.set("StudyRoot", root + "/study");
	cfg.set_list("RequiredStreams", {"EEG (pc1)", "Markers (pc2)"});
	cfg.set_list("OnlineSync", {"EEG (pc1) post_clocksync post_dejitter", "bad"});
	cfg.set("BidsSuffix", "physio");
	cfg.set("BidsSourcedata", "false");
	cfg.save(cfg_path);
	plan = plan_cli({"-c", cfg_path.string(), "--sub", "P01", "--task", "rest"});
	CHECK_EQ(plan.required.size(), 2u);
	CHECK(plan.queries.empty());
	CHECK_EQ(plan.sync_options["EEG (pc1)"], lsl::post_clocksync | lsl::post_dejitter);
	CHECK_EQ(plan.warnings.size(), 1u); // the "bad" OnlineSync entry
	CHECK_EQ(plan.output.generic_string(), root + "/study/sub-P01/eeg/sub-P01_task-rest_run-01_physio.xdf");
	CHECK(throws({"-c", cfg_path.string()})); // BIDS without --sub and --task
	CHECK_EQ(out({"-c", cfg_path.string(), "-o", "x.xdf"}), std::string("x.xdf"));

	cfg.set("PathTemplate", "block_%b.xdf");
	cfg.save(cfg_path);
	CHECK_EQ(out({"-c", cfg_path.string(), "--task", "rest"}), root + "/study/block_rest.xdf");
	cfg.set("StorageLocation", "C:/x/%b.xdf");
	cfg.save(cfg_path);
	CHECK(throws({"-c", cfg_path.string(), "--task", "rest"}));

	// Remote control: nothing to record yet, names are made at each start.
	plan = plan_cli({"--rcs"});
	CHECK(plan.rcs && plan.output.empty() && plan.naming && plan.naming->bids);
	CHECK_EQ(plan.rcs_port, 22345);
	CHECK_EQ(plan_cli({"--rcs-port", "1234"}).rcs_port, 1234);
	CHECK(plan_cli({"--rcs-port=1234"}).rcs);
	CHECK(throws({"--rcs-port", "0"}));
	auto naming = *plan.naming;
	std::vector<std::string> warnings;
	bool threw = false;
	try {
		next_output(naming, warnings);
	} catch (const CliUsageError &) { threw = true; }
	CHECK(threw); // no participant and task yet
	apply_filename_options(naming, {{"root", root}, {"participant", "P01"}, {"task", "rest"},
		{"modality", "BEH"}, {"suffix", "physio"}});
	CHECK_EQ(next_output(naming, warnings).generic_string(),
		root + "/sourcedata/sub-P01/beh/sub-P01_task-rest_run-01_physio.xdf");
	// The README's example; {run:} applies to this command only.
	apply_filename_options(naming, {{"root", root}, {"template", "exp%n/%p_block_%b.xdf"},
		{"run", "2"}, {"participant", "P003"}, {"task", "MemoryGuided"}});
	CHECK_EQ(next_output(naming, warnings).generic_string(), root + "/exp002/P003_block_MemoryGuided.xdf");
	apply_filename_options(naming, {{"task", "Rest"}});
	CHECK_EQ(next_output(naming, warnings).generic_string(), root + "/exp001/P003_block_Rest.xdf");
	CHECK(warnings.empty());

	fs::remove_all(tmp);
	return check_failures ? 1 : 0;
}
