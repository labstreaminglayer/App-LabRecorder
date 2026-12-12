#pragma once
// INI config files compatible with the QSettings(IniFormat) files LabRecorder has always used.
// Pure C++20, no Qt.

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace lslrecorder {

class Config {
public:
	/// Reads `file`. A missing or unreadable file gives an empty config, as QSettings does.
	static Config load(const std::filesystem::path &file);

	/// Keys are case-insensitive. Keys outside [General] are named "Section/Key".
	bool contains(std::string_view key) const;
	/// A list value is returned joined with ", ".
	std::string get(std::string_view key, std::string_view fallback = {}) const;
	/// `a, "b, c"` -> {"a", "b, c"}. An empty value is an empty list.
	std::vector<std::string> get_list(
		std::string_view key, const std::vector<std::string> &fallback = {}) const;
	/// QVariant semantics: "", "0" and "false" are false, anything else is true.
	bool get_bool(std::string_view key, bool fallback) const;
	int get_int(std::string_view key, int fallback) const;

	void set(std::string_view key, std::string value);
	void set_list(std::string_view key, std::vector<std::string> values);
	void remove(std::string_view key);

	/// Writes all entries (comments are not kept, as with QSettings). Throws on failure.
	void save(const std::filesystem::path &file) const;

private:
	struct Entry {
		std::string key;
		std::vector<std::string> values;
		bool is_list = false;
	};
	const Entry *find(std::string_view key) const;
	void put(std::string_view key, std::vector<std::string> values, bool is_list);
	std::vector<Entry> entries_;
};

} // namespace lslrecorder
