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

// Empty inputs are valid RandomX inputs. Check real HTTP responses against
// direct RandomX, then confirm the server remains responsive.

#include "test_support.h"

#include <cstring>
#include <iostream>
#include <string>

using namespace testsupport;

namespace {

	int port = 0;

	// The service still answers, and still hashes correctly.
	void expectAlive(const std::string& after) {
		Response info = oneShot(port, httpGet("/info", false), 30);
		check(info.status == 200, "GET /info after " + after + ": status " + std::to_string(info.status));
		Response hash = oneShot(port, hashRequest(kKeyA), 30);
		check(hash.status == 200 && hash.body == kHashA, "hash after " + after + ": status " + std::to_string(hash.status));
	}

	// Empty inputs are valid RandomX inputs. They used to reach memcpy with
	// a null destination, which aborts a build with UndefinedBehaviorSanitizer
	// (CI runs this test under it).
	void emptyInputs() {
		const std::string emptyHash = referenceHash(kKeyA, "");
		check(emptyHash.size() == 64, "reference hash of the empty input");
		std::vector<std::pair<std::string, std::string>> seed;
		seed.push_back(std::make_pair(std::string("RandomX-Seed"), toHex(kKeyA)));
		{
			Response res = oneShot(port, httpPost("/hash", "", kBin, seed, false), 30);
			check(res.status == 200 && res.body == emptyHash, "empty binary /hash body: status " + std::to_string(res.status) +
				", body " + res.body);
		}
		{
			Response res = oneShot(port, httpPost("/hash", "", kHex, seed, false), 30);
			check(res.status == 200 && res.body == emptyHash, "empty hex /hash body: status " + std::to_string(res.status));
		}
		{
			// One binary batch entry of length 0, then one of 3 bytes.
			std::string batch = std::string(1, '\0') + std::string(1, '\3') + "abc";
			Response res = oneShot(port, httpPost("/batch", batch, "application/x.randomx.batch+bin", seed, false), 30);
			check(res.status == 200 && res.body == emptyHash + " " + referenceHash(kKeyA, "abc") + " ",
				"binary batch with a zero-length entry: status " + std::to_string(res.status) + ", body " + res.body);
		}
		expectAlive("empty inputs");
	}

}

int main() {
	startWatchdog(240, "http_hardening");
	Server server(2, lightFlags(), 1);
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	port = server.port();
	check(oneShot(port, seedRequest(kKeyA)).status == 204, "POST /seed A");

	emptyInputs();

	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
