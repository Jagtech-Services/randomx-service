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

// When accept() fails because the process is out of file descriptors
// (EMFILE), the service keeps its listening socket, logs the problem once,
// and accepts again as soon as descriptors are free. It used to close the
// listener and stop, reported as "Failed to bind".
//
// The connections are opened by a child process (this binary, started
// with --hold-connections), so only the service's own descriptors count
// against the lowered limit. Ported from the review's emfile reproducer.
//
// Nothing here depends on timing: the limit is set once the service holds
// no connection, the connections it accepts stay open (idle connections are
// kept for 600 s instead of 5 s), so it runs out of descriptors exactly
// once, and the test waits for what the service does: for it to have
// failed to accept several times (Service::acceptFailures), and for it to
// log that it accepts again once the limit is raised.

#include "test_support.h"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/wait.h>

#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

extern char** environ;

using namespace testsupport;

namespace {

	const int kChildConnections = 40;
	// More than one, so a message per failed attempt would show.
	const unsigned long kFailedAttempts = 3;
	// Idle connections are kept this long, far longer than the test runs.
	const int kIdleSeconds = 600;

	// Child: waits for "go" on stdin, opens count connections to port,
	// sends a keep-alive GET /info on each, writes "ready" to stdout and
	// keeps them open until stdin closes.
	int holdConnections(int port, int count) {
		rlimit lim;
		if (getrlimit(RLIMIT_NOFILE, &lim) == 0) {
			lim.rlim_cur = lim.rlim_max;
			setrlimit(RLIMIT_NOFILE, &lim);
		}
		char go[8];
		if (read(0, go, sizeof(go)) <= 0) {
			return 1;
		}
		std::vector<int> fds;
		const std::string request = httpGet("/info");
		for (int i = 0; i < count; ++i) {
			int fd = socket(AF_INET, SOCK_STREAM, 0);
			if (fd < 0) {
				break;
			}
			sockaddr_in addr;
			memset(&addr, 0, sizeof(addr));
			addr.sin_family = AF_INET;
			addr.sin_port = htons((uint16_t)port);
			addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			if (connect(fd, (sockaddr*)&addr, sizeof(addr)) != 0) {
				close(fd);
				break;
			}
			if (send(fd, request.data(), request.size(), MSG_NOSIGNAL) < 0) {
				close(fd);
				break;
			}
			fds.push_back(fd);
		}
		std::string ready = "ready " + std::to_string(fds.size()) + "\n";
		if (write(1, ready.data(), ready.size()) < 0) {
			return 1;
		}
		char buf[64];
		while (read(0, buf, sizeof(buf)) > 0) {
		}
		for (int fd : fds) {
			close(fd);
		}
		return 0;
	}

	int openDescriptors() {
		int count = 0;
		DIR* dir = opendir("/proc/self/fd");
		if (dir == nullptr) {
			return -1;
		}
		while (readdir(dir) != nullptr) {
			++count;
		}
		closedir(dir);
		return count - 3; // ".", ".." and the directory itself
	}

	// The limit is only a safety net.
	std::string readLine(int fd, long long timeoutMs = kSafetyNetMs) {
		std::string line;
		auto start = std::chrono::steady_clock::now();
		while (millisSince(start) < timeoutMs) {
			pollfd p;
			p.fd = fd;
			p.events = POLLIN;
			p.revents = 0;
			if (poll(&p, 1, 100) <= 0) {
				continue;
			}
			char c;
			if (read(fd, &c, 1) != 1) {
				break;
			}
			if (c == '\n') {
				return line;
			}
			line += c;
		}
		return line;
	}

	// Sockets of the service's connections on port, whatever their state:
	// every socket on that local port but the listening one. One the
	// service has not closed yet would be freed after the limit is set,
	// letting it accept once more and run into the limit a second time.
	int serviceSockets(int port) {
		int count = 0;
		for (int fd : openFds()) {
			sockaddr_in local;
			socklen_t len = sizeof(local);
			int listening = 0;
			socklen_t optLen = sizeof(listening);
			if (getsockname(fd, (sockaddr*)&local, &len) == 0 && local.sin_family == AF_INET &&
				ntohs(local.sin_port) == port && getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &listening, &optLen) == 0 &&
				listening == 0) {
				++count;
			}
		}
		return count;
	}

	// What the service logged so far. pread leaves the offset that the
	// service's stderr shares with the file alone, and opens nothing, so it
	// works while descriptors are out.
	std::string logged(FILE* log) {
		std::string text;
		char buf[4096];
		off_t off = 0;
		ssize_t n;
		while ((n = pread(fileno(log), buf, sizeof(buf), off)) > 0) {
			text.append(buf, (size_t)n);
			off += n;
		}
		return text;
	}

	int countLines(const std::string& text, const std::string& needle) {
		int n = 0;
		for (size_t pos = text.find(needle); pos != std::string::npos; pos = text.find(needle, pos + 1)) {
			++n;
		}
		return n;
	}

}

