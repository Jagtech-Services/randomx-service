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

// The linker wraps three calls in this test only. No listener, other
// threads or clock measurements are needed to exercise httplib::Client.

#include <algorithm>
#include <cerrno>
#include <iostream>
#include <limits>
#include <string>
#include <vector>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include "httplib.h"

namespace {
	struct Trace {
		int endpoint = -1;
		int client = -1;
		int connects = 0;
		int closes = 0;
		std::vector<int> waits;
	} trace;
}

extern "C" int __real_close(int);
extern "C" int __real_poll(pollfd*, nfds_t, int);
#ifdef __GLIBC__
extern "C" int __real___poll_chk(pollfd*, nfds_t, int, size_t);
#endif

extern "C" int __wrap_connect(int fd, const sockaddr*, socklen_t) {
	trace.client = fd;
	++trace.connects;
	if (trace.endpoint < 0) {
		errno = ECONNREFUSED;
		return -1;
	}
	// The peer has already sent the entire response.
	return dup2(trace.endpoint, fd) < 0 ? -1 : 0;
}

extern "C" int __wrap_close(int fd) {
	if (fd == trace.client) {
		++trace.closes;
	}
	return __real_close(fd);
}

static int observedTimeout(pollfd* fds, nfds_t count, int timeout) {
	if (count == 1 && fds[0].fd == trace.client && fds[0].events == POLLIN) {
		trace.waits.push_back(timeout);
		return 0;
	}
	return timeout;
}

extern "C" int __wrap_poll(pollfd* fds, nfds_t count, int timeout) {
	return __real_poll(fds, count, observedTimeout(fds, count, timeout));
}

#ifdef __GLIBC__
// With _FORTIFY_SOURCE and optimization, glibc replaces poll() with
// __poll_chk(). Cover both paths so sanitizer builds exercise the same
// client read timeout assertion as Release builds.
extern "C" int __wrap___poll_chk(pollfd* fds, nfds_t count, int timeout,
		size_t size) {
	return __real___poll_chk(fds, count, observedTimeout(fds, count, timeout), size);
}
#endif

static bool refusedConnection() {
	httplib::Client client("127.0.0.1", 80);
	if (client.Get("/") || trace.connects != 1 || trace.closes != 1) {
		std::cerr << "FAIL: refused connect, " << trace.connects << " attempts, "
			<< trace.closes << " closes, want one each\n";
		return false;
	}
	return true;
}

static bool readTimeout(size_t count, int seconds) {
	trace = Trace();
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) {
		std::cerr << "FAIL: socketpair\n";
		return false;
	}
	trace.endpoint = pair[0];
	std::vector<httplib::Request> requests;
	std::string replies;
	for (size_t i = 0; i < count; ++i) {
		httplib::Get(requests, "/");
		replies += "HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\nx";
	}

	std::vector<httplib::Response> responses;
	httplib::Client client("127.0.0.1", 80, seconds);
	bool ok = write(pair[1], replies.data(), replies.size()) == static_cast<ssize_t>(replies.size()) &&
		client.send(requests, responses);
	close(pair[0]);
	close(pair[1]);
	if (!ok || responses.size() != count || trace.connects != 1 || trace.waits.empty()) {
		std::cerr << "FAIL: expected " << count << " responses on one connection with read waits\n";
		return false;
	}
	for (int ms : trace.waits) {
		if (ms != seconds * 1000) {
			std::cerr << "FAIL: " << count << " request(s), poll timeout " << ms
				<< " ms, want " << seconds * 1000 << " ms\n";
			return false;
		}
	}
	return true;
}

int main() {
	bool closedOnce = refusedConnection();
	bool single = readTimeout(1, 17);
	bool keepAlive = readTimeout(2, 2);
	return closedOnce && single && keepAlive ? 0 : 1;
}
