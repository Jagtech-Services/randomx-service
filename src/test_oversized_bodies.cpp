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

// A request that declares a body over the 20000-byte limit is answered 413
// at once and the connection is closed; the body is not read. The parser
// used to read and discard such a body before it answered, however long
// the declared length: a client that sent nothing more got no answer, only
// the close at the 5 s request deadline, and clients that declared 10^15
// bytes and sent without a pause had the server read gigabytes from each
// of them until then. Checked here with the reviewer's streaming clients,
// one and then four at a time: each gets its 413, and is cut off at once,
// after no more than its socket buffers hold.

#include "test_support.h"

#include <atomic>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace testsupport;

namespace {

	int port = 0;

	// A 413 needs nothing but the headers, so "at once" below means before
	// the request's deadline (kServiceDeadlineMs after its first byte): the
	// old parser, which read the body first, answered or cut a client off
	// only there. Every time is taken before the request is sent, so a
	// server that waited for the deadline cannot pass.
	// Far more than the socket buffers on both sides hold.
	const long long kMaxTakenBytes = 64LL << 20;

	std::string hashHead(const std::string& length) {
		return "POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n"
			"RandomX-Seed: " + toHex(kKeyA) + "\r\nContent-Length: " + length + "\r\n\r\n";
	}

	void expectAlive(const std::string& after) {
		Response info = oneShot(port, httpGet("/info", false), 30);
		check(info.status == 200, "GET /info after " + after + ": status " + std::to_string(info.status));
		Response hash = oneShot(port, hashRequest(kKeyA), 30);
		check(hash.status == 200 && hash.body == kHashA, "hash after " + after + ": status " + std::to_string(hash.status));
	}

	// Only the headers are sent, and the connection is kept open.
	void declaredLengths() {
		const char* const lengths[] = { "20001", "30000", "1000000000000000" };
		for (const char* length : lengths) {
			const std::string what = "Content-Length " + std::string(length) + " with no body sent";
			RawConn conn;
			check(conn.open(port, 10), what + ": connect");
			auto start = std::chrono::steady_clock::now();
			Response res = conn.request(hashHead(length));
			long long ms = millisSince(start);
			std::cout << what << ": status " << res.status << " after " << ms << " ms" << std::endl;
			check(res.status == 413 && ms < kServiceDeadlineMs, what + ": status " + std::to_string(res.status) + " after " +
				std::to_string(ms) + " ms, want 413 at once");
			check(closedAfter(conn, res, start), what + ": the connection is closed after the 413");
		}
		// The limit itself still holds a body.
		{
			Response res = oneShot(port, hashHead("20000") + std::string(20000, 'x'), 30);
			check(res.status == 200 && res.body.size() == 64, "Content-Length 20000 with its body: status " +
				std::to_string(res.status));
		}
		expectAlive("declared lengths over the limit");
	}

	// A client that declares 10^15 bytes and sends as fast as it can (the
	// reviewer's reproducer), then reads what it was answered.
	struct Streamer {
		int fd = -1;
		std::atomic<long long> bytes;
		std::atomic<long long> failedAtMs;
		std::atomic<int> status;
		std::thread thread;
		Streamer() : bytes(0), failedAtMs(-1), status(-1) {}
	};

