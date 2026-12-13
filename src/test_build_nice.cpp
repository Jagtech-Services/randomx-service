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

// Seed builds run at a lower priority than hashing: on Linux the builder
// thread, and in full-memory mode the threads that initialize a dataset,
// get a nice value 10 higher than the rest of the service by default
// (-build-nice), so that under full hashing load a build takes the CPU time
// that hashing leaves. Checked here through /proc/self/task/<tid>/stat:
// the builder's nice value while it builds, with the default, with 3 and
// with 0, and that no other thread of the process changes. In light mode
// there are no dataset threads; those inherit the builder's value, and set
// it themselves too.

#include "test_support.h"

#include <climits>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#if defined(__linux__)
#include <dirent.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

using namespace testsupport;

#if defined(__linux__)
namespace {

	long currentTid() {
		return (long)syscall(SYS_gettid);
	}

	// Field 19 of /proc/self/task/<tid>/stat. Field 2, the thread's name,
	// is in parentheses and may hold spaces, so counting starts after it.
	int niceOf(long tid) {
		std::ifstream in("/proc/self/task/" + std::to_string(tid) + "/stat");
		std::string stat((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		size_t close = stat.rfind(')');
		if (close == std::string::npos) {
			return INT_MIN;
		}
		std::istringstream fields(stat.substr(close + 1));
		std::string field;
		for (int i = 3; i <= 19; ++i) {
			if (!(fields >> field)) {
				return INT_MIN;
			}
		}
		return atoi(field.c_str());
	}

	std::vector<long> threadIds() {
		std::vector<long> ids;
		DIR* dir = opendir("/proc/self/task");
		if (dir == nullptr) {
			return ids;
		}
		while (dirent* entry = readdir(dir)) {
			if (entry->d_name[0] != '.') {
				ids.push_back(atol(entry->d_name));
			}
		}
		closedir(dir);
		return ids;
	}

	struct Seen {
		long builderTid = 0;
		int builderNice = INT_MIN;
		// Threads other than the builder whose nice value differs from the
		// rest of the process, read while the build runs.
		std::vector<std::string> changed;
	};

	// One service, one build: what the build hook sees.
	Seen buildWith(bool set, int nice, int base) {
		Seen seen;
		Server server(2, lightFlags(), 1);
		server.service().setBuildHook([&seen, base](size_t, const std::string&) {
			seen.builderTid = currentTid();
			seen.builderNice = niceOf(seen.builderTid);
			for (long tid : threadIds()) {
				int value = niceOf(tid);
				if (tid != seen.builderTid && value != base) {
					seen.changed.push_back("thread " + std::to_string(tid) + " at nice " + std::to_string(value));
				}
			}
		});
		if (set) {
			server.service().setBuildNice(nice);
		}
		if (!server.start()) {
			check(false, "server never came up");
			return seen;
		}
		int port = server.port();
		check(oneShot(port, seedRequest(kKeyA)).status == 204, "POST /seed A");
		Response hash = oneShot(port, hashRequest(kKeyA));
		check(hash.status == 200 && hash.body == kHashA, "hash after the build: status " + std::to_string(hash.status));
		server.stop();
		return seen;
	}

	void expectBuild(const std::string& what, bool set, int nice, int base) {
		Seen seen = buildWith(set, nice, base);
		int want = std::min(19, base + nice);
		std::cout << what << ": builder thread " << seen.builderTid << " at nice " << seen.builderNice << ", want " << want
			<< std::endl;
		check(seen.builderTid != 0 && seen.builderNice == want, what + ": the builder ran at nice " +
			std::to_string(seen.builderNice) + ", want " + std::to_string(want));
		check(seen.builderTid != currentTid(), what + ": the build ran on a thread of its own");
		for (const auto& other : seen.changed) {
			check(false, what + ": only the build is lowered, but " + other);
		}
	}

}
#endif

int main() {
#if defined(__linux__)
	startWatchdog(120, "build_nice");
	int base = niceOf(currentTid());
	check(base != INT_MIN, "nice value of the test's own thread");
	std::cout << "the test runs at nice " << base << std::endl;
	check(randomx::Service::buildNiceSupported(), "build nice is supported on Linux");
	check(randomx::Service::getDefaultBuildNice() == 10, "the default build nice is 10");

	expectBuild("default", false, randomx::Service::getDefaultBuildNice(), base);
	expectBuild("-build-nice 3", true, 3, base);
	expectBuild("-build-nice 0", true, 0, base);

	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
#else
	std::cout << "PASS (nothing to check: build nice is Linux only)" << std::endl;
#endif
	return 0;
}
