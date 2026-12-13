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

// Clients that send a request slowly, or never finish it, or do not read
// their responses, cannot hold the server's I/O threads. There are only
// four of those (CPPHTTPLIB_IO_THREAD_COUNT); each used to wait up to 5 s on
// such a client, so four of them stalled every other request, /info
// included, and the writing of hashes already computed. A request is now
// read from whatever has arrived, and a connection that waits for more of
// its request, or for room to send a response, is parked in the poller
// with its deadline instead.

#include "test_support.h"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#ifdef __linux__
#include <linux/sockios.h>
#endif

#include <iostream>
#include <string>
#include <vector>

using namespace testsupport;

namespace {

	int port = 0;

	// A fresh request needs no hash, or one hash: it must not wait for
	// the slow clients (it used to wait 5 s for every four of them).
	const long long kFreshLimitMs = 2500;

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
		return count - 3;
	}

	// Once it has not changed for 200 ms: connections closed by earlier
	// checks may still be closing on the server's side.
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

	// A connection that sends something and then holds it. rcvbuf > 0
	// shrinks its receive buffer, so the server soon runs out of room to
	// send to it.
	int openRaw(int rcvbuf = 0) {
		int fd = ::socket(AF_INET, SOCK_STREAM, 0);
		if (fd < 0) {
			return -1;
		}
		if (rcvbuf > 0) {
			setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
		}
		sockaddr_in addr;
		memset(&addr, 0, sizeof(addr));
		addr.sin_family = AF_INET;
		addr.sin_port = htons((uint16_t)port);
		addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		if (::connect(fd, (sockaddr*)&addr, sizeof(addr)) != 0) {
			::close(fd);
			return -1;
		}
		int one = 1;
		setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
		return fd;
	}

	// Sends without blocking; returns the bytes sent.
	size_t sendSome(int fd, const std::string& data) {
		size_t off = 0;
		while (off < data.size()) {
			ssize_t n = ::send(fd, data.data() + off, data.size() - off, MSG_NOSIGNAL | MSG_DONTWAIT);
			if (n <= 0) {
				break;
			}
			off += (size_t)n;
		}
		return off;
	}

	// Watches every connection in fds at once until the server has closed
	// it (end of stream or reset), for at most limitMs after its start, and
	// returns how long after its start each one was closed, or -1. Anything
	// the server sent first is discarded.
	std::vector<long long> closeTimes(const std::vector<int>& fds,
		const std::vector<std::chrono::steady_clock::time_point>& starts, long long limitMs) {
		std::vector<long long> closedAt(fds.size(), -1);
		for (;;) {
			std::vector<pollfd> watched;
			std::vector<size_t> index;
			for (size_t i = 0; i < fds.size(); ++i) {
				if (closedAt[i] < 0 && millisSince(starts[i]) < limitMs) {
					pollfd p;
					p.fd = fds[i];
					p.events = POLLIN;
					p.revents = 0;
					watched.push_back(p);
					index.push_back(i);
				}
			}
			if (watched.empty()) {
				return closedAt;
			}
			if (poll(watched.data(), watched.size(), 50) <= 0) {
				continue;
			}
			for (size_t k = 0; k < watched.size(); ++k) {
				if (watched[k].revents == 0) {
					continue;
				}
				char buf[4096];
				ssize_t n = ::recv(watched[k].fd, buf, sizeof(buf), MSG_DONTWAIT);
				if (n == 0 || (n < 0 && errno == ECONNRESET)) {
					closedAt[index[k]] = millisSince(starts[index[k]]);
				}
			}
		}
	}

	long long timedInfo(Response& res) {
		auto start = std::chrono::steady_clock::now();
		res = oneShot(port, httpGet("/info", false), 30);
		return millisSince(start);
	}

	// A request trickled in small pieces, well within its deadline, is
	// read across several turns and answered.
	void trickledRequests() {
		RawConn conn;
		check(conn.open(port, 30), "connect for a trickled request");
		std::string request = hashRequest(kKeyA) + hashRequest(kKeyA);
		size_t pieces = 12;
		size_t step = request.size() / pieces + 1;
		for (size_t off = 0; off < request.size(); off += step) {
			check(conn.send(request.substr(off, step)), "send a piece of a trickled request");
			std::this_thread::sleep_for(std::chrono::milliseconds(80));
		}
		Response first = conn.read();
		Response second = conn.read();
		check(first.status == 200 && first.body == kHashA, "first trickled request: status " + std::to_string(first.status));
		check(second.status == 200 && second.body == kHashA, "second trickled request: status " + std::to_string(second.status));
	}

	void slowRequests() {
		const std::string seedHex = toHex(kKeyA);
		// A batch that takes a while to compute, sent before the slow
		// clients: its response must not wait for them either.
		std::vector<std::pair<std::string, std::string>> seed;
		seed.push_back(std::make_pair(std::string("RandomX-Seed"), seedHex));
		RawConn batch;
		check(batch.open(port, 60), "connect for a batch");
		auto batchStart = std::chrono::steady_clock::now();
		check(batch.send(httpPost("/batch", "6869 6869 6869 6869 6869 6869 6869 6869 6869 6869 6869 6869 6869 6869 6869 6869",
			"application/x.randomx.batch+hex", seed)), "send a batch of 16");

		// 16 clients that each send part of a request and then nothing.
		const std::string head = "POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n"
			"RandomX-Seed: " + seedHex + "\r\n";
		const std::string partial[] = {
			"G",                                                  // part of a request line
			"POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\n",        // headers without their end
			head + "Content-Length: 1000\r\n\r\nx",              // 1 of 1000 body bytes
			head + "Transfer-Encoding: chunked\r\n\r\n5\r\nab",  // part of a chunk
			head + "Content-Length: 20000\r\n\r\n",              // a body of the largest size, never sent
		};
		std::vector<int> slow;
		std::vector<std::chrono::steady_clock::time_point> slowStart;
		for (int i = 0; i < 16; ++i) {
			int fd = openRaw();
			check(fd >= 0, "connect slow client " + std::to_string(i));
			const std::string& data = partial[i % 5];
			check(sendSome(fd, data) == data.size(), "send of slow client " + std::to_string(i));
			slow.push_back(fd);
			slowStart.push_back(std::chrono::steady_clock::now());
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(200));

		Response info;
		long long infoMs = timedInfo(info);
		std::cout << "GET /info with 16 slow clients: " << info.status << " after " << infoMs << " ms" << std::endl;
		check(info.status == 200 && infoMs < kFreshLimitMs, "GET /info with 16 slow clients took " + std::to_string(infoMs) + " ms");

		RawConn hashing;
		check(hashing.open(port, 30), "connect for keep-alive hashes");
		long long worstHashMs = 0;
		for (int i = 0; i < 5; ++i) {
			auto start = std::chrono::steady_clock::now();
			Response hash = hashing.request(hashRequest(kKeyA));
			worstHashMs = std::max(worstHashMs, millisSince(start));
			check(hash.status == 200 && hash.body == kHashA, "keep-alive hash with slow clients: status " + std::to_string(hash.status));
		}
		std::cout << "worst of 5 keep-alive hashes with 16 slow clients: " << worstHashMs << " ms" << std::endl;
		check(worstHashMs < kFreshLimitMs, "keep-alive hashes with slow clients: worst " + std::to_string(worstHashMs) + " ms");

		Response batchRes = batch.read();
		long long batchMs = millisSince(batchStart);
		std::cout << "batch of 16 sent before the slow clients: " << batchRes.status << " after " << batchMs << " ms" << std::endl;
		check(batchRes.status == 200 && batchRes.body.size() == 16 * 65, "batch of 16: status " + std::to_string(batchRes.status));
		check(batchMs < 4000, "the batch's response did not wait for the slow clients: " + std::to_string(batchMs) + " ms");

		// Each slow request is dropped at its deadline, 5 s after its first
		// byte: not much earlier, and not much later. All of them are
		// watched at once, so that each close is timed on its own: one
		// closed at once used to pass unseen behind the 5 s waited for the
		// clients checked before it.
		std::vector<long long> closedAt = closeTimes(slow, slowStart, 9000);
		for (size_t i = 0; i < slow.size(); ++i) {
			check(closedAt[i] >= 4500 && closedAt[i] < 9000, "slow client " + std::to_string(i) +
				" closed by the server after " + std::to_string(closedAt[i]) + " ms (-1: not within 9 s)");
			::close(slow[i]);
		}
	}

	// Clients that pipeline requests and never read the answers: once
	// their buffers are full the server cannot send, and it used to wait
	// 5 s for each of them on an I/O thread.
	void stalledReaders() {
		int before = stableDescriptors();
		// Each /info answer is several hundred bytes: thousands of them
		// fill the server's send buffer and this client's small receive
		// buffer.
		std::string requests;
		for (int i = 0; i < 20000; ++i) {
			requests += httpGet("/info");
		}
		std::vector<int> stalled;
		std::vector<size_t> sent;
		for (int i = 0; i < 6; ++i) {
			int fd = openRaw(4096);
			check(fd >= 0, "connect stalled reader " + std::to_string(i));
			stalled.push_back(fd);
			sent.push_back(0);
		}
		// Keep sending for a while: the server reads requests as long as it
		// can still send the answers.
		auto sendStart = std::chrono::steady_clock::now();
		while (millisSince(sendStart) < 800) {
			bool progress = false;
			for (size_t i = 0; i < stalled.size(); ++i) {
				size_t n = sendSome(stalled[i], requests.substr(sent[i], 65536));
				sent[i] += n;
				progress = progress || n > 0;
			}
			if (!progress) {
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
			}
		}
		auto stalledStart = std::chrono::steady_clock::now();
		std::cout << "stalled readers sent";
		for (size_t n : sent) {
			std::cout << " " << n / httpGet("/info").size();
		}
		std::cout << " requests" << std::endl;

		Response info;
		long long infoMs = timedInfo(info);
		std::cout << "GET /info with 6 stalled readers: " << info.status << " after " << infoMs << " ms" << std::endl;
		check(info.status == 200 && infoMs < kFreshLimitMs, "GET /info with 6 stalled readers took " + std::to_string(infoMs) + " ms");
		RawConn hashing;
		check(hashing.open(port, 30), "connect for a hash");
		auto start = std::chrono::steady_clock::now();
		Response hash = hashing.request(hashRequest(kKeyA));
		long long hashMs = millisSince(start);
		check(hash.status == 200 && hash.body == kHashA && hashMs < kFreshLimitMs, "hash with 6 stalled readers: status " +
			std::to_string(hash.status) + " after " + std::to_string(hashMs) + " ms");
		hashing.close();

		// The server gives up on them at the 5 s write deadline and closes
		// its side: only the test's own descriptors are left.
		int during = openDescriptors();
		int after = during;
		while (millisSince(stalledStart) < 10000) {
			after = openDescriptors();
			if (after <= before + (int)stalled.size()) {
				break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
		std::cout << "descriptors: " << before << " before, " << during << " with stalled readers, " << after << " after "
			<< millisSince(stalledStart) << " ms" << std::endl;
		check(during >= before + 2 * (int)stalled.size(), "the server held the stalled readers' connections");
		check(after <= before + (int)stalled.size(), "the server closed the stalled readers' connections");
		for (int fd : stalled) {
			::close(fd);
		}
	}

}

namespace {

	// The server's end of the connection whose client end is fd. The
	// service runs in this process, so that is one of its own sockets: the
	// one whose peer is fd's local address.
	int serverEndOf(int fd) {
		sockaddr_in local;
		socklen_t len = sizeof(local);
		if (getsockname(fd, (sockaddr*)&local, &len) != 0) {
			return -1;
		}
		auto start = std::chrono::steady_clock::now();
		while (millisSince(start) < 3000) {
			for (int other = 3; other < 1024; ++other) {
				sockaddr_in peer;
				socklen_t peerLen = sizeof(peer);
				if (other != fd && getpeername(other, (sockaddr*)&peer, &peerLen) == 0 && peer.sin_family == AF_INET &&
					peer.sin_port == local.sin_port && peer.sin_addr.s_addr == local.sin_addr.s_addr) {
					return other;
				}
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		return -1;
	}

	// When, in ms after start, the connection of fd was reset by its peer;
	// -1 if it was not within limitMs. Nothing is read from fd.
	long long resetAfter(int fd, std::chrono::steady_clock::time_point start, long long limitMs) {
		while (millisSince(start) < limitMs) {
			pollfd p;
			p.fd = fd;
			p.events = 0;
			p.revents = 0;
			if (poll(&p, 1, 20) > 0 && (p.revents & (POLLERR | POLLHUP)) != 0) {
				int err = 0;
				socklen_t len = sizeof(err);
				getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
				return err == ECONNRESET ? millisSince(start) : -1;
			}
		}
		return -1;
	}

	// A client that does not read its answers is given up on after 5 s,
	// and its connection is then reset. It used to be closed in the
	// ordinary way, which leaves the unsent answers to the kernel: that
	// keeps them, megabytes for one connection, and keeps offering them to
	// the client for about 100 s more, and the client is told nothing
	// until then.
	//
	// The client sends its requests in one piece, small enough for the
	// server to read at once, so nothing unread is left on the server's
	// side: closing a socket with unread input resets the connection
	// anyway. The server's send buffer is set from here, so that the case
	// does not depend on how far the kernel lets it grow: small, and an
	// answer is stuck in the server; large, and all the answers are in the
	// kernel's send queue while the server waits for the next request.
	void unreadResponses() {
#ifdef __linux__
		Response sample = oneShot(port, httpGet("/info", false), 30);
		const size_t answerSize = sample.headers.size() + sample.body.size();
		check(sample.status == 200 && answerSize > 300, "GET /info for the size of an answer");
		struct Case {
			const char* what;
			int sendBuffer;
			int requests;
			bool stuckInServer;
		};
		const Case cases[] = {
			{ "an answer the socket has no room for", 4096, 400, true },
			{ "answers left in the socket's send queue", 262144, 200, false },
		};
		for (const Case& c : cases) {
			const std::string what = c.what;
			int before = stableDescriptors();
			int fd = openRaw(4096);
			check(fd >= 0, what + ": connect");
			int serverEnd = serverEndOf(fd);
			check(serverEnd >= 0, what + ": the server's end of the connection was not found");
			if (fd < 0 || serverEnd < 0) {
				continue;
			}
			int size = c.sendBuffer;
			check(setsockopt(serverEnd, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size)) == 0, what + ": set the server's send buffer");
			std::string requests;
			for (int i = 0; i < c.requests; ++i) {
				requests += "GET /info HTTP/1.1\r\n\r\n";
			}
			auto start = std::chrono::steady_clock::now();
			check(sendSome(fd, requests) == requests.size(), what + ": send " + std::to_string(c.requests) + " requests");

			// Where the answers are after a second: what the kernel still
			// has to send, against all of them.
			std::this_thread::sleep_for(std::chrono::milliseconds(1000));
			int queued = -1;
			check(ioctl(serverEnd, SIOCOUTQ, &queued) == 0, what + ": SIOCOUTQ");
			const long long total = (long long)c.requests * (long long)answerSize;
			std::cout << what << ": " << queued << " bytes in the server's send queue, about " << total << " bytes of answers" << std::endl;
			if (c.stuckInServer) {
				check(queued > 0 && queued < total / 4, what + ": most of the answers should not fit in the send queue");
			}
			else {
				check(queued > total * 3 / 4, what + ": the send queue should hold nearly all the answers");
			}

			long long ms = resetAfter(fd, start, 9000);
			std::cout << what << ": connection reset after " << ms << " ms" << std::endl;
			check(ms >= 4500 && ms < 9000, what + ": connection reset after " + std::to_string(ms) +
				" ms, want about 5000 (-1: not reset within 9 s)");
			int after = stableDescriptors();
			check(after == before + 1, what + ": " + std::to_string(after) + " descriptors, " + std::to_string(before) +
				" before the client connected");
			::close(fd);
		}
#endif
	}

	// The other side of that: a client that has read its answers and then
	// sends nothing is not reset. Its connection is closed in the ordinary
	// way after 5 s without a request, so it sees the end of the stream.
	void idleClose() {
		RawConn conn;
		check(conn.open(port, 30), "connect the idle client");
		Response res = conn.request(httpGet("/info"));
		auto start = std::chrono::steady_clock::now();
		check(res.status == 200, "GET /info from the idle client: status " + std::to_string(res.status));
		pollfd p;
		p.fd = conn.fd();
		p.events = POLLIN;
		p.revents = 0;
		int ready = poll(&p, 1, 9000);
		long long ms = millisSince(start);
		char c;
		ssize_t n = ready > 0 ? ::recv(conn.fd(), &c, 1, MSG_DONTWAIT) : -2;
		std::cout << "idle client: " << (n == 0 ? "end of stream" : n == -2 ? "nothing" : n < 0 ? strerror(errno) : "data")
			<< " after " << ms << " ms" << std::endl;
		check(n == 0, "the idle client's connection should end with an end of stream, not a reset or data");
		check(ms >= 4500 && ms < 9000, "the idle client's connection was closed after " + std::to_string(ms) + " ms, want about 5000");
	}

}

int main() {
	startWatchdog(240, "slow_clients");
	Server server(2, lightFlags(), 2);
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	port = server.port();
	check(oneShot(port, seedRequest(kKeyA)).status == 204, "POST /seed A");

	trickledRequests();
	slowRequests();
	stalledReaders();
	unreadResponses();
	idleClose();

	Response info;
	check(timedInfo(info) < kFreshLimitMs && info.status == 200, "GET /info at the end");
	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
