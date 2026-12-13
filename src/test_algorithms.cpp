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

// Checks the RandomX v1 (rx/0) and RandomX v2 (rx/2) reference vectors from
// the RandomX test suite through the real HTTP server, for every way a
// request can select a variant, and across in-place reseeds of a slot.
//
// It runs the whole suite twice: once interpreted, and once with the flags
// randomx_get_flags() reports for this machine (JIT and hardware AES where
// available), because the two virtual machine implementations bind to a
// cache differently. Both runs are cache-only, so the test needs no dataset
// memory and no large pages.

#include "httplib.h"
#include "service.h"
#include "../RandomX/src/randomx.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <process.h>
#define GETPID() _getpid()
#else
#include <unistd.h>
#define GETPID() getpid()
#endif

using namespace std::chrono;

namespace {

	constexpr int kHardWatchdogSeconds = 240;
	constexpr int kClientTimeoutSeconds = 60;

	const char* kHost = "127.0.0.1";
	const char* kBin = "application/x.randomx+bin";
	const char* kHex = "application/x.randomx+hex";
	const char* kBatchHex = "application/x.randomx.batch+hex";

	struct Vector {
		const char* key;
		const char* input;
		bool hexInput;
		const char* rx0;
		const char* rx2;
	};

	// RandomX/src/tests/tests.cpp, test_a..test_e (v1) and test_a_v2..test_e_v2.
	const Vector kVectors[] = {
		{ "test key 000", "This is a test", false,
			"639183aae1bf4c9a35884cb46b09cad9175f04efd7684e7262a0ac1c2f0b4e3f",
			"22ec6b861b3eb23686b2efbad69513c967ecfce80983df66c9c5b4fbfb4cdb6f" },
		{ "test key 000", "Lorem ipsum dolor sit amet", false,
			"300a0adb47603dedb42228ccb2b211104f4da45af709cd7547cd049e9489c969",
			"9e2c772c12fd48f93c14c97fdc89d556264d9100597023f44d9163e279012ecf" },
		{ "test key 000", "sed do eiusmod tempor incididunt ut labore et dolore magna aliqua", false,
			"c36d4ed4191e617309867ed66a443be4075014e2b061bcdaf9ce7b721d2b77a8",
			"4d6b063a1a603751d525f18a171336a4002f2f06df6c17e4b25fe17e17796e42" },
		{ "test key 001", "sed do eiusmod tempor incididunt ut labore et dolore magna aliqua", false,
			"e9ff4503201c0c2cca26d285c93ae883f9b1d30c9eb240b820756f2d5a7905fc",
			"97024134686ce27d362ea8d86d8ef16483ac272abdabd46ef13359400777fe5e" },
		{ "test key 001", "0b0b98bea7e805e0010a2126d287a2a0cc833d312cb786385a7c2f9de69d25537f584a9bc9977b00000000666fd8753bf61a8631f12984e3fd44f4014eca629276817b56f32e9b68bd82f416", true,
			"c56414121acda1713c2f2a819d8ae38aed7c80c35c2a769298d34f03833cd5f1",
			"c8e92c5f7c1946fecf06bc382b92e3111da38ee3e6a5ad90704e1a9d8aaf6e76" },
	};

	int failures = 0;

	void check(bool ok, const std::string& what) {
		if (!ok) {
			++failures;
			std::cerr << "FAIL: " << what << std::endl;
		}
	}

	std::string toHex(const std::string& s) {
		static const char* digits = "0123456789abcdef";
		std::string out;
		for (unsigned char c : s) {
			out += digits[c >> 4];
			out += digits[c & 15];
		}
		return out;
	}

	// False once run() has returned (it could not bind the port).
	bool waitForServerUp(int port, const std::atomic<bool>& returned) {
		auto deadline = steady_clock::now() + seconds(10);
		while (steady_clock::now() < deadline && !returned.load()) {
			httplib::Client cli(kHost, port, 1);
			auto res = cli.Get("/info");
			if (res && res->status == 200) {
				return true;
			}
			std::this_thread::sleep_for(milliseconds(25));
		}
		return false;
	}

	struct Reply {
		int status = 0;
		std::string body;
		std::string algorithm;
	};

