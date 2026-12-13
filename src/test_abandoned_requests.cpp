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

#include "test_support.h"

#include <algorithm>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace testsupport;

namespace {

	int port = 0;

	const size_t kBatchSize = 64;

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

	// Waits until all of `count` requests sent before are with the hash
	// worker: one being computed, the others queued. The I/O threads read
	// requests in parallel, so a request sent after them could otherwise
	// get ahead of them in the queue and be computed at once.
	void waitQueued(size_t count) {
		auto start = std::chrono::steady_clock::now();
		while (counter("queued_hashes") < (long long)count - 1 && millisSince(start) < 5000) {
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		check(counter("queued_hashes") >= (long long)count - 1, "the batches sent first are queued");
	}

	// The time one batch takes on the single hash worker.
	long long batchMillis() {
		RawConn conn;
		check(conn.open(port, 120), "connect for a batch");
		auto start = std::chrono::steady_clock::now();
		Response res = conn.request(batchRequest('t'));
		long long ms = millisSince(start);
		check(res.status == 200, "batch: status " + std::to_string(res.status));
		return ms;
	}

	// Queued work from clients that closed their connections is dropped,
	// so a fresh request is answered about 1 s later instead of after all
	// of it. The hashes of a batch dropped part way still count in
	// "hashes": they were calculated.
	void abandonedBatches(long long batchMs) {
		const int kAbandoned = 8;
		long long before = counter("abandoned_requests");
		long long hashesBefore = counter("hashes");
		auto start = std::chrono::steady_clock::now();
		std::vector<std::unique_ptr<RawConn>> abandoned;
		for (int i = 0; i < kAbandoned; ++i) {
			std::unique_ptr<RawConn> conn(new RawConn());
			check(conn->open(port, 30), "connect for abandoned batch " + std::to_string(i));
			check(conn->send(batchRequest((char)('A' + i))), "send abandoned batch " + std::to_string(i));
			abandoned.push_back(std::move(conn));
		}
		// The clients give up some time after sending, as a client that
		// times out does (closing together with the request would be a
		// half-close, which is answered).
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		abandoned.clear();
		RawConn fresh;
		check(fresh.open(port, 120), "connect for a fresh hash");
		Response res = fresh.request(hashRequest(kKeyA));
		long long ms = millisSince(start);
		check(res.status == 200 && res.body == kHashA, "fresh hash after abandoned batches: status " + std::to_string(res.status));
		std::cout << "fresh hash behind " << kAbandoned << " abandoned batches of " << batchMs << " ms each: " << ms << " ms" << std::endl;
		// Without dropping them: kAbandoned * batchMs. With: at most one
		// batch, or 1 s and 16 more hashes, whichever is longer.
		long long limit = std::max(batchMs, 1000LL) + batchMs / 4 + 1000;
		check(ms < limit, "fresh hash took " + std::to_string(ms) + " ms, want under " + std::to_string(limit) + " ms");
		check(ms < kAbandoned * batchMs / 2, "fresh hash took " + std::to_string(ms) + " ms, want well under " +
			std::to_string(kAbandoned * batchMs) + " ms");
		long long dropped = counter("abandoned_requests") - before;
		// The first batch may finish before it is 1 s old.
		check(dropped >= kAbandoned - 1 && dropped <= kAbandoned,
			"abandoned_requests grew by " + std::to_string(dropped) + ", want " + std::to_string(kAbandoned - 1) + " or " +
			std::to_string(kAbandoned));
		// Besides the fresh hash: every batch that finished before it was
		// 1 s old, in full, and what was done of the batch that was being
		// computed when it turned 1 s old. That one is dropped at one of
		// its checks (after every kAbandonCheckInterval = 16 inputs), with
		// 15, 31 or 47 hashes done: the first batch where a batch takes
		// well over a second, the one after it on a faster machine. The
		// batches behind it are dropped before they start, and so is the
		// one after a batch that finished when it was just over 1 s old.
		long long batchHashes = counter("hashes") - hashesBefore - 1;
		long long inFull = kAbandoned - dropped;
		long long partWay = batchHashes - inFull * (long long)kBatchSize;
		std::cout << "hashes calculated for the abandoned batches: " << batchHashes << " (" << inFull
			<< " batch(es) in full)" << std::endl;
		bool counted = partWay == 15 || partWay == 31 || partWay == 47;
		check(counted || (inFull > 0 && partWay == 0), "hashes grew by " + std::to_string(batchHashes) + " with " +
			std::to_string(inFull) + " batch(es) computed in full: " + std::to_string(partWay) +
			" for the batch dropped part way, want 15, 31 or 47" + (inFull > 0 ? ", or 0 if none was" : ""));
	}

	// Clients that wait (longer than 1 s) with their connections open are
	// all answered, and so is a client that sent its request and closed its
	// sending side in one go.
	void connectedClientsAreAnswered(long long batchMs) {
		// Enough batches ahead that the last requests wait over 1.5 s.
		size_t ahead = (size_t)(1500 / std::max(batchMs, 1LL)) + 2;
		long long before = counter("abandoned_requests");
		std::vector<std::unique_ptr<RawConn>> waiting;
		for (size_t i = 0; i < ahead; ++i) {
			std::unique_ptr<RawConn> conn(new RawConn());
			check(conn->open(port, 120), "connect for waiting batch " + std::to_string(i));
			check(conn->send(batchRequest((char)('a' + i % 26))), "send waiting batch " + std::to_string(i));
			waiting.push_back(std::move(conn));
		}
		waitQueued(ahead);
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
		RawConn last;
		check(last.open(port, 120), "connect for the last hash");
		check(last.send(hashRequest(kKeyA)), "send the last hash");

		for (size_t i = 0; i < waiting.size(); ++i) {
			Response res = waiting[i]->read();
			check(res.status == 200, "waiting batch " + std::to_string(i) + ": status " + std::to_string(res.status));
		}
		Response res = halfClosed.read();
		long long ms = millisSince(start);
		check(res.status == 200 && res.body == kHashA, "half-closed hash: status " + std::to_string(res.status));
		std::cout << "half-closed hash answered after " << ms << " ms" << std::endl;
		check(ms > 1000, "the half-closed hash waited " + std::to_string(ms) + " ms, more than 1 s as intended");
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
	void pipelinedThenHalfClosed(long long batchMs) {
		size_t ahead = (size_t)(1500 / std::max(batchMs, 1LL)) + 2;
		long long before = counter("abandoned_requests");
		std::vector<std::unique_ptr<RawConn>> waiting;
		for (size_t i = 0; i < ahead; ++i) {
			std::unique_ptr<RawConn> conn(new RawConn());
			check(conn->open(port, 120), "connect for waiting batch " + std::to_string(i));
			check(conn->send(batchRequest((char)('a' + i % 26))), "send waiting batch " + std::to_string(i));
			waiting.push_back(std::move(conn));
		}
		waitQueued(ahead);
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
		for (size_t i = 0; i < waiting.size(); ++i) {
			Response res = waiting[i]->read();
			check(res.status == 200, "waiting batch " + std::to_string(i) + ": status " + std::to_string(res.status));
		}
		Response first = conn.read();
		Response second = conn.read();
		check(first.status == 200 && first.body == kHashA, "first of two pipelined hashes before a half-close: status " +
			std::to_string(first.status) + " (-1: closed unanswered)");
		check(second.status == 200 && second.body == kHashA, "second of two pipelined hashes before a half-close: status " +
			std::to_string(second.status));
		check(conn.peerClosed(2000), "the connection is closed after the last answer");
		check(counter("abandoned_requests") == before, "a request of a pipelining, half-closed client was dropped");
	}

}

int main() {
	startWatchdog(240, "abandoned_requests");
	// One hash worker, so requests queue behind each other.
	Server server(1, lightFlags(), 1);
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	port = server.port();
	check(oneShot(port, seedRequest(kKeyA)).status == 204, "POST /seed A");
	long long batchMs = batchMillis();
	abandonedBatches(batchMs);
	connectedClientsAreAnswered(batchMs);
	pipelinedThenHalfClosed(batchMs);
	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
