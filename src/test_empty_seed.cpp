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

// The empty seed is a seed like any other, also as the first one a service
// is given. In light mode with the JIT compiler it used to be hashed
// wrongly: the virtual machines were created with slot 0's cache before
// anything had been built into it, so they remembered the empty key with
// code compiled from an uninitialized cache, and when the empty seed was
// then built into that slot, the library took the machine for already
// bound to it and kept that code. A machine that had hashed with another
// slot in between was right, so the same input could get different hashes
// from different workers. (Creating a machine with an uninitialized cache
// also broke the library's rule, which a build with assertions enforces by
// aborting at startup.)

#include "test_support.h"

#include <iostream>
#include <string>
#include <vector>

using namespace testsupport;

namespace {

	const char* const kInputs[] = { "empty seed check", "", kInput };

	// The library's own hashes with the empty seed, from one cache.
	class EmptySeedReference {
	public:
		EmptySeedReference() : flags_(randomx_get_flags()), cache_(randomx_alloc_cache(flags_)) {
			if (cache_ != nullptr) {
				randomx_init_cache(cache_, "", 0);
			}
		}
		~EmptySeedReference() {
			if (cache_ != nullptr) {
				randomx_release_cache(cache_);
			}
		}
		EmptySeedReference(const EmptySeedReference&) = delete;
		EmptySeedReference& operator=(const EmptySeedReference&) = delete;

		std::string hash(const std::string& input, bool v2) const {
			randomx_vm* vm = cache_ != nullptr ? randomx_create_vm(v2 ? flags_ | RANDOMX_FLAG_V2 : flags_, cache_, nullptr) : nullptr;
			if (vm == nullptr) {
				return std::string();
			}
			char out[RANDOMX_HASH_SIZE];
			randomx_calculate_hash(vm, input.data(), input.size(), out);
			randomx_destroy_vm(vm);
			return toHex(std::string(out, sizeof(out)));
		}

	private:
		randomx_flags flags_;
		randomx_cache* cache_;
	};

	std::string hashWith(int port, const std::string* seedHex, const char* algorithm, const std::string& input) {
		std::vector<std::pair<std::string, std::string>> headers;
		if (seedHex != nullptr) {
			headers.push_back(std::make_pair(std::string("RandomX-Seed"), *seedHex));
		}
		headers.push_back(std::make_pair(std::string("RandomX-Algorithm"), std::string(algorithm)));
		Response res = oneShot(port, httpPost("/hash", input, kBin, headers), 60);
		return res.status == 200 ? res.body : "status " + std::to_string(res.status);
	}

	// The empty seed as the first seed of a service with the given number
	// of hash workers: every hash must be the library's own.
	void emptySeedFirst(const EmptySeedReference& reference, size_t workers) {
		const std::string what = std::to_string(workers) + " worker(s): ";
		Server server(workers, lightFlags(), 2);
		if (!server.start()) {
			check(false, what + "server never came up");
			return;
		}
		int port = server.port();
		check(oneShot(port, httpPost("/seed", "", kBin), 60).status == 204, what + "POST /seed with the empty seed");
		Response info = oneShot(port, httpGet("/info", false), 30);
		check(info.status == 200 && info.body.find("\"seed\": \"\"") != std::string::npos &&
			info.body.find("\"seeds\": [\"\"]") != std::string::npos,
			what + "/info reports the empty seed as built: " + info.body);

		const std::string empty;
		for (const char* algorithm : { "rx/0", "rx/2" }) {
			bool v2 = std::string(algorithm) == "rx/2";
			for (const char* input : kInputs) {
				const std::string want = reference.hash(input, v2);
				// Several times, so that with more than one worker each of
				// them gets a turn: without the header, and with an empty one.
				for (size_t i = 0; i < 2 * workers; ++i) {
					std::string got = hashWith(port, i % 2 ? &empty : nullptr, algorithm, input);
					check(got == want, what + algorithm + " hash of \"" + input + "\" with the empty seed: " + got + ", want " + want);
				}
			}
		}

		// Another seed, and the empty one again: both still right.
		check(oneShot(port, seedRequest(kKeyA)).status == 204, what + "POST /seed A");
		const std::string seedA = toHex(kKeyA);
		check(hashWith(port, &seedA, "rx/0", kInput) == kHashA, what + "hash with seed A");
		check(hashWith(port, &empty, "rx/0", kInput) == reference.hash(kInput, false), what + "hash with the empty seed after seed A");
		server.stop();
	}

}

int main() {
	startWatchdog(240, "empty_seed");
	EmptySeedReference reference;
	const std::string v1 = reference.hash(kInput, false);
	if (v1.size() != 64 || v1 == kHashA || reference.hash(kInput, true) == v1 || referenceHash(kKeyA, kInput) != kHashA) {
		std::cerr << "FAIL: the reference hashes are not usable" << std::endl;
		return 2;
	}
	emptySeedFirst(reference, 1);
	emptySeedFirst(reference, 3);
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
