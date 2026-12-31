// RecordingSession against real liblsl outlets in this process, writing into memory.
#include "check.hpp"

#include <lslrecorder/recording_session.hpp>

#include <algorithm>
#include <atomic>
#include <iostream>
#include <mutex>
#include <optional>
#include <random>
#include <thread>

using namespace lslrecorder;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

// What the session handed to the writer, in order.
struct Recorded {
	struct Stream {
		StreamDescriptor desc;
		std::vector<double> stamps;
		std::vector<double> first_channel; // float32 streams only
		std::optional<StreamSummary> footer;
		int offsets = 0;
	};
	std::mutex mut;
	std::map<StreamId, Stream> streams;
	std::vector<std::pair<char, StreamId>> events; // h(eader) d(ata) o(ffset) f(ooter)
	bool closed = false;

	Stream *find(const std::string &name) {
		for (auto &[id, s] : streams)
			if (s.desc.name == name) return &s;
		return nullptr;
	}
	/// all headers, then data, then all footers (only meaningful without late streams)
	bool sorted() const {
		bool data = false, footer = false;
		for (const auto &[kind, id] : events) {
			if (kind == 'h' && (data || footer)) return false;
			if (kind == 'd' && footer) return false;
			data |= kind == 'd';
			footer |= kind == 'f';
		}
		return true;
	}
};

class MemoryWriter final : public IDataWriter {
public:
	explicit MemoryWriter(std::shared_ptr<Recorded> r) : r_(std::move(r)) {}
	void open(const std::filesystem::path &) override {}
	void register_stream(const StreamDescriptor &d) override {
		std::lock_guard lock(r_->mut);
		r_->streams[d.id].desc = d;
		r_->events.emplace_back('h', d.id);
	}
	void write_samples(StreamId id, std::span<const double> ts, const void *data) override {
		std::lock_guard lock(r_->mut);
		auto &s = r_->streams.at(id);
		s.stamps.insert(s.stamps.end(), ts.begin(), ts.end());
		if (s.desc.format == ChannelFormat::Float32)
			for (size_t i = 0; i < ts.size(); ++i)
				s.first_channel.push_back(static_cast<const float *>(data)[i * s.desc.channel_count]);
		r_->events.emplace_back('d', id);
	}
	void write_strings(StreamId id, std::span<const double> ts, std::span<const std::string>) override {
		std::lock_guard lock(r_->mut);
		auto &s = r_->streams.at(id);
		s.stamps.insert(s.stamps.end(), ts.begin(), ts.end());
		r_->events.emplace_back('d', id);
	}
	void write_clock_offset(StreamId id, double, double) override {
		std::lock_guard lock(r_->mut);
		++r_->streams.at(id).offsets;
		r_->events.emplace_back('o', id);
	}
	void checkpoint() override {}
	void finalize_stream(StreamId id, const StreamSummary &summary) override {
		std::lock_guard lock(r_->mut);
		r_->streams.at(id).footer = summary;
		r_->events.emplace_back('f', id);
	}
	void close() override {
		std::lock_guard lock(r_->mut);
		r_->closed = true;
	}

private:
	std::shared_ptr<Recorded> r_;
};

const std::string run_id = std::to_string(std::random_device{}());

// Pushes samples in real time; each is stamped `stamp_offset` seconds from when it is due. With
// `speed` > 1 the stamps advance faster than real time, like a backlog being delivered.
class Producer {
public:
	Producer(const std::string &name, double srate, int channels, double stamp_offset = 0,
		double speed = 1)
		: outlet_(lsl::stream_info(name, srate > 0 ? "EEG" : "Markers", channels, srate,
			  srate > 0 ? lsl::cf_float32 : lsl::cf_string, name + run_id)),
		  thread_([=, this] { run(srate, channels, stamp_offset, speed); }) {}
	~Producer() {
		running_ = false;
		thread_.join();
	}
	lsl::stream_info info() const {
		auto found = lsl::resolve_stream("source_id", outlet_.info().source_id(), 1, 5.0);
		if (found.empty()) throw std::runtime_error("cannot resolve " + outlet_.info().name());
		return found[0];
	}
	/// samples pushed so far that are stamped within [from, cutoff]
	size_t pushed_between(double from, double cutoff) {
		std::lock_guard lock(mut_);
		return std::count_if(
			pushed_.begin(), pushed_.end(), [&](double t) { return t >= from && t <= cutoff; });
	}

private:
	void run(double srate, int channels, double stamp_offset, double speed) {
		const double t0 = lsl::local_clock();
		const double interval = srate > 0 ? 1 / srate : 0.25;
		std::vector<float> sample(channels);
		for (long i = 0; running_;) {
			for (const double now = lsl::local_clock(); t0 + i * interval <= now; ++i) {
				const double ts = t0 + i * interval * speed + stamp_offset;
				if (srate > 0) {
					sample[0] = static_cast<float>(i);
					outlet_.push_sample(sample, ts);
				} else {
					std::string marker = "m" + std::to_string(i);
					outlet_.push_sample(&marker, ts);
				}
				std::lock_guard lock(mut_);
				pushed_.push_back(ts);
			}
			std::this_thread::sleep_for(5ms);
		}
	}
	lsl::stream_outlet outlet_;
	std::mutex mut_;
	std::vector<double> pushed_;
	std::atomic<bool> running_{true};
	std::thread thread_; // last: starts after everything it uses exists
};

