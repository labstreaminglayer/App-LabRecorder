#include <lslrecorder/recording_session.hpp>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <iostream>
#include <limits>
#include <list>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <type_traits>

namespace lslrecorder {
namespace {

using Clock = std::chrono::steady_clock;
using Phase = StreamStatus::Phase;
using inlet_p = std::shared_ptr<lsl::stream_inlet>;

// Blocking liblsl calls are issued in slices of this many seconds so that Stop is noticed promptly.
constexpr double poll_slice = 0.2;
// While stopping, streams look for late samples this often.
constexpr auto stop_poll = std::chrono::milliseconds(20);
// For status only: a stopping stream that advanced this recently is "catching up".
constexpr auto recent_progress = std::chrono::milliseconds(500);
// Values per pull. Bounds memory and stop latency, not throughput: a full batch is followed by
// another one at once.
constexpr size_t batch_values = 1 << 18;
// Upper bound for one clock offset measurement.
constexpr auto max_time_correction_wait = std::chrono::seconds(2);

struct Abandoned : std::runtime_error {
	using std::runtime_error::runtime_error;
};

ChannelFormat to_format(lsl::channel_format_t format, const std::string &name) {
	switch (format) {
	case lsl::cf_int8: return ChannelFormat::Int8;
	case lsl::cf_int16: return ChannelFormat::Int16;
	case lsl::cf_int32: return ChannelFormat::Int32;
	case lsl::cf_float32: return ChannelFormat::Float32;
	case lsl::cf_double64: return ChannelFormat::Double64;
	case lsl::cf_string: return ChannelFormat::String;
	default: throw std::runtime_error("Unsupported channel format in stream " + name);
	}
}

} // namespace

struct RecordingSession::Impl : std::enable_shared_from_this<Impl> {
	Impl(std::unique_ptr<IDataWriter> w, SessionOptions o)
		: writer(std::move(w)), opt(std::move(o)) {}

	std::unique_ptr<IDataWriter> writer;
	const SessionOptions opt;

	// Everything below is guarded by mut, and every change is announced on cv, so no wait can
	// miss a wakeup. Never log or call the writer while holding mut.
	mutable std::mutex mut;
	std::condition_variable cv;
	bool stop_requested = false, finish_now = false, finished = false;
	double cutoff = 0; // lsl::local_clock() at Stop
	Clock::time_point stop_at{}, last_change{};
	std::list<std::thread> threads; // stream, watchlist and checkpoint workers; the finalizer joins
	int headers_to_finish = 0, streaming_to_finish = 0; // phase gates that keep the file sorted
	struct Entry {
		StreamStatus status;
		Clock::time_point progress{}; // last new pre-stop sample, once stopping
		bool collecting = true;
		std::vector<ClockOffsetSample> offsets;
	};
	std::map<StreamId, Entry> streams;
	std::vector<std::pair<std::string, bool>> watches; // query, matched
	StreamId last_id = 0;
	std::string error;

	std::mutex log_mut;
	std::promise<std::string> result;

	// === plumbing ===

	void log(LogLevel level, const std::string &line) {
		std::lock_guard lock(log_mut);
		try {
			if (opt.log)
				opt.log(level, line);
			else
				(level == LogLevel::Info ? std::cout : std::cerr) << line << std::endl;
		} catch (...) {} // a failing sink must not end the recording
	}

	void fail(const std::string &what) {
		{
			std::lock_guard lock(mut);
			if (error.empty()) error = what;
		}
		log(LogLevel::Error, what);
	}

	template <class Pred> bool wait_until(Clock::time_point deadline, Pred pred) {
		std::unique_lock lock(mut);
		return cv.wait_until(lock, deadline, pred);
	}

	bool stopping() const {
		std::lock_guard lock(mut);
		return stop_requested;
	}

	template <class F> void update(StreamId id, F &&change) {
		{
			std::lock_guard lock(mut);
			change(streams[id]);
			last_change = Clock::now();
		}
		cv.notify_all();
	}

