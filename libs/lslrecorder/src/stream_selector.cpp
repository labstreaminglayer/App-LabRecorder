#include <lslrecorder/stream_selector.hpp>

#include <algorithm>
#include <regex>

namespace lslrecorder {

StreamIdentity StreamIdentity::of(const lsl::stream_info &info) {
	return {info.name(), info.type(), info.source_id(), info.hostname(), info.session_id()};
}

bool StreamIdentity::matches(const lsl::stream_info &info) const {
	// The hostname tells apart copies of a program that use a fixed source_id on several PCs (#99).
	if (name != info.name() || type != info.type() || hostname != info.hostname()) return false;
	if (!source_id.empty() || !info.source_id().empty()) return source_id == info.source_id();
	return session_id == info.session_id();
}

std::string StreamIdentity::label() const { return name + " (" + hostname + ")"; }

std::string stream_label(const lsl::stream_info &info) {
	return info.name() + " (" + info.hostname() + ")";
}

bool StreamSelector::Missing::matches(const lsl::stream_info &info) const {
	return last_known ? last_known->matches(info) : label == stream_label(info);
}

void StreamSelector::require(const std::vector<std::string> &labels) {
	missing.clear();
	for (const auto &label : labels)
		if (std::none_of(missing.begin(), missing.end(), [&](const Missing &m) { return m.label == label; }))
			missing.push_back({label, true, std::nullopt});
}

std::vector<lsl::stream_info> StreamSelector::update(const std::vector<lsl::stream_info> &found) {
	for (const auto &s : found) {
		auto k = std::find_if(available.begin(), available.end(),
			[&](const Available &a) { return a.identity.matches(s); });
		if (k != available.end()) {
			k->identity = StreamIdentity::of(s);
			continue;
		}
		// Carry over a missing entry's selection when its stream becomes available.
		bool checked = false;
		std::erase_if(missing, [&](const Missing &m) {
			if (!m.matches(s)) return false;
			checked |= m.checked;
			return true;
		});
		available.push_back({StreamIdentity::of(s), checked});
	}
	const auto is_found = [&](const Available &a) {
		return std::any_of(found.begin(), found.end(), [&](const auto &s) { return a.identity.matches(s); });
	};
	std::erase_if(available, [&](const Available &a) {
		if (is_found(a)) return false;
		if (a.checked) missing.push_back({a.identity.label(), true, a.identity});
		return true;
	});

	std::vector<lsl::stream_info> selected;
	for (const auto &s : found) {
		auto k = std::find_if(available.begin(), available.end(),
			[&](const Available &a) { return a.identity.matches(s); });
		if (k != available.end() && k->checked) selected.push_back(s);
	}
	return selected;
}

std::vector<lsl::stream_info> StreamSelector::refresh(double timeout) {
	return update(lsl::resolve_streams(timeout));
}

void StreamSelector::select(const std::vector<lsl::stream_info> &matched) {
	for (const auto &s : matched) {
		auto k = std::find_if(available.begin(), available.end(),
			[&](const Available &a) { return a.identity.matches(s); });
		if (k != available.end()) {
			k->identity = StreamIdentity::of(s);
			k->checked = true;
		} else
			available.push_back({StreamIdentity::of(s), true});
		std::erase_if(missing, [&](const Missing &m) { return m.matches(s); });
	}
}

StreamSelector::SelectResult StreamSelector::select(const std::string &query, double timeout) {
	std::vector<lsl::stream_info> matched;
	try {
		matched = lsl::resolve_stream(query, 0, timeout);
	} catch (const std::exception &) { return SelectResult::InvalidQuery; }
	if (matched.empty()) return SelectResult::NoMatches;
	select(matched);
	return SelectResult::Selected;
}

void StreamSelector::set_all(bool checked) {
	for (auto &a : available) a.checked = checked;
	for (auto &m : missing) m.checked = checked;
}

bool StreamSelector::any_checked() const {
	return std::any_of(available.begin(), available.end(), [](const auto &a) { return a.checked; }) ||
		   std::any_of(missing.begin(), missing.end(), [](const auto &m) { return m.checked; });
}

std::vector<std::string> StreamSelector::missing_labels() const {
	std::vector<std::string> labels;
	for (const auto &m : missing)
		if (m.checked) labels.push_back(m.label);
	return labels;
}

// XPath string literals do not use backslash escaping. Handle metadata containing quotes.
static std::string query_literal(const std::string &value) {
	if (value.find('\'') == std::string::npos) return "'" + value + "'";
	if (value.find('"') == std::string::npos) return "\"" + value + "\"";
	std::string result = "concat(";
	size_t start = 0, quote;
	while ((quote = value.find('\'', start)) != std::string::npos) {
		result += "'" + value.substr(start, quote - start) + "',\"'\",";
		start = quote + 1;
	}
	return result + "'" + value.substr(start) + "')";
}

std::vector<std::string> StreamSelector::watch_queries() const {
	std::vector<std::string> queries;
	static const std::regex name_host(R"((.+)\s+\((\S+)\))");
	for (const auto &m : missing) {
		if (!m.checked) continue;
		std::string query;
		if (m.last_known) {
			const auto &id = *m.last_known;
			query = "name=" + query_literal(id.name) + " and type=" + query_literal(id.type) +
					" and source_id=" + query_literal(id.source_id) +
					" and hostname=" + query_literal(id.hostname);
			if (id.source_id.empty()) query += " and session_id=" + query_literal(id.session_id);
		} else {
			// Configured RequiredStreams entries are "name (hostname)", or just a name.
			std::smatch match;
			const bool has_host = std::regex_search(m.label, match, name_host);
			query = "name=" + query_literal(has_host ? match.str(1) : m.label);
			if (has_host && match.length(2) > 1) query += " and hostname=" + query_literal(match.str(2));
		}
		queries.push_back(query);
	}
	return queries;
}

std::vector<std::string> StreamSelector::required_labels() const {
	auto labels = missing_labels();
	for (const auto &a : available)
		if (a.checked) labels.push_back(a.identity.label());
	return labels;
}

} // namespace lslrecorder
