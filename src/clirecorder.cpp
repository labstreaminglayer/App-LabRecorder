#include "cli_options.hpp"

#include <lslrecorder/path_resolver.hpp>
#include <lslrecorder/recording_session.hpp>
#include <lslrecorder/remote_control.hpp>
#include <lslrecorder/stream_selector.hpp>
#include <lslrecorder/xdf_writer.hpp>

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

using namespace lslrecorder;
using namespace std::chrono_literals;

// Stop requests from Enter, Ctrl+C and signals: 1 stops, 2 also stops waiting for late data,
// 3 abandons the file.
static std::atomic<int> stop_requests{0};
static std::atomic<bool> done{false};

static void request_at_least(int level) {
	int current = stop_requests.load();
	while (current < level && !stop_requests.compare_exchange_weak(current, level)) {}
}

#ifdef _WIN32
static BOOL WINAPI on_console_event(DWORD type) {
	if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT) {
		++stop_requests;
		return TRUE;
	}
	// The process ends when this returns, a few seconds at most: close the file now.
	request_at_least(2);
	for (int i = 0; i < 45 && !done; ++i) Sleep(100);
	return TRUE;
}
#else
static void on_signal(int) { ++stop_requests; }
#endif

static void install_stop_handlers() {
#ifdef _WIN32
	SetConsoleCtrlHandler(on_console_event, TRUE);
#else
	struct sigaction sa {};
	sa.sa_handler = on_signal;
	sa.sa_flags = SA_RESTART; // do not abort the read of standard input
	sigemptyset(&sa.sa_mask);
	for (int sig : {SIGINT, SIGTERM, SIGHUP}) sigaction(sig, &sa, nullptr);
#endif
}

// The recording in progress, if any. With remote control, guarded by `mut`.
struct Recorder {
	std::mutex mut;
	CliPlan plan;
	StreamSelector selector;
	std::unique_ptr<RecordingSession> session;
	std::string out;   // the current file, for messages
	int handled = 0;   // stop requests acted on for this recording: 1 stopping, 2 finishing
	bool incomplete = false;

	/// Returns false (after saying why) if the file cannot be opened.
	bool start(const std::vector<lsl::stream_info> &streams, std::vector<std::string> watchfor,
		const std::filesystem::path &file) {
		out = path_to_utf8(std::filesystem::path(file).make_preferred());
		auto writer = std::make_unique<XdfDataWriter>();
		try {
			if (const auto moved = prepare_output_path(file, CollisionPolicy::RenameExisting))
				std::cout << "Moved the existing file to " << path_to_utf8(*moved) << '\n';
			writer->open(file);
		} catch (const std::exception &e) {
			std::cerr << e.what() << '\n';
			return false;
		}
		if (!watchfor.empty()) std::cout << "Waiting for " << watchfor.size() << " missing stream(s).\n";
		SessionOptions options;
		options.watchfor = std::move(watchfor);
		options.sync_options = plan.sync_options;
		std::cout << "Recording to " << out << '\n';
		session = std::make_unique<RecordingSession>(std::move(writer), streams, std::move(options));
		handled = 0;
		return true;
	}

	void stop() {
		const char *again = plan.read_stdin ? "Enter or Ctrl+C" : "Ctrl+C";
		std::cout << "Stopping; press " << again << " again to stop waiting for late data." << std::endl;
		session->request_stop();
		handled = 1;
	}

	/// Acts on stop requests and reports a finished recording. Call every 100 ms or so.
	void tick() {
		if (!session) return;
		const int requested = stop_requests.load();
		if (requested >= 1 && handled < 1) stop();
		// After Stop, streams catch up to the stop time. A second request, or no progress for a
		// while, ends collection; if even that does not finish the file, give up without running
		// destructors a stuck worker may block.
		const auto stall = 5s;
		const auto idle = handled ? session->status().idle : 0ms;
		if (handled == 1 && (requested >= 2 || idle >= stall)) {
			if (requested < 2)
				std::cerr << "No progress for " << stall.count() << " s; finishing the file now.\n";
			else
				std::cerr << "Finishing the file now.\n";
			session->finish_now();
			handled = 2;
		} else if (handled == 2 && (requested >= 3 || idle >= 2 * stall)) {
			std::cerr << "The recording could not be finalized and may be incomplete: " << out << std::endl;
			std::_Exit(3);
		}
		if (!session->wait_for(0ms)) return;
		for (const auto &s : session->status().streams)
			if (s.ended_early)
				std::cerr << "Warning: " << s.name << " may be missing data from before the stop ("
						  << s.end_reason << ").\n";
		if (const auto error = session->error(); !error.empty()) {
			std::cerr << "The recording is incomplete: " << error << std::endl;
			incomplete = true;
		} else if (plan.rcs)
			std::cout << "Finished " << out << std::endl;
		session.reset();
	}

