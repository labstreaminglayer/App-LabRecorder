#pragma once
// Recording path templates and BIDS naming. Pure C++20, no Qt.

#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lslrecorder {

/// Values substituted for the template placeholders.
struct TemplateFields {
	std::string participant; ///< %p
	std::string session;     ///< %s
	std::string task;        ///< %b (block / BIDS task)
	std::string acquisition; ///< %a
	std::string datatype;    ///< %m (BIDS datatype folder, e.g. eeg)
	std::optional<int> run;  ///< %r; left untouched in the template when unset
	int run_width = 2;
	std::optional<int> number; ///< %n (legacy experiment number); left untouched when unset
	int number_width = 3;
	/// %datetime (YYYY-MM-DDTHHmmssZ), %date (YYYY-MM-DD), %time (HHmmssZ), all UTC.
	std::chrono::system_clock::time_point time = std::chrono::system_clock::now();
};

/// Replaces placeholders in one pass, so substituted values are never re-expanded.
/// Unknown placeholders are kept verbatim. Leading/trailing whitespace is trimmed.
std::string expand_template(std::string_view tpl, const TemplateFields &fields);

struct BidsOptions {
	bool use_sourcedata = true; ///< XDF is not a BIDS raw format, so it belongs in sourcedata/
	std::string suffix;         ///< defaults to the datatype (%m), e.g. "physio" inside beh/
	std::string recording;      ///< optional recording-<label> entity
	std::string extension = ".xdf";
};

/// Builds a BIDS path template (with placeholders) from the entities present in `fields`:
/// [sourcedata/]sub-%p[/ses-%s]/%m/sub-%p[_ses-%s][_task-%b][_acq-%a][_run-%r][_recording-X]_<suffix><ext>
/// Session, task, acquisition (empty) and run (unset) are omitted from folders and file name.
std::string bids_template(const TemplateFields &fields, const BidsOptions &options);

/// Human-readable problems that keep the path from being BIDS-valid; empty if none.
std::vector<std::string> validate_bids(const TemplateFields &fields, const BidsOptions &options);

/// Drops a duplicated entity prefix (e.g. "sub-") and every character outside [a-zA-Z0-9].
std::string sanitize_label(std::string_view label, std::string_view prefix = {});

/// Returns the first run in [first, last] whose path does not exist, or `last` if all do.
int find_next_free_run(const std::function<std::filesystem::path(int)> &path_for_run,
	int first = 1, int last = 1000);

enum class CollisionPolicy {
	RenameExisting, ///< move an existing file to <stem>_old<N><ext>
	FailIfExists,
	Overwrite
};

/// Creates the parent directories and resolves a collision with an existing file.
/// Returns where an existing file was moved to, if it was. Throws on failure.
std::optional<std::filesystem::path> prepare_output_path(
	const std::filesystem::path &path, CollisionPolicy policy);

/// Splits a legacy StorageLocation at the last separator before the first placeholder,
/// e.g. "C:/Study/exp%n/block_%b.xdf" -> {"C:/Study", "exp%n/block_%b.xdf"}.
struct StorageLocation {
	std::string root;
	std::string path_template;
};
StorageLocation split_storage_location(std::string_view location);

} // namespace lslrecorder
