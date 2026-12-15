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

// A client hashing with seed A over one keep-alive connection keeps being
// served, without reconnecting, while POST /seed builds seed B in another
// slot.
//
// The build of B is held (by the service's build hook) until the client
// has received a number of hashes for A, so the test does not depend on
// how fast the machine builds a cache or computes a hash: if a build
// stopped hashing with other slots, the hold would end only at its safety
// net, with fewer hashes than wanted, and the test would fail. No hash is
// timed.

#include "test_support.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>

using namespace testsupport;

namespace {

	const int kHashesDuringBuild = 20;

}

int main() {
	startWatchdog(240, "reseed_keepalive");
	Server server(2, lightFlags(), 2);
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	int port = server.port();

	check(oneShot(port, seedRequest(kKeyA)).status == 204, "POST /seed A");

	std::atomic<int> hashed(0);
	std::atomic<bool> stopHashing(false);
	std::atomic<bool> clientFailed(false);

	// Holds the build of B until the client got kHashesDuringBuild more
	// hashes for A (or the safety net ran out).
	std::atomic<bool> buildStarted(false);
	std::atomic<int> hashesWhileBuilding(-1);
	const std::string seedB = toHex(kKeyB);
	server.service().setBuildHook([&](size_t, const std::string& seedHex) {
		if (seedHex != seedB) {
			return;
		}
		buildStarted = true;
		int start = hashed.load();
		waitUntil([&] { return hashed.load() >= start + kHashesDuringBuild || clientFailed.load(); });
		hashesWhileBuilding = hashed.load() - start;
	});

	std::thread client([&] {
		RawConn conn;
		if (!conn.open(port, 60)) {
			check(false, "client: connect");
			clientFailed = true;
			return;
		}
		const std::string request = hashRequest(kKeyA);
		// The server closes a connection after 5000 requests; stay below.
		while (!stopHashing.load() && hashed.load() < 4500) {
			Response res = conn.request(request);
			if (res.status != 200 || res.body != kHashA) {
				check(false, "client: hash " + std::to_string(hashed.load() + 1) + " with seed A on the kept-alive connection: status " +
					std::to_string(res.status) + ", body " + res.body);
				clientFailed = true;
				return;
			}
			++hashed;
		}
	});

	// Warm up: the client is hashing.
	waitUntil([&] { return hashed.load() >= 5 || clientFailed.load(); });
	check(hashed.load() >= 5, "client hashes with seed A before the reseed");

	Response seeded = oneShot(port, seedRequest(kKeyB), 120);
	check(seeded.status == 204, "POST /seed B: status " + std::to_string(seeded.status));
	check(buildStarted.load(), "seed B was built");
	check(hashesWhileBuilding.load() >= kHashesDuringBuild,
		"hashes with seed A while B was building: " + std::to_string(hashesWhileBuilding.load()) +
		", want at least " + std::to_string(kHashesDuringBuild));

	// A few more hashes after the build, still on the same connection.
	int after = hashed.load();
	check(waitUntil([&] { return hashed.load() >= after + 5 || clientFailed.load(); }) && hashed.load() >= after + 5,
		"client hashes with seed A after the build of B");
	stopHashing = true;
	client.join();
	check(!clientFailed.load(), "the client's keep-alive connection served every hash");

	// Both seeds are resident now.
	Response hashB = oneShot(port, hashRequest(kKeyB));
	check(hashB.status == 200 && hashB.body == kHashB, "hash with seed B after its build: " + hashB.body);
	Response hashA = oneShot(port, hashRequest(kKeyA));
	check(hashA.status == 200 && hashA.body == kHashA, "hash with seed A after the build of B: " + hashA.body);

	std::cout << "reseed_keepalive: " << hashed.load() << " hashes with seed A on one connection, "
		<< hashesWhileBuilding.load() << " of them while B was building" << std::endl;

	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
