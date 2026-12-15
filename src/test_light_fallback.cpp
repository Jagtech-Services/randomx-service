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

// When full-memory mode is chosen automatically (no -flags) but only some
// seed slots get a dataset, the service falls back to light mode for all
// slots. It must say so loudly (standard error and /info "mode"), and it
// must give back the datasets it already allocated for the earlier slots,
// which light mode never uses (about 2 GiB each).
//
// Flags given explicitly (-flags) are used as given for every slot: the
// same shortage then stops the service at startup, for slot 1 just as for
// slot 0. It used to stop for slot 0 but fall back for slot 1 and later.
//
// The address space limit (RLIMIT_AS) is lowered so that the first slot's
// dataset fits and the second one's does not. Datasets are only reserved
// here, never initialized, so the test needs little real memory. Skipped
// under AddressSanitizer and ThreadSanitizer, which reserve far more
// address space than any such limit allows.

#include "test_support.h"

#include <sys/resource.h>

#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>

using namespace testsupport;

namespace {

	const int kSkip = 77;

	// Virtual memory size of this process in bytes, from /proc.
	uint64_t addressSpace() {
		std::ifstream status("/proc/self/status");
		std::string line;
		while (std::getline(status, line)) {
			if (line.compare(0, 7, "VmSize:") == 0) {
				return (uint64_t)strtoull(line.c_str() + 7, nullptr, 10) * 1024;
			}
		}
		return 0;
	}

}

int main() {
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
	std::cout << "SKIP: an address space limit cannot be used under a sanitizer" << std::endl;
	return kSkip;
#else
	startWatchdog(240, "light_fallback");
	const uint64_t MiB = 1024 * 1024;
	const uint64_t datasetBytes = (uint64_t)randomx_dataset_item_count() * RANDOMX_DATASET_ITEM_SIZE;

	uint64_t before = addressSpace();
	if (before == 0) {
		std::cout << "SKIP: /proc/self/status is not available" << std::endl;
		return kSkip;
	}
	// Room for one dataset, both caches, the worker's virtual machines and
	// the threads, but not for a second dataset.
	rlimit original;
	getrlimit(RLIMIT_AS, &original);
	rlimit low = original;
	low.rlim_cur = (rlim_t)(before + datasetBytes + 1200 * MiB);
	if (original.rlim_max != RLIM_INFINITY && low.rlim_cur > original.rlim_max) {
		std::cout << "SKIP: the address space hard limit is too low" << std::endl;
		return kSkip;
	}

	// Full memory, explicitly, without large pages: slot 0 gets a dataset,
	// slot 1 does not, and the service does not start.
	{
		setrlimit(RLIMIT_AS, &low);
		std::string error;
		Server* strict = nullptr;
		try {
			strict = new Server(1, lightFlags() | RANDOMX_FLAG_FULL_MEM, 2);
		}
		catch (const std::exception& e) {
			error = e.what();
		}
		setrlimit(RLIMIT_AS, &original);
		std::cout << "explicit full-memory flags: " << (strict != nullptr ? "started" : "error: " + error) << std::endl;
		check(strict == nullptr, "explicit full-memory flags: the service does not fall back to light mode");
		check(error.find("randomx_alloc_dataset failed for seed slot 1") != std::string::npos &&
			error.find("-flags") != std::string::npos, "the error names the slot and -flags: " + error);
		if (strict != nullptr && !strict->service().fullMemory()) {
			check(false, "explicit full-memory flags ended in light mode");
		}
		delete strict;
		uint64_t now = addressSpace();
		check(now < before + datasetBytes / 2, "the failed start released its memory: address space grew by " +
			std::to_string((now - before) / MiB) + " MiB");
	}

	FILE* log = tmpfile();
	int savedStderr = dup(2);
	fflush(stderr);
	dup2(fileno(log), 2);
	setrlimit(RLIMIT_AS, &low);

	// Automatic flags (full memory, large pages if available): slot 0 gets
	// a dataset, slot 1 does not, and the service falls back.
	Server* server = new Server(1, randomx::Service::getAutoFlags(), 2);

	setrlimit(RLIMIT_AS, &original);
	fflush(stderr);
	dup2(savedStderr, 2);
	close(savedStderr);
	uint64_t after = addressSpace();

	std::string logged;
	{
		char buf[4096];
		rewind(log);
		size_t n;
		while ((n = fread(buf, 1, sizeof(buf), log)) > 0) {
			logged.append(buf, n);
		}
		fclose(log);
	}
	std::cout << "standard error while starting:\n" << logged;
	std::cout << "address space: " << before / MiB << " MiB before, " << after / MiB << " MiB after starting" << std::endl;

	check(!server->service().fullMemory(), "the service fell back to light mode");
	check(logged.find("WARNING: full-memory mode is not available") != std::string::npos &&
		logged.find("LIGHT mode") != std::string::npos, "the fallback is logged to standard error");
	check(logged.find("dataset for seed slot 1.") != std::string::npos &&
		logged.find("The 1 dataset(s) already allocated for earlier slots were released.") != std::string::npos,
		"the log names the slot and the released dataset");
	// Had the first slot's dataset been kept, it alone would add its whole
	// size to the address space.
	check(after < before + datasetBytes / 2, "the dataset of slot 0 was released: address space grew by " +
		std::to_string((after - before) / MiB) + " MiB");

	if (!server->start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	int port = server->port();
	Response info = oneShot(port, httpGet("/info", false), 30);
	check(info.body.find("\"mode\": \"light\",") != std::string::npos, "/info reports light mode: " + info.body);
	check(oneShot(port, seedRequest(kKeyA)).status == 204, "POST /seed A");
	Response hash = oneShot(port, hashRequest(kKeyA), 30);
	check(hash.status == 200 && hash.body == kHashA, "hash in light mode after the fallback");

	delete server;
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
#endif
}
