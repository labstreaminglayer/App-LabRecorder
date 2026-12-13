#pragma once
// Which streams to record: discovered streams, the user's selection, and selected streams that are
// offline. Pure C++20, no Qt. Not thread-safe.

#include <lsl_cpp.h>

#include <optional>
#include <string>
#include <vector>

namespace lslrecorder {

/// The metadata that tells one stream apart from another.
struct StreamIdentity {
	std::string name, type, source_id, hostname, session_id;

	static StreamIdentity of(const lsl::stream_info &info);
	/// Same name, type, hostname and source_id; without a source_id on either side, same name,
	/// type, hostname and session_id.
	bool matches(const lsl::stream_info &info) const;
	/// "name (hostname)", the form used in the stream list and in RequiredStreams.
	std::string label() const;
};

std::string stream_label(const lsl::stream_info &info);

class StreamSelector {
public:
	/// A stream seen in the last update.
	struct Available {
		StreamIdentity identity;
		bool checked = false;
	};
	/// A selected or required stream that is not currently available.
	struct Missing {
		std::string label;
		bool checked = true;
		/// Configured requirements have only a label; streams that went offline keep their identity.
		std::optional<StreamIdentity> last_known;
		bool matches(const lsl::stream_info &info) const;
	};
	enum class SelectResult { Selected, NoMatches, InvalidQuery };

	/// Replaces the missing list with these "name (hostname)" labels, all checked.
	void require(const std::vector<std::string> &labels);

	/// Reconciles with the streams found now. A missing stream that appears is available again with
	/// its selection; a checked stream that disappears becomes missing. Returns the found streams
	/// that are checked, in the order given.
	std::vector<lsl::stream_info> update(const std::vector<lsl::stream_info> &found);
	/// update() with lsl::resolve_streams(timeout).
	std::vector<lsl::stream_info> refresh(double timeout = 1.0);

	/// Checks these streams, adding any not yet listed, and drops missing entries they satisfy.
	void select(const std::vector<lsl::stream_info> &matched);
	/// Checks the streams matching an LSL query (e.g. "source_id='abc'"). The selection is unchanged
	/// if the query is invalid or nothing matches.
	SelectResult select(const std::string &query, double timeout = 1.0);
	void set_all(bool checked);

	bool any_checked() const;
	/// Labels of the checked missing streams.
	std::vector<std::string> missing_labels() const;
	/// One LSL query per checked missing stream, in missing_labels() order, for
	/// SessionOptions::watchfor. Uses the full identity when known, else the label's name/hostname.
	std::vector<std::string> watch_queries() const;
	/// Labels of all checked streams, missing then available, for RequiredStreams.
	std::vector<std::string> required_labels() const;

	std::vector<Available> available;
	std::vector<Missing> missing;
};

} // namespace lslrecorder
