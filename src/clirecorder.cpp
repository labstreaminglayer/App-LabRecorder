#include "cli_options.hpp"

#include <lslrecorder/path_resolver.hpp>
#include <lslrecorder/recording_session.hpp>
#include <lslrecorder/stream_selector.hpp>
#include <lslrecorder/xdf_writer.hpp>

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <iostream>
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

static int run(const std::string &program, const std::vector<std::string> &args) {
	CliPlan plan;
	try {
		plan = plan_cli(args);
	} catch (const std::exception &e) {
		std::cerr << e.what() << "\n\n" << cli_usage(program);
		return 1;
	}
	if (plan.help) {
		std::cout << cli_usage(program);
		return 0;
	}
	for (const auto &w : plan.warnings) std::cerr << "Warning: " << w << '\n';

	StreamSelector selector;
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
			if (!plan.watch) return 2;
			watchfor.push_back(query);
		}
		selector.select(matched);
	}
	const auto streams = selector.update(found);
	for (const auto &label : selector.missing_labels()) {
		std::cout << "Required stream " << label << " is not available!\n";
		if (!plan.watch) return 2;
	}
	for (auto &q : selector.watch_queries()) watchfor.push_back(std::move(q));
	if (!watchfor.empty()) std::cout << "Waiting for " << watchfor.size() << " missing stream(s).\n";

	const std::string out = path_to_utf8(std::filesystem::path(plan.output).make_preferred());
	auto writer = std::make_unique<XdfDataWriter>();
	try {
		if (const auto moved = prepare_output_path(plan.output, CollisionPolicy::RenameExisting))
			std::cout << "Moved the existing file to " << path_to_utf8(*moved) << '\n';
		writer->open(plan.output);
	} catch (const std::exception &e) {
		std::cerr << e.what() << '\n';
		return 3;
	}

	SessionOptions options;
	options.watchfor = std::move(watchfor);
	options.sync_options = plan.sync_options;
	install_stop_handlers();
	std::cout << "Recording to " << out << '\n';
	std::cout << "Starting the recording, press " << (plan.read_stdin ? "Enter or " : "")
			  << "Ctrl+C to quit" << std::endl;
	RecordingSession session(std::move(writer), streams, std::move(options));

	if (plan.read_stdin)
		std::thread([] {
			std::string line;
			if (!std::getline(std::cin, line) && stop_requests == 0)
				std::cout << "Standard input closed; stopping (use --no-stdin to record in the background)."
						  << std::endl;
			request_at_least(1);
			while (std::getline(std::cin, line)) ++stop_requests;
		}).detach();

	// After Stop, streams catch up to the stop time. A second request, or no progress for a while,
	// ends collection; if even that does not finish the file, give up without running destructors
	// a stuck worker may block.
	const auto stall = 5s;
	int handled = 0;
	while (!session.wait_for(100ms)) {
		const int requested = stop_requests.load();
		if (requested >= 1 && handled < 1) {
			std::cout << "Stopping; press " << (plan.read_stdin ? "Enter or " : "")
					  << "Ctrl+C again to stop waiting for late data." << std::endl;
			session.request_stop();
			handled = 1;
		}
		const auto idle = handled ? session.status().idle : 0ms;
		if (handled == 1 && (requested >= 2 || idle >= stall)) {
			if (requested < 2)
				std::cerr << "No progress for " << stall.count() << " s; finishing the file now.\n";
			else
				std::cerr << "Finishing the file now.\n";
			session.finish_now();
			handled = 2;
		} else if (handled == 2 && (requested >= 3 || idle >= 2 * stall)) {
			std::cerr << "The recording could not be finalized and may be incomplete: " << out << std::endl;
			std::_Exit(3);
		}
	}
	done = true;
	for (const auto &s : session.status().streams)
		if (s.ended_early)
			std::cerr << "Warning: " << s.name << " may be missing data from before the stop ("
					  << s.end_reason << ").\n";
	if (const auto error = session.error(); !error.empty()) {
		std::cerr << "The recording is incomplete: " << error << std::endl;
		return 4;
	}
	return 0;
}

#ifdef _WIN32
// Wide arguments, so file names and queries outside the ANSI code page survive.
int wmain(int argc, wchar_t **argv) {
	SetConsoleOutputCP(CP_UTF8);
	std::vector<std::string> args;
	for (int i = 0; i < argc; ++i) {
		const int n = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, nullptr, 0, nullptr, nullptr);
		std::string s(n > 0 ? n - 1 : 0, '\0');
		if (n > 1) WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, s.data(), n, nullptr, nullptr);
		args.push_back(std::move(s));
	}
	return run(args.front(), {args.begin() + 1, args.end()});
}
#else
int main(int argc, char **argv) { return run(argv[0], {argv + 1, argv + argc}); }
#endif