	int openStreamer() {
		int fd = ::socket(AF_INET, SOCK_STREAM, 0);
		if (fd < 0) {
			return -1;
		}
		int sndbuf = 4 << 20;
		setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));
		// The send timeout only lets a blocked sender look at its stop flag;
		// the receive timeout is a safety net for a server that never answers.
		timeval tv;
		tv.tv_sec = 2;
		tv.tv_usec = 0;
		setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
		tv.tv_sec = 30;
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		sockaddr_in addr;
		memset(&addr, 0, sizeof(addr));
		addr.sin_family = AF_INET;
		addr.sin_port = htons((uint16_t)port);
		addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		if (::connect(fd, (sockaddr*)&addr, sizeof(addr)) != 0) {
			::close(fd);
			return -1;
		}
		return fd;
	}

	void stream(Streamer* s, const std::atomic<bool>* stop, std::chrono::steady_clock::time_point start) {
		std::string block(1 << 20, '\0');
		while (!stop->load()) {
			ssize_t n = ::send(s->fd, block.data(), block.size(), MSG_NOSIGNAL);
			if (n > 0) {
				s->bytes += n;
				continue;
			}
			if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
				continue; // the server is not reading right now
			}
			s->failedAtMs = millisSince(start); // closed or reset by the server
			break;
		}
		// An answer that arrived before the close is still there to read.
		std::string head;
		char buf[4096];
		while (head.find("\r\n\r\n") == std::string::npos) {
			ssize_t n = ::recv(s->fd, buf, sizeof(buf), 0);
			if (n <= 0) {
				break;
			}
			head.append(buf, (size_t)n);
		}
		if (head.compare(0, 9, "HTTP/1.1 ") == 0) {
			s->status = atoi(head.c_str() + 9);
		}
	}

	void streamers(int count) {
		const std::string what = std::to_string(count) + " streaming client" + (count > 1 ? "s" : "");
		const std::string head = hashHead("1000000000000000");
		std::atomic<bool> stop(false);
		std::vector<std::unique_ptr<Streamer>> clients;
		auto start = std::chrono::steady_clock::now();
		for (int i = 0; i < count; ++i) {
			std::unique_ptr<Streamer> s(new Streamer());
			s->fd = openStreamer();
			check(s->fd >= 0, what + ": connect " + std::to_string(i));
			check(::send(s->fd, head.data(), head.size(), MSG_NOSIGNAL) == (ssize_t)head.size(), what + ": send head " +
				std::to_string(i));
			s->thread = std::thread(stream, s.get(), &stop, start);
			clients.push_back(std::move(s));
		}
		// The service answers others meanwhile: before the streamers' request
		// deadline, which is when the old code let go of them.
		{
			Response info = oneShot(port, httpGet("/info", false), 30);
			long long ms = millisSince(start);
			check(info.status == 200 && ms < kServiceDeadlineMs, what + ": GET /info answered " + std::to_string(ms) +
				" ms after the streamers started (status " + std::to_string(info.status) + "), want before their deadline");
		}
		// Every streamer is cut off; the limit is only a safety net.
		waitUntil([&]() {
			for (auto& s : clients) {
				if (s->failedAtMs.load() < 0) {
					return false;
				}
			}
			return true;
		});
		stop = true;
		for (size_t i = 0; i < clients.size(); ++i) {
			Streamer& s = *clients[i];
			::shutdown(s.fd, SHUT_WR);
			s.thread.join();
			::close(s.fd);
			const std::string who = what + ", client " + std::to_string(i);
			std::cout << who << ": status " << s.status.load() << ", " << (s.bytes.load() >> 10) << " KiB sent, cut off after "
				<< s.failedAtMs.load() << " ms" << std::endl;
			check(s.status.load() == 413, who + ": answered " + std::to_string(s.status.load()) + ", want 413");
			check(s.failedAtMs.load() >= 0 && s.failedAtMs.load() < kServiceDeadlineMs, who + ": cut off after " +
				std::to_string(s.failedAtMs.load()) + " ms, want at once (before the request deadline)");
			check(s.bytes.load() < kMaxTakenBytes, who + ": the server took " + std::to_string(s.bytes.load() >> 20) +
				" MiB of a body it refuses");
		}
		expectAlive(what);
	}

}

int main() {
	startWatchdog(240, "oversized_bodies");
	Server server(1, lightFlags(), 1);
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	port = server.port();
	check(oneShot(port, seedRequest(kKeyA)).status == 204, "POST /seed A");

	declaredLengths();
	streamers(1);
	streamers(4);

	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