int main(int argc, char** argv) {
	if (argc == 4 && std::string(argv[1]) == "--hold-connections") {
		return holdConnections(atoi(argv[2]), atoi(argv[3]));
	}
	startWatchdog(240, "fd_exhaustion");

	Server server(1, lightFlags(), 1);
	server.service().setKeepAliveTimeout(kIdleSeconds);
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	int port = server.port();
	randomx::Service& service = server.service();
	// Connection: close, so the service closes this connection itself
	// right after answering.
	check(oneShot(port, httpPost("/seed", kKeyA, kBin, std::vector<std::pair<std::string, std::string>>(), false)).status == 204,
		"POST /seed A");

	// The child, started while descriptors are plentiful.
	int toChild[2], fromChild[2];
	if (pipe(toChild) != 0 || pipe(fromChild) != 0) {
		std::cerr << "FAIL: pipe" << std::endl;
		return 2;
	}
	fcntl(toChild[1], F_SETFD, FD_CLOEXEC);
	fcntl(fromChild[0], F_SETFD, FD_CLOEXEC);
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, toChild[0], 0);
	posix_spawn_file_actions_adddup2(&actions, fromChild[1], 1);
	std::string portArg = std::to_string(port), countArg = std::to_string(kChildConnections);
	char* childArgv[] = { argv[0], (char*)"--hold-connections", (char*)portArg.c_str(), (char*)countArg.c_str(), nullptr };
	pid_t child = -1;
	if (posix_spawn(&child, argv[0], &actions, nullptr, childArgv, environ) != 0) {
		std::cerr << "FAIL: posix_spawn" << std::endl;
		return 2;
	}
	posix_spawn_file_actions_destroy(&actions);
	close(toChild[0]);
	close(fromChild[1]);

	// The service's messages go to a file while the limit is low.
	FILE* log = tmpfile();
	int savedStderr = dup(2);
	fflush(stderr);
	dup2(fileno(log), 2);

	// Leave the service room for a few connections only, once it has
	// closed all of its earlier ones.
	int sockets = -1;
	check(waitUntil([&] { sockets = serviceSockets(port); return sockets == 0; }),
		"the service closed its connections before the limit is lowered: " + std::to_string(sockets) + " left");
	rlimit original;
	getrlimit(RLIMIT_NOFILE, &original);
	rlimit low = original;
	low.rlim_cur = (rlim_t)(openDescriptors() + 6);
	setrlimit(RLIMIT_NOFILE, &low);

	ssize_t sent = write(toChild[1], "go\n", 3);
	std::string ready = readLine(fromChild[0]);
	// The service runs into the limit, backs off and tries again: wait
	// until it has failed several times (or stopped, as it used to).
	// Nothing in this window may open a descriptor.
	waitUntil([&] { return service.acceptFailures() >= kFailedAttempts || server.returned(); });
	bool stoppedWhileLow = server.returned();
	unsigned long failuresWhileLow = service.acceptFailures();
	const std::string loggedWhileLow = logged(log);

	// Descriptors are plentiful again: the service accepts the waiting
	// connections and says so.
	setrlimit(RLIMIT_NOFILE, &original);
	const std::string recovered = "accepting connections again after ";
	waitUntil([&] { return logged(log).find(recovered) != std::string::npos || server.returned(); });
	const std::string loggedAll = logged(log);
	fflush(stderr);
	dup2(savedStderr, 2);
	close(savedStderr);
	fclose(log);

	check(sent == 3 && ready == "ready " + std::to_string(kChildConnections),
		"child opened " + std::to_string(kChildConnections) + " connections: \"" + ready + "\"");
	check(!stoppedWhileLow, "the server kept running while out of file descriptors");
	check(failuresWhileLow >= kFailedAttempts, "accept() failed " + std::to_string(failuresWhileLow) +
		" time(s) while out of descriptors, want at least " + std::to_string(kFailedAttempts));

	std::cout << "logged while out of descriptors:\n" << loggedAll;
	// Logged once for the whole episode, not once per failed attempt, and
	// once more when it ends, with the number of attempts.
	const std::string failed = "accept() failed: Too many open files";
	check(countLines(loggedWhileLow, failed) == 1 && countLines(loggedWhileLow, recovered) == 0,
		"while out of descriptors, after " + std::to_string(failuresWhileLow) + " failed attempts: " +
		std::to_string(countLines(loggedWhileLow, failed)) + " failure line(s), want 1, and " +
		std::to_string(countLines(loggedWhileLow, recovered)) + " recovery line(s), want 0");
	size_t at = loggedAll.find(recovered);
	unsigned long attempts = at == std::string::npos ? 0 : strtoul(loggedAll.c_str() + at + recovered.size(), nullptr, 10);
	check(countLines(loggedAll, failed) == 1 && countLines(loggedAll, recovered) == 1 && attempts >= failuresWhileLow,
		"one episode: " + std::to_string(countLines(loggedAll, failed)) + " failure line(s), " +
		std::to_string(countLines(loggedAll, recovered)) + " recovery line(s) after " + std::to_string(attempts) +
		" failed attempts, want 1, 1 and at least " + std::to_string(failuresWhileLow));
	check(service.acceptFailures() == 0, "the failures are reset once the service accepts again");

	// The child lets go of its connections; the service serves new ones.
	close(toChild[1]);
	int status = 0;
	waitpid(child, &status, 0);
	close(fromChild[0]);

	Response info = oneShot(port, httpGet("/info", false), 30);
	check(info.status == 200, "GET /info after the descriptors were freed: status " + std::to_string(info.status));
	Response hash = oneShot(port, hashRequest(kKeyA), 30);
	check(hash.status == 200 && hash.body == kHashA, "hash after the descriptors were freed");
	check(!server.returned(), "the server is still running");

	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