	/// Start a worker that keeps this state alive. Refused once Stop was requested, so the
	/// finalizer's list can only shrink.
	template <class F> bool spawn(F &&body) {
		std::lock_guard lock(mut);
		if (stop_requested) return false;
		threads.emplace_back([self = shared_from_this(), body = std::forward<F>(body)]() mutable {
			try {
				body(*self);
			} catch (const std::exception &e) {
				self->fail(std::string("Recording worker failed: ") + e.what());
			} catch (...) { self->fail("Recording worker failed"); }
		});
		return true;
	}

	void request_stop(bool now) noexcept {
		{
			std::lock_guard lock(mut);
			if (!stop_requested) {
				stop_requested = true;
				cutoff = lsl::local_clock();
				stop_at = last_change = Clock::now();
			}
			if (now || opt.stop_policy == StopPolicy::Immediate) finish_now = true;
		}
		cv.notify_all();
	}

	/// Runs on its own thread: after Stop, join every worker, then close the file.
	static void finalize(std::shared_ptr<Impl> self) {
		{
			std::unique_lock lock(self->mut);
			self->cv.wait(lock, [&] { return self->stop_requested; });
		}
		for (;;) {
			std::thread t;
			{
				std::lock_guard lock(self->mut);
				if (self->threads.empty()) break;
				t = std::move(self->threads.front());
				self->threads.pop_front();
			}
			t.join();
		}
		self->log(LogLevel::Info, "Closing the file.");
		try {
			self->writer->close();
		} catch (const std::exception &e) {
			self->fail(std::string("Cannot close the recording file: ") + e.what());
		}
		std::string error;
		{
			std::lock_guard lock(self->mut);
			self->finished = true;
			self->last_change = Clock::now();
			error = self->error;
		}
		self->cv.notify_all();
		self->result.set_value(error);
	}

	// === phase gates: all headers first, then data, then all footers ===

	void leave_headers(bool to_streaming) {
		{
			std::lock_guard lock(mut);
			--headers_to_finish;
			if (to_streaming) ++streaming_to_finish;
		}
		cv.notify_all();
	}

	void leave_streaming() {
		{
			std::lock_guard lock(mut);
			--streaming_to_finish;
		}
		cv.notify_all();
	}

	void enter_streaming(bool phase_locked) {
		if (!phase_locked) return;
		std::unique_lock lock(mut);
		cv.wait_for(lock, opt.timing.max_headers_wait,
			[this] { return headers_to_finish == 0 || finish_now; });
	}

	/// Unbounded while catching up, so a normal stop stays sorted; finish_now() releases it.
	void enter_footers(bool phase_locked) {
		if (!phase_locked) return;
		std::unique_lock lock(mut);
		cv.wait(lock, [this] {
			return (headers_to_finish == 0 && streaming_to_finish == 0) || finish_now;
		});
	}

	// === bounded liblsl calls ===

	bool open(lsl::stream_inlet &in) {
		const auto deadline = Clock::now() + opt.timing.max_open_wait;
		do {
			try {
				in.open_stream(poll_slice);
				return true;
			} catch (const lsl::timeout_error &) {}
		} while (Clock::now() < deadline && !stopping());
		return false;
	}

	/// The metadata receiver is separate from the data connection; poll it so an unreachable
	/// source cannot block Stop. After Stop it gets the same grace as a stream catching up.
	lsl::stream_info fetch_info(lsl::stream_inlet &in) {
		for (;;) {
			try {
				return in.info(poll_slice);
			} catch (const lsl::timeout_error &) {}
			std::lock_guard lock(mut);
			if (finish_now ||
				(stop_requested && Clock::now() - stop_at >= opt.timing.inactivity_grace))
				throw Abandoned("its metadata did not arrive before the recording stopped");
		}
	}

	// === workers ===

	StreamId add_stream(const lsl::stream_info &src) {
		std::lock_guard lock(mut);
		const StreamId id = ++last_id;
		auto &s = streams[id].status;
		s.id = id;
		s.name = src.name();
		s.source_id = src.source_id();
		s.hostname = src.hostname();
		last_change = Clock::now();
		return id;
	}

