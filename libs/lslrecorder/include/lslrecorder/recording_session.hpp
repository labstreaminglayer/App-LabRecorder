#pragma once
// Records a set of LSL streams into an IDataWriter. Pure C++20 (liblsl + std), no Qt.

#include <lslrecorder/data_writer.hpp>

#include <chrono>
#include <functional>
#include <future>
#include <lsl_cpp.h>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace lslrecorder {

/// What happens to data still in flight when Stop is requested.
enum class StopPolicy {
	/// Keep collecting until each stream has delivered the samples stamped before the stop time,
	/// then close. Samples stamped after the stop time are dropped. A stream that makes no
	/// progress, or is too far behind to get there, gets a bounded grace (SessionTiming) and is
	/// flagged as ended early.
	CatchUpToCutoff,
	/// Write whatever the inlets hold at Stop, including samples stamped after it, then close.
	DrainBuffered,
	/// Close as soon as possible. Samples still buffered in the inlets are discarded.
	Immediate,
};

enum class LogLevel { Info, Warning, Error };
/// Receives one complete line (no trailing newline) per call. Calls are serialized.
using LogSink = std::function<void(LogLevel, const std::string &)>;

struct SessionTiming {
	std::chrono::milliseconds pull_interval{500};        ///< between pulls while recording
	std::chrono::milliseconds checkpoint_interval{10000}; ///< between IDataWriter::checkpoint()
	std::chrono::milliseconds offset_interval{5000};      ///< between clock offset measurements
	std::chrono::milliseconds resolve_interval{1000};     ///< between watchlist checks
	std::chrono::milliseconds max_open_wait{5000};        ///< before reporting a slow subscription
	std::chrono::milliseconds max_headers_wait{10000};    ///< for other streams' headers at start
	// Stop (CatchUpToCutoff):
	std::chrono::milliseconds reorder_grace{150};     ///< after a sample past the stop time arrived
	std::chrono::milliseconds sparse_grace{500};      ///< irregular stream without new pre-stop data
	std::chrono::milliseconds inactivity_grace{2000}; ///< regular stream without new pre-stop data
	/// A stream further behind than this has lost samples or is stamped with another clock: inlets
	/// ask for at most 360 s of queued data.
	std::chrono::milliseconds max_lag{360000};
};

struct SessionOptions {
	std::vector<std::string> watchfor;       ///< LSL predicates to record as soon as they appear
	std::map<std::string, int> sync_options; ///< "name (hostname)" -> lsl::proc_* flags
	bool collect_offsets = true;
	StopPolicy stop_policy = StopPolicy::CatchUpToCutoff;
	LogSink log; ///< default: Info lines to stdout, the rest to stderr
	SessionTiming timing;
};

/// Parses OnlineSync config entries, "name (hostname) post_clocksync post_dejitter ...", into
/// SessionOptions::sync_options. Entries with fewer than two words are skipped and listed in
/// `invalid`.
std::map<std::string, int> parse_sync_options(
	const std::vector<std::string> &entries, std::vector<std::string> *invalid = nullptr);

struct StreamStatus {
	enum class Phase {
		Connecting, ///< subscribing and fetching the stream header
		Recording,
		CatchingUp, ///< stopping; pre-stop samples are still arriving
		Waiting,    ///< stopping; no pre-stop samples arrived recently
		Closing,    ///< collection ended; footer pending
		Done,
	};
	StreamId id = 0;
	std::string name, source_id, hostname;
	Phase phase = Phase::Connecting;
	bool connect_timed_out = false; ///< subscription timed out and no data has arrived since
	uint64_t sample_count = 0;
	std::chrono::steady_clock::time_point last_data{}; ///< default-constructed until data arrives
	std::string end_reason;   ///< why collection ended, once it has
	bool ended_early = false; ///< ended without confirming that all pre-stop data arrived
};

struct SessionStatus {
	bool stop_requested = false;
	bool finished = false; ///< all workers ended and the writer was closed
	std::vector<StreamStatus> streams;
	std::vector<std::string> unmatched_queries; ///< watchlist entries no stream has matched yet
	/// Since Stop: the longest time an unfinished stream has gone without progress.
	std::chrono::milliseconds idle{0};
};

class RecordingSession {
public:
	/// Starts recording at once. `writer` must be open; the session closes it when finished.
	RecordingSession(std::unique_ptr<IDataWriter> writer, const std::vector<lsl::stream_info> &streams,
		SessionOptions options = {});
	/// Requests Stop if that has not happened yet and returns without waiting: finishing the file
	/// continues in the background. Call wait() before the process exits.
	~RecordingSession();
	RecordingSession(const RecordingSession &) = delete;
	RecordingSession &operator=(const RecordingSession &) = delete;

	/// Fix the stop time and start finishing the file according to the StopPolicy. Returns at once.
	void request_stop() noexcept;
	/// Stop catching up: write what is already buffered, then the footers, then close.
	void finish_now() noexcept;

	SessionStatus status() const;
	/// Wait until the writer is closed, at most `timeout`. Returns whether it is.
	bool wait_for(std::chrono::milliseconds timeout) const;
	void wait() const;
	/// Once finished: empty on success, otherwise what went wrong.
	std::string error() const;

private:
	struct Impl;
	std::shared_ptr<Impl> impl_; // shared with every worker thread, so none can outlive its state
	std::shared_future<std::string> done_;
};

} // namespace lslrecorder