SessionOptions quiet_options() {
	SessionOptions o;
	o.log = [](LogLevel level, const std::string &line) {
		if (level != LogLevel::Info) std::cerr << "  [session] " << line << '\n';
	};
	return o;
}

double seconds_since(Clock::time_point t) {
	return std::chrono::duration<double>(Clock::now() - t).count();
}

/// Stop, wait, and return how long finishing took.
double stop_and_wait(RecordingSession &session) {
	const auto t = Clock::now();
	session.request_stop();
	CHECK(session.wait_for(30s));
	return seconds_since(t);
}

const StreamStatus *status_of(const SessionStatus &s, const std::string &name) {
	for (const auto &st : s.streams)
		if (st.name == name) return &st;
	return nullptr;
}

// From the first sample received (earlier ones predate the subscription) up to the stop time,
// every sample is in the file, none after it, and without gaps.
void check_complete(Recorded &r, const std::string &name, Producer &p) {
	auto *s = r.find(name);
	CHECK(s && s->footer && s->footer->stop_time);
	if (!s || !s->footer || !s->footer->stop_time) return;
	const double cutoff = *s->footer->stop_time;
	CHECK(!s->stamps.empty());
	if (s->stamps.empty()) return;
	// The session cuts at stamp + clock correction; on one machine the correction is not exactly 0.
	const double tol = 1e-3;
	CHECK(s->stamps.size() >= p.pushed_between(s->stamps.front(), cutoff - tol));
	CHECK(s->stamps.size() <= p.pushed_between(s->stamps.front(), cutoff + tol));
	CHECK_EQ(s->footer->sample_count, s->stamps.size());
	CHECK(std::all_of(s->stamps.begin(), s->stamps.end(), [&](double t) { return t <= cutoff + tol; }));
	for (size_t i = 1; i < s->first_channel.size(); ++i)
		if (s->first_channel[i] != s->first_channel[i - 1] + 1) {
			CHECK(!"samples are contiguous");
			break;
		}
}

void throughput_and_fast_stop() {
	std::cout << "5 kHz throughput, normal stop\n";
	Producer eeg("FastEEG", 5000, 8), markers("FastMarkers", 0, 1);
	auto r = std::make_shared<Recorded>();
	RecordingSession session(std::make_unique<MemoryWriter>(r), {eeg.info(), markers.info()}, quiet_options());
	std::this_thread::sleep_for(3s);
	const double took = stop_and_wait(session);
	std::cout << "  stop took " << took << " s\n";
	CHECK(took < 1.0); // reorder grace for EEG, sparse grace for the markers
	CHECK(session.error().empty());
	std::lock_guard lock(r->mut);
	CHECK(r->closed);
	CHECK(r->sorted());
	check_complete(*r, "FastEEG", eeg);
	CHECK(r->find("FastEEG")->stamps.size() > 14000); // ~3 s at 5 kHz
	CHECK_EQ(r->find("FastEEG")->footer->stop_reason, "cutoff_observed");
	// a marker pushed during the grace confirms the stop; otherwise the grace runs out
	const auto &marker_reason = r->find("FastMarkers")->footer->stop_reason;
	CHECK(marker_reason == "idle" || marker_reason == "cutoff_observed");
	CHECK(r->find("FastMarkers")->stamps.size() >= 10);
	CHECK(r->find("FastEEG")->offsets >= 1); // measured right away, not after 5 s
	for (const auto &s : session.status().streams) CHECK(!s.ended_early);
}

