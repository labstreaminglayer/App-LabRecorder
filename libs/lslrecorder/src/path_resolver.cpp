#include "lslrecorder/path_resolver.hpp"

#include <ctime>
#include <stdexcept>

namespace fs = std::filesystem;

namespace lslrecorder {
namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }

bool is_alnum(char c) {
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool starts_with_icase(std::string_view s, std::string_view prefix) {
	if (s.size() < prefix.size()) return false;
	for (size_t i = 0; i < prefix.size(); ++i)
		if (lower(s[i]) != lower(prefix[i])) return false;
	return true;
}

std::string zero_pad(int value, int width) {
	std::string s = std::to_string(value);
	if (static_cast<int>(s.size()) < width) s.insert(0, width - s.size(), '0');
	return s;
}

std::string utc(std::chrono::system_clock::time_point tp, const char *format) {
	const std::time_t t = std::chrono::system_clock::to_time_t(tp);
	std::tm tm{};
#ifdef _WIN32
	gmtime_s(&tm, &t);
#else
	gmtime_r(&t, &tm);
#endif
	char buf[32];
	return {buf, std::strftime(buf, sizeof buf, format, &tm)};
}

std::string to_utf8(const fs::path &p) {
	const auto s = p.u8string();
	return {s.begin(), s.end()};
}

void check_label(std::vector<std::string> &problems, std::string_view what,
	std::string_view prefix, const std::string &label) {
	const std::string entity = std::string(prefix) + '-';
	if (starts_with_icase(label, entity))
		problems.push_back(std::string(what) + " '" + label + "' must not repeat the '" + entity +
			"' prefix");
	else
		for (char c : label)
			if (!is_alnum(c)) {
				problems.push_back(std::string(what) + " '" + label +
					"' may contain only letters and digits");
				break;
			}
}

} // namespace

std::string expand_template(std::string_view tpl, const TemplateFields &f) {
	std::string out;
	for (size_t i = 0; i < tpl.size(); ++i) {
		const std::string_view rest = tpl.substr(i + 1);
		if (tpl[i] != '%' || rest.empty()) {
			out += tpl[i];
		} else if (rest.starts_with("datetime")) {
			out += utc(f.time, "%Y-%m-%dT%H%M%SZ");
			i += 8;
		} else if (rest.starts_with("date")) {
			out += utc(f.time, "%Y-%m-%d");
			i += 4;
		} else if (rest.starts_with("time")) {
			out += utc(f.time, "%H%M%SZ");
			i += 4;
		} else {
			const char c = rest[0];
			if (c == 'p') out += f.participant;
			else if (c == 's') out += f.session;
			else if (c == 'b') out += f.task;
			else if (c == 'a') out += f.acquisition;
			else if (c == 'm') out += f.datatype;
			else if (c == 'r' && f.run) out += zero_pad(*f.run, f.run_width);
			else if (c == 'n' && f.number) out += zero_pad(*f.number, f.number_width);
			else {
				out += '%';
				continue;
			}
			++i;
		}
	}
	const auto first = out.find_first_not_of(" \t\r\n");
	if (first == std::string::npos) return {};
	return out.substr(first, out.find_last_not_of(" \t\r\n") - first + 1);
}

std::string bids_template(const TemplateFields &f, const BidsOptions &o) {
	std::string path = o.use_sourcedata ? "sourcedata/sub-%p/" : "sub-%p/";
	if (!f.session.empty()) path += "ses-%s/";
	path += "%m/sub-%p";
	if (!f.session.empty()) path += "_ses-%s";
	if (!f.task.empty()) path += "_task-%b";
	if (!f.acquisition.empty()) path += "_acq-%a";
	if (f.run) path += "_run-%r";
	if (!o.recording.empty()) path += "_recording-" + o.recording;
	return path + '_' + (o.suffix.empty() ? "%m" : o.suffix) + o.extension;
}

std::vector<std::string> validate_bids(const TemplateFields &f, const BidsOptions &o) {
	static constexpr std::string_view task_based[] = {
		"eeg", "ieeg", "meg", "beh", "motion", "nirs", "emg", "func"};
	std::vector<std::string> problems;
	if (f.participant.empty()) problems.emplace_back("participant (sub) is required");
	else check_label(problems, "participant", "sub", f.participant);
	if (!f.session.empty()) check_label(problems, "session", "ses", f.session);
	if (!f.task.empty()) check_label(problems, "task", "task", f.task);
	else
		for (auto dt : task_based)
			if (f.datatype == dt) {
				problems.push_back("task is required for " + f.datatype + " data");
				break;
			}
	if (!f.acquisition.empty()) check_label(problems, "acquisition", "acq", f.acquisition);
	if (!o.recording.empty()) check_label(problems, "recording", "recording", o.recording);
	if (f.datatype.empty()) problems.emplace_back("datatype is required");
	else check_label(problems, "datatype", "", f.datatype);
	if (!o.suffix.empty()) check_label(problems, "suffix", "", o.suffix);
	if (f.run && *f.run < 0) problems.emplace_back("run must not be negative");
	return problems;
}

std::string sanitize_label(std::string_view label, std::string_view prefix) {
	if (!prefix.empty() && starts_with_icase(label, prefix) && label.size() > prefix.size() &&
		label[prefix.size()] == '-')
		label.remove_prefix(prefix.size() + 1);
	std::string out;
	for (char c : label)
		if (is_alnum(c)) out += c;
	return out;
}

int find_next_free_run(
	const std::function<fs::path(int)> &path_for_run, int first, int last) {
	for (int run = first; run < last; ++run)
		if (!fs::exists(path_for_run(run))) return run;
	return last;
}

std::optional<fs::path> prepare_output_path(const fs::path &path, CollisionPolicy policy) {
	std::optional<fs::path> moved;
	if (fs::is_directory(path))
		throw std::runtime_error("Recording path " + to_utf8(path) + " is a directory");
	if (fs::exists(path)) {
		if (policy == CollisionPolicy::FailIfExists)
			throw std::runtime_error("Recording file " + to_utf8(path) + " already exists");
		if (policy == CollisionPolicy::RenameExisting) {
			for (int i = 1; !moved; ++i) {
				fs::path name = path.stem();
				name += "_old" + std::to_string(i);
				name += path.extension();
				if (fs::path candidate = path.parent_path() / name; !fs::exists(candidate)) {
					fs::rename(path, candidate);
					moved = candidate;
				}
			}
		}
	}
	if (path.has_parent_path()) fs::create_directories(path.parent_path());
	return moved;
}

StorageLocation split_storage_location(std::string_view location) {
	const auto sep = location.substr(0, location.find('%')).find_last_of("/\\");
	if (sep == std::string_view::npos) return {{}, std::string(location)};
	return {std::string(location.substr(0, sep == 0 ? 1 : sep)),
		std::string(location.substr(sep + 1))};
}

} // namespace lslrecorder
