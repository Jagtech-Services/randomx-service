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
// the client leaving; the build goes on, and clients still waiting are
// answered as before.

#include "test_support.h"

#include <dirent.h>

#include <condition_variable>
#include <iostream>
#include <memory>
#include <mutex>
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
			cond_.wait_for(lock, std::chrono::seconds(100), [&] { return released_ == seedHex; });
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
		int builds() {
			std::lock_guard<std::mutex> lock(mutex_);
			return builds_;
		}
	private:
		std::mutex mutex_;
		std::condition_variable cond_;
		std::string building_;
		std::string released_;
		int builds_;
	};

	int openDescriptors() {
		int count = 0;
		DIR* dir = opendir("/proc/self/fd");
		if (dir == nullptr) {
			return -1;
		}
		while (readdir(dir) != nullptr) {
			++count;
		}
		closedir(dir);
		return count - 3;
	}

	// Once it has not changed for 200 ms: connections closed by earlier
	// requests may still be closing on the server's side.
	int stableDescriptors() {
		int last = openDescriptors();
		int same = 0;
		auto start = std::chrono::steady_clock::now();
		while (same < 4 && millisSince(start) < 5000) {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			int now = openDescriptors();
			same = now == last ? same + 1 : 0;
			last = now;
		}
		return last;
	}

	// Waits until the number of open descriptors is `want` (true), or
	// limitMs have passed (false).
	bool waitDescriptors(int want, long long limitMs, int& last) {
		auto start = std::chrono::steady_clock::now();
		for (;;) {
			last = openDescriptors();
			if (last == want) {
				return true;
			}
			if (millisSince(start) >= limitMs) {
				return false;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
	}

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

}

int main() {
	startWatchdog(200, "seed_waiters");
	Server server(1, lightFlags(), 2);
	BuildGate gate;
	server.service().setBuildHook([&gate](size_t slot, const std::string& seedHex) { gate.hook(slot, seedHex); });
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	port = server.port();
	const std::string a = toHex(kKeyA), b = toHex(kKeyB);
	gate.release(a);
	check(oneShot(port, seedRequest(kKeyA)).status == 204, "POST /seed A");

	int before = stableDescriptors();

	// The build of B is held. One client waits for it to the end, one has
	// closed its sending side with its request and still reads the answer.
	RawConn staying;
	check(staying.open(port, 120), "connect the client that stays");
	check(staying.send(seedRequest(kKeyB)), "POST /seed B from the client that stays");
	check(gate.waitBuilding(b), "build of B started");
	RawConn halfClosed;
	check(halfClosed.open(port, 120), "connect the client that half-closes");
	check(sendAndHalfClose(halfClosed, seedRequest(kKeyB)), "POST /seed B with a half-close");

	// 40 clients join the build and give up: half of them close, half
	// reset their connections. Each waits until the service has read its
	// request; a close that arrives with the request is taken for a
	// half-close (see above).
	const int kLeaving = 40;
	std::vector<std::unique_ptr<RawConn>> leaving;
	for (int i = 0; i < kLeaving; ++i) {
		std::unique_ptr<RawConn> conn(new RawConn());
		check(conn->open(port, 120), "connect leaving client " + std::to_string(i));
		check(conn->send(seedRequest(kKeyB)), "POST /seed B from leaving client " + std::to_string(i));
		leaving.push_back(std::move(conn));
	}
	const int clients = 2 + kLeaving;
	int held = 0;
	check(waitDescriptors(before + 2 * clients, 5000, held), "the service holds " + std::to_string(held - before - clients) +
		" connections, want " + std::to_string(clients));
	std::this_thread::sleep_for(std::chrono::milliseconds(500));
	auto left = std::chrono::steady_clock::now();
	for (int i = 0; i < kLeaving; ++i) {
		if (i % 2 == 1) {
			linger reset;
			reset.l_onoff = 1;
			reset.l_linger = 0;
			setsockopt(leaving[i]->fd(), SOL_SOCKET, SO_LINGER, &reset, sizeof(reset));
		}
		leaving[i]->close();
	}

	// The service closes their connections while the build is still held:
	// what is left are the two clients that wait, with a descriptor on
	// either side each.
	int now = 0;
	bool closed = waitDescriptors(before + 4, 5000, now);
	std::cout << "descriptors: " << before << " before, " << held << " with " << clients << " clients waiting, " << now << " "
		<< millisSince(left) << " ms after " << kLeaving << " of them left (the build is held)" << std::endl;
	check(closed, "the service still holds " + std::to_string(now - before - 2) + " connections " + std::to_string(millisSince(left)) +
		" ms after " + std::to_string(kLeaving) + " clients left, want 2");
	check(gate.builds() == 2, std::to_string(gate.builds()) + " builds started, want 2 (A and B)");

	// It still answers, and the build was not given up: the two clients
	// that wait get their 204 when it is done, and no second build of B
	// is started for them or for a client that asks later.
	check(oneShot(port, httpGet("/info", false), 30).status == 200, "GET /info while the build is held");
	gate.release(b);
	Response res = staying.read();
	check(res.status == 204, "the client that stayed: status " + std::to_string(res.status) + ", want 204");
	res = halfClosed.read();
	check(res.status == 204, "the client that half-closed with its request: status " + std::to_string(res.status) + ", want 204");
	check(oneShot(port, seedRequest(kKeyB)).status == 204, "POST /seed B once it is built");
	check(gate.builds() == 2, std::to_string(gate.builds()) + " builds started in the end, want 2 (A and B)");
	Response hash = oneShot(port, hashRequest(kKeyB), 60);
	check(hash.status == 200 && hash.body == kHashB, "hash with B: status " + std::to_string(hash.status));

	staying.close();
	halfClosed.close();
	check(waitDescriptors(before, 5000, now), std::to_string(now) + " descriptors in the end, " + std::to_string(before) + " before");

	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