	void record_stream(const lsl::stream_info &src, bool phase_locked) {
		const StreamId id = add_stream(src);
		const std::string name = src.name();
		StreamSummary summary;
		bool in_headers = phase_locked, in_streaming = false;
		try {
			auto in = std::make_shared<lsl::stream_inlet>(src);
			bool clocksync = false;
			if (auto it = opt.sync_options.find(name + " (" + src.hostname() + ")");
				it != opt.sync_options.end()) {
				in->set_postprocessing(it->second);
				clocksync = (it->second & lsl::post_clocksync) != 0;
			}
			if (open(*in))
				log(LogLevel::Info, "Opened the stream " + name + ".");
			else if (!stopping()) {
				log(LogLevel::Warning, "Subscribing to the stream " + name +
										   " is taking relatively long; collection from this "
										   "stream will be delayed.");
				update(id, [](Entry &e) { e.status.connect_timed_out = true; });
			}
			// Start liblsl's clock measurement now, so even a short recording can map its
			// timestamps to the stop time.
			try {
				in->time_correction(0.0);
			} catch (const lsl::timeout_error &) {}

			const lsl::stream_info info = fetch_info(*in);
			writer->register_stream({id, info.name(), info.type(), info.source_id(),
				static_cast<uint32_t>(info.channel_count()), info.nominal_srate(),
				to_format(info.channel_format(), name), info.as_xml()});
			log(LogLevel::Info, "Received header for stream " + name + ".");
			if (phase_locked) {
				leave_headers(true);
				in_headers = false;
				in_streaming = true;
			}

			enter_streaming(phase_locked);
			update(id, [](Entry &e) {
				if (e.status.phase == Phase::Connecting) e.status.phase = Phase::Recording;
			});
			log(LogLevel::Info, "Started data collection for stream " + name + ".");
			try {
				switch (info.channel_format()) {
				case lsl::cf_int8: transfer<char>(id, in, info, clocksync, summary); break;
				case lsl::cf_int16: transfer<int16_t>(id, in, info, clocksync, summary); break;
				case lsl::cf_int32: transfer<int32_t>(id, in, info, clocksync, summary); break;
				case lsl::cf_float32: transfer<float>(id, in, info, clocksync, summary); break;
				case lsl::cf_double64: transfer<double>(id, in, info, clocksync, summary); break;
				case lsl::cf_string: transfer<std::string>(id, in, info, clocksync, summary); break;
				default: break; // rejected by to_format()
				}
			} catch (const std::exception &e) {
				// the header is on disk, so still write a footer
				summary.stop_reason = "transfer_error";
				fail("Error while recording from " + name + ": " + e.what());
			}

			update(id, [&](Entry &e) {
				e.status.phase = Phase::Closing;
				e.status.end_reason = summary.stop_reason;
			});
			if (in_streaming) {
				leave_streaming();
				in_streaming = false;
			}
			enter_footers(phase_locked);
			{
				std::lock_guard lock(mut);
				summary.clock_offsets = streams[id].offsets;
				if (stop_requested) summary.stop_time = cutoff;
			}
			writer->finalize_stream(id, summary);
			log(LogLevel::Info, "Wrote footer for stream " + name + ".");
		} catch (const Abandoned &e) {
			log(LogLevel::Warning, "Not recording " + name + ": " + e.what());
			update(id, [](Entry &e) {
				e.status.end_reason = "no_header";
				e.status.ended_early = true;
			});
		} catch (const std::exception &e) {
			fail("Error in the recording thread for " + name + ": " + e.what());
			update(id, [](Entry &e) {
				if (e.status.end_reason.empty()) e.status.end_reason = "error";
			});
		}
		if (in_headers) leave_headers(false);
		if (in_streaming) leave_streaming();
		update(id, [](Entry &e) { e.status.phase = Phase::Done; });
	}

	template <class T>
	void write(StreamId id, const std::vector<double> &stamps, const std::vector<T> &values,
		size_t n, size_t channels, StreamSummary &summary) {
		if (!n) return;
		const std::span<const double> ts(stamps.data(), n);
		if constexpr (std::is_same_v<T, std::string>)
			writer->write_strings(id, ts, std::span<const std::string>(values.data(), n * channels));
		else
			writer->write_samples(id, ts, values.data());
		if (!summary.sample_count) summary.first_timestamp = stamps[0];
		summary.last_timestamp = stamps[n - 1];
		summary.sample_count += n;
	}

