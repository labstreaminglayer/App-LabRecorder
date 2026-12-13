#pragma once
// LabRecorder's remote control protocol: newline-terminated text commands over TCP, each answered
// with "OK", "WARNING ..." or "ERROR ..." (no newline). Pure C++20, no Qt.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lslrecorder {

struct RemoteCommand {
	enum class Kind { Start, Stop, Update, Filename, SelectAll, SelectNone, Select, Unknown };
	Kind kind = Kind::Unknown;
	std::string line;  ///< the command as received, trimmed
	std::string query; ///< Select: the LSL query
	/// Filename: the {option:value} pairs in order, option names lower-cased.
	std::vector<std::pair<std::string, std::string>> options;

	static RemoteCommand parse(std::string_view line);
};

class RemoteControlServer {
public:
	/// Sends the answer to a command. May be called from any thread, later or not at all; does
	/// nothing once the client has disconnected or the server is gone.
	using Reply = std::function<void(const std::string &)>;
	/// Called on the server's thread for every command, in order per client.
	using Handler = std::function<void(const RemoteCommand &, Reply)>;

	/// Listens on all interfaces (IPv6 and IPv4) on `port`; 0 picks a free port.
	/// Throws std::runtime_error if the port cannot be used.
	RemoteControlServer(uint16_t port, Handler handler);
	/// Closes every connection and waits for the server thread; the handler is not called after.
	~RemoteControlServer();
	RemoteControlServer(const RemoteControlServer &) = delete;
	RemoteControlServer &operator=(const RemoteControlServer &) = delete;

	uint16_t port() const;

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

} // namespace lslrecorder
