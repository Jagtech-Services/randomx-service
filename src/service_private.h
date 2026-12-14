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

#include <cstdint>
#include <atomic>
#include <climits>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include "../RandomX/src/randomx.h"
#include "httplib.h"
#include "seed_slots.h"
#include "thread_pool.h"

namespace randomx {

	// RandomX variants this service can compute. The cache and dataset are
	// identical for both, so every seed slot serves either variant; only the
	// virtual machine differs (RANDOMX_FLAG_V2).
	enum Algorithm : int {
		AlgorithmRx0 = 0,
		AlgorithmRx2 = 1,
		AlgorithmCount = 2,
	};

	// Who does what:
	//  - The thread that calls Service::run() waits for socket events
	//    (epoll on Linux, poll elsewhere) and accepts connections.
	//    Connections that wait for their next request, for the rest of a
	//    request or for room to send a response are parked there and cost
	//    no thread.
	//  - httplib's I/O threads take what has arrived on a connection,
	//    without waiting for more, run the handler once a request is
	//    complete and send what the socket takes of the response. /info,
	//    /seed for a resident seed and every error answer complete right
	//    there.
	//  - /hash and /batch are queued to the hash pool (pool_), whose
	//    workers each own virtual machines; the finished response goes back
	//    to an I/O thread to be written.
	//  - /seed for a seed that is not resident is handed to the slot
	//    builder (slots_), which builds one slot at a time; the response is
	//    written when that build is done.
	// No thread ever waits for a client or for another request: waiting is
	// done by parked connections and deferred responses, not by threads.
	struct ServicePrivate {
		static const int AutoFlags = INT_MAX;
		// Default number of concurrently-held seed slots when the caller
		// (main.cpp's -seeds flag) doesn't specify one explicitly.
		static const size_t DefaultSeedSlots = 3;

		// The variant is chosen per request, never service-wide: flags
		// describe memory and CPU features only, and RANDOMX_FLAG_V2 is
		// added when the rx/2 virtual machines are created.
		static int effectiveFlags(int flags) {
			if (flags == AutoFlags) {
				flags = randomx_get_flags() | RANDOMX_FLAG_FULL_MEM | RANDOMX_FLAG_LARGE_PAGES;
			}
			return flags & ~RANDOMX_FLAG_V2;
		}

		ServicePrivate(size_t threads, int flags, size_t seedSlots, int defaultAlgorithm) :
			slots_(seedSlots, effectiveFlags(flags), flags == AutoFlags, threads),
			threads_(threads),
			hashes_(0),
			abandoned_(0),
			defaultAlgorithm_(defaultAlgorithm),
			hashHookSet_(false)
		{
		}

		~ServicePrivate() {
			// Answer what is still waiting before the server goes away:
			// /seed requests waiting for a build, then queued hashes.
			slots_.stop();
			pool_.reset();
		}

		// Declared first: destroyed last, after everything that hashes
		// against or waits for a slot.
		SeedSlots slots_;
		httplib::Server server_;
		size_t threads_;
		std::string origin_;
		std::atomic<uint64_t> hashes_;
		// Hash requests dropped because their client had gone away,
		// a /batch also part way.
		std::atomic<uint64_t> abandoned_;
		// Variant used when a request carries no RandomX-Algorithm header.
		int defaultAlgorithm_;
		// Service::setHashHook.
		std::mutex hashHookMutex_;
		std::function<void()> hashHook_;
		std::atomic<bool> hashHookSet_;
		// Created by the Service constructor (its workers need the
		// Service to create their virtual machines).
		std::unique_ptr<ThreadPool> pool_;
	};

}