	template <class T>
	void transfer(StreamId id, const inlet_p &in, const lsl::stream_info &info, bool clocksync,
		StreamSummary &summary) {
		const auto &t = opt.timing;
		const size_t channels = std::max(1, info.channel_count());
		const bool regular = info.nominal_srate() > 0;
		const bool catch_up = opt.stop_policy == StopPolicy::CatchUpToCutoff;
		const size_t capacity = std::max<size_t>(1, batch_values / channels);
		std::vector<T> values(capacity * channels);
		std::vector<double> stamps(capacity);

		std::thread offsets;
		if (opt.collect_offsets && !stopping())
			offsets = std::thread([self = shared_from_this(), id, in] { self->record_offsets(id, *in); });
		auto stop_offsets = [&] {
			update(id, [](Entry &e) { e.collecting = false; });
			if (offsets.joinable()) offsets.join();
		};

		std::string reason;
		bool early = false;
		try {
			auto last_arrival = Clock::now(), progress = last_arrival;
			bool stopping = false, first_stop_drain = false, idle_before_stop = false;
			bool have_correction = clocksync, invalid = false;
			double correction = 0, high_water = -std::numeric_limits<double>::infinity();
			std::optional<Clock::time_point> saw_cutoff;
			for (;;) {
				bool stop, finish;
				double cut;
				Clock::time_point stopped;
				{
					std::lock_guard lock(mut);
					stop = stop_requested;
					finish = finish_now;
					cut = cutoff;
					stopped = stop_at;
				}
				if (stop && !stopping) {
					stopping = first_stop_drain = true;
					progress = Clock::now();
					update(id, [&](Entry &e) {
						e.progress = progress;
						e.status.phase = Phase::CatchingUp;
					});
				}
				if (stopping && opt.stop_policy == StopPolicy::Immediate) {
					reason = "immediate";
					break;
				}
				if (stopping && catch_up && !have_correction) {
					// Zero timeout: uses the measurement started at subscription, never waits.
					try {
						correction = in->time_correction(0.0);
						have_correction = std::isfinite(correction);
					} catch (const lsl::timeout_error &) {}
				}

				// Drain everything buffered right now, in bounded batches.
				size_t pulled = 0, n;
				bool advanced = false;
				do {
					n = in->pull_chunk_multiplexed(
							values.data(), stamps.data(), values.size(), stamps.size(), 0.0) /
						channels;
					pulled += n;
					size_t keep = n;
					if (stopping && catch_up) {
						keep = 0;
						for (size_t i = 0; i < n; ++i) {
							const double local = stamps[i] + correction;
							if (!std::isfinite(local))
								invalid = true;
							else if (have_correction) {
								if (local > cut) { // stamped after Stop
									if (!saw_cutoff) saw_cutoff = Clock::now();
									continue;
								}
								if (local > high_water) {
									high_water = local;
									advanced = true;
								}
							}
							// Without a clock mapping, keep arrivals; they do not count as progress.
							if (keep != i) {
								stamps[keep] = stamps[i];
								std::move(values.begin() + i * channels,
									values.begin() + (i + 1) * channels,
									values.begin() + keep * channels);
							}
							++keep;
						}
					}
					write(id, stamps, values, keep, channels, summary);
				} while (n == capacity);

				const auto now = Clock::now();
				if (advanced) progress = now;
				if (pulled) {
					last_arrival = now;
					update(id, [&](Entry &e) {
						e.status.sample_count = summary.sample_count;
						e.status.last_data = now;
						e.status.connect_timed_out = false;
						if (advanced) e.progress = now;
					});
				}
				if (first_stop_drain) {
					first_stop_drain = false;
					// A regular stream that had gone silent before Stop (e.g. its source was
					// closed first) has nothing left to catch up on.
					idle_before_stop =
						regular && !pulled && stopped - last_arrival >= t.inactivity_grace;
				}

				if (finish) {
					reason = "finish_now";
					early = catch_up && !saw_cutoff;
					break;
				}
				if (!stopping) {
					wait_until(now + t.pull_interval, [this] { return stop_requested; });
					continue;
				}
				if (!catch_up) {
					reason = "drained";
					break;
				}
				const auto quiet = now - progress;
				if (saw_cutoff && now - *saw_cutoff >= t.reorder_grace) {
					reason = "cutoff_observed";
					break;
				}
				if (idle_before_stop) {
					reason = "inactive_before_stop";
					break;
				}
				if (!regular && quiet >= t.sparse_grace) {
					reason = have_correction ? "idle" : "clock_unavailable";
					early = !have_correction;
					break;
				}
				if (quiet >= t.inactivity_grace) {
					reason = invalid ? "unreliable_timestamps"
						: !have_correction ? "clock_unavailable"
										   : "inactivity_timeout";
					early = true;
					break;
				}
				// Too far behind: advances, but may not reach the stop time for ages, if ever.
				if (std::isfinite(high_water) && now - stopped >= t.inactivity_grace &&
					cut - high_water > std::chrono::duration<double>(t.max_lag).count()) {
					reason = "too_far_behind";
					early = true;
					break;
				}
				const auto phase = quiet < recent_progress ? Phase::CatchingUp : Phase::Waiting;
				update(id, [&](Entry &e) { e.status.phase = phase; });
				wait_until(now + stop_poll, [this] { return finish_now; });
			}
		} catch (const lsl::lost_error &) {
			reason = "source_lost";
			log(LogLevel::Warning, "Lost the stream " + info.name() + ".");
		} catch (...) {
			stop_offsets();
			throw;
		}
		stop_offsets();
		summary.stop_reason = reason;
		update(id, [&](Entry &e) { e.status.ended_early = early; });
		if (stopping())
			log(early ? LogLevel::Warning : LogLevel::Info,
				"Collection ended for stream " + info.name() + ": " + reason);
	}

