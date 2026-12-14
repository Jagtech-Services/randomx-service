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

// Per-slot builds, one at a time, with -seeds 3:
//  - while seed C is built, hashes with A and B succeed, a hash or batch
//    with C is a 422 at once (a hash never waits for a build), /info
//    answers, POST /seed for a resident seed returns at once, and a second
//    POST /seed C (what a client sends after that 422) waits for the build
//    in progress and succeeds without a second build;
//  - a fourth seed evicts the least recently used slot (not the most
//    recently built one): only that seed becomes unavailable (422), and a
//    hash with the seed being built into its slot is a 422 too;
//  - a hash without a seed header while the most recently activated slot
//    is rebuilt is a 422 at once, and uses the new seed once it is built;
//  - a build that fails answers its POST /seed with a 500, and hashes with
//    its seed stay a 422.
//
// Builds are held by the service's build hook, so every "while building"
// check runs while the build is really in progress, and "at once" means
// answered while the build is still held: nothing is timed, and nothing
// depends on how fast the machine is.

#include "test_support.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>

using namespace testsupport;

namespace {

	const char* const kKeyC = "test key 002";
	const char* const kKeyD = "test key 003";
	const char* const kKeyE = "test key 004";
	const char* const kKeyF = "test key 005";

	// Lets the test hold a build until it is released, and fail one.
	class BuildGate {
	public:
		void hook(size_t, const std::string& seedHex) {
			std::unique_lock<std::mutex> lock(mutex_);
			++builds_[seedHex];
			building_ = seedHex;
			cond_.notify_all();
			cond_.wait_for(lock, std::chrono::milliseconds(kSafetyNetMs), [&] { return released_ == seedHex; });
			building_.clear();
			if (seedHex == failing_) {
				throw std::runtime_error("build failed on purpose");
			}
		}
		void failBuildOf(const std::string& seedHex) {
			std::lock_guard<std::mutex> lock(mutex_);
			failing_ = seedHex;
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
		std::string failing_;
		std::map<std::string, int> builds_;
	};

	BuildGate gate;
	// The seed whose build is held while the requests below are made, if
	// any: each of them must be answered while it still is.
	std::string held;

	// A request that must be answered at once: while the build in progress
	// is still held. The client waits 30 s, less than the hold's safety net.
	Response prompt(int port, const std::string& request, const std::string& what) {
		Response res = oneShot(port, request, 30);
		if (!held.empty()) {
			check(gate.holding(held), what + " was answered only after the build was let go");
		}
		return res;
	}

	void expectHash(int port, const char* key, const char* want, const std::string& what) {
		Response res = prompt(port, hashRequest(key), what);
		check(res.status == 200 && res.body == want, what + ": status " + std::to_string(res.status) + ", body " + res.body);
	}

	void expectUnknown(int port, const char* key, const std::string& what) {
		Response res = prompt(port, hashRequest(key), what);
		check(res.status == 422, what + ": status " + std::to_string(res.status) + ", want 422");
	}

	std::string info(int port) {
		return prompt(port, httpGet("/info", false), "GET /info").body;
	}