	// algorithm == nullptr sends no RandomX-Algorithm header.
	Reply post(int port, const char* path, const std::string& body, const char* contentType,
		const char* algorithm = nullptr, const std::string& seedHex = std::string()) {
		httplib::Client cli(kHost, port, kClientTimeoutSeconds);
		httplib::Headers headers;
		if (algorithm != nullptr) {
			headers.emplace("RandomX-Algorithm", algorithm);
		}
		if (!seedHex.empty()) {
			headers.emplace("RandomX-Seed", seedHex);
		}
		Reply reply;
		auto res = cli.Post(path, headers, body, contentType);
		if (res) {
			reply.status = res->status;
			reply.body = res->body;
			reply.algorithm = res->get_header_value("RandomX-Algorithm");
		}
		return reply;
	}

	bool seed(int port, const char* key) {
		return post(port, "/seed", key, kBin).status == 204;
	}

	Reply hashVector(int port, const Vector& v, const char* algorithm, bool pinSeed = true) {
		return post(port, "/hash", v.input, v.hexInput ? kHex : kBin, algorithm,
			pinSeed ? toHex(v.key) : std::string());
	}

	void expectHash(const Reply& reply, const char* wantHash, const char* wantAlgorithm, const std::string& what) {
		check(reply.status == 200, what + ": status " + std::to_string(reply.status));
		check(reply.body == wantHash, what + ": got " + reply.body + ", want " + wantHash);
		check(reply.algorithm == wantAlgorithm,
			what + ": RandomX-Algorithm response header is \"" + reply.algorithm + "\", want " + wantAlgorithm);
	}

	// One service instance with the given flags, seed slot count and
	// default algorithm, serving on its own port for the life of the test.
	// The port may be taken, for example as the local port of a client
	// connection (the ports chosen lie in the ephemeral range): then other
	// ports are tried.
	struct Instance {
		Instance(int port, int flags, size_t slots, const char* defaultAlgorithm) :
			port_(port),
			svc_(new randomx::Service(2, flags, slots, randomx::Service::parseAlgorithm(defaultAlgorithm)))
		{
			auto* svc = svc_;
			for (int attempt = 0; attempt < 8; ++attempt) {
				port_ = port + attempt * 2003;
				auto returned = std::make_shared<std::atomic<bool>>(false);
				int p = port_;
				std::thread([svc, p, returned] {
					svc->run(kHost, p);
					returned->store(true);
				}).detach();
				if (waitForServerUp(port_, *returned)) {
					return;
				}
				if (!returned->load()) {
					break;
				}
				std::cerr << "port " << port_ << " is taken; trying another" << std::endl;
			}
			std::cerr << "FAIL: server never came up on port " << port_ << std::endl;
			std::_Exit(2);
		}
		int port_;
		// Deliberately leaked: the server thread keeps using it until the
		// process exits.
		randomx::Service* svc_;
	};

