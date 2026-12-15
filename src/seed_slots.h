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

#pragma once

#include <atomic>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "../RandomX/src/randomx.h"

namespace randomx {

	// The service's seed slots: each holds one seed's RandomX cache and, in
	// full-memory mode, its dataset, so several seeds can be served at once.
	//
	// Slots are built one at a time, by a dedicated builder thread, and a
	// build never stops hashing with the seeds held in the other slots:
	//
	//  - A slot is Empty, Building or Ready. Only Ready slots serve hashes.
	//  - A hash pins its slot (acquire/release) for the duration of the
	//    computation only. A pin is taken only on a Ready slot.
	//  - To build a seed, the builder picks a victim (an empty slot, else
	//    the least recently used one), marks it Building so that no new pin
	//    can be taken on it, waits until the pins already held on it are
	//    released (in-flight hashes: milliseconds), and only then overwrites
	//    the victim's cache and dataset, without holding any lock. Pins on
	//    other slots are never waited for.
	//  - A finished build marks the slot Ready and bumps its generation, so
	//    a virtual machine still bound to the slot's old contents re-binds
	//    before its next hash (see Service::bindWorkerToSlot).
	//
	// All slot metadata is guarded by one mutex, which is never held while a
	// hash is computed or a slot is built.
	class SeedSlots {
	public:
		enum class State { Empty, Building, Ready };

		// Called once a requested seed is resident (true), or its build
		// failed or the service is stopping (false). Runs on the builder
		// thread (or the thread that stops the SeedSlots) without locks.
		typedef std::function<void(bool ok)> SeedCallback;
		// Creates the SeedCallback for a request that has to wait, which
		// cancelWaiter(waiter) removes again. Only called when the seed is
		// not resident, under the slots lock; it must not call back into
		// SeedSlots.
		typedef std::function<SeedCallback(uint64_t waiter)> WaitFactory;
		// Test hook: runs on the builder thread right before a slot is
		// built, after the victim has been drained.
		typedef std::function<void(size_t slot, const std::string& seedHex)> BuildHook;

		struct Pin {
			int slot = -1;
			uint64_t generation = 0;
		};

		struct SlotInfo {
			State state;
			std::string seedHex;
			uint64_t lastUsed;
		};

		struct Snapshot {
			// Seed of the most recently activated slot if it is Ready
			// (hasCurrent), as reported by /info "seed".
			bool hasCurrent = false;
			std::string currentSeed;
			// Ready seeds, most recently used first.
			std::vector<std::string> seeds;
			std::vector<SlotInfo> slots;
			uint64_t builds = 0;
			uint64_t lastBuildMs = 0;
		};

		enum class SeedResult { Resident, Pending };

		// Allocates every slot's cache (and dataset in full-memory mode); in
		// light mode it also initializes slot 0's cache (see machineCache).
		// flags are the effective RandomX flags (without RANDOMX_FLAG_V2);
		// autoFlags allows falling back from large pages and from full memory
		// when an allocation fails. Without it (explicit -flags) the flags are
		// used as given for every slot, and a failed allocation throws.
		// buildThreads threads initialize a dataset.
		SeedSlots(size_t slots, int flags, bool autoFlags, size_t buildThreads);
		// Stops the builder: a build in progress finishes, queued requests
		// are answered with false.
		~SeedSlots();

		SeedSlots(const SeedSlots&) = delete;
		SeedSlots& operator=(const SeedSlots&) = delete;

		void start();
		void stop();

		randomx_flags flags() const { return flags_; }
		bool fullMemory() const { return (flags_ & RANDOMX_FLAG_FULL_MEM) != 0; }
		size_t size() const { return slots_.size(); }
		// Whether a seed has ever been activated (otherwise /hash is 403).
		bool initialized() const { return initialized_.load(); }

		// The slot's memory never moves; only its contents change, and only
		// while the slot is Building with no pins.
		randomx_cache* cache(int slot) const { return slots_[slot].cache; }
		randomx_dataset* dataset(int slot) const { return slots_[slot].dataset; }
		// What a virtual machine is created with (randomx_create_vm), before
		// any seed has been built: in full-memory mode a dataset and no cache,
		// in light mode a cache, which the constructor has initialized (for
		// the empty seed) because the library requires that.
		randomx_cache* machineCache() const { return fullMemory() ? nullptr : slots_[0].cache; }
		randomx_dataset* machineDataset() const { return slots_[0].dataset; }