	bool contains(const std::string& haystack, const std::string& needle) {
		return haystack.find(needle) != std::string::npos;
	}

}

int main() {
	startWatchdog(280, "slot_builds");
	Server server(2, lightFlags(), 3);
	server.service().setBuildHook([](size_t slot, const std::string& seedHex) { gate.hook(slot, seedHex); });
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	int port = server.port();
	const std::string a = toHex(kKeyA), b = toHex(kKeyB), c = toHex(kKeyC), d = toHex(kKeyD);

	// A and B have published reference vectors; C and D are checked
	// against the RandomX library itself.
	const std::string wantC = referenceHash(kKeyC, kInput);
	const std::string wantD = referenceHash(kKeyD, kInput);
	check(wantC.size() == 64 && wantD.size() == 64 && wantC != wantD, "reference hashes for C and D");

	gate.release(a);
	check(oneShot(port, seedRequest(kKeyA)).status == 204, "POST /seed A");
	gate.release(b);
	check(oneShot(port, seedRequest(kKeyB)).status == 204, "POST /seed B");
	expectHash(port, kKeyA, kHashA, "hash with A");
	expectHash(port, kKeyB, kHashB, "hash with B");

	// Build C in the third (empty) slot and hold it.
	auto seedC1 = std::async(std::launch::async, [port] { return oneShot(port, seedRequest(kKeyC), 120); });
	check(gate.waitBuilding(c), "build of C started");
	held = c;

	// A hash for the seed being built is answered at once; it does not
	// wait for the build.
	expectUnknown(port, kKeyC, "hash with C while C builds");
	{
		std::vector<std::pair<std::string, std::string>> seedC;
		seedC.push_back(std::make_pair(std::string("RandomX-Seed"), c));
		Response res = prompt(port, httpPost("/batch", "6869 6869", "application/x.randomx.batch+hex", seedC, false),
			"batch with C while C builds");
		check(res.status == 422, "batch with C while C builds: status " + std::to_string(res.status) + ", want 422");
	}
	expectHash(port, kKeyA, kHashA, "hash with A while C builds");
	expectHash(port, kKeyB, kHashB, "hash with B while C builds");
	{
		std::string body = info(port);
		check(contains(body, "\"seeds\": [\"" + b + "\", \"" + a + "\"]"), "/info while C builds lists A and B only: " + body);
		check(contains(body, "{\"slot\": 0, \"state\": \"ready\", \"seed\": \"" + a + "\"}") &&
			contains(body, "{\"slot\": 1, \"state\": \"ready\", \"seed\": \"" + b + "\"}") &&
			contains(body, "{\"slot\": 2, \"state\": \"building\", \"seed\": \"" + c + "\"}"),
			"/info while C builds shows slot states: " + body);
		check(contains(body, "\"builds\": 2,\n"), "/info while C builds counts 2 builds: " + body);
		check(contains(body, "\"mode\": \"light\",\n"), "/info reports light mode: " + body);
	}
	// A resident seed: answered at once, no build.
	{
		Response res = prompt(port, seedRequest(kKeyA), "POST /seed A while C builds");
		check(res.status == 204, "POST /seed A while C builds: status " + std::to_string(res.status));
	}
	// Header-less requests use the seed last activated (A, just now).
	{
		Response res = prompt(port, httpPost("/hash", kInput, kBin), "hash without a seed header while C builds");
		check(res.status == 200 && res.body == kHashA, "hash without a seed header while C builds uses A: " + res.body);
	}

	// A second POST /seed C joins the build in progress (go-xmr-lib sends it
	// after the 422 above, then retries the hash).
	auto seedC2 = std::async(std::launch::async, [port] { return oneShot(port, seedRequest(kKeyC), 120); });
	size_t waiting = 0;
	bool attached = waitUntil([&] { waiting = server.service().waitingSeedRequests(); return waiting == 2; });
	check(attached,
		std::to_string(waiting) + " POST /seed requests wait for the build of C, want 2");
	check(seedC2.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout,
		"a second POST /seed C waits for the build in progress");
	check(seedC1.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout,
		"the first POST /seed C waits for its build");

	held.clear();
	gate.release(c);
	Response c1 = seedC1.get();
	Response c2 = seedC2.get();
	check(c1.status == 204, "first POST /seed C: status " + std::to_string(c1.status));
	check(c2.status == 204, "second POST /seed C: status " + std::to_string(c2.status));
	check(gate.builds(c) == 1, "C was built " + std::to_string(gate.builds(c)) + " times, want once");

	expectHash(port, kKeyC, wantC.c_str(), "hash with C after its build");
	expectHash(port, kKeyA, kHashA, "hash with A after C");
	expectHash(port, kKeyB, kHashB, "hash with B after C");

	// All three slots are full. Use A and C, so B is the least recently
	// used slot, then build D: it evicts B only.
	expectHash(port, kKeyA, kHashA, "hash with A before D");
	expectHash(port, kKeyC, wantC.c_str(), "hash with C before D");
	auto seedD = std::async(std::launch::async, [port] { return oneShot(port, seedRequest(kKeyD), 120); });
	check(gate.waitBuilding(d), "build of D started");
	held = d;
	expectUnknown(port, kKeyB, "hash with B while D builds in its slot");
	{
		std::string body = info(port);
		check(contains(body, "{\"slot\": 1, \"state\": \"building\", \"seed\": \"" + d + "\"}"),
			"/info while D builds shows it in the slot of B: " + body);
	}
	expectUnknown(port, kKeyD, "hash with D while D builds");
	expectHash(port, kKeyA, kHashA, "hash with A while D builds");
	expectHash(port, kKeyC, wantC.c_str(), "hash with C while D builds");
	held.clear();
	gate.release(d);
	check(seedD.get().status == 204, "POST /seed D");
	expectHash(port, kKeyD, wantD.c_str(), "hash with D after its build");
	expectUnknown(port, kKeyB, "hash with B after it was evicted");
	expectHash(port, kKeyA, kHashA, "hash with A after D");
	check(gate.builds(a) == 1 && gate.builds(b) == 1 && gate.builds(d) == 1, "one build per seed");
	{
		std::string body = info(port);
		check(contains(body, "\"builds\": 4,\n"), "/info counts 4 builds: " + body);
		check(contains(body, "{\"slot\": 1, \"state\": \"ready\", \"seed\": \"" + d + "\"}"), "/info after D: " + body);
	}

	// D is the most recently activated seed, so a hash without a seed
	// header uses it. Then use A and C, so D's slot is the least recently
	// used, and build E into it: a hash without a seed header is now a 422
	// at once, and uses E once E is built.
	{
		Response res = prompt(port, httpPost("/hash", kInput, kBin), "hash without a seed header before E");
		check(res.status == 200 && res.body == wantD, "hash without a seed header before E uses D: " + res.body);
	}
	expectHash(port, kKeyA, kHashA, "hash with A before E");
	expectHash(port, kKeyC, wantC.c_str(), "hash with C before E");
	auto seedE = std::async(std::launch::async, [port] { return oneShot(port, seedRequest(kKeyE), 120); });
	const std::string e = toHex(kKeyE);
	check(gate.waitBuilding(e), "build of E started");
	held = e;
	{
		Response res = prompt(port, httpPost("/hash", kInput, kBin), "hash without a seed header while E replaces D");
		check(res.status == 422, "hash without a seed header while E replaces D: status " + std::to_string(res.status) +
			", want 422");
	}
	expectUnknown(port, kKeyD, "hash with D while E replaces it");
	held.clear();
	gate.release(e);
	check(seedE.get().status == 204, "POST /seed E");
	{
		Response res = prompt(port, httpPost("/hash", kInput, kBin), "hash without a seed header after E");
		check(res.status == 200 && res.body == referenceHash(kKeyE, kInput),
			"hash without a seed header after E was built uses E: status " + std::to_string(res.status));
	}

	// A build that fails (it replaces A, now the least recently used): the
	// POST /seed is a 500, and a hash with F is a 422 during the build and
	// after it.
	const std::string f = toHex(kKeyF);
	gate.failBuildOf(f);
	auto seedF = std::async(std::launch::async, [port] { return oneShot(port, seedRequest(kKeyF), 120); });
	check(gate.waitBuilding(f), "build of F started");
	held = f;
	expectUnknown(port, kKeyF, "hash with F while F builds");
	held.clear();
	gate.release(f);
	check(seedF.get().status == 500, "POST /seed F whose build fails is a 500");
	expectUnknown(port, kKeyF, "hash with F after its build failed");
	expectUnknown(port, kKeyA, "hash with A after F failed in its slot");
	expectHash(port, kKeyC, wantC.c_str(), "hash with C after the failed build");
	expectHash(port, kKeyE, referenceHash(kKeyE, kInput).c_str(), "hash with E after the failed build");

	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
