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

// A /hash or /batch request whose client has gone away (it timed out and
// closed its connection) is not computed once it has waited 1 s: its work
// used to stay in the queue, so every later request waited behind hashes
// nobody would read, and a client timing out under load made the next
// clients time out too. Clients that are still connected are answered
// however long they waited, and so is a client that closed its sending
// side together with its request, or with requests it pipelined.
//
// The single hash worker is held by the service's hash hook while requests
// queue behind it, so what the worker does with them does not depend on how
// long a hash takes: the test lets it go once the requests are queued, are
// older than the 1 s after which an abandoned one is dropped, and the
// clients that leave have left. Waiting for that second to pass is the one
// wait for time here, and it can only be too long, never too short.

#include "test_support.h"

#include <algorithm>
#include <condition_variable>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using namespace testsupport;

namespace {

	int port = 0;

	const size_t kBatchSize = 64;
	// The service drops a queued request whose client has gone once it is
	// this old (kAbandonAfter in service.cpp).
	const long long kAbandonAfterMs = 1000;

	// Holds the hash worker: a request it is about to compute waits in the
	// hook while the gate is closed.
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

	// A batch of kBatchSize different 8-byte inputs (binary format: each
	// input is preceded by its length).
	std::string batchBody(char tag) {
		std::string body;
		for (size_t i = 0; i < kBatchSize; ++i) {
			body += '\x08';
			body += tag;
			body += "input";
			body += (char)('a' + i % 26);
			body += (char)('a' + i / 26);
		}
		return body;
	}

	std::string batchRequest(char tag) {
		std::vector<std::pair<std::string, std::string>> headers;
		headers.push_back(std::make_pair(std::string("RandomX-Seed"), toHex(kKeyA)));
		return httpPost("/batch", batchBody(tag), "application/x.randomx.batch+bin", headers);
	}

	long long counter(const std::string& name) {
		Response res = oneShot(port, httpGet("/info", false), 30);
		size_t p = res.body.find("\"" + name + "\": ");
		if (res.status != 200 || p == std::string::npos) {
			check(false, "/info has " + name + ": " + res.body);
			return -1;
		}
		return atoll(res.body.c_str() + p + name.size() + 4);
	}

	// Waits until exactly count requests are queued behind the held worker.
	// The I/O threads read requests in parallel, so a request sent later
	// could otherwise get ahead of one sent before it.
	std::chrono::steady_clock::time_point waitQueued(long long count, const std::string& what) {
		long long queued = -1;
		bool atDepth = waitUntil([&] { queued = counter("queued_hashes"); return queued == count; });
		check(atDepth,
			what + ": " + std::to_string(queued) + " requests queued, want " + std::to_string(count));
		return std::chrono::steady_clock::now();
	}

	// Until every request queued before `queued` is older than the age at
	// which the service drops an abandoned one.
	void waitOlderThanAbandonAge(std::chrono::steady_clock::time_point queued) {
		while (millisSince(queued) <= kAbandonAfterMs) {
			std::this_thread::sleep_for(std::chrono::milliseconds(kAbandonAfterMs + 1 - millisSince(queued)));
		}
	}

	// Closes a client connection and waits until the server's end has seen
	// it (its state is CLOSE_WAIT), so the service will find the client
	// gone.
	void leave(std::unique_ptr<RawConn>& conn, const std::string& what) {
#ifdef __linux__
		int serverEnd = serverEndOf(conn->fd());
		check(serverEnd >= 0, what + ": the server's end of the connection was not found");
		conn->close();
		if (serverEnd >= 0) {
			check(waitUntil([&] { return tcpState(serverEnd) == TCP_CLOSE_WAIT; }), what + ": the server did not see the close");
		}
#else
		(void)what;
		conn->close();
#endif
	}

