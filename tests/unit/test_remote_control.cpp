#include "check.hpp"

#include <lslrecorder/remote_control.hpp>

#include <chrono>
#include <mutex>
#include <optional>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
static void close_socket(socket_t s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using socket_t = int;
static void close_socket(socket_t s) { ::close(s); }
#endif

using namespace lslrecorder;
using K = RemoteCommand::Kind;

static socket_t connect_v4(uint16_t port) {
	socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_port = htons(port);
	inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
	CHECK(connect(s, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0);
#ifdef _WIN32
	DWORD ms = 5000;
#else
	timeval ms{5, 0};
#endif
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&ms), sizeof ms);
	return s;
}

static void send_text(socket_t s, const std::string &text) {
	send(s, text.data(), int(text.size()), 0);
}

/// Reads until `expected` bytes arrived, the connection closed or 5 s passed.
static std::string receive(socket_t s, size_t expected) {
	std::string got;
	char buf[256];
	while (got.size() < expected) {
		const auto n = recv(s, buf, int(sizeof buf), 0);
		if (n <= 0) break;
		got.append(buf, size_t(n));
	}
	return got;
}

static void parse() {
	CHECK(RemoteCommand::parse("start").kind == K::Start);
	CHECK(RemoteCommand::parse("  stop\r").kind == K::Stop);
	CHECK(RemoteCommand::parse("update").kind == K::Update);
	CHECK(RemoteCommand::parse("select all").kind == K::SelectAll);
	CHECK(RemoteCommand::parse("select none").kind == K::SelectNone);
	const auto sel = RemoteCommand::parse("select name='EEG' and type='x'\r\n");
	CHECK(sel.kind == K::Select);
	CHECK_EQ(sel.query, std::string("name='EEG' and type='x'"));
	CHECK(RemoteCommand::parse("starts").kind == K::Unknown);
	CHECK(RemoteCommand::parse("").kind == K::Unknown);
	CHECK(RemoteCommand::parse("filename").kind == K::Filename);
	const auto f = RemoteCommand::parse(R"(filename {root:C:\Data\} {Task:Memory Guided}{run:2} {bad})");
	CHECK(f.kind == K::Filename);
	CHECK_EQ(f.options.size(), 3u);
	if (f.options.size() == 3) {
		CHECK_EQ(f.options[0].second, std::string(R"(C:\Data\)"));
		CHECK_EQ(f.options[1].first, std::string("task"));
		CHECK_EQ(f.options[1].second, std::string("Memory Guided"));
		CHECK_EQ(f.options[2].second, std::string("2"));
	}
}

static void server() {
	std::mutex mut;
	std::vector<RemoteCommand> received;
	std::optional<RemoteControlServer::Reply> later;
	auto rcs = std::make_optional<RemoteControlServer>(0, [&](const RemoteCommand &c, auto reply) {
		std::lock_guard lock(mut);
		received.push_back(c);
		if (c.kind == K::Start)
			later = reply; // answered after the handler returned
		else
			reply(c.kind == K::Unknown ? "ERROR unknown command" : "OK");
	});
	const uint16_t port = rcs->port();
	CHECK(port != 0);

	// A second server cannot take the same port.
	bool threw = false;
	try {
		RemoteControlServer again(port, [](const RemoteCommand &, auto) {});
	} catch (const std::runtime_error &) { threw = true; }
	CHECK(threw);

	const socket_t a = connect_v4(port), b = connect_v4(port);
	send_text(a, "select all\nbog");
	CHECK_EQ(receive(a, 2), std::string("OK"));
	send_text(a, "us\nupdate\nst");
	CHECK_EQ(receive(a, 23), std::string("ERROR unknown commandOK"));
	send_text(b, "select none\n");
	CHECK_EQ(receive(b, 2), std::string("OK"));
	send_text(a, "art\n"); // "start"
	for (int i = 0; i < 100; ++i) {
		{
			std::lock_guard lock(mut);
			if (later) break;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	{
		std::lock_guard lock(mut);
		CHECK(later.has_value());
		if (later) (*later)("OK");
		CHECK_EQ(received.size(), 5u);
	}
	CHECK_EQ(receive(a, 2), std::string("OK"));

	// Closing the server ends the connections; a pending answer is dropped.
	rcs.reset();
	CHECK(receive(b, 1).empty());
	if (later) (*later)("too late");
	close_socket(a);
	close_socket(b);
}

int main() {
#ifdef _WIN32
	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
	parse();
	server();
	return check_failures ? 1 : 0;
}
