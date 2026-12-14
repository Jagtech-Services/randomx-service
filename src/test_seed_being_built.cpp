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

// A /hash or /batch for a seed that is being built, or waiting to be built,
// is answered 422 at once, and before the first seed has been built it is a
// 403, also while that first build is under way. 39b07ea made such a hash
// wait for the build instead, with no bound of its own and nothing watching
// its connection:
//  - go-xmr-lib bounds /hash at 10 s and does not retry a timeout, but it
//    heals a 403 or 422 by itself: it sends the seed with POST /seed (bounded
//    at 2 min), which joins the build in progress and is answered when it is
//    done, and retries the hash once. A full-memory build takes 15 to 30 s,
//    so every hash that waited for one failed on the client instead.
//  - The connections of clients that gave up stayed open on the server
//    (descriptor, request and body) until the build ended, invisible in
//    GET /info.
// Here builds are held with the service's build hook, as a full-memory build
// would last. Checked: the 403 and 422 come at once, the clients that got
// them and closed leave no descriptor behind while the build is still held,
// and go-xmr-lib's flow (the 403 or 422, then POST /seed on the same
// connection, which joins the build, then the retry) gets the right hash with
// no second build.
//
// "At once" means answered while the build is still held: nothing is timed
// except the client's timeouts for hashes and seed pushes. The test waits for
// what it can observe (the requests attached to a build, the connections
// the server holds), so nothing depends on how fast the machine is.

#include "test_support.h"

#include <poll.h>

#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using namespace testsupport;

namespace {

	const char* const kKeyC = "test key 002";
	// go-xmr-lib's bound for /hash (DefaultRXVerifierTimeout).
	const int kClientTimeoutSec = 10;
	const int kSeedTimeoutSec = 120;
	const int kClients = 200;

	// Holds each build until the test releases it, as in test_slot_builds.
	class BuildGate {
	public:
		void hook(size_t, const std::string& seedHex) {
			std::unique_lock<std::mutex> lock(mutex_);
			++builds_[seedHex];
			building_ = seedHex;
			cond_.notify_all();
			cond_.wait_for(lock, std::chrono::milliseconds(kSafetyNetMs), [&] { return released_ == seedHex; });
			building_.clear();
		}
		bool waitBuilding(const std::string& seedHex) {
			std::unique_lock<std::mutex> lock(mutex_);
			return cond_.wait_for(lock, std::chrono::milliseconds(kSafetyNetMs), [&] { return building_ == seedHex; });
		}
		// Whether the build of seedHex is being held right now.
		bool holding(const std::string& seedHex) {
			std::lock_guard<std::mutex> lock(mutex_);
			return building_ == seedHex;
		}
		void release(const std::string& seedHex) {
			std::lock_guard<std::mutex> lock(mutex_);
			released_ = seedHex;
			cond_.notify_all();
		}
		int builds(const std::string& seedHex) {
			std::lock_guard<std::mutex> lock(mutex_);
			return builds_[seedHex];
		}
	private:
		std::mutex mutex_;
		std::condition_variable cond_;
		std::string building_;
		std::string released_;
		std::map<std::string, int> builds_;
	};

	long long counter(int port, const std::string& name) {
		Response res = oneShot(port, httpGet("/info", false), 30);
		size_t p = res.body.find("\"" + name + "\": ");
		if (res.status != 200 || p == std::string::npos) {
			check(false, "/info has " + name + ": " + res.body);
			return -1;
		}
		return atoll(res.body.c_str() + p + name.size() + 4);
	}

	// One request on a fresh connection, with go-xmr-lib's bound, that must
	// be answered while the build of heldSeed is still held.
	Response promptRequest(int port, BuildGate& gate, const std::string& heldSeed, const std::string& request,
		const std::string& what) {
		Response res = oneShot(port, request, kClientTimeoutSec);
		check(gate.holding(heldSeed), what + " was answered only after the build was let go");
		return res;
	}