void delayed_catch_up() {
	std::cout << "stream 1.5 s behind catches up after Stop\n";
	Producer lag("LagEEG", 200, 2, -1.5);
	auto r = std::make_shared<Recorded>();
	RecordingSession session(std::make_unique<MemoryWriter>(r), {lag.info()}, quiet_options());
	std::this_thread::sleep_for(1s);
	const auto t = Clock::now();
	session.request_stop();
	std::this_thread::sleep_for(700ms);
	const auto mid = session.status();
	CHECK(mid.stop_requested && !mid.finished);
	CHECK(status_of(mid, "LagEEG") && status_of(mid, "LagEEG")->phase == StreamStatus::Phase::CatchingUp);
	CHECK(mid.idle < 500ms);
	CHECK(session.wait_for(30s));
	const double took = seconds_since(t);
	std::cout << "  stop took " << took << " s\n";
	CHECK(took > 1.4 && took < 2.5);
	std::lock_guard lock(r->mut);
	check_complete(*r, "LagEEG", lag);
	CHECK_EQ(r->find("LagEEG")->footer->stop_reason, "cutoff_observed");
}

void unreachable_metadata() {
	std::cout << "stop while a source is gone and a healthy stream waits at the header gate\n";
	Producer eeg("GatedEEG", 100, 2);
	lsl::stream_info gone_info;
	{
		Producer gone("GoneEEG", 100, 2);
		gone_info = gone.info();
	}
	auto r = std::make_shared<Recorded>();
	auto options = quiet_options();
	options.timing.max_open_wait = 300ms;
	options.timing.inactivity_grace = 1s;
	RecordingSession session(std::make_unique<MemoryWriter>(r), {gone_info, eeg.info()}, options);
	std::this_thread::sleep_for(800ms); // GatedEEG is parked at the gate, its samples buffered
	const auto during = session.status();
	CHECK(status_of(during, "GoneEEG") && status_of(during, "GoneEEG")->connect_timed_out);
	const double took = stop_and_wait(session);
	std::cout << "  stop took " << took << " s\n";
	CHECK(took < 2.0);
	std::lock_guard lock(r->mut);
	CHECK(r->closed);
	CHECK(!r->find("GoneEEG")); // no header, so no footer either
	check_complete(*r, "GatedEEG", eeg); // the buffered samples were drained, not dropped
	CHECK(r->find("GatedEEG")->stamps.size() >= 60);
	const auto done = session.status();
	CHECK(status_of(done, "GoneEEG")->ended_early);
	CHECK(!status_of(done, "GatedEEG")->ended_early);
}

void late_watched_stream() {
	std::cout << "a watched stream that appears late is recorded and its warning clears\n";
	Producer eeg("OnTimeEEG", 100, 2);
	auto r = std::make_shared<Recorded>();
	auto options = quiet_options();
	options.watchfor = {"source_id='LateEEG" + run_id + "'"};
	options.timing.resolve_interval = 200ms;
	RecordingSession session(std::make_unique<MemoryWriter>(r), {eeg.info()}, options);
	std::this_thread::sleep_for(500ms);
	CHECK_EQ(session.status().unmatched_queries.size(), size_t(1));
	std::optional<Producer> late;
	late.emplace("LateEEG", 100, 2);
	const auto t = Clock::now();
	while (session.status().unmatched_queries.size() && seconds_since(t) < 10)
		std::this_thread::sleep_for(50ms);
	CHECK(session.status().unmatched_queries.empty());
	std::this_thread::sleep_for(1500ms);
	const auto now = session.status();
	const auto *s = status_of(now, "LateEEG");
	CHECK(s && s->sample_count > 0 && !s->connect_timed_out);
	stop_and_wait(session);
	std::lock_guard lock(r->mut);
	CHECK(r->find("LateEEG") && r->find("LateEEG")->footer);
	check_complete(*r, "LateEEG", *late);
}