	void record_offsets(StreamId id, lsl::stream_inlet &in) noexcept {
		try {
			auto done = [&] { return !streams[id].collecting; }; // called under mut
			auto is_done = [&] {
				std::lock_guard lock(mut);
				return done();
			};
			auto next = Clock::now(); // first measurement right away
			while (!wait_until(next, done)) {
				next = Clock::now() + opt.timing.offset_interval;
				// liblsl keeps measuring across timeouts, so slicing the wait loses nothing.
				const auto deadline = Clock::now() + max_time_correction_wait;
				std::optional<double> offset;
				do {
					try {
						offset = in.time_correction(poll_slice);
					} catch (const lsl::timeout_error &) {}
				} while (!offset && Clock::now() < deadline && !is_done());
				if (!offset) {
					if (!is_done())
						log(LogLevel::Warning,
							"Timeout in time correction query for stream " + std::to_string(id));
					continue;
				}
				const double now = lsl::local_clock();
				writer->write_clock_offset(id, now, *offset);
				std::lock_guard lock(mut);
				streams[id].offsets.push_back({now - *offset, *offset});
			}
		} catch (const lsl::lost_error &) {
		} catch (const std::exception &e) {
			fail(std::string("Error in the clock offset thread: ") + e.what());
		} catch (...) { fail("Error in the clock offset thread"); }
	}

	void watch(size_t index) {
		const std::string query = opt.watchfor[index];
		log(LogLevel::Info, "Watching for a stream with properties " + query);
		lsl::continuous_resolver resolver(query); // resolves in the background; results() is instant
		// A restarted outlet (new uid, same source) is recovered by its inlet; the same source_id
		// on another host is a different stream.
		std::set<std::string> known_uids, known_sources;
		const auto source = [](const lsl::stream_info &r) { return r.source_id() + '\n' + r.hostname(); };
		do {
			for (const auto &r : resolver.results()) {
				if (known_uids.count(r.uid()) || (!r.source_id().empty() && known_sources.count(source(r))))
					continue;
				log(LogLevel::Info, "Found a new stream named " + r.name() + ", adding it to the recording.");
				if (!spawn([r](Impl &self) { self.record_stream(r, false); })) return;
				known_uids.insert(r.uid());
				if (!r.source_id().empty()) known_sources.insert(source(r));
				std::lock_guard lock(mut);
				watches[index].second = true;
			}
		} while (!wait_until(Clock::now() + opt.timing.resolve_interval, [this] { return stop_requested; }));
	}