	// Queued work from clients that closed their connections is dropped, so
	// a fresh request is computed right after it, not after all of it. A
	// batch the worker has started is dropped part way, and the hashes it
	// had done still count in "hashes": they were calculated.
	void abandonedBatches() {
		const int kAbandoned = 8;
		long long before = counter("abandoned_requests");
		long long hashesBefore = counter("hashes");
		gate.close();
		int entered = gate.entered();

		// The worker takes this batch and is held right before it computes
		// it; the client is still there.
		std::unique_ptr<RawConn> started(new RawConn());
		check(started->open(port, 30), "connect for the batch dropped part way");
		check(started->send(batchRequest('P')), "send the batch dropped part way");
		check(gate.waitEntered(entered + 1), "the worker took the batch dropped part way");

		std::vector<std::unique_ptr<RawConn>> abandoned;
		for (int i = 0; i < kAbandoned; ++i) {
			std::unique_ptr<RawConn> conn(new RawConn());
			check(conn->open(port, 30), "connect for abandoned batch " + std::to_string(i));
			check(conn->send(batchRequest((char)('A' + i))), "send abandoned batch " + std::to_string(i));
			abandoned.push_back(std::move(conn));
		}
		auto queued = waitQueued(kAbandoned, "abandoned batches");
		// The clients give up after the service has read their requests, as
		// a client that times out does (closing together with the request
		// would be a half-close, which is answered).
		leave(started, "the client of the batch dropped part way");
		for (int i = 0; i < kAbandoned; ++i) {
			leave(abandoned[i], "abandoned client " + std::to_string(i));
		}
		waitOlderThanAbandonAge(queued);
		gate.open();

		RawConn fresh;
		check(fresh.open(port, 120), "connect for a fresh hash");
		Response res = fresh.request(hashRequest(kKeyA));
		check(res.status == 200 && res.body == kHashA, "fresh hash after abandoned batches: status " + std::to_string(res.status));
		// The worker computes in order: by the time the fresh hash is
		// answered, everything queued before it was computed or dropped.
		long long dropped = counter("abandoned_requests") - before;
		long long hashes = counter("hashes") - hashesBefore;
		std::cout << "abandoned_requests grew by " << dropped << ", hashes by " << hashes << std::endl;
		check(dropped == kAbandoned + 1, "abandoned_requests grew by " + std::to_string(dropped) + ", want " +
			std::to_string(kAbandoned + 1) + ": the batch dropped part way and " + std::to_string(kAbandoned) +
			" batches dropped before they were started");
		// The batch the worker had started is dropped at its first check
		// (after every kAbandonCheckInterval = 16 inputs) with 15 hashes
		// done; the others are not computed at all. Without dropping them,
		// all of their 9 * 64 hashes would be computed before the fresh one.
		check(hashes == 15 + 1, "hashes grew by " + std::to_string(hashes) +
			", want 16: 15 of the batch dropped part way and the fresh hash");
	}

