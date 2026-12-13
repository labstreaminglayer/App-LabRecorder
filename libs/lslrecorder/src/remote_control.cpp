#include <lslrecorder/remote_control.hpp>

#include <atomic>
#include <cctype>
#include <mutex>
#include <regex>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
static constexpr socket_t bad_socket = INVALID_SOCKET;
static void close_socket(socket_t s) { closesocket(s); }
static int poll_sockets(pollfd *fds, size_t n, int ms) { return WSAPoll(fds, ULONG(n), ms); }
static constexpr int send_flags = 0;
static bool address_in_use() { return WSAGetLastError() == WSAEADDRINUSE; }
#else
#include <cerrno>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
static constexpr socket_t bad_socket = -1;
static void close_socket(socket_t s) { ::close(s); }
static int poll_sockets(pollfd *fds, size_t n, int ms) { return ::poll(fds, nfds_t(n), ms); }
static bool address_in_use() { return errno == EADDRINUSE; }
#ifdef MSG_NOSIGNAL
static constexpr int send_flags = MSG_NOSIGNAL;
#else
static constexpr int send_flags = 0; // macOS: SO_NOSIGPIPE on each socket instead
#endif
#endif

namespace lslrecorder {

RemoteCommand RemoteCommand::parse(std::string_view line) {
	constexpr std::string_view space = " \t\r\n\v\f";
	const auto first = line.find_first_not_of(space);
	RemoteCommand c;
	if (first != std::string_view::npos)
		c.line = line.substr(first, line.find_last_not_of(space) - first + 1);
	const std::string &s = c.line;
	using K = Kind;
	if (s == "start") c.kind = K::Start;
	else if (s == "stop") c.kind = K::Stop;
	else if (s == "update") c.kind = K::Update;
	else if (s == "filename" || s.starts_with("filename ")) {
		c.kind = K::Filename;
		static const std::regex option(R"(\{(\w+?):([^}]*)\})");
		for (std::sregex_iterator it(s.begin(), s.end(), option), end; it != end; ++it) {
			std::string name = (*it)[1];
			for (auto &ch : name) ch = char(std::tolower(static_cast<unsigned char>(ch)));
			c.options.emplace_back(std::move(name), (*it)[2]);
		}
	} else if (s == "select all") c.kind = K::SelectAll;
	else if (s == "select none") c.kind = K::SelectNone;
	else if (s.starts_with("select ")) {
		c.kind = K::Select;
		c.query = s.substr(7);
	}
	return c;
}

namespace {
struct Client {
	explicit Client(socket_t fd) : fd(fd) {}
	void send(const std::string &s) {
		std::lock_guard lock(mut);
		for (size_t sent = 0; open && sent < s.size();) {
			const auto n = ::send(fd, s.data() + sent, int(s.size() - sent), send_flags);
			if (n <= 0) break;
			sent += size_t(n);
		}
	}
	void close() {
		std::lock_guard lock(mut);
		if (open) close_socket(fd);
		open = false;
	}
	const socket_t fd;
	std::mutex mut;
	bool open = true;
	std::string pending; // received text without a newline yet; server thread only
};

void no_sigpipe([[maybe_unused]] socket_t s) {
#ifdef SO_NOSIGPIPE
	int on = 1;
	setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
}

// Only this socket may use the port: a second LabRecorder must fail rather than share it.
void claim_port(socket_t s) {
	int on = 1;
#ifdef _WIN32
	setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&on), sizeof on);
#else
	// allows a restart while old connections linger in TIME_WAIT; POSIX still refuses a second listener
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#endif
}

[[noreturn]] void port_in_use(uint16_t port) {
	throw std::runtime_error(
		"Cannot listen for remote control on port " + std::to_string(port) + "; is it in use?");
}

socket_t open_listener(uint16_t port) {
	socket_t s = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
	if (s != bad_socket) {
		int off = 0; // dual stack: accept IPv4 clients too, as Qt's QHostAddress::Any did
		setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char *>(&off), sizeof off);
		claim_port(s);
		sockaddr_in6 a{};
		a.sin6_family = AF_INET6;
		a.sin6_addr = in6addr_any;
		a.sin6_port = htons(port);
		if (bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0 && listen(s, 8) == 0) return s;
		const bool in_use = address_in_use();
		close_socket(s);
		if (in_use) port_in_use(port);
	}
	// No IPv6 on this machine.
	s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == bad_socket) throw std::runtime_error("Cannot create the remote control socket");
	claim_port(s);
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_ANY);
	a.sin_port = htons(port);
	if (bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0 || listen(s, 8) != 0) {
		close_socket(s);
		port_in_use(port);
	}
	return s;
}
} // namespace

struct RemoteControlServer::Impl {
	Handler handler;
	socket_t listener = bad_socket;
	uint16_t port = 0;
	std::atomic<bool> stop{false};
	std::vector<std::shared_ptr<Client>> clients;
	std::thread thread;

	void run() {
		constexpr size_t max_line = 64 * 1024; // drop clients that send endless lines
		std::vector<pollfd> fds;
		while (!stop) {
			fds.assign(1, pollfd{listener, POLLIN, 0});
			for (const auto &c : clients) fds.push_back(pollfd{c->fd, POLLIN, 0});
			if (poll_sockets(fds.data(), fds.size(), 100) <= 0) continue;
			std::vector<std::shared_ptr<Client>> keep;
			for (size_t i = 0; i < clients.size(); ++i) {
				auto &c = clients[i];
				if (fds[i + 1].revents) {
					char buf[4096];
					const auto n = recv(c->fd, buf, int(sizeof buf), 0);
					if (n <= 0) {
						c->close();
						continue;
					}
					c->pending.append(buf, size_t(n));
					for (size_t nl; (nl = c->pending.find('\n')) != std::string::npos;) {
						const auto cmd = RemoteCommand::parse(std::string_view(c->pending).substr(0, nl));
						c->pending.erase(0, nl + 1);
						handler(cmd, [c](const std::string &answer) { c->send(answer); });
					}
					if (c->pending.size() > max_line) {
						c->close();
						continue;
					}
				}
				keep.push_back(c);
			}
			clients = std::move(keep);
			if (fds[0].revents & POLLIN) {
				const socket_t s = accept(listener, nullptr, nullptr);
				if (s != bad_socket) {
					no_sigpipe(s);
					clients.push_back(std::make_shared<Client>(s));
				}
			}
		}
	}
};

RemoteControlServer::RemoteControlServer(uint16_t port, Handler handler) : impl_(new Impl) {
#ifdef _WIN32
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) throw std::runtime_error("Cannot start Winsock");
#endif
	impl_->handler = std::move(handler);
	try {
		impl_->listener = open_listener(port);
	} catch (...) {
#ifdef _WIN32
		WSACleanup();
#endif
		throw;
	}
	sockaddr_storage a{};
	socklen_t len = sizeof a;
	getsockname(impl_->listener, reinterpret_cast<sockaddr *>(&a), &len);
	impl_->port = ntohs(a.ss_family == AF_INET6 ? reinterpret_cast<sockaddr_in6 &>(a).sin6_port
												: reinterpret_cast<sockaddr_in &>(a).sin_port);
	impl_->thread = std::thread([impl = impl_.get()] { impl->run(); });
}

RemoteControlServer::~RemoteControlServer() {
	impl_->stop = true;
	impl_->thread.join();
	for (auto &c : impl_->clients) c->close();
	close_socket(impl_->listener);
#ifdef _WIN32
	WSACleanup();
#endif
}

uint16_t RemoteControlServer::port() const { return impl_->port; }

} // namespace lslrecorder