		// Pins the Ready slot holding seedHex (lowercase hex), or the most
		// recently activated slot when seedHex is null. Returns false when
		// that seed is not resident (including while it is being built).
		bool acquire(const std::string* seedHex, Pin& pin);
		void release(const Pin& pin);
		// Same lookup as acquire, without pinning. A hash request never
		// waits for a build: its seed is resident, or it is answered 422
		// (the client sends the seed with POST /seed, which waits for the
		// build, and retries).
		bool isResident(const std::string* seedHex);

		// POST /seed. If the seed is resident, marks it most recently used
		// and current and returns Resident. Otherwise attaches a callback
		// from makeWaiter to the seed's build (starting one if none is
		// queued or running for that seed) and returns Pending.
		SeedResult seed(const std::string& seed, const WaitFactory& makeWaiter);
		// Remove a departed client's callback while it is still attached
		// to a build. Once completion has detached the callbacks they may
		// still run. Cancellation leaves the build running and is safe
		// from any thread, even after the build finishes.
		void cancelWaiter(uint64_t waiter);
		// Callbacks attached to builds that are queued or running.
		size_t waiting();

		Snapshot snapshot();

		void setBuildHook(BuildHook hook);

		// How much lower than the rest of the service builds run: the
		// builder thread and the threads that initialize a dataset get a
		// nice value this much higher (at most 19), so that hashing keeps
		// the CPU when both want it and a build takes what is left. 0
		// leaves their priority as it is. Linux only, where the nice value
		// is per thread; no effect elsewhere. Takes effect at the next
		// build; going back to a smaller value needs CAP_SYS_NICE.
		// Values outside 0 through 19 are clamped.
		void setBuildNice(int nice);
		static int defaultBuildNice() { return 0; }
		// Whether setBuildNice has an effect on this platform.
		static bool buildNiceSupported();

	private:
		struct Slot {
			randomx_cache* cache = nullptr;
			randomx_dataset* dataset = nullptr;
			State state = State::Empty;
			// Ready: the seed held. Building: the seed being built.
			std::string seedHex;
			// Logical timestamp of the last use, for LRU eviction.
			uint64_t lastUsed = 0;
			// Bumped by every finished build of this slot.
			uint64_t generation = 0;
			// Hashes currently computing against this slot.
			unsigned pins = 0;
		};

		// Waiters by id: in the order they came.
		typedef std::map<uint64_t, SeedCallback> Waiters;

		struct BuildRequest {
			std::string seed;
			std::string seedHex;
			Waiters waiters;
		};

		int findReady(const std::string& seedHex) const;
		// The build running or queued for seedHex, if any.
		std::shared_ptr<BuildRequest> findRequest(const std::string& seedHex) const;
		int resolve(const std::string* seedHex) const;
		size_t chooseVictim() const;
		void builderMain();
		// On the builder thread, before each build: gives it the priority
		// set with setBuildNice, and returns the nice value for the dataset
		// threads (kKeepNice: leave theirs as it is).
		int prepareBuildNice();
		static const int kKeepNice = INT_MIN;
		void build(size_t slot, const std::string& seed, int nice);
		void allocate(size_t count, int flags, bool autoFlags);
		void releaseMemory();

		std::vector<Slot> slots_;
		randomx_flags flags_;
		size_t buildThreads_;

		std::mutex mutex_;
		// Signalled when a Building slot's last pin is released.
		std::condition_variable drained_;
		// Signalled when a build is queued or the builder must stop.
		std::condition_variable work_;
		std::deque<std::shared_ptr<BuildRequest>> queue_;
		std::shared_ptr<BuildRequest> building_;
		size_t current_ = 0;
		uint64_t clock_ = 0;
		uint64_t nextWaiter_ = 0;
		uint64_t builds_ = 0;
		uint64_t lastBuildMs_ = 0;
		bool stopping_ = false;
		std::atomic<bool> initialized_;
		BuildHook hook_;
		std::thread builder_;
		std::atomic<int> buildNice_;
		// Builder thread only: its nice value when it first built, the one
		// it has now, and the last one it tried to set.
		bool niceKnown_ = false;
		int baseNice_ = 0;
		int appliedNice_ = 0;
		int triedNice_ = kKeepNice;
	};

}
