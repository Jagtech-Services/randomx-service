/*
Copyright (c) 2020, tevador <tevador@gmail.com>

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

#pragma once

#include <string>
#include <memory>
#include <cstdint>
#include <functional>

#define RANDOMX_SERVICE_VERSION "1.2.0"

namespace httplib {
	struct Request;
	struct Response;
}

struct randomx_vm;

namespace randomx {

	struct ServiceWorker;
	struct ServicePrivate;
	struct HashJob;

	class Service {
	public:
		// threads: hashing workers (each with its own virtual machines);
		// also the number of threads that initialize a dataset. It does not
		// limit the number of client connections.
		// seedSlots: number of concurrently-held seed/cache/dataset slots
		// (default ServicePrivate::DefaultSeedSlots, i.e. 3). See -seeds in
		// main.cpp.
		// defaultAlgorithm: variant used for requests without a
		// RandomX-Algorithm header, as returned by parseAlgorithm(). See
		// -algo in main.cpp.
		Service(size_t threads, int flags, size_t seedSlots = 0, int defaultAlgorithm = 0);
		// Call only after run() has returned (or was never called).
		~Service();
		// Serves until stop() is called. Returns false if the address
		// cannot be bound.
		bool run(const char* hostname, int port);
		// Makes run() return. Safe to call from any thread.
		void stop();
		// Creates a virtual machine for the given variant (0 = rx/0,
		// 1 = rx/2). It is not bound to a usable seed until
		// bindWorkerToSlot() points it at one.
		randomx_vm* createMachine(int algorithm) const;
		void destroyMachine(randomx_vm* machine) const;

		// Points the worker's VM for the given variant at the given slot's
		// cache/dataset and returns it, skipping the (cheap, but non-free)
		// randomx_vm_set_cache/dataset call if that VM is already pointed at
		// the same generation of the slot. The caller holds a pin on the
		// slot (see SeedSlots::acquire), so its contents cannot change
		// until the hash is done.
		randomx_vm* bindWorkerToSlot(ServiceWorker& worker, int algorithm, int slot, uint64_t generation) const;

		// Maps "rx/0" / "rx/2" (case-insensitive) to the variant index used
		// by this class, or -1 if the name is not a supported algorithm.
		static int parseAlgorithm(const std::string& name);
		static const char* algorithmName(int algorithm);

		void setOrigin(const std::string& origin);
		void enableLog();
		bool allowCors(const char* method, const httplib::Request& req, httplib::Response& res);
		static int getAutoFlags();
		static int getMachineThreads();
		static size_t getDefaultSeedSlots();
		int getFlags() const;
		bool fullMemory() const;
		// git describe of this build and of its RandomX library.
		static const char* buildId();
		static const char* randomxVersion();

		// Test hook: runs on the slot builder thread right before a slot is
		// built (after in-flight hashes on it have finished, and with the
		// builder at its build priority), with the slot index and the seed
		// in hex. Blocking in it holds the build.
		void setBuildHook(std::function<void(size_t slot, const std::string& seedHex)> hook);

		// Test hook: runs on a hash worker right before it computes a /hash
		// or /batch request it has not dropped (see the check for a client
		// that has gone away in computeHashJob). Blocking in it holds the
		// worker, and the requests queued behind it.
		void setHashHook(std::function<void()> hook);

		// How long an idle keep-alive connection is kept for its next
		// request (default 5 s). For tests; set it before run().
		void setKeepAliveTimeout(int seconds);

		// POST /seed requests waiting for a build that is queued or
		// running (a request whose client has gone is dropped from it). For
		// tests and diagnostics.
		size_t waitingSeedRequests() const;

		// accept() calls that failed for lack of file descriptors or memory
		// since the service last accepted a connection: 0 while it accepts.
		// For tests and diagnostics.
		unsigned long acceptFailures() const;

		// Builds run this much lower in priority than hashing: on Linux the
		// builder thread and the threads that initialize a dataset get a
		// nice value this much higher (at most 19). 0 leaves their priority
		// as it is; no effect on other systems. Set it before the first
		// build (see -build-nice in main.cpp).
		// Values outside 0 through 19 are clamped.
		void setBuildNice(int nice);
		static int getDefaultBuildNice();
		static bool buildNiceSupported();
	private:
		void computeHashJob(ServiceWorker& worker, HashJob& job);

		std::unique_ptr<ServicePrivate> data_;
	};

}
