/*
Copyright (c) 2026, Jagtech Services

All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:
	* Redistributions of source code must retain the above copyright
	  notice, this list of conditions and the following disclaimer.
	* Redistributions in binary form must reproduce the above copyright
	  notice, this list of conditions and the following disclaimer in the
	  documentation and/or other materials provided with the distribution.
	* Neither the name of the copyright holder nor the
	  names of its contributors may be used to endorse or promote products
	  derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

// With -threads 2, 1024 concurrent keep-alive connections are all served
// and kept alive, and a connection that is open but idle does not hold a
// thread: while all 1024 are parked, a new connection is answered before
// the server lets any of them go.
//
// Nothing is timed. The idle connections are kept by the server for
// kIdleSeconds instead of 5 s (Service::setKeepAliveTimeout), so that a
// pause between two rounds, on however slow a machine, cannot close them;
// a round gives up only at its safety net. A server where idle connections
// held threads would answer the new connection only after letting one of
// them go, or not at all.

#include "test_support.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/resource.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

using namespace testsupport;

namespace {

	const size_t kConnections = 1024;
	// A round gives up after this long: a safety net. The longest round,
	// 1024 light-mode hashes on two threads, takes about 20 s on a 4-core
	// machine, and under a sanitizer a few times that.
	const int kClientTimeoutSec = 200;
	// How long the server keeps an idle connection here: longer than the
	// whole test may take.
	const int kIdleSeconds = 600;

	struct Client {
		int fd = -1;
		std::string out;
		size_t sent = 0;
		std::string in;
		bool done = false;
		bool failed = false;
		int status = -1;
		std::string body;
		bool closeAnnounced = false;
	};

	bool setNonBlocking(int fd) {
		int fl = fcntl(fd, F_GETFL, 0);
		return fl >= 0 && fcntl(fd, F_SETFL, fl | O_NONBLOCK) == 0;
	}

	// Parses one complete response from c.in, if there is one.
	bool parse(Client& c) {
		size_t end = c.in.find("\r\n\r\n");
		if (end == std::string::npos) {
			return false;
		}
		std::string head = c.in.substr(0, end + 4);
		size_t length = 0;
		size_t p = head.find("Content-Length: ");
		if (p != std::string::npos) {
			length = (size_t)strtoull(head.c_str() + p + 16, nullptr, 10);
		}
		if (c.in.size() < end + 4 + length) {
			return false;
		}
		c.status = head.compare(0, 9, "HTTP/1.1 ") == 0 ? atoi(head.c_str() + 9) : -1;
		c.body = c.in.substr(end + 4, length);
		c.closeAnnounced = head.find("Connection: close") != std::string::npos;
		c.in.erase(0, end + 4 + length);
		return true;
	}

	// Sends request on every connection at once and waits for every
	// response. Returns the time the whole round took.
	long long round(std::vector<Client>& clients, const std::string& request) {
		auto start = std::chrono::steady_clock::now();
		for (auto& c : clients) {
			c.out = request;
			c.sent = 0;
			c.done = false;
			c.status = -1;
			c.body.clear();
		}
		size_t remaining = 0;
		for (auto& c : clients) {
			remaining += c.failed ? 0 : 1;
		}
		std::vector<pollfd> fds(clients.size());
		while (remaining > 0) {
			if (millisSince(start) > kClientTimeoutSec * 1000LL) {
				break;
			}
			for (size_t i = 0; i < clients.size(); ++i) {
				Client& c = clients[i];
				fds[i].fd = (c.done || c.failed) ? -1 : c.fd;
				fds[i].events = (short)(c.sent < c.out.size() ? POLLOUT : POLLIN);
				fds[i].revents = 0;
			}
			int n = poll(fds.data(), (nfds_t)fds.size(), 100);
			if (n < 0 && errno != EINTR) {
				break;
			}
			for (size_t i = 0; i < clients.size(); ++i) {
				Client& c = clients[i];
				if (fds[i].fd < 0 || fds[i].revents == 0) {
					continue;
				}
				if (c.sent < c.out.size()) {
					ssize_t w = ::send(c.fd, c.out.data() + c.sent, c.out.size() - c.sent, MSG_NOSIGNAL);
					if (w > 0) {
						c.sent += (size_t)w;
					}
					else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
						c.failed = true;
						--remaining;
					}
					continue;
				}
				char buf[4096];
				ssize_t r = ::recv(c.fd, buf, sizeof(buf), 0);
				if (r > 0) {
					c.in.append(buf, (size_t)r);
					if (parse(c)) {
						c.done = true;
						--remaining;
					}
				}
				else if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
					c.failed = true;
					--remaining;
				}
			}
		}
		return millisSince(start);
	}

	void report(const char* what, std::vector<Client>& clients, long long ms, const std::string& wantBody) {
		size_t ok = 0;
		for (auto& c : clients) {
			if (c.done && !c.failed && c.status == 200 && (wantBody.empty() || c.body == wantBody) && !c.closeAnnounced) {
				++ok;
			}
		}
		std::cout << what << ": " << ok << "/" << clients.size() << " answered in " << ms << " ms" << std::endl;
		check(ok == clients.size(), std::string(what) + ": " + std::to_string(ok) + "/" +
			std::to_string(clients.size()) + " connections answered with 200, kept alive");
	}

	// How many of the connections the server has closed.
	size_t closedByServer(const std::vector<Client>& clients) {
		size_t closed = 0;
		for (auto& c : clients) {
			closed += (c.fd >= 0 && peerHasClosed(c.fd)) ? 1 : 0;
		}
		return closed;
	}

}

int main() {
	startWatchdog(290, "many_connections");

	// Client and server descriptors live in this one process.
	rlimit lim;
	if (getrlimit(RLIMIT_NOFILE, &lim) == 0 && lim.rlim_cur < 4 * kConnections) {
		rlim_t want = 4 * kConnections;
		lim.rlim_cur = lim.rlim_max == RLIM_INFINITY ? want : std::min(want, lim.rlim_max);
		setrlimit(RLIMIT_NOFILE, &lim);
		getrlimit(RLIMIT_NOFILE, &lim);
	}
	if (lim.rlim_cur < 2 * kConnections + 64) {
		std::cerr << "FAIL: need " << 2 * kConnections + 64 << " file descriptors, the limit is " << lim.rlim_cur << std::endl;
		return 1;
	}

	Server server(2, lightFlags(), 1);
	server.service().setKeepAliveTimeout(kIdleSeconds);
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	int port = server.port();
	check(oneShot(port, seedRequest(kKeyA)).status == 204, "POST /seed A");

	// Open every connection.
	std::vector<Client> clients(kConnections);
	auto connectStart = std::chrono::steady_clock::now();
	for (auto& c : clients) {
		c.fd = ::socket(AF_INET, SOCK_STREAM, 0);
		if (c.fd < 0 || !setNonBlocking(c.fd)) {
			check(false, "socket");
			c.failed = true;
			continue;
		}
		sockaddr_in addr;
		memset(&addr, 0, sizeof(addr));
		addr.sin_family = AF_INET;
		addr.sin_port = htons((uint16_t)port);
		addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		if (::connect(c.fd, (sockaddr*)&addr, sizeof(addr)) != 0 && errno != EINPROGRESS) {
			c.failed = true;
		}
	}
	std::cout << "opened " << kConnections << " connections in " << millisSince(connectStart) << " ms" << std::endl;

	// Round 1: a request on every connection at once. Connection handling
	// alone: two hashing threads do not limit it.
	long long ms = round(clients, httpGet("/info"));
	report("GET /info on 1024 connections", clients, ms, std::string());

	// Round 2: the same connections again, kept alive in between.
	ms = round(clients, httpGet("/info"));
	report("GET /info again on the same 1024 connections", clients, ms, std::string());

	// Every connection is open and idle now. A new client is served while
	// the server still holds every one of them: idle connections do not
	// hold the I/O or hashing threads.
	Response probe = oneShot(port, hashRequest(kKeyA), kClientTimeoutSec);
	size_t closed = closedByServer(clients);
	std::cout << "new connection while 1024 are idle: status " << probe.status << ", " << closed
		<< " idle connections closed by then" << std::endl;
	check(probe.status == 200 && probe.body == kHashA, "hash on a new connection while 1024 are idle: status " +
		std::to_string(probe.status));
	check(closed == 0, "the hash on a new connection was answered only after the server closed " + std::to_string(closed) +
		" idle connections");

	// Round 3: a hash on each of the 1024 connections at once. Two threads
	// compute them first come, first served; every connection gets its
	// hash. In light mode a hash costs tens of milliseconds, so the round
	// takes 1024 * that / 2 in total.
	ms = round(clients, hashRequest(kKeyA));
	report("hash on the same 1024 connections", clients, ms, kHashA);

	for (auto& c : clients) {
		if (c.fd >= 0) {
			::close(c.fd);
		}
	}
	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
