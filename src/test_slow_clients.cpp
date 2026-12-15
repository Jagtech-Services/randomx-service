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
//
// Nothing here depends on how fast the machine is. That other requests do
// not wait for the slow clients is checked by order, not by time: they are
// answered while the server still holds every slow client, which it lets go
// only at the client's 5 s deadline (an I/O thread that waited for a slow
// client gave it up only then). The test waits for what it can observe:
// the server's ends of the connections (they live in this process), their
// TCP state and queues, and a hash worker held by the hash hook. A deadline
// is checked to be met not before it is due, and not more than
// kDeadlineSlackMs after.

#include "test_support.h"

#include <condition_variable>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <sys/ioctl.h>
#ifdef __linux__
#include <linux/sockios.h>
#endif

#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace testsupport;

namespace {

	int port = 0;

	// The server's deadlines: for the rest of a request after its first
	// byte, for a response to be taken, and for the next request on an
	// idle connection.
	const long long kDeadlineMs = 5000;
	// How late a deadline may be met: far above any delay in scheduling the
	// server's polling thread.
	const long long kDeadlineSlackMs = 15000;

	// Holds the hash workers while the gate is closed.
	class WorkerGate {
	public:
		WorkerGate() : open_(true), entered_(0) {}
		void hook() {
			std::unique_lock<std::mutex> lock(mutex_);
			++entered_;
			cond_.notify_all();
			cond_.wait_for(lock, std::chrono::milliseconds(kSafetyNetMs), [&] { return open_; });
		}
		int entered() {
			std::lock_guard<std::mutex> lock(mutex_);
			return entered_;
		}
		bool waitEntered(int count) {
			std::unique_lock<std::mutex> lock(mutex_);
			return cond_.wait_for(lock, std::chrono::milliseconds(kSafetyNetMs), [&] { return entered_ >= count; });
		}
		void close() {
			std::lock_guard<std::mutex> lock(mutex_);
			open_ = false;
		}
		void open() {
			std::lock_guard<std::mutex> lock(mutex_);
			open_ = true;
			cond_.notify_all();
		}
	private:
		std::mutex mutex_;
		std::condition_variable cond_;
		bool open_;
		int entered_;
	};

	WorkerGate gate;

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

