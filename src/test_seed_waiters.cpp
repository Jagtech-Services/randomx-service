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

// A POST /seed is answered when its seed is built, and a build takes
// longer than some clients wait: go-xmr-lib 1.1.0 gives up after 10 s and
// sends the seed again, on a new connection, with its next call. The
// connection of a client that has gone used to stay open in the service
// until the build was done, so during one build such clients added up
// towards the descriptor limit. It is now closed within about a second of
// the client leaving, and the request is dropped from the build's waiters
// then too: it used to stay there, with its request and response, until
// the build was done, so clients that kept coming and going still added up
// in memory. The build goes on, and clients still waiting are answered as
// before.
//
// The test waits for what it can observe: the requests the service has
// attached to builds (Service::waitingSeedRequests), the connections it
// holds, and builds held by the build hook. Nothing depends on how fast
// the machine is.

#include "test_support.h"

#include <condition_variable>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

using namespace testsupport;

namespace {

	int port = 0;

	// Holds every build until its seed is released, and counts them.
	class BuildGate {
	public:
		BuildGate() : builds_(0) {}
		void hook(size_t, const std::string& seedHex) {
			std::unique_lock<std::mutex> lock(mutex_);
			++builds_;
			building_ = seedHex;
			cond_.notify_all();
			cond_.wait_for(lock, std::chrono::milliseconds(kSafetyNetMs), [&] { return released_.count(seedHex) > 0; });
			building_.clear();
		}
		bool waitBuilding(const std::string& seedHex) {
			std::unique_lock<std::mutex> lock(mutex_);
			return cond_.wait_for(lock, std::chrono::milliseconds(kSafetyNetMs), [&] { return building_ == seedHex; });
		}
		void release(const std::string& seedHex) {
			std::lock_guard<std::mutex> lock(mutex_);
			released_.insert(seedHex);
			cond_.notify_all();
		}
		int builds() {
			std::lock_guard<std::mutex> lock(mutex_);
			return builds_;
		}
	private:
		std::mutex mutex_;
		std::condition_variable cond_;
		std::string building_;
		std::set<std::string> released_;
		int builds_;
	};

	// Sends a request together with the end of the stream (one segment).
	bool sendAndHalfClose(RawConn& conn, const std::string& request) {
#ifdef MSG_MORE
		if (::send(conn.fd(), request.data(), request.size(), MSG_MORE | MSG_NOSIGNAL) != (ssize_t)request.size()) {
			return false;
		}
#else
		if (!conn.send(request)) {
			return false;
		}
#endif
		return ::shutdown(conn.fd(), SHUT_WR) == 0;
	}

	const char* const kKeyC = "test key 002";

}

