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

	std::string readLine(int fd, int timeoutMs) {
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

	// The number of open descriptors once it has not changed for 200 ms:
	// a connection the service is still closing would otherwise be counted
	// now and freed later, letting the service accept once more and run
	// into the limit a second time.
	int stableDescriptors() {
		int last = openDescriptors();
		int same = 0;
		auto start = std::chrono::steady_clock::now();
		while (same < 4 && millisSince(start) < 5000) {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			int now = openDescriptors();
			same = now == last ? same + 1 : 0;
			last = now;
		}
		return last;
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
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	int port = server.port();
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

	// Leave the service room for a few connections only.
	rlimit original;
	getrlimit(RLIMIT_NOFILE, &original);
	rlimit low = original;
	low.rlim_cur = (rlim_t)(stableDescriptors() + 6);
	setrlimit(RLIMIT_NOFILE, &low);

	ssize_t sent = write(toChild[1], "go\n", 3);
	std::string ready = readLine(fromChild[0], 30000);
	// Let the service run into the limit, back off and retry a few times.
	std::this_thread::sleep_for(std::chrono::milliseconds(1500));
	bool stoppedWhileLow = server.returned();

	setrlimit(RLIMIT_NOFILE, &original);
	fflush(stderr);
	dup2(savedStderr, 2);
	close(savedStderr);

	check(sent == 3 && ready == "ready " + std::to_string(kChildConnections),
		"child opened " + std::to_string(kChildConnections) + " connections: \"" + ready + "\"");
	check(!stoppedWhileLow, "the server kept running while out of file descriptors");

	std::string logged;
	{
		char buf[4096];
		rewind(log);
		size_t n;
		while ((n = fread(buf, 1, sizeof(buf), log)) > 0) {
			logged.append(buf, n);
		}
		fclose(log);
	}
	std::cout << "logged while out of descriptors:\n" << logged;
	// Logged once per episode of failures, not once per retry: about 15
	// retries fit in the 1.5 s above. A descriptor freed meanwhile (for
	// example a connection the service closes late) ends an episode and
	// may start another one, so a second episode is allowed, as long as
	// every episode but the last one was followed by a recovery line.
	int failedLines = countLines(logged, "accept() failed: Too many open files");
	int recoveredLines = countLines(logged, "accepting connections again after");
	check(failedLines >= 1 && failedLines <= 2 && (failedLines == recoveredLines || failedLines == recoveredLines + 1),
		"the accept() failure was logged once per episode: " + std::to_string(failedLines) + " failure line(s), " +
		std::to_string(recoveredLines) + " recovery line(s)");

	// The child lets go of its connections; the service accepts again.
	close(toChild[1]);
	int status = 0;
	waitpid(child, &status, 0);
	close(fromChild[0]);

	auto start = std::chrono::steady_clock::now();
	Response info;
	while (millisSince(start) < 10000) {
		info = oneShot(port, httpGet("/info", false), 5);
		if (info.status == 200) {
			break;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	std::cout << "GET /info after the descriptors were freed: " << info.status << " after " << millisSince(start) << " ms" << std::endl;
	check(info.status == 200, "GET /info after the descriptors were freed");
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
