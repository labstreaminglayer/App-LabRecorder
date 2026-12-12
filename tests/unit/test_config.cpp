#include "check.hpp"
#include "lslrecorder/config.hpp"

#include <fstream>

using namespace lslrecorder;
namespace fs = std::filesystem;

static const fs::path dir = fs::temp_directory_path() / "lslrecorder_test_config";

static Config parse(const std::string &text) {
	std::ofstream(dir / "in.cfg", std::ios::binary) << text;
	return Config::load(dir / "in.cfg");
}

static void reading() {
	const Config c = parse("\xEF\xBB\xBF; comment\n"
						   "# also a comment\n"
						   "[General]\n"
						   "SessionBlocks=\"T1\", \"T 2\" , T3 ; trailing comment\n"
						   "requiredstreams=\"A (host), B\"\n"
						   "StorageLocation = \"C:/Rec/exp%n/b_%b.xdf\"\n"
						   "StudyRoot=C:\\Recordings\\new\n"
						   "Escaped=\"a\\\"b\\\\c\"\n"
						   "Empty=\n"
						   "EmptyList=@Invalid()\n"
						   "RCSEnabled=false\n"
						   "AutoStart=1\n"
						   "RCSPort = 22345\n"
						   "[Other]\n"
						   "Key=v\n");
	const std::vector<std::string> blocks{"T1", "T 2", "T3"};
	CHECK(c.get_list("SessionBlocks") == blocks);
	CHECK(c.get_list("RequiredStreams") == std::vector<std::string>{"A (host), B"});
	CHECK_EQ(c.get("storagelocation"), "C:/Rec/exp%n/b_%b.xdf");
	CHECK_EQ(c.get("StudyRoot"), "C:\\Recordings\\new");
	CHECK_EQ(c.get("Escaped"), "a\"b\\c");
	CHECK_EQ(c.get("SessionBlocks"), "T1, T 2, T3");
	CHECK(c.contains("Empty") && c.get_list("Empty").empty());
	CHECK(c.contains("EmptyList") && c.get_list("EmptyList").empty());
	CHECK(!c.get_bool("RCSEnabled", true));
	CHECK(c.get_bool("AutoStart", false));
	CHECK(c.get_bool("Missing", true));
	CHECK_EQ(c.get_int("RCSPort", 0), 22345);
	CHECK_EQ(c.get_int("StudyRoot", -1), -1);
	CHECK_EQ(c.get("Other/Key"), "v");
	CHECK(!c.contains("Key"));
	CHECK(c.get_list("BidsModalities", {"eeg"}) == std::vector<std::string>{"eeg"});
	CHECK(Config::load(dir / "does-not-exist.cfg").get("x", "fb") == "fb");
}

static void round_trip() {
	Config c = parse("Keep=1\nPathTemplate=old.xdf\n");
	const std::vector<std::string> streams{"A (h)", "with, comma", "q\"uote", " pad ", "C:\\x"};
	c.set_list("RequiredStreams", streams);
	c.set_list("None", {});
	c.set("StudyRoot", "C:/Study");
	c.remove("pathtemplate");
	c.save(dir / "out.cfg");
	const Config r = Config::load(dir / "out.cfg");
	CHECK(r.get_list("RequiredStreams") == streams);
	CHECK(r.contains("None") && r.get_list("None").empty());
	CHECK_EQ(r.get("StudyRoot"), "C:/Study");
	CHECK_EQ(r.get_int("Keep", 0), 1);
	CHECK(!r.contains("PathTemplate"));
	CHECK(!fs::exists(dir / "out.cfg.tmp"));
}

int main() {
	fs::remove_all(dir);
	fs::create_directories(dir);
	reading();
	round_trip();
	fs::remove_all(dir);
	if (check_failures) std::cerr << check_failures << " check(s) failed\n";
	return check_failures ? 1 : 0;
}