int main() {
	startWatchdog(240, "seed_waiters");
	Server server(1, lightFlags(), 2);
	BuildGate gate;
	server.service().setBuildHook([&gate](size_t slot, const std::string& seedHex) { gate.hook(slot, seedHex); });
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	port = server.port();
	randomx::Service& service = server.service();
	const std::string a = toHex(kKeyA), b = toHex(kKeyB), c = toHex(kKeyC);
	gate.release(a);
	check(oneShot(port, seedRequest(kKeyA)).status == 204, "POST /seed A");
	int held = -1;
	bool initiallyIdle = waitServerConnections(port, 0, held);
	check(initiallyIdle, "the service still holds " + std::to_string(held) +
		" connections after POST /seed A");

	// The build of B is held, and C is queued behind it. One client waits
	// for B to the end, one has closed its sending side with its request and
	// still reads the answer.
	RawConn staying;
	check(staying.open(port, 120), "connect the client that stays");
	check(staying.send(seedRequest(kKeyB)), "POST /seed B from the client that stays");
	check(gate.waitBuilding(b), "build of B started");
	RawConn halfClosed;
	check(halfClosed.open(port, 120), "connect the client that half-closes");
	check(sendAndHalfClose(halfClosed, seedRequest(kKeyB)), "POST /seed B with a half-close");

	// 40 clients join the builds and give up: half of them join B (being
	// built), half C (queued); half of them close, half reset their
	// connections. They leave only once the service has read every
	// request and attached it to its build: a close that arrives with an
	// unread request is taken for a half-close (see above).
	const int kLeaving = 40;
	std::vector<std::unique_ptr<RawConn>> leaving;
	for (int i = 0; i < kLeaving; ++i) {
		std::unique_ptr<RawConn> conn(new RawConn());
		check(conn->open(port, 120), "connect leaving client " + std::to_string(i));
		check(conn->send(seedRequest(i % 2 == 0 ? kKeyB : kKeyC)), "POST /seed from leaving client " + std::to_string(i));
		leaving.push_back(std::move(conn));
	}
	const int clients = 2 + kLeaving;
	size_t waiting = 0;
	bool attached = waitUntil([&] { waiting = service.waitingSeedRequests(); return waiting == (size_t)clients; });
	check(attached,
		std::to_string(waiting) + " POST /seed requests attached to the builds, want " + std::to_string(clients));
	held = serverConnections(port);
	check(held == clients, "the service holds " + std::to_string(held) + " connections, want " + std::to_string(clients));
	auto left = std::chrono::steady_clock::now();
	for (int i = 0; i < kLeaving; ++i) {
		if (i % 4 >= 2) {
			linger reset;
			reset.l_onoff = 1;
			reset.l_linger = 0;
			setsockopt(leaving[i]->fd(), SOL_SOCKET, SO_LINGER, &reset, sizeof(reset));
		}
		leaving[i]->close();
	}

	// The service closes their connections while the build is still held,
	// and drops their requests from the builds' waiters before it closes
	// each connection: what is left are the two clients that wait.
	int now = -1;
	bool closed = waitServerConnections(port, 2, now);
	waiting = service.waitingSeedRequests();
	std::cout << "connections held: " << clients << " with every client waiting, " << now << " " << millisSince(left)
		<< " ms after " << kLeaving << " of them left (the build is held); requests waiting: " << waiting << std::endl;
	check(closed, "the service still holds " + std::to_string(now) + " connections " + std::to_string(millisSince(left)) +
		" ms after " + std::to_string(kLeaving) + " clients left, want 2");
	check(waiting == 2, std::to_string(waiting) + " POST /seed requests still attached to the builds after " +
		std::to_string(kLeaving) + " of their clients left, want 2");
	check(gate.builds() == 2, std::to_string(gate.builds()) + " builds started, want 2 (A and B)");

	// It still answers, and the builds were not given up: the two clients
	// that wait get their 204 when B is done, C is built after it although
	// nobody waits for it any more, and no second build of B is started for
	// them or for a client that asks later.
	check(oneShot(port, httpGet("/info", false), 30).status == 200, "GET /info while the build is held");
	gate.release(b);
	Response res = staying.read();
	check(res.status == 204, "the client that stayed: status " + std::to_string(res.status) + ", want 204");
	res = halfClosed.read();
	check(res.status == 204, "the client that half-closed with its request: status " + std::to_string(res.status) + ", want 204");
	check(gate.waitBuilding(c), "build of C started after B");
	gate.release(c);
	check(oneShot(port, seedRequest(kKeyC)).status == 204, "POST /seed C, which joins its build");
	check(oneShot(port, seedRequest(kKeyB)).status == 204, "POST /seed B once it is built");
	check(gate.builds() == 3, std::to_string(gate.builds()) + " builds started in the end, want 3 (A, B and C)");
	Response hash = oneShot(port, hashRequest(kKeyB), 60);
	check(hash.status == 200 && hash.body == kHashB, "hash with B: status " + std::to_string(hash.status));
	check(service.waitingSeedRequests() == 0, std::to_string(service.waitingSeedRequests()) +
		" POST /seed requests waiting in the end, want 0");

	staying.close();
	halfClosed.close();
	bool drained = waitServerConnections(port, 0, now);
	check(drained, std::to_string(now) + " connections held in the end, want 0");

	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