	// Clients that wait (longer than 1 s) with their connections open are
	// all answered, and so is a client that sent its request and closed its
	// sending side in one go.
	void connectedClientsAreAnswered() {
		const int kWaiting = 2;
		long long before = counter("abandoned_requests");
		gate.close();
		int entered = gate.entered();
		RawConn first;
		check(first.open(port, 120), "connect for the hash the worker is held at");
		check(first.send(hashRequest(kKeyA)), "send the hash the worker is held at");
		check(gate.waitEntered(entered + 1), "the worker took the first hash");

		std::vector<std::unique_ptr<RawConn>> waiting;
		for (int i = 0; i < kWaiting; ++i) {
			std::unique_ptr<RawConn> conn(new RawConn());
			check(conn->open(port, 120), "connect for waiting batch " + std::to_string(i));
			check(conn->send(batchRequest((char)('a' + i))), "send waiting batch " + std::to_string(i));
			waiting.push_back(std::move(conn));
		}
		waitQueued(kWaiting, "waiting batches");
		auto start = std::chrono::steady_clock::now();
		RawConn halfClosed;
		check(halfClosed.open(port, 120), "connect for the half-closed hash");
		std::string request = hashRequest(kKeyA);
#ifdef MSG_MORE
		// The request and the end of the stream arrive together.
		check(::send(halfClosed.fd(), request.data(), request.size(), MSG_MORE | MSG_NOSIGNAL) == (ssize_t)request.size(),
			"send the half-closed hash");
#else
		check(halfClosed.send(request), "send the half-closed hash");
#endif
		check(::shutdown(halfClosed.fd(), SHUT_WR) == 0, "shut down the sending side");
		waitQueued(kWaiting + 1, "the half-closed hash");
		RawConn last;
		check(last.open(port, 120), "connect for the last hash");
		check(last.send(hashRequest(kKeyA)), "send the last hash");
		auto queued = waitQueued(kWaiting + 2, "the last hash");
		waitOlderThanAbandonAge(queued);
		gate.open();

		Response res = first.read();
		check(res.status == 200 && res.body == kHashA, "the hash the worker was held at: status " + std::to_string(res.status));
		for (size_t i = 0; i < waiting.size(); ++i) {
			res = waiting[i]->read();
			check(res.status == 200, "waiting batch " + std::to_string(i) + ": status " + std::to_string(res.status));
		}
		res = halfClosed.read();
		long long ms = millisSince(start);
		check(res.status == 200 && res.body == kHashA, "half-closed hash: status " + std::to_string(res.status));
		std::cout << "half-closed hash answered after " << ms << " ms" << std::endl;
		check(ms > kAbandonAfterMs, "the half-closed hash waited " + std::to_string(ms) + " ms, more than 1 s as intended");
		res = last.read();
		check(res.status == 200 && res.body == kHashA, "last hash: status " + std::to_string(res.status));
		check(counter("abandoned_requests") == before, "no request of a connected client was dropped");
	}

	// Two pipelined requests and the end of the stream, all in one
	// segment: both are answered, then the connection is closed. The end
	// of the stream used to be noted only when nothing else was buffered,
	// so the first request, once it had waited 1 s, was taken for one whose
	// client had gone away, and the connection was closed with neither
	// answered.
	void pipelinedThenHalfClosed() {
		long long before = counter("abandoned_requests");
		gate.close();
		int entered = gate.entered();
		RawConn first;
		check(first.open(port, 120), "connect for the hash the worker is held at");
		check(first.send(hashRequest(kKeyA)), "send the hash the worker is held at");
		check(gate.waitEntered(entered + 1), "the worker took the first hash");

		RawConn conn;
		check(conn.open(port, 120), "connect for the pipelined, half-closed hashes");
		std::string requests = hashRequest(kKeyA) + hashRequest(kKeyA);
#ifdef MSG_MORE
		check(::send(conn.fd(), requests.data(), requests.size(), MSG_MORE | MSG_NOSIGNAL) == (ssize_t)requests.size(),
			"send two pipelined hashes");
#else
		check(conn.send(requests), "send two pipelined hashes");
#endif
		check(::shutdown(conn.fd(), SHUT_WR) == 0, "shut down the sending side");
		// The second request is read once the first is answered.
		auto queued = waitQueued(1, "the first of two pipelined hashes");
		waitOlderThanAbandonAge(queued);
		gate.open();

		Response res = first.read();
		check(res.status == 200 && res.body == kHashA, "the hash the worker was held at: status " + std::to_string(res.status));
		Response one = conn.read();
		Response two = conn.read();
		check(one.status == 200 && one.body == kHashA, "first of two pipelined hashes before a half-close: status " +
			std::to_string(one.status) + " (-1: closed unanswered)");
		check(two.status == 200 && two.body == kHashA, "second of two pipelined hashes before a half-close: status " +
			std::to_string(two.status));
		check(conn.peerClosed(), "the connection is closed after the last answer");
		check(counter("abandoned_requests") == before, "a request of a pipelining, half-closed client was dropped");
	}

}

int main() {
	startWatchdog(240, "abandoned_requests");
	// One hash worker, so requests queue behind each other.
	Server server(1, lightFlags(), 1);
	server.service().setHashHook([] { gate.hook(); });
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	port = server.port();
	check(oneShot(port, seedRequest(kKeyA)).status == 204, "POST /seed A");
	abandonedBatches();
	connectedClientsAreAnswered();
	pipelinedThenHalfClosed();
	gate.open();
	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