	// The server's end of the connection of client fd, once it has
	// accepted it.
	int waitServerEnd(int fd, const std::string& what) {
		int end = -1;
		check(waitUntil([&] { end = serverEndOf(fd); return end >= 0; }), what + ": the server's end of the connection was not found");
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

	// Until everything client sent has reached the server's end
	// (acknowledged) and the server has read it from there.
	bool waitRead(int client, int serverEnd) {
#ifdef __linux__
		return waitUntil([&] { return queued(client, SIOCOUTQ) == 0 && queued(serverEnd, SIOCINQ) == 0; });
#else
		(void)client;
		(void)serverEnd;
		return true;
#endif
	}

	enum class WaitFor { Close, Reset };

	// Watch all connections together so an early close cannot hide behind
	// a later one. A stalled reader must never drain its receive buffer:
	// doing so would let the server finish writing and close normally.
	// -1 means the deadline passed, -2 a hangup without the expected reset.
	std::vector<long long> closeTimes(const std::vector<int>& fds,
		const std::vector<std::chrono::steady_clock::time_point>& starts, WaitFor want) {
		const long long limitMs = kDeadlineMs + kDeadlineSlackMs;
		std::vector<long long> closedAt(fds.size(), -1);
		for (;;) {
			std::vector<pollfd> watched;
			std::vector<size_t> index;
			for (size_t i = 0; i < fds.size(); ++i) {
				if (closedAt[i] == -1 && millisSince(starts[i]) < limitMs) {
					pollfd p;
					p.fd = fds[i];
					p.events = want == WaitFor::Reset ? 0 : POLLIN;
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
				if (want == WaitFor::Reset) {
					int err = 0;
					socklen_t len = sizeof(err);
					bool reset = getsockopt(watched[k].fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 &&
						err == ECONNRESET;
					closedAt[index[k]] = reset ? millisSince(starts[index[k]]) : -2;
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

	// How many of the connections in fds the server has closed or reset.
	int closedByServer(const std::vector<int>& fds) {
		int closed = 0;
		for (int fd : fds) {
			closed += peerHasClosed(fd) ? 1 : 0;
		}
		return closed;
	}

	bool deadlineMet(long long ms) {
		return ms >= kDeadlineMs && ms < kDeadlineMs + kDeadlineSlackMs;
	}

	// A request trickled in small pieces is read across several turns and
	// answered: each piece is sent once the server has read the one before.
	void trickledRequests() {
		RawConn conn;
		check(conn.open(port, 30), "connect for a trickled request");
		int serverEnd = waitServerEnd(conn.fd(), "trickled request");
		std::string request = hashRequest(kKeyA) + hashRequest(kKeyA);
		size_t pieces = 12;
		size_t step = request.size() / pieces + 1;
		for (size_t off = 0; off < request.size(); off += step) {
			check(conn.send(request.substr(off, step)), "send a piece of a trickled request");
			check(serverEnd < 0 || waitRead(conn.fd(), serverEnd), "the server did not read a piece of a trickled request");
		}
		Response first = conn.read();
		Response second = conn.read();
		check(first.status == 200 && first.body == kHashA, "first trickled request: status " + std::to_string(first.status));
		check(second.status == 200 && second.body == kHashA, "second trickled request: status " + std::to_string(second.status));
	}

	void slowRequests() {
		const std::string seedHex = toHex(kKeyA);
		// A batch whose response is due while the slow clients wait: the
		// hash workers are held until the slow clients are there.
		gate.close();
		int entered = gate.entered();
		std::vector<std::pair<std::string, std::string>> seed;
		seed.push_back(std::make_pair(std::string("RandomX-Seed"), seedHex));
		RawConn batch;
		check(batch.open(port, 60), "connect for a batch");
		check(batch.send(httpPost("/batch", "6869 6869 6869 6869", "application/x.randomx.batch+hex", seed)), "send a batch of 4");
		check(gate.waitEntered(entered + 1), "a hash worker took the batch");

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
			int serverEnd = waitServerEnd(fd, "slow client " + std::to_string(i));
			const std::string& data = partial[i % 5];
			// Before the server can have seen the first byte: its deadline
			// is at least kDeadlineMs after this.
			slowStart.push_back(std::chrono::steady_clock::now());
			check(sendSome(fd, data) == data.size(), "send of slow client " + std::to_string(i));
			check(serverEnd < 0 || waitRead(fd, serverEnd), "the server did not read slow client " + std::to_string(i));
			slow.push_back(fd);
		}
		gate.open();

		Response info = oneShot(port, httpGet("/info", false), 30);
		int closed = closedByServer(slow);
		std::cout << "GET /info with 16 slow clients: " << info.status << ", " << closed << " of them closed by then" << std::endl;
		check(info.status == 200, "GET /info with 16 slow clients: status " + std::to_string(info.status));
		check(closed == 0, "GET /info was answered only after the server let " + std::to_string(closed) + " slow clients go");

		RawConn hashing;
		check(hashing.open(port, 30), "connect for keep-alive hashes");
		for (int i = 0; i < 5; ++i) {
			Response hash = hashing.request(hashRequest(kKeyA));
			check(hash.status == 200 && hash.body == kHashA, "keep-alive hash with slow clients: status " + std::to_string(hash.status));
		}
		Response batchRes = batch.read();
		closed = closedByServer(slow);
		std::cout << "5 keep-alive hashes and a batch of 4 with 16 slow clients: " << batchRes.status << ", " << closed
			<< " of them closed by then" << std::endl;
		check(batchRes.status == 200 && batchRes.body.size() == 4 * 65, "batch of 4: status " + std::to_string(batchRes.status));
		check(closed == 0, "the hashes and the batch were answered only after the server let " + std::to_string(closed) +
			" slow clients go");

		// Each slow request is dropped at its deadline, 5 s after its first
		// byte: not before, and not much later. All of them are watched at
		// once, so that each close is timed on its own: one closed at once
		// used to pass unseen behind the 5 s waited for the clients checked
		// before it.
		std::vector<long long> closedAt = closeTimes(slow, slowStart, WaitFor::Close);
		for (size_t i = 0; i < slow.size(); ++i) {
			check(deadlineMet(closedAt[i]), "slow client " + std::to_string(i) + " closed by the server after " +
				std::to_string(closedAt[i]) + " ms, want " + std::to_string(kDeadlineMs) + " or a little more (-1: not closed)");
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
	server.service().setHashHook([] { gate.hook(); });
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
	gate.open();
	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