	/// A remote control command, on the server's thread.
	std::string command(const RemoteCommand &c) {
		using K = RemoteCommand::Kind;
		std::lock_guard lock(mut);
		std::cout << "Remote: " << c.line << std::endl;
		switch (c.kind) {
		case K::Start: {
			if (session) return "WARNING already recording";
			if (stop_requests > 0) return "ERROR shutting down";
			if (!selector.any_checked()) return "ERROR no streams selected";
			const auto streams = selector.refresh();
			std::filesystem::path file = plan.output;
			try {
				std::vector<std::string> warnings;
				if (plan.naming) file = next_output(*plan.naming, warnings);
				for (const auto &w : warnings) std::cerr << "Warning: " << w << '\n';
			} catch (const std::exception &e) {
				std::cerr << e.what() << '\n';
				return "ERROR failed to start recording";
			}
			return start(streams, selector.watch_queries(), file) ? "OK" : "ERROR failed to start recording";
		}
		case K::Stop:
			if (session && handled == 0) stop();
			return "OK";
		case K::Update: selector.refresh(); return "OK";
		case K::Filename:
			if (!plan.naming) plan.naming.emplace(); // -o no longer applies
			apply_filename_options(*plan.naming, c.options);
			return "OK";
		case K::SelectAll: selector.set_all(true); return "OK";
		case K::SelectNone: selector.set_all(false); return "OK";
		case K::Select:
			switch (selector.select(c.query)) {
			case StreamSelector::SelectResult::Selected: return "OK";
			case StreamSelector::SelectResult::NoMatches: return "WARNING no streams matched";
			default: return "ERROR invalid select query";
			}
		case K::Unknown: break;
		}
		return "ERROR unknown command";
	}
};

static int run(const std::string &program, const std::vector<std::string> &args) {
	Recorder r;
	try {
		r.plan = plan_cli(args);
	} catch (const std::exception &e) {
		std::cerr << e.what() << "\n\n" << cli_usage(program);
		return 1;
	}
	const auto &plan = r.plan;
	if (plan.help) {
		std::cout << cli_usage(program);
		return 0;
	}
	for (const auto &w : plan.warnings) std::cerr << "Warning: " << w << '\n';

	auto &selector = r.selector;
	selector.require(plan.required);
	const auto found = lsl::resolve_streams();
	selector.update(found);
	std::vector<std::string> watchfor;
	for (const auto &query : plan.queries) {
		std::vector<lsl::stream_info> matched;
		for (const auto &info : found)
			if (info.matches_query(query.c_str())) {
				std::cout << "Found " << info.name() << '@' << info.hostname() << " matching '" << query
						  << "'\n";
				matched.push_back(info);
			}
		if (matched.empty()) {
			std::cout << '"' << query << "\" matched no stream!\n";
			if (!plan.watch && !plan.rcs) return 2;
			watchfor.push_back(query);
		}
		selector.select(matched);
	}
	const auto streams = selector.update(found);
	if (!plan.rcs)
		for (const auto &label : selector.missing_labels()) {
			std::cout << "Required stream " << label << " is not available!\n";
			if (!plan.watch) return 2;
		}
	for (auto &q : selector.watch_queries()) watchfor.push_back(std::move(q));

	install_stop_handlers();
	const char *keys = plan.read_stdin ? "Enter or Ctrl+C" : "Ctrl+C";
	std::unique_ptr<RemoteControlServer> rcs;
	if (plan.rcs) {
		try {
			rcs = std::make_unique<RemoteControlServer>(
				plan.rcs_port, [&r](const RemoteCommand &c, auto reply) { reply(r.command(c)); });
		} catch (const std::exception &e) {
			std::cerr << e.what() << std::endl;
			return 1;
		}
		std::cout << "Waiting for remote control commands on port " << rcs->port() << "; press " << keys
				  << " to quit" << std::endl;
	} else {
		if (!r.start(streams, std::move(watchfor), plan.output)) return 3;
		std::cout << "Starting the recording, press " << keys << " to quit" << std::endl;
	}

	if (plan.read_stdin)
		std::thread([] {
			std::string line;
			if (!std::getline(std::cin, line) && stop_requests == 0)
				std::cout << "Standard input closed; stopping (use --no-stdin to record in the background)."
						  << std::endl;
			request_at_least(1);
			while (std::getline(std::cin, line)) ++stop_requests;
		}).detach();

	// Without remote control, run until the recording is finished; with it, until asked to quit.
	for (;;) {
		{
			std::lock_guard lock(r.mut);
			r.tick();
			if (!r.session && (!plan.rcs || stop_requests > 0)) break;
		}
		std::this_thread::sleep_for(100ms);
	}
	rcs.reset();
	done = true;
	return r.incomplete ? 4 : 0;
}

#ifdef _WIN32
// Wide arguments, so file names and queries outside the ANSI code page survive.
int wmain(int argc, wchar_t **argv) {
	const UINT code_page = GetConsoleOutputCP();
	SetConsoleOutputCP(CP_UTF8);
	std::vector<std::string> args;
	for (int i = 0; i < argc; ++i) {
		const int n = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, nullptr, 0, nullptr, nullptr);
		std::string s(n > 0 ? n - 1 : 0, '\0');
		if (n > 1) WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, s.data(), n, nullptr, nullptr);
		args.push_back(std::move(s));
	}
	const int rc = run(args.front(), {args.begin() + 1, args.end()});
	SetConsoleOutputCP(code_page); // the console outlives this program
	return rc;
}
#else
int main(int argc, char **argv) { return run(argv[0], {argv + 1, argv + argc}); }
#endif