	void checkpoints() {
		while (!wait_until(Clock::now() + opt.timing.checkpoint_interval,
			[this] { return stop_requested; }))
			writer->checkpoint();
	}
};

RecordingSession::RecordingSession(std::unique_ptr<IDataWriter> writer,
	const std::vector<lsl::stream_info> &streams, SessionOptions options) {
	if (!writer) throw std::invalid_argument("RecordingSession needs a writer");
	impl_ = std::make_shared<Impl>(std::move(writer), std::move(options));
	done_ = impl_->result.get_future().share();
	for (const auto &q : impl_->opt.watchfor) impl_->watches.emplace_back(q, false);
	// Counted before any thread starts, so no stream writes data before every header is in.
	impl_->headers_to_finish = static_cast<int>(streams.size());
	std::thread(&Impl::finalize, impl_).detach();
	try {
		for (const auto &s : streams) impl_->spawn([s](Impl &self) { self.record_stream(s, true); });
		for (size_t i = 0; i < impl_->watches.size(); ++i)
			impl_->spawn([i](Impl &self) { self.watch(i); });
		impl_->spawn([](Impl &self) { self.checkpoints(); });
	} catch (...) {
		impl_->request_stop(true); // the finalizer joins what did start and closes the file
		throw;
	}
}

RecordingSession::~RecordingSession() {
	if (impl_) impl_->request_stop(false);
}

void RecordingSession::request_stop() noexcept { impl_->request_stop(false); }

void RecordingSession::finish_now() noexcept { impl_->request_stop(true); }

SessionStatus RecordingSession::status() const {
	SessionStatus out;
	const auto now = Clock::now();
	std::lock_guard lock(impl_->mut);
	const Impl &i = *impl_;
	out.stop_requested = i.stop_requested;
	out.finished = i.finished;
	std::optional<Clock::time_point> oldest;
	for (const auto &[id, e] : i.streams) {
		out.streams.push_back(e.status);
		if (e.status.phase != Phase::Closing && e.status.phase != Phase::Done) {
			const auto progress = std::max(i.stop_at, e.progress);
			oldest = oldest ? std::min(*oldest, progress) : progress;
		}
	}
	for (const auto &[query, matched] : i.watches)
		if (!matched) out.unmatched_queries.push_back(query);
	if (i.stop_requested && !i.finished)
		out.idle = std::chrono::duration_cast<std::chrono::milliseconds>(
			now - oldest.value_or(std::max(i.stop_at, i.last_change)));
	return out;
}

bool RecordingSession::wait_for(std::chrono::milliseconds timeout) const {
	return done_.wait_for(timeout) == std::future_status::ready;
}

void RecordingSession::wait() const { done_.wait(); }

std::string RecordingSession::error() const {
	if (!wait_for(std::chrono::milliseconds(0)))
		throw std::logic_error("The recording is still finishing");
	return done_.get();
}

std::map<std::string, int> parse_sync_options(
	const std::vector<std::string> &entries, std::vector<std::string> *invalid) {
	std::map<std::string, int> options;
	for (const auto &entry : entries) {
		std::vector<std::string> words;
		std::istringstream in(entry);
		for (std::string w; in >> w;) words.push_back(w);
		// The first two words ("StreamName (PC)") identify the stream.
		if (words.size() < 2) {
			if (invalid) invalid->push_back(entry);
			continue;
		}
		int flags = 0;
		for (size_t i = 2; i < words.size(); ++i) {
			if (words[i] == "post_clocksync") flags |= lsl::post_clocksync;
			if (words[i] == "post_dejitter") flags |= lsl::post_dejitter;
			if (words[i] == "post_monotonize") flags |= lsl::post_monotonize;
			if (words[i] == "post_threadsafe") flags |= lsl::post_threadsafe;
			if (words[i] == "post_ALL") flags = lsl::post_ALL;
		}
		options[words[0] + ' ' + words[1]] = flags;
	}
	return options;
}

} // namespace lslrecorder