	// go-xmr-lib's way to heal a 403 or 422 (RXVerifier.hash): POST /seed on
	// the same keep-alive connection, which joins the build in progress, and
	// one retry of the hash. The build is held until release() is called,
	// so the POST /seed must not be answered before that: it is attached to
	// the build, besides the first POST /seed of that seed.
	void healAfterRefusal(int port, randomx::Service& service, BuildGate& gate, const char* key, const std::string& seedHex,
		int refusal, const std::string& want, const std::string& what) {
		RawConn conn;
		check(conn.open(port, kClientTimeoutSec), what + ": connect");
		Response first = conn.request(hashRequest(key));
		check(first.status == refusal, what + ": first hash: status " + std::to_string(first.status) + ", want " +
			std::to_string(refusal));
		check(gate.holding(seedHex), what + ": the first hash was answered only after the build was let go");
		check(conn.setReceiveTimeout(kSeedTimeoutSec), what + ": set seed timeout");
		check(conn.send(seedRequest(key)), what + ": send POST /seed");
		RawConn* c = &conn;
		auto seeded = std::async(std::launch::async, [c] { return c->read(); });
		size_t waiting = 0;
		bool attached = waitUntil([&] { waiting = service.waitingSeedRequests(); return waiting == 2; });
		check(attached,
			what + ": " + std::to_string(waiting) + " POST /seed requests wait for the build in progress, want 2");
		check(seeded.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout,
			what + ": POST /seed waits for the build in progress");
		gate.release(seedHex);
		Response seedRes = seeded.get();
		check(seedRes.status == 204, what + ": POST /seed: status " + std::to_string(seedRes.status));
		check(conn.setReceiveTimeout(kClientTimeoutSec), what + ": restore hash timeout");
		Response retry = conn.request(hashRequest(key));
		check(retry.status == 200 && retry.body == want, what + ": retried hash: status " + std::to_string(retry.status) +
			", body " + retry.body);
	}

	// Waits, at most limitMs in all (a safety net), for the answer to the
	// request sent on each connection. Returns how many were answered with
	// want.
	int answeredWith(std::vector<std::unique_ptr<RawConn>>& conns, int want, long long limitMs) {
		std::vector<bool> done(conns.size(), false);
		int answered = 0;
		size_t pending = conns.size();
		auto start = std::chrono::steady_clock::now();
		while (pending > 0 && millisSince(start) < limitMs) {
			std::vector<pollfd> fds;
			std::vector<size_t> index;
			for (size_t i = 0; i < conns.size(); ++i) {
				if (!done[i]) {
					pollfd p;
					p.fd = conns[i]->fd();
					p.events = POLLIN;
					p.revents = 0;
					fds.push_back(p);
					index.push_back(i);
				}
			}
			if (poll(fds.data(), fds.size(), 50) <= 0) {
				continue;
			}
			for (size_t k = 0; k < fds.size(); ++k) {
				if (fds[k].revents == 0) {
					continue;
				}
				// A whole answer to a hash is a few hundred bytes and arrives
				// in one piece.
				Response res = conns[index[k]]->read();
				done[index[k]] = true;
				--pending;
				if (res.status == want) {
					++answered;
				}
			}
		}
		return answered;
	}

}