void policies_and_finish_now() {
	std::cout << "finish_now() during catch-up, DrainBuffered, Immediate\n";
	{
		Producer lag("FinishEEG", 200, 2, -3.0);
		auto r = std::make_shared<Recorded>();
		RecordingSession session(std::make_unique<MemoryWriter>(r), {lag.info()}, quiet_options());
		std::this_thread::sleep_for(1s);
		const auto t = Clock::now();
		session.request_stop();
		std::this_thread::sleep_for(300ms);
		session.finish_now();
		CHECK(session.wait_for(30s));
		CHECK(seconds_since(t) < 1.0);
		std::lock_guard lock(r->mut);
		const auto *s = r->find("FinishEEG");
		CHECK(s && s->footer && s->footer->stop_reason == "finish_now");
		CHECK(status_of(session.status(), "FinishEEG")->ended_early);
		CHECK(std::all_of(s->stamps.begin(), s->stamps.end(), [&](double ts) { return ts <= *s->footer->stop_time; }));
	}
	{
		// stamped 1 s ahead: everything buffered at Stop is "after" it, and is kept anyway
		Producer ahead("DrainEEG", 200, 2, +1.0);
		auto r = std::make_shared<Recorded>();
		auto options = quiet_options();
		options.stop_policy = StopPolicy::DrainBuffered;
		RecordingSession session(std::make_unique<MemoryWriter>(r), {ahead.info()}, options);
		std::this_thread::sleep_for(1200ms);
		CHECK(stop_and_wait(session) < 0.5);
		std::lock_guard lock(r->mut);
		const auto *s = r->find("DrainEEG");
		CHECK(s && s->footer && s->footer->stop_reason == "drained");
		CHECK(s->stamps.size() > 150);
		CHECK(s->stamps.back() > *s->footer->stop_time);
	}
	{
		Producer eeg("ImmediateEEG", 200, 2);
		auto r = std::make_shared<Recorded>();
		auto options = quiet_options();
		options.stop_policy = StopPolicy::Immediate;
		RecordingSession session(std::make_unique<MemoryWriter>(r), {eeg.info()}, options);
		std::this_thread::sleep_for(800ms);
		CHECK(stop_and_wait(session) < 0.5);
		std::lock_guard lock(r->mut);
		const auto *s = r->find("ImmediateEEG");
		CHECK(s && s->footer && s->footer->stop_reason == "immediate");
	}
}

// Stamped with another clock (e.g. seconds since power-on), so the stop time is out of reach.
void unreachable_stop_time() {
	std::cout << "stream stamped 1000 s behind\n";
	Producer device("DeviceClock", 100, 1, -1000);
	auto r = std::make_shared<Recorded>();
	RecordingSession session(std::make_unique<MemoryWriter>(r), {device.info()}, quiet_options());
	std::this_thread::sleep_for(1s);
	const double before = lsl::local_clock();
	const double took = stop_and_wait(session);
	std::cout << "  stop took " << took << " s\n";
	CHECK(took < 5.0);
	session.finish_now(); // ends the test if the stop did not
	session.wait();
	CHECK(session.error().empty());
	CHECK(status_of(session.status(), "DeviceClock")->ended_early);
	std::lock_guard lock(r->mut);
	const auto *s = r->find("DeviceClock");
	CHECK_EQ(s->footer->stop_reason, "too_far_behind");
	CHECK(s->stamps.size() >= device.pushed_between(s->stamps.front(), before - 1000)); // all until Stop
	for (size_t i = 1; i < s->first_channel.size(); ++i)
		CHECK_EQ(s->first_channel[i], s->first_channel[i - 1] + 1);
}

// Far behind too, but catching up quickly: nothing may be cut off.
void large_backlog() {
	std::cout << "backlog of 300 s arriving at 60x real time\n";
	Producer backlog("Backlog", 100, 1, -300, 60);
	auto r = std::make_shared<Recorded>();
	RecordingSession session(std::make_unique<MemoryWriter>(r), {backlog.info()}, quiet_options());
	std::this_thread::sleep_for(1s);
	const double took = stop_and_wait(session);
	std::cout << "  stop took " << took << " s\n";
	CHECK(took > 2.5); // past the point where a stream that is too far behind is given up
	std::lock_guard lock(r->mut);
	check_complete(*r, "Backlog", backlog);
	CHECK_EQ(r->find("Backlog")->footer->stop_reason, "cutoff_observed");
}

int main() {
	// Before any other liblsl call: keep discovery on this machine and liblsl quiet.
	lsl_set_config_content("[multicast]\nResolveScope = machine\n[log]\nlevel = -2\n");
	throughput_and_fast_stop();
	delayed_catch_up();
	unreachable_metadata();
	late_watched_stream();
	policies_and_finish_now();
	unreachable_stop_time();
	large_backlog();
	if (check_failures) std::cerr << check_failures << " check(s) failed\n";
	return check_failures ? 1 : 0;
}
