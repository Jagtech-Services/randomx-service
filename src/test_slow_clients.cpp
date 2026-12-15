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

// A partial request parks its connection instead of holding an I/O thread.
// The status and hash probes finish while all slow connections remain open.

#include "test_support.h"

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
	const long long kDeadlineMs = 5000;
	const long long kDeadlineSlackMs = 15000;

	int openRaw(int rcvbuf = 0) {
		int fd = ::socket(AF_INET, SOCK_STREAM, 0);
		if (fd < 0) { return -1; }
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
			if (n <= 0) { break; }
			off += (size_t)n;
		}
		return off;
	}

	int waitServerEnd(int fd, const std::string& what) {
		int end = -1;
		check(waitUntil([&] { end = serverEndOf(fd); return end >= 0; }, 15000),
			what + ": server end was not accepted");
		return end;
	}

#ifdef __linux__
	// Bytes in a socket's receive queue (SIOCINQ) or not yet acknowledged
	// by its peer (SIOCOUTQ); -1 if unknown.
	int queued(int fd, unsigned long request) {
		int bytes = -1;
		return ioctl(fd, request, &bytes) == 0 ? bytes : -1;
	}
#endif

	bool waitRead(int client, int serverEnd) {
#ifdef __linux__
		return waitUntil([&] {
			int outgoing = -1;
			int incoming = -1;
			return ioctl(client, SIOCOUTQ, &outgoing) == 0 && outgoing == 0 &&
				ioctl(serverEnd, SIOCINQ, &incoming) == 0 && incoming == 0;
		}, 15000);
#else
		(void)client;
		(void)serverEnd;
		return true;
#endif
	}

	enum class WaitFor { Close, Reset };

	// A stalled reader must not drain its receive buffer: doing so would
	// let the server finish the response and close normally.
	std::vector<long long> closeTimes(const std::vector<int>& fds,
		const std::vector<std::chrono::steady_clock::time_point>& starts,
		WaitFor want = WaitFor::Close) {
		std::vector<long long> closed(fds.size(), -1);
		for (;;) {
			std::vector<pollfd> watched;
			std::vector<size_t> index;
			for (size_t i = 0; i < fds.size(); ++i) {
				if (closed[i] == -1 && millisSince(starts[i]) < kDeadlineMs + kDeadlineSlackMs) {
					pollfd p;
					p.fd = fds[i];
					p.events = want == WaitFor::Reset ? 0 : POLLIN;
					p.revents = 0;
					watched.push_back(p);
					index.push_back(i);
				}
			}
			if (watched.empty()) { return closed; }
			if (poll(watched.data(), watched.size(), 50) <= 0) { continue; }
			for (size_t j = 0; j < watched.size(); ++j) {
				if (watched[j].revents == 0) { continue; }
				if (want == WaitFor::Reset) {
					int err = 0;
					socklen_t len = sizeof(err);
					bool reset = getsockopt(watched[j].fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 &&
						err == ECONNRESET;
					closed[index[j]] = reset ? millisSince(starts[index[j]]) : -2;
					continue;
				}
				char buf[4096];
				ssize_t n = ::recv(watched[j].fd, buf, sizeof(buf), MSG_DONTWAIT);
				if (n == 0 || (n < 0 && errno == ECONNRESET)) {
					closed[index[j]] = millisSince(starts[index[j]]);
				}
			}
		}
	}

	int closedByServer(const std::vector<int>& fds) {
		int closed = 0;
		for (int fd : fds) { closed += peerHasClosed(fd) ? 1 : 0; }
		return closed;
	}

	bool deadlineMet(long long ms) {
		return ms >= kDeadlineMs && ms < kDeadlineMs + kDeadlineSlackMs;
	}

	void trickledRequests() {
		RawConn conn;
		check(conn.open(port, 30), "connect for a trickled request");
		int serverEnd = waitServerEnd(conn.fd(), "trickled request");
		std::string request = hashRequest(kKeyA) + hashRequest(kKeyA);
		size_t step = request.size() / 12 + 1;
		for (size_t off = 0; off < request.size(); off += step) {
			check(conn.send(request.substr(off, step)), "send a trickled piece");
			check(serverEnd < 0 || waitRead(conn.fd(), serverEnd), "server read a trickled piece");
		}
		Response first = conn.read();
		Response second = conn.read();
		check(first.status == 200 && first.body == kHashA, "first trickled hash");
		check(second.status == 200 && second.body == kHashA, "second trickled hash");
	}

	void slowRequests() {
		const std::string seedHex = toHex(kKeyA);
		const std::string head = "POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n"
			"RandomX-Seed: " + seedHex + "\r\n";
		const std::string partial[] = {
			"G",
			"POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\n",
			head + "Content-Length: 1000\r\n\r\nx",
			head + "Transfer-Encoding: chunked\r\n\r\n5\r\nab",
			head + "Content-Length: 20000\r\n\r\n",
		};
		std::vector<int> slow;
		std::vector<std::chrono::steady_clock::time_point> starts;
		for (int i = 0; i < 16; ++i) {
			int fd = openRaw();
			check(fd >= 0, "connect slow client " + std::to_string(i));
			if (fd < 0) { continue; }
			int serverEnd = waitServerEnd(fd, "slow client " + std::to_string(i));
			const std::string& input = partial[i % 5];
			starts.push_back(std::chrono::steady_clock::now());
			check(::send(fd, input.data(), input.size(), MSG_NOSIGNAL) == (ssize_t)input.size(),
				"send slow client " + std::to_string(i));
			check(serverEnd < 0 || waitRead(fd, serverEnd), "server read slow client " + std::to_string(i));
			slow.push_back(fd);
		}

		Response info = oneShot(port, httpGet("/info", false), 30);
		int alreadyClosed = 0;
		for (int fd : slow) { alreadyClosed += peerHasClosed(fd) ? 1 : 0; }
		check(info.status == 200 && alreadyClosed == 0,
			"GET /info answered while all slow clients remained open");
		Response hash = oneShot(port, hashRequest(kKeyA), 30);
		alreadyClosed = 0;
		for (int fd : slow) { alreadyClosed += peerHasClosed(fd) ? 1 : 0; }
		check(hash.status == 200 && hash.body == kHashA && alreadyClosed == 0,
			"hash answered while all slow clients remained open");

		std::vector<long long> closed = closeTimes(slow, starts);
		for (size_t i = 0; i < slow.size(); ++i) {
			check(closed[i] >= kDeadlineMs && closed[i] < kDeadlineMs + kDeadlineSlackMs,
				"slow client " + std::to_string(i) + " closed at its deadline: " + std::to_string(closed[i]));
			::close(slow[i]);
		}
	}

	// Clients that pipeline requests and never read the answers: once
	// their buffers are full the server cannot send, and it used to wait
	// 5 s for each of them on an I/O thread. The server's send buffer for
	// them is set small from here, so that it is full after a few dozen
	// answers whatever the kernel's defaults, and each client sends fewer
	// requests than a connection serves (5000), so that the server never
	// answers them all and closes the connection itself.
	void stalledReaders() {
		int before = -1;
		bool initiallyIdle = waitServerConnections(port, 0, before);
		check(initiallyIdle, "connections held before the stalled readers: " + std::to_string(before));
		const int kRequests = 4000;
		std::string requests;
		for (int i = 0; i < kRequests; ++i) {
			requests += httpGet("/info");
		}
		std::vector<int> stalled;
		std::vector<int> serverEnds;
		std::vector<std::chrono::steady_clock::time_point> starts;
		for (int i = 0; i < 6; ++i) {
			const std::string what = "stalled reader " + std::to_string(i);
			int fd = openRaw(4096);
			check(fd >= 0, "connect " + what);
			int serverEnd = waitServerEnd(fd, what);
			int size = 4096;
			check(serverEnd >= 0 && setsockopt(serverEnd, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size)) == 0,
				what + ": set the server's send buffer");
			starts.push_back(std::chrono::steady_clock::now());
			size_t sent = sendSome(fd, requests);
			check(sent > 0, what + ": send requests");
			stalled.push_back(fd);
			serverEnds.push_back(serverEnd);
		}
		// A positive send queue alone can just mean an ACK is in flight.
		// Watch all the server ends together until each has no more room
		// to write. A sequential wait can use up another reader's deadline.
#ifdef __linux__
		std::vector<long long> blockedAt(stalled.size(), -1);
		std::vector<int> inputQueued(stalled.size(), -1);
		std::vector<int> outputQueued(stalled.size(), -1);
		std::vector<int> pollResult(stalled.size(), -1);
		std::vector<int> pollEvents(stalled.size(), 0);
		for (;;) {
			bool pending = false;
			for (size_t i = 0; i < stalled.size(); ++i) {
				if (blockedAt[i] >= 0 || serverEnds[i] < 0 || millisSince(starts[i]) >= kDeadlineMs) {
					continue;
				}
				inputQueued[i] = queued(stalled[i], SIOCINQ);
				outputQueued[i] = queued(serverEnds[i], SIOCOUTQ);
				pollfd writer = { serverEnds[i], POLLOUT, 0 };
				pollResult[i] = poll(&writer, 1, 0);
				pollEvents[i] = writer.revents;
				if (inputQueued[i] > 0 && outputQueued[i] > 0 && pollResult[i] == 0) {
					blockedAt[i] = millisSince(starts[i]);
				}
				else {
					pending = true;
				}
			}
			if (!pending) {
				break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		bool allBlocked = true;
		for (size_t i = 0; i < stalled.size(); ++i) {
			bool blocked = blockedAt[i] >= 0 && blockedAt[i] < kDeadlineMs;
			check(blocked, "stalled reader " + std::to_string(i) + ": no blocked output before " +
				std::to_string(kDeadlineMs) + " ms; observed at " + std::to_string(blockedAt[i]) +
				" ms, elapsed " + std::to_string(millisSince(starts[i])) + " ms, input queue " +
				std::to_string(inputQueued[i]) + ", output queue " + std::to_string(outputQueued[i]) +
				", poll result " + std::to_string(pollResult[i]) + ", revents " + std::to_string(pollEvents[i]));
			allBlocked = allBlocked && blocked;
		}
		if (!allBlocked) {
			for (int fd : stalled) {
				::close(fd);
			}
			return;
		}
#endif

		Response info = oneShot(port, httpGet("/info", false), 30);
		int closed = closedByServer(stalled);
		std::cout << "GET /info with 6 stalled readers: " << info.status << ", " << closed << " of them closed by then" << std::endl;
		check(info.status == 200, "GET /info with 6 stalled readers: status " + std::to_string(info.status));
		RawConn hashing;
		check(hashing.open(port, 30), "connect for a hash");
		Response hash = hashing.request(hashRequest(kKeyA));
		check(hash.status == 200 && hash.body == kHashA, "hash with 6 stalled readers: status " + std::to_string(hash.status));
		hashing.close();
		closed = closedByServer(stalled);
		int held = serverConnections(port);
		std::cout << "a hash with 6 stalled readers: " << closed << " of them closed by then, " << held
			<< " connections held" << std::endl;
		check(closed == 0, "GET /info and a hash were answered only after the server let " + std::to_string(closed) +
			" stalled readers go");

		// The server gives up on them at the 5 s write deadline and resets
		// the connections: none is left.
		std::vector<long long> closedAt = closeTimes(stalled, starts, WaitFor::Reset);
		int after = -1;
		bool drained = waitServerConnections(port, 0, after);
		check(drained, "the server still holds " + std::to_string(after) +
			" connections after the stalled readers' deadline");
		for (size_t i = 0; i < stalled.size(); ++i) {
			check(deadlineMet(closedAt[i]), "stalled reader " + std::to_string(i) +
				": connection reset after " + std::to_string(closedAt[i]) + " ms (-1: timeout, -2: no reset)");
			::close(stalled[i]);
		}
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
		check(sample.status == 200 && answerSize > 100, "GET /info for the size of an answer");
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
			int before = -1;
			bool initiallyIdle = waitServerConnections(port, 0, before);
			check(initiallyIdle, what + ": connections held before: " + std::to_string(before));
			int fd = openRaw(4096);
			check(fd >= 0, what + ": connect");
			int serverEnd = fd >= 0 ? waitServerEnd(fd, what) : -1;
			if (fd < 0 || serverEnd < 0) {
				continue;
			}
			sockaddr_in local;
			socklen_t len = sizeof(local);
			getsockname(fd, (sockaddr*)&local, &len);
			int size = c.sendBuffer;
			check(setsockopt(serverEnd, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size)) == 0, what + ": set the server's send buffer");
			std::string requests;
			for (int i = 0; i < c.requests; ++i) {
				requests += "GET /info HTTP/1.1\r\n\r\n";
			}
			auto start = std::chrono::steady_clock::now();
			check(sendSome(fd, requests) == requests.size(), what + ": send " + std::to_string(c.requests) + " requests");

			// Where the answers go: what the kernel still has to send, against
			// all of them. Looked at only while the server's end is still
			// this connection (its descriptor is reused once it is closed),
			// so the answers must be there before the 5 s deadline.
			const long long total = (long long)c.requests * (long long)answerSize;
			int inQueue = -1;
			auto stillOurs = [&] {
				sockaddr_in peer;
				socklen_t peerLen = sizeof(peer);
				return getpeername(serverEnd, (sockaddr*)&peer, &peerLen) == 0 && peer.sin_port == local.sin_port;
			};
			bool there = waitUntil([&] {
				if (!stillOurs()) {
					return false;
				}
				inQueue = queued(serverEnd, SIOCOUTQ);
				return c.stuckInServer ? inQueue > 0 : inQueue > total * 3 / 4;
			}, kDeadlineMs - 500);
			std::cout << what << ": " << inQueue << " bytes in the server's send queue, about " << total << " bytes of answers" << std::endl;
			if (c.stuckInServer) {
				check(there && inQueue < total / 4, what + ": most of the answers should not fit in the send queue");
			}
			else {
				check(there, what + ": the send queue should hold nearly all the answers");
			}

			long long ms = closeTimes({fd}, {start}, WaitFor::Reset).front();
			std::cout << what << ": connection reset after " << ms << " ms" << std::endl;
			check(deadlineMet(ms), what + ": connection reset after " + std::to_string(ms) + " ms, want " +
				std::to_string(kDeadlineMs) + " or a little more (-1: timeout, -2: no reset)");
			int after = -1;
			bool drained = waitServerConnections(port, 0, after);
			check(drained, what + ": the server still holds " + std::to_string(after) + " connections");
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
		// Before the server can have answered: its idle deadline is at
		// least kDeadlineMs after this.
		auto start = std::chrono::steady_clock::now();
		Response res = conn.request(httpGet("/info"));
		check(res.status == 200, "GET /info from the idle client: status " + std::to_string(res.status));
		pollfd p;
		p.fd = conn.fd();
		p.events = POLLIN;
		p.revents = 0;
		int ready = poll(&p, 1, (int)(kDeadlineMs + kDeadlineSlackMs));
		long long ms = millisSince(start);
		char c;
		ssize_t n = ready > 0 ? ::recv(conn.fd(), &c, 1, MSG_DONTWAIT) : -2;
		std::cout << "idle client: " << (n == 0 ? "end of stream" : n == -2 ? "nothing" : n < 0 ? strerror(errno) : "data")
			<< " after " << ms << " ms" << std::endl;
		check(n == 0, "the idle client's connection should end with an end of stream, not a reset or data");
		check(deadlineMet(ms), "the idle client's connection was closed after " + std::to_string(ms) + " ms, want " +
			std::to_string(kDeadlineMs) + " or a little more");
	}

}

int main() {
	startWatchdog(280, "slow_clients");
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
	check(oneShot(port, httpGet("/info", false), 30).status == 200, "GET /info at the end");
	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