	void runSuite(int basePort, int flags, const std::string& label) {
		std::cout << "-- " << label << " (flags " << flags << ")" << std::endl;

		// Two slots, default rx/0: both test keys stay resident.
		Instance a(basePort, flags, 2, "rx/0");

		{
			httplib::Client cli(kHost, a.port_, kClientTimeoutSeconds);
			auto info = cli.Get("/info");
			check(info && info->status == 200, label + ": GET /info");
			if (info) {
				check(info->body.find("\"algorithm\": \"rx/0\"") != std::string::npos, label + ": /info default algorithm: " + info->body);
				check(info->body.find("\"algorithms\": [\"rx/0\", \"rx/2\"]") != std::string::npos, label + ": /info algorithms: " + info->body);
				check(info->body.find("\n	\"seed\": null,") != std::string::npos, label + ": /info seed before seeding: " + info->body);
				check(info->body.find("\"hashes\": 0\n") != std::string::npos, label + ": /info hash counter starts at zero: " + info->body);
			}
		}

		check(post(a.port_, "/hash", "x", kBin, "rx/2").status == 403, label + ": hash before any seed is 403");

		check(seed(a.port_, "test key 000"), label + ": seed key 000");
		check(seed(a.port_, "test key 001"), label + ": seed key 001");

		for (const auto& v : kVectors) {
			std::string what = label + " [" + v.key + " / " + std::string(v.input).substr(0, 16) + "]";
			expectHash(hashVector(a.port_, v, nullptr), v.rx0, "rx/0", what + " no header");
			expectHash(hashVector(a.port_, v, "rx/2"), v.rx2, "rx/2", what + " rx/2");
			expectHash(hashVector(a.port_, v, "rx/0"), v.rx0, "rx/0", what + " rx/0");
			expectHash(hashVector(a.port_, v, "RX/2"), v.rx2, "rx/2", what + " RX/2");
		}

		// A variant the service does not implement must never be answered
		// with some other variant's hash.
		for (const char* bad : { "rx/1", "rx/wow", "2", "" }) {
			auto reply = hashVector(a.port_, kVectors[0], bad);
			check(reply.status == 400, label + ": algorithm \"" + bad + "\" -> status " + std::to_string(reply.status) + ", want 400");
			check(reply.body.empty(), label + ": algorithm \"" + std::string(bad) + "\" returned a body");
		}
		check(post(a.port_, "/batch", "00", kBatchHex, "rx/1").status == 400, label + ": batch with unknown algorithm is 400");

		// A seed that is not resident is still a 422, whatever the variant.
		check(post(a.port_, "/hash", "x", kBin, "rx/2", toHex("not seeded")).status == 422, label + ": unknown seed is 422");

		// Batch: the three key-000 vectors in one request, both variants.
		{
			std::string batch = toHex(kVectors[0].input) + " " + toHex(kVectors[1].input) + " " + toHex(kVectors[2].input);
			std::string seedHex = toHex("test key 000");
			auto r0 = post(a.port_, "/batch", batch, kBatchHex, nullptr, seedHex);
			expectHash(r0, (std::string(kVectors[0].rx0) + " " + kVectors[1].rx0 + " " + kVectors[2].rx0 + " ").c_str(), "rx/0", label + " batch rx/0");
			auto r2 = post(a.port_, "/batch", batch, kBatchHex, "rx/2", seedHex);
			expectHash(r2, (std::string(kVectors[0].rx2) + " " + kVectors[1].rx2 + " " + kVectors[2].rx2 + " ").c_str(), "rx/2", label + " batch rx/2");
		}

		// One slot, default rx/2: every change of key rebuilds the same
		// cache in place. Both workers' machines for both variants must
		// follow it; each request below may land on either worker, so the
		// sequence is repeated enough for both to see every transition.
		Instance b(basePort + 1, flags, 1, "rx/2");
		{
			httplib::Client cli(kHost, b.port_, kClientTimeoutSeconds);
			auto info = cli.Get("/info");
			check(info && info->body.find("\"algorithm\": \"rx/2\"") != std::string::npos, label + ": /info default algorithm rx/2");
		}
		const Vector& k0 = kVectors[2];
		const Vector& k1 = kVectors[3];
		for (int round = 0; round < 3; ++round) {
			for (const Vector* v : { &k0, &k1 }) {
				std::string what = label + " reseed round " + std::to_string(round) + " [" + v->key + "]";
				check(seed(b.port_, v->key), what + ": seed");
				for (int i = 0; i < 4; ++i) {
					expectHash(hashVector(b.port_, *v, nullptr, false), v->rx2, "rx/2", what + " default");
					expectHash(hashVector(b.port_, *v, "rx/0"), v->rx0, "rx/0", what + " rx/0");
				}
				// The other key was evicted by this seed call.
				const Vector* other = (v == &k0) ? &k1 : &k0;
				check(hashVector(b.port_, *other, "rx/2").status == 422, what + ": evicted seed is 422");
			}
		}
	}

}

int main() {
	std::thread([] {
		std::this_thread::sleep_for(seconds(kHardWatchdogSeconds));
		std::cerr << "FAIL: hard watchdog fired after " << kHardWatchdogSeconds << "s" << std::endl;
		std::_Exit(3);
	}).detach();

	int basePort = 40100 + (int)(GETPID() % 500) * 4;

	runSuite(basePort, RANDOMX_FLAG_DEFAULT, "interpreted");

	int native = (int)randomx_get_flags();
	if (native != RANDOMX_FLAG_DEFAULT) {
		runSuite(basePort + 2, native, "native");
	}
	else {
		std::cout << "-- native flags equal the interpreted run; skipped" << std::endl;
	}

	if (failures > 0) {
		std::cerr << failures << " check(s) failed" << std::endl;
		std::_Exit(1);
	}
	std::cout << "PASS: rx/0 and rx/2 reference vectors match for every algorithm selection" << std::endl;
	std::_Exit(0);
}