int main() {
	startWatchdog(200, "seed_being_built");
	Server server(2, lightFlags(), 2);
	BuildGate gate;
	server.service().setBuildHook([&gate](size_t slot, const std::string& seedHex) { gate.hook(slot, seedHex); });
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	int port = server.port();
	const std::string a = toHex(kKeyA), c = toHex(kKeyC);
	const std::string wantC = referenceHash(kKeyC, kInput);
	check(wantC.size() == 64, "reference hash for C");

	// Before any seed: the first build is held. A hash is a 403 at once,
	// not a wait for that build (a restarted service whose first POST /seed
	// came from another client).
	auto seedA = std::async(std::launch::async, [port] { return oneShot(port, seedRequest(kKeyA), kSeedTimeoutSec); });
	check(gate.waitBuilding(a), "build of A started");
	{
		Response res = promptRequest(port, gate, a, hashRequest(kKeyA), "hash before the first seed, while it builds");
		std::cout << "hash with A while the first seed builds: status " << res.status << std::endl;
		check(res.status == 403, "hash before the first seed, while it builds: status " + std::to_string(res.status) +
			", want 403");
	}
	healAfterRefusal(port, server.service(), gate, kKeyA, a, 403, kHashA, "healing a 403");
	check(seedA.get().status == 204, "the first POST /seed A");
	check(gate.builds(a) == 1, "A was built " + std::to_string(gate.builds(a)) + " times, want once");

	// C is built into the second slot and held there.
	auto seedC = std::async(std::launch::async, [port] { return oneShot(port, seedRequest(kKeyC), kSeedTimeoutSec); });
	check(gate.waitBuilding(c), "build of C started");

	// 1. A client with go-xmr-lib's 10 s bound gets its 422 at once.
	{
		Response res = promptRequest(port, gate, c, hashRequest(kKeyC), "hash with C while C builds");
		std::cout << "hash with C while C builds: status " << res.status << std::endl;
		check(res.status == 422, "hash with C while C builds: status " + std::to_string(res.status) +
			", want 422 (-1: no answer within the client's " + std::to_string(kClientTimeoutSec) + " s)");
	}
	{
		std::vector<std::pair<std::string, std::string>> seedHeader;
		seedHeader.push_back(std::make_pair(std::string("RandomX-Seed"), c));
		Response res = promptRequest(port, gate, c, httpPost("/batch", "6869 6869", "application/x.randomx.batch+hex", seedHeader, false),
			"batch with C while C builds");
		check(res.status == 422, "batch with C while C builds: status " + std::to_string(res.status) + ", want 422");
	}
	// Hashes with the resident seed are served meanwhile.
	{
		Response res = promptRequest(port, gate, c, hashRequest(kKeyA), "hash with A while C builds");
		check(res.status == 200 && res.body == kHashA, "hash with A while C builds: status " + std::to_string(res.status));
	}

	// 2. Many clients hash with C while it builds: every one is answered at
	// once, and once they have closed their connections the server holds
	// none of them, although the build is still in progress.
	{
		long long abandonedBefore = counter(port, "abandoned_requests");
		// The first POST /seed C is still waiting for its build.
		int before = -1;
		bool firstWaiting = waitServerConnections(port, 1, before);
		check(firstWaiting, std::to_string(before) +
			" connections held before the clients, want 1 (the first POST /seed C)");
		std::vector<std::unique_ptr<RawConn>> clients;
		for (int i = 0; i < kClients; ++i) {
			std::unique_ptr<RawConn> conn(new RawConn());
			check(conn->open(port, 30), "connect client " + std::to_string(i));
			check(conn->send(hashRequest(kKeyC)), "send hash with C " + std::to_string(i));
			clients.push_back(std::move(conn));
		}
		int refused = answeredWith(clients, 422, kSafetyNetMs);
		std::cout << refused << " of " << kClients << " hashes with C answered 422 while C builds" << std::endl;
		check(refused == kClients, std::to_string(refused) + " of " + std::to_string(kClients) +
			" hashes with C were answered 422 while C builds");
		check(gate.holding(c), "the hashes with C were answered only after the build was let go");
		check(counter(port, "queued_hashes") == 0, "no hash is queued while C builds");
		clients.clear();
		int held = -1;
		bool released = waitServerConnections(port, before, held);
		std::cout << "connections held after " << kClients << " clients closed: " << held << std::endl;
		check(released && gate.holding(c), "connections of clients that got a 422 and closed are released while the build "
			"is held (" + std::to_string(held) + " held, want " + std::to_string(before) + ")");
		check(counter(port, "abandoned_requests") == abandonedBefore, "no request was left to be abandoned");
	}

	// 3. go-xmr-lib's flow for a 422: POST /seed C joins the build in
	// progress, and the retried hash gets C's hash. Releasing the build
	// answers both POST /seed C requests; C is built once.
	healAfterRefusal(port, server.service(), gate, kKeyC, c, 422, wantC, "healing a 422");
	{
		Response res = seedC.get();
		check(res.status == 204, "the first POST /seed C: status " + std::to_string(res.status));
	}
	check(gate.builds(c) == 1, "C was built " + std::to_string(gate.builds(c)) + " times, want once");
	{
		Response res = oneShot(port, hashRequest(kKeyC), kClientTimeoutSec);
		check(res.status == 200 && res.body == wantC, "hash with C after its build: status " + std::to_string(res.status));
	}

	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
