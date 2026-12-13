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
//  - while seed C is built, hashes with A and B succeed, a hash with C is
//    a 422 at once, /info answers, POST /seed for a resident seed returns
//    at once, and a second POST /seed C waits for the build in progress
//    and succeeds without a second build;
//  - a fourth seed evicts the least recently used slot (not the most
//    recently built one), and only that seed becomes unavailable.
//
// Builds are held by the service's build hook, so every "while building"
// check runs while the build is really in progress.

#include "test_support.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <string>

using namespace testsupport;

namespace {

	const char* const kKeyC = "test key 002";
	const char* const kKeyD = "test key 003";
	const long long kPromptMs = 2000;

	// Lets the test hold a build until it is released.
	class BuildGate {
	public:
		void hook(size_t, const std::string& seedHex) {
			std::unique_lock<std::mutex> lock(mutex_);
			++builds_[seedHex];
			building_ = seedHex;
			cond_.notify_all();
			cond_.wait_for(lock, std::chrono::seconds(60), [&] { return released_ == seedHex; });
			building_.clear();
		}
		bool waitBuilding(const std::string& seedHex) {
			std::unique_lock<std::mutex> lock(mutex_);
			return cond_.wait_for(lock, std::chrono::seconds(60), [&] { return building_ == seedHex; });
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

	// A request that must be answered quickly.
	Response prompt(int port, const std::string& request, const std::string& what) {
		auto start = std::chrono::steady_clock::now();
		Response res = oneShot(port, request, 30);
		long long ms = millisSince(start);
		check(ms < kPromptMs, what + " took " + std::to_string(ms) + " ms, want under " + std::to_string(kPromptMs) + " ms");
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
	Server server(pickPort(43000), 2, lightFlags(), 3);
	BuildGate gate;
	server.service().setBuildHook([&gate](size_t slot, const std::string& seedHex) { gate.hook(slot, seedHex); });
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

	expectHash(port, kKeyA, kHashA, "hash with A while C builds");
	expectHash(port, kKeyB, kHashB, "hash with B while C builds");
	expectUnknown(port, kKeyC, "hash with C while C builds");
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

	// A second POST /seed C joins the build in progress.
	auto seedC2 = std::async(std::launch::async, [port] { return oneShot(port, seedRequest(kKeyC), 120); });
	check(seedC2.wait_for(std::chrono::milliseconds(500)) == std::future_status::timeout,
		"a second POST /seed C waits for the build in progress");
	check(seedC1.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout,
		"the first POST /seed C waits for its build");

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
	expectUnknown(port, kKeyB, "hash with B while D builds in its slot");
	{
		std::string body = info(port);
		check(contains(body, "{\"slot\": 1, \"state\": \"building\", \"seed\": \"" + d + "\"}"),
			"/info while D builds shows it in the slot of B: " + body);
	}
	expectUnknown(port, kKeyD, "hash with D while D builds");
	expectHash(port, kKeyA, kHashA, "hash with A while D builds");
	expectHash(port, kKeyC, wantC.c_str(), "hash with C while D builds");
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

	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
