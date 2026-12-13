// StreamSelector: identity, missing-stream tracking and watchlist queries. Mostly offline; the
// query test uses real outlets on this machine.
#include "check.hpp"

#include <lslrecorder/stream_selector.hpp>

#include <algorithm>
#include <random>
#include <regex>

using namespace lslrecorder;
using Result = StreamSelector::SelectResult;

static lsl::stream_info info(const std::string &name, const std::string &id) {
	return lsl::stream_info(name, "Test", 1, 0, lsl::cf_float32, id);
}

static bool has(const std::vector<std::string> &v, const std::string &s) {
	return std::find(v.begin(), v.end(), s) != v.end();
}

static bool only(const std::vector<lsl::stream_info> &v, const std::string &id) {
	return v.size() == 1 && v.front().source_id() == id;
}

// Two streams that differ only by source_id stay apart, whatever order they are listed in.
static void source_ids() {
	const auto anonymous = info("Twin", ""), identified = info("Twin", "different-source");
	for (bool reverse : {false, true}) {
		StreamSelector sel;
		sel.update(reverse ? std::vector{identified, anonymous} : std::vector{anonymous, identified});
		CHECK_EQ(sel.available.size(), 2u);
		CHECK(!sel.any_checked());
		sel.select({identified});
		CHECK(only(sel.update({anonymous, identified}), "different-source"));
	}
}

static void missing_selection() {
	const auto intended = info("Intended", "intended");
	const std::string missing = "Missing (" + intended.hostname() + ")";
	StreamSelector sel;
	sel.require({missing, missing});
	CHECK_EQ(sel.missing.size(), 1u);
	CHECK(has(sel.missing_labels(), missing));

	sel.set_all(false);
	CHECK(!sel.any_checked());
	sel.update({intended});
	CHECK(!sel.any_checked()); // update does not reselect a missing stream
	sel.require({missing});
	CHECK(has(sel.missing_labels(), missing));

	sel.set_all(false);
	sel.select({intended});
	CHECK(only(sel.update({intended}), "intended"));
	CHECK_EQ(sel.missing.size(), 1u);
	CHECK(!sel.missing.front().checked);
	CHECK(sel.watch_queries().empty()); // unchecked missing streams are not watched
	CHECK(!has(sel.required_labels(), missing));
	CHECK(has(sel.required_labels(), "Intended (" + intended.hostname() + ")"));

	sel.set_all(true);
	sel.update({intended});
	CHECK(has(sel.missing_labels(), missing));
	CHECK_EQ(sel.watch_queries().size(), 1u);

	// The missing stream appears, but stays unselected.
	sel.set_all(false);
	sel.select({intended});
	const auto late = info("Missing", "excluded-late");
	CHECK(only(sel.update({intended, late}), "intended"));
	CHECK(sel.missing.empty());
	CHECK_EQ(sel.available.size(), 2u);
}

// A selected stream that goes offline is remembered by identity, not by label.
static void reconnect_identity() {
	const auto a = info("ReconnectTwin", "source-A"), b = info("ReconnectTwin", "source-B");
	StreamSelector sel;
	sel.select({a});
	CHECK(only(sel.update({a}), "source-A"));
	CHECK(sel.update({}).empty());
	CHECK_EQ(sel.missing_labels().size(), 1u);
	CHECK(sel.update({b}).empty()); // same label, different source
	CHECK_EQ(sel.missing_labels().size(), 1u);
	const auto queries = sel.watch_queries();
	CHECK(queries.size() == 1 && a.matches_query(queries.front().c_str()) &&
		  !b.matches_query(queries.front().c_str()));
	CHECK(only(sel.update({a}), "source-A"));
	sel.update({b});
	sel.select({b});
	CHECK_EQ(sel.missing_labels().size(), 1u); // selecting B kept A pending
}

static void watch_queries() {
	// Metadata quoting and the empty-ID fallback: rows with equal labels keep their own identity.
	for (const std::string id : {std::string(), std::string("source-'\"A")}) {
		const auto original = info("Quoted '\" stream", id), other = info("Quoted '\" stream", "other");
		StreamSelector sel;
		sel.missing = {{"same label", true, StreamIdentity::of(original)},
			{"same label", false, StreamIdentity::of(other)}};
		const auto queries = sel.watch_queries();
		CHECK(queries.size() == 1 && original.matches_query(queries.front().c_str()) &&
			  !other.matches_query(queries.front().c_str()));
	}
	// Configured labels: "name (hostname)" or a bare name.
	StreamSelector sel;
	sel.require({"EEG (lab-pc)", "Markers"});
	const auto queries = sel.watch_queries();
	CHECK_EQ(queries.size(), 2u);
	CHECK_EQ(queries[0], std::string("name='EEG' and hostname='lab-pc'"));
	CHECK_EQ(queries[1], std::string("name='Markers'"));
}

// The same program on two PCs, with a fixed source_id: two streams (#99).
static lsl::stream_info on_host(const lsl::stream_info &src, const std::string &host) {
	std::string xml = src.as_xml(); // an unpublished info has an empty hostname and uid
	const auto set = [&](const std::string &tag, const std::string &value) {
		const std::regex element("<" + tag + R"(\s*/>|<)" + tag + ">[^<]*</" + tag + ">");
		xml = std::regex_replace(xml, element, "<" + tag + ">" + value + "</" + tag + ">");
	};
	set("hostname", host);
	set("uid", "uid-" + host); // from_xml requires one
	return lsl::stream_info::from_xml(xml);
}

static void same_source_id_on_two_hosts() {
	const auto a = on_host(info("RDA", "fixed"), "pc-a"), b = on_host(info("RDA", "fixed"), "pc-b");
	CHECK_EQ(a.hostname(), std::string("pc-a"));
	StreamSelector sel;
	sel.update({a, b});
	CHECK_EQ(sel.available.size(), 2u);
	sel.select({b});
	CHECK(only(sel.update({a, b}), "fixed") && sel.update({a, b}).front().hostname() == "pc-b");
	sel.set_all(true);
	CHECK_EQ(sel.update({a, b}).size(), 2u);
	// pc-b goes offline: its stream on pc-a does not stand in for it.
	CHECK_EQ(sel.update({a}).size(), 1u);
	const auto queries = sel.watch_queries();
	CHECK(queries.size() == 1 && b.matches_query(queries.front().c_str()) &&
		  !a.matches_query(queries.front().c_str()));
}

static void live_queries() {
	const std::string id = "selector-" + std::to_string(std::random_device{}());
	lsl::stream_outlet outlet(info("SelectorLive", id));
	StreamSelector sel;
	CHECK(sel.select("name='unterminated") == Result::InvalidQuery);
	CHECK(sel.select("source_id='" + id + "-absent'") == Result::NoMatches);
	CHECK(!sel.any_checked());
	CHECK(sel.select("source_id='" + id + "'", 5.0) == Result::Selected);
	CHECK(sel.select("name='unterminated") == Result::InvalidQuery); // selection kept
	const auto selected = sel.refresh(2.0);
	CHECK(std::count_if(selected.begin(), selected.end(),
			  [&](const auto &s) { return s.source_id() == id; }) == 1);
}

int main() {
	// Before any other liblsl call: keep discovery on this machine and liblsl quiet.
	lsl_set_config_content("[multicast]\nResolveScope = machine\n[log]\nlevel = -2\n");
	source_ids();
	missing_selection();
	reconnect_identity();
	watch_queries();
	same_source_id_on_two_hosts();
	live_queries();
	if (check_failures) std::cerr << check_failures << " check(s) failed\n";
	return check_failures ? 1 : 0;
}
