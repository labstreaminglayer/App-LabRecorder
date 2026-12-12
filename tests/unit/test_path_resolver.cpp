#include "check.hpp"
#include "lslrecorder/path_resolver.hpp"

#include <fstream>

using namespace lslrecorder;
namespace fs = std::filesystem;

static TemplateFields sample() {
	TemplateFields f;
	f.participant = "P001";
	f.task = "Rest";
	f.datatype = "eeg";
	f.run = 1;
	f.time = std::chrono::system_clock::from_time_t(1797102309); // 2026-12-12T19:05:09Z
	return f;
}

static void expand() {
	TemplateFields f = sample();
	f.session = "S1";
	f.acquisition = "hd";
	f.number = 7;
	CHECK_EQ(expand_template("%p/%s/%b_%a_%m_%r_%n.xdf", f), "P001/S1/Rest_hd_eeg_01_007.xdf");
	CHECK_EQ(expand_template("%datetime %date %time", f), "2026-12-12T190509Z 2026-12-12 190509Z");
	f.run_width = 0;
	f.run = 12;
	CHECK_EQ(expand_template("run-%r", f), "run-12");
	// Unset counters and unknown placeholders stay as they are; trailing '%' is kept.
	f.run.reset();
	f.number.reset();
	CHECK_EQ(expand_template("  %r_%n_%x_100%  ", f), "%r_%n_%x_100%");
	// Substituted values are not expanded again.
	f.participant = "%s";
	CHECK_EQ(expand_template("%p", f), "%s");
}

static void bids() {
	TemplateFields f = sample();
	BidsOptions o;
	CHECK_EQ(bids_template(f, o), "sourcedata/sub-%p/%m/sub-%p_task-%b_run-%r_%m.xdf");
	CHECK_EQ(expand_template(bids_template(f, o), f),
		"sourcedata/sub-P001/eeg/sub-P001_task-Rest_run-01_eeg.xdf");

	f.session = "S1";
	f.acquisition = "hd";
	f.run.reset();
	f.datatype = "beh";
	o.use_sourcedata = false;
	o.suffix = "physio";
	o.recording = "eye1";
	o.extension = ".xdfz";
	CHECK_EQ(expand_template(bids_template(f, o), f),
		"sub-P001/ses-S1/beh/sub-P001_ses-S1_task-Rest_acq-hd_recording-eye1_physio.xdfz");
	CHECK(validate_bids(f, o).empty());

	f = sample();
	o = {};
	f.participant = "sub-01";
	f.session = "S 1";
	f.task.clear();
	const auto problems = validate_bids(f, o);
	CHECK_EQ(problems.size(), size_t(3));
	CHECK(problems.size() == 3 && problems[0].find("prefix") != std::string::npos);
	f.participant.clear();
	f.task = "x";
	f.session.clear();
	CHECK_EQ(validate_bids(f, o).size(), size_t(1));

	CHECK_EQ(sanitize_label("sub-P_01", "sub"), "P01");
	CHECK_EQ(sanitize_label("Rest State-2"), "RestState2");
	CHECK_EQ(sanitize_label("subject", "sub"), "subject");
}

static void storage_location() {
	auto s = split_storage_location("C:/Recordings/Study/expi_%n/blockvar_%b.xdf");
	CHECK_EQ(s.root, "C:/Recordings/Study");
	CHECK_EQ(s.path_template, "expi_%n/blockvar_%b.xdf");
	s = split_storage_location("C:\\Data\\%p\\x.xdf");
	CHECK_EQ(s.root, "C:\\Data");
	CHECK_EQ(s.path_template, "%p\\x.xdf");
	s = split_storage_location("/data/untitled.xdf");
	CHECK_EQ(s.root, "/data");
	CHECK_EQ(s.path_template, "untitled.xdf");
	s = split_storage_location("/%p.xdf");
	CHECK_EQ(s.root, "/");
	s = split_storage_location("untitled.xdf");
	CHECK_EQ(s.root, "");
	CHECK_EQ(s.path_template, "untitled.xdf");
}

static void output_paths() {
	const fs::path dir = fs::temp_directory_path() / "lslrecorder_test_paths";
	fs::remove_all(dir);
	const fs::path file = dir / u8"süb-ü" / "rec.v1.xdf"; // non-ASCII folder (#117)

	CHECK(!prepare_output_path(file, CollisionPolicy::RenameExisting));
	CHECK(fs::is_directory(file.parent_path()));
	std::ofstream(file) << "first";
	auto moved = prepare_output_path(file, CollisionPolicy::RenameExisting);
	CHECK(moved && moved->filename() == "rec.v1_old1.xdf" && !fs::exists(file));
	std::ofstream(file) << "second";
	moved = prepare_output_path(file, CollisionPolicy::RenameExisting);
	CHECK(moved && moved->filename() == "rec.v1_old2.xdf");

	std::ofstream(file) << "third";
	bool threw = false;
	try {
		prepare_output_path(file, CollisionPolicy::FailIfExists);
	} catch (const std::exception &) { threw = true; }
	CHECK(threw && fs::exists(file));
	CHECK(!prepare_output_path(file, CollisionPolicy::Overwrite));
	threw = false;
	try {
		prepare_output_path(file.parent_path(), CollisionPolicy::Overwrite);
	} catch (const std::exception &) { threw = true; }
	CHECK(threw);

	const auto run_path = [&](int run) { return dir / ("run" + std::to_string(run)); };
	CHECK_EQ(find_next_free_run(run_path), 1);
	std::ofstream(run_path(1));
	std::ofstream(run_path(2));
	CHECK_EQ(find_next_free_run(run_path), 3);
	CHECK_EQ(find_next_free_run(run_path, 1, 2), 2);
	fs::remove_all(dir);
}

int main() {
	expand();
	bids();
	storage_location();
	output_paths();
	if (check_failures) std::cerr << check_failures << " check(s) failed\n";
	return check_failures ? 1 : 0;
}
