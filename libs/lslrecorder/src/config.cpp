#include "lslrecorder/config.hpp"

#include <charconv>
#include <fstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace lslrecorder {
namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }

bool iequals(std::string_view a, std::string_view b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (lower(a[i]) != lower(b[i])) return false;
	return true;
}

std::string utf8(const fs::path &p) {
	const auto s = p.u8string();
	return {s.begin(), s.end()};
}

std::string_view trim(std::string_view s) {
	const auto first = s.find_first_not_of(" \t\r\n");
	if (first == std::string_view::npos) return {};
	return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

// QSettings value syntax: comma-separated, optionally double-quoted parts; ';' starts a comment.
// Unlike QSettings, only \\ \" \' are escapes, so unquoted Windows paths like C:\new survive.
std::vector<std::string> parse_value(std::string_view v, bool &is_list) {
	std::vector<std::string> items;
	std::string cur;
	size_t keep = 0; // length of `cur` up to its last significant character
	bool quoted = false;
	is_list = false;
	for (size_t i = 0; i < v.size(); ++i) {
		const char c = v[i];
		if (c == '\\' && i + 1 < v.size() &&
			(v[i + 1] == '\\' || v[i + 1] == '"' || v[i + 1] == '\'')) {
			cur += v[++i];
			keep = cur.size();
		} else if (c == '"') {
			quoted = !quoted;
			keep = cur.size();
		} else if (quoted) {
			cur += c;
			keep = cur.size();
		} else if (c == ';') {
			break;
		} else if (c == ',') {
			items.push_back(cur.substr(0, keep));
			cur.clear();
			keep = 0;
			is_list = true;
		} else if (c == ' ' || c == '\t') {
			if (!cur.empty()) cur += c;
		} else {
			cur += c;
			keep = cur.size();
		}
	}
	items.push_back(cur.substr(0, keep));
	if (!is_list && items.front() == "@Invalid()") { // how QSettings writes an empty list
		items.clear();
		is_list = true;
	}
	return items;
}

std::string quote_if_needed(const std::string &s) {
	if (s.empty()) return s;
	bool needed = s.front() == ' ' || s.back() == ' ' || s.front() == '@';
	for (char c : s) needed |= c == ',' || c == ';' || c == '"' || c == '\\' || c == '=' || c == '#';
	if (!needed) return s;
	std::string out = "\"";
	for (char c : s) {
		if (c == '\\' || c == '"') out += '\\';
		out += c;
	}
	return out + '"';
}

} // namespace

Config Config::load(const fs::path &file) {
	Config cfg;
	std::ifstream in(file, std::ios::binary);
	std::string section, raw;
	for (bool first = true; std::getline(in, raw); first = false) {
		std::string_view line = raw;
		if (first && line.starts_with("\xEF\xBB\xBF")) line.remove_prefix(3); // UTF-8 BOM
		line = trim(line);
		if (line.empty() || line.front() == ';' || line.front() == '#') continue;
		if (line.front() == '[' && line.back() == ']') {
			section = trim(line.substr(1, line.size() - 2));
			if (iequals(section, "General")) section.clear();
			continue;
		}
		const auto eq = line.find('=');
		if (eq == std::string_view::npos) continue;
		std::string key(trim(line.substr(0, eq)));
		if (!section.empty()) key = section + '/' + key;
		bool is_list;
		auto values = parse_value(trim(line.substr(eq + 1)), is_list);
		cfg.put(key, std::move(values), is_list);
	}
	return cfg;
}

const Config::Entry *Config::find(std::string_view key) const {
	for (const auto &e : entries_)
		if (iequals(e.key, key)) return &e;
	return nullptr;
}

void Config::put(std::string_view key, std::vector<std::string> values, bool is_list) {
	for (auto &e : entries_)
		if (iequals(e.key, key)) {
			e.values = std::move(values);
			e.is_list = is_list;
			return;
		}
	entries_.push_back({std::string(key), std::move(values), is_list});
}

bool Config::contains(std::string_view key) const { return find(key) != nullptr; }

std::string Config::get(std::string_view key, std::string_view fallback) const {
	const Entry *e = find(key);
	if (!e) return std::string(fallback);
	std::string out;
	for (const auto &v : e->values) out += (out.empty() ? "" : ", ") + v;
	return out;
}

std::vector<std::string> Config::get_list(
	std::string_view key, const std::vector<std::string> &fallback) const {
	const Entry *e = find(key);
	if (!e) return fallback;
	if (!e->is_list && e->values.front().empty()) return {};
	return e->values;
}

bool Config::get_bool(std::string_view key, bool fallback) const {
	if (!contains(key)) return fallback;
	const std::string v = get(key);
	return !(v.empty() || v == "0" || iequals(v, "false"));
}

int Config::get_int(std::string_view key, int fallback) const {
	const std::string v = get(key);
	int out;
	const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), out);
	return ec == std::errc() && end == v.data() + v.size() ? out : fallback;
}

void Config::set(std::string_view key, std::string value) { put(key, {std::move(value)}, false); }

void Config::set_list(std::string_view key, std::vector<std::string> values) {
	put(key, std::move(values), true);
}

void Config::remove(std::string_view key) {
	std::erase_if(entries_, [&](const Entry &e) { return iequals(e.key, key); });
}

void Config::save(const fs::path &file) const {
	fs::path tmp = file;
	tmp += ".tmp";
	{
		std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
		if (!out) throw std::runtime_error("Cannot write config file " + utf8(tmp));
		out << "[General]\n";
		for (const auto &e : entries_) {
			out << e.key << '=';
			if (e.is_list && e.values.empty()) out << "@Invalid()";
			for (size_t i = 0; i < e.values.size(); ++i)
				out << (i ? ", " : "") << quote_if_needed(e.values[i]);
			out << '\n';
		}
		if (!out.flush()) throw std::runtime_error("Cannot write config file " + utf8(tmp));
	}
	fs::rename(tmp, file); // replace atomically so a failed write never truncates the old config
}

} // namespace lslrecorder
