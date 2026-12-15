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

#include "seed_slots.h"
#include "hex.h"
#include "log.h"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstring>
#include <iostream>
#include <sstream>
#include <stdexcept>
#if defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace randomx {

	namespace {

		std::string describeSeed(const std::string& seedHex) {
			return seedHex.empty() ? std::string("(empty)") : seedHex;
		}

		// Light mode keeps working but hashes several times slower than
		// full-memory mode, so a fallback must not go unnoticed: it is
		// logged to standard error, besides the stdout line above, and
		// reported as "mode" in /info.
		void warnLightMode(size_t slot, size_t released) {
			uint64_t datasetMiB = ((uint64_t)randomx_dataset_item_count() * RANDOMX_DATASET_ITEM_SIZE) >> 20;
			std::string msg = "WARNING: full-memory mode is not available: could not allocate a " +
				std::to_string(datasetMiB) + " MiB dataset for seed slot " + std::to_string(slot) + ".";
			if (released > 0) {
				msg += " The " + std::to_string(released) + " dataset(s) already allocated for earlier slots were released.";
			}
			msg += " The service runs in LIGHT mode (cache only): every hash is several times slower. Free memory "
				"(each slot needs its own dataset), lower -seeds, or choose light mode explicitly with -flags "
				"without RANDOMX_FLAG_FULL_MEM (4).";
			logLine(msg);
		}

		// Why the service does not start: an allocation failed with flags
		// it must not change (or, with automatic flags, even after every
		// fallback).
		std::string explicitFlagsFailure(const char* what, size_t slot, bool autoFlags) {
			std::string msg = std::string(what) + " failed for seed slot " + std::to_string(slot);
			if (!autoFlags) {
				msg += " with the flags given by -flags, which are used as given (only automatic flags fall back to "
					"regular pages or light mode). Free memory, lower -seeds, or change -flags";
			}
			return msg;
		}

		uint64_t millisSince(std::chrono::steady_clock::time_point start) {
			return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - start).count();
		}

#if defined(__linux__)
		// On Linux the nice value belongs to a thread, and setpriority with
		// PRIO_PROCESS and a thread id sets that thread's alone. (Elsewhere
		// PRIO_PROCESS is the whole process, so nothing is changed there.)
		id_t threadId() {
			return (id_t)syscall(SYS_gettid);
		}

		bool currentThreadNice(int& nice) {
			errno = 0;
			int value = getpriority(PRIO_PROCESS, threadId());
			if (value == -1 && errno != 0) {
				return false;
			}
			nice = value;
			return true;
		}

		bool setCurrentThreadNice(int nice, std::string& error) {
			if (setpriority(PRIO_PROCESS, threadId(), nice) != 0) {
				error = strerror(errno);
				return false;
			}
			return true;
		}
#endif

		// A dataset thread: the builder's nice value (Linux threads inherit
		// it from the thread that creates them; set again to be sure), then
		// its share of the dataset.
		void initDatasetPart(randomx_dataset* dataset, randomx_cache* cache, uint32_t startItem, uint32_t count,
			bool setNice, int nice) {
#if defined(__linux__)
			if (setNice) {
				std::string error;
				setCurrentThreadNice(nice, error);
			}
#else
			(void)setNice;
			(void)nice;
#endif
			randomx_init_dataset(dataset, cache, startItem, count);
		}

	}

	SeedSlots::SeedSlots(size_t slots, int flags, bool autoFlags, size_t buildThreads) :
		flags_(RANDOMX_FLAG_DEFAULT),
		buildThreads_(buildThreads > 0 ? buildThreads : 1),
		initialized_(false),
		buildNice_(defaultBuildNice())
	{
		if (slots == 0) {
			slots = 1;
		}
		try {
			allocate(slots, flags, autoFlags);
			if (!fullMemory()) {
				// A light-mode virtual machine is created with a cache, which
				// the library requires to be initialized: the machine compiles
				// code from it and remembers its key, and later skips a cache
				// with the same key at the same address. Machines used to be
				// created with slot 0's cache as allocated, so they remembered
				// the empty key with code compiled from nothing, and the empty
				// seed, built into slot 0 as the first seed, was then hashed
				// with that code: a wrong hash. So slot 0's cache is initialized
				// here, for the empty seed; the slot itself stays Empty. This
				// costs light mode one cache initialization at startup.
				randomx_init_cache(slots_[0].cache, "", 0);
			}
		}
		catch (...) {
			releaseMemory();
			throw;
		}
	}

	SeedSlots::~SeedSlots() {
		stop();
		releaseMemory();
	}

	void SeedSlots::allocate(size_t count, int flags, bool autoFlags) {
		// Explicit flags (-flags) are used exactly as given, for every slot:
		// an allocation that fails with them stops the service at startup.
		// Only automatic flags fall back, from large pages to regular pages
		// and then from full memory to light mode.
		//
		// Probe allocation behavior using the first slot; the same flags
		// are then reused (without re-probing) for the remaining slots,
		// since RandomX flags are a service-wide setting, not a per-slot
		// one.
		randomx_cache* probeCache = randomx_alloc_cache((randomx_flags)flags);
		if (autoFlags && probeCache == nullptr && (flags & RANDOMX_FLAG_LARGE_PAGES)) {
			std::cout << "RANDOMX_FLAG_LARGE_PAGES was not successful (randomx_cache)" << std::endl;
			flags &= ~RANDOMX_FLAG_LARGE_PAGES;
			probeCache = randomx_alloc_cache((randomx_flags)flags);
		}
		if (probeCache == nullptr) {
			throw std::runtime_error(explicitFlagsFailure("randomx_alloc_cache", 0, autoFlags));
		}
		slots_.resize(count);
		slots_[0].cache = probeCache;

		if (flags & RANDOMX_FLAG_FULL_MEM) {
			randomx_dataset* probeDataset = randomx_alloc_dataset((randomx_flags)flags);
			if (probeDataset == nullptr) {
				if (!autoFlags) {
					throw std::runtime_error(explicitFlagsFailure("randomx_alloc_dataset", 0, autoFlags));
				}
				if (flags & RANDOMX_FLAG_LARGE_PAGES) {
					std::cout << "RANDOMX_FLAG_LARGE_PAGES was not successful (randomx_dataset)" << std::endl;
					flags &= ~RANDOMX_FLAG_LARGE_PAGES;
					probeDataset = randomx_alloc_dataset((randomx_flags)flags);
				}
				if (probeDataset == nullptr) {
					std::cout << "RANDOMX_FLAG_FULL_MEM was not successful" << std::endl;
					flags &= ~RANDOMX_FLAG_FULL_MEM;
					warnLightMode(0, 0);
				}
			}
			slots_[0].dataset = probeDataset;
		}
		flags_ = (randomx_flags)flags;

		for (size_t i = 1; i < count; ++i) {
			// With automatic flags, slot 0 (the probe above) may get
			// "lucky" and succeed with RANDOMX_FLAG_LARGE_PAGES even when
			// the kernel's hugepage pool is nearly exhausted. A later
			// slot's allocation can still fail under that same flag, so
			// retry with large pages stripped (and, if the dataset alloc
			// still fails, with full-mem stripped too) before giving up.
			randomx_flags slotFlags = flags_;

			slots_[i].cache = randomx_alloc_cache(slotFlags);
			if (autoFlags && slots_[i].cache == nullptr && (slotFlags & RANDOMX_FLAG_LARGE_PAGES)) {
				std::cout << "RANDOMX_FLAG_LARGE_PAGES was not successful (randomx_cache, seed slot " << i << ")" << std::endl;
				slotFlags = (randomx_flags)(slotFlags & ~RANDOMX_FLAG_LARGE_PAGES);
				slots_[i].cache = randomx_alloc_cache(slotFlags);
			}
			if (slots_[i].cache == nullptr) {
				throw std::runtime_error(explicitFlagsFailure("randomx_alloc_cache", i, autoFlags));
			}

			if (flags_ & RANDOMX_FLAG_FULL_MEM) {
				slots_[i].dataset = randomx_alloc_dataset(slotFlags);
				if (autoFlags && slots_[i].dataset == nullptr && (slotFlags & RANDOMX_FLAG_LARGE_PAGES)) {
					std::cout << "RANDOMX_FLAG_LARGE_PAGES was not successful (randomx_dataset, seed slot " << i << ")" << std::endl;
					slotFlags = (randomx_flags)(slotFlags & ~RANDOMX_FLAG_LARGE_PAGES);
					slots_[i].dataset = randomx_alloc_dataset(slotFlags);
				}
				if (slots_[i].dataset == nullptr) {
					if (!autoFlags) {
						throw std::runtime_error(explicitFlagsFailure("randomx_alloc_dataset", i, autoFlags));
					}
					// Even plain-page allocation failed. The mode is
					// service-wide (virtual machines bind either a dataset
					// or a cache), so every slot runs cache-only from here,
					// and the datasets of the earlier slots would never be
					// used: give their memory back.
					std::cout << "RANDOMX_FLAG_FULL_MEM was not successful for seed slot " << i << std::endl;
					flags_ = (randomx_flags)(flags_ & ~RANDOMX_FLAG_FULL_MEM);
					size_t released = 0;
					for (size_t j = 0; j < i; ++j) {
						if (slots_[j].dataset != nullptr) {
							randomx_release_dataset(slots_[j].dataset);
							slots_[j].dataset = nullptr;
							++released;
						}
					}
					warnLightMode(i, released);
				}
			}
		}
	}

	void SeedSlots::releaseMemory() {
		for (auto& slot : slots_) {
			if (slot.cache != nullptr) {
				randomx_release_cache(slot.cache);
				slot.cache = nullptr;
			}
			if (slot.dataset != nullptr) {
				randomx_release_dataset(slot.dataset);
				slot.dataset = nullptr;
			}
		}
	}

	void SeedSlots::start() {
		std::lock_guard<std::mutex> lock(mutex_);
		if (!builder_.joinable() && !stopping_) {
			builder_ = std::thread(&SeedSlots::builderMain, this);
		}
	}

	void SeedSlots::stop() {
		{
			std::lock_guard<std::mutex> lock(mutex_);
			stopping_ = true;
		}
		work_.notify_all();
		if (builder_.joinable()) {
			builder_.join();
		}
		// Anything still queued (the builder was never started, or exited
		// first) is answered here.
		std::deque<std::shared_ptr<BuildRequest>> pending;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			pending.swap(queue_);
		}
		for (auto& request : pending) {
			for (auto& waiter : request->waiters) {
				waiter.second(false);
			}
		}
	}

	void SeedSlots::setBuildHook(BuildHook hook) {
		std::lock_guard<std::mutex> lock(mutex_);
		hook_ = hook;
	}

	void SeedSlots::setBuildNice(int nice) {
		buildNice_.store(std::max(0, std::min(19, nice)));
	}

	bool SeedSlots::buildNiceSupported() {
#if defined(__linux__)
		return true;
#else
		return false;
#endif
	}

	int SeedSlots::prepareBuildNice() {
#if defined(__linux__)
		if (!niceKnown_) {
			// The builder thread has its creator's nice value until it
			// first sets its own: that is the rest of the service's.
			niceKnown_ = currentThreadNice(baseNice_);
			appliedNice_ = baseNice_;
			if (!niceKnown_) {
				logLine(std::string("seed slot builds: could not read the builder's nice value (") + strerror(errno) +
					"); builds run at the priority of the rest of the service");
			}
		}
		if (!niceKnown_) {
			return kKeepNice;
		}
		int target = std::min(19, baseNice_ + buildNice_.load());
		if (target != appliedNice_ && target != triedNice_) {
			triedNice_ = target;
			std::string error;
			if (setCurrentThreadNice(target, error)) {
				appliedNice_ = target;
			}
			else {
				logLine("seed slot builds: could not set nice " + std::to_string(target) + " (" + error +
					"); builds run at nice " + std::to_string(appliedNice_));
			}
		}
		return appliedNice_;
#else
		return kKeepNice;
#endif
	}

	int SeedSlots::findReady(const std::string& seedHex) const {
		for (size_t i = 0; i < slots_.size(); ++i) {
			if (slots_[i].state == State::Ready && slots_[i].seedHex == seedHex) {
				return (int)i;
			}
		}
		return -1;
	}

	int SeedSlots::resolve(const std::string* seedHex) const {
		if (seedHex != nullptr) {
			return findReady(*seedHex);
		}
		// No RandomX-Seed header: the most recently activated slot, as long
		// as it is Ready (it is not while it is being rebuilt).
		return slots_[current_].state == State::Ready ? (int)current_ : -1;
	}

	bool SeedSlots::acquire(const std::string* seedHex, Pin& pin) {
		std::lock_guard<std::mutex> lock(mutex_);
		int i = resolve(seedHex);
		if (i < 0) {
			return false;
		}
		Slot& slot = slots_[i];
		++slot.pins;
		slot.lastUsed = ++clock_;
		pin.slot = i;
		pin.generation = slot.generation;
		return true;
	}

	void SeedSlots::release(const Pin& pin) {
		bool notify;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			Slot& slot = slots_[pin.slot];
			--slot.pins;
			notify = slot.pins == 0 && slot.state == State::Building;
		}
		if (notify) {
			drained_.notify_all();
		}
	}

	std::shared_ptr<SeedSlots::BuildRequest> SeedSlots::findRequest(const std::string& seedHex) const {
		if (building_ && building_->seedHex == seedHex) {
			return building_;
		}
		for (const auto& queued : queue_) {
			if (queued->seedHex == seedHex) {
				return queued;
			}
		}
		return std::shared_ptr<BuildRequest>();
	}

	bool SeedSlots::isResident(const std::string* seedHex) {
		std::lock_guard<std::mutex> lock(mutex_);
		return resolve(seedHex) >= 0;
	}

	SeedSlots::SeedResult SeedSlots::seed(const std::string& seed, const WaitFactory& makeWaiter) {
		std::string seedHex = bin2hex(seed.data(), seed.size());
		bool queued = false;
		SeedCallback refused;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			int i = findReady(seedHex);
			if (i >= 0) {
				// Already resident: no build. It becomes the seed for
				// requests without a RandomX-Seed header.
				slots_[i].lastUsed = ++clock_;
				current_ = (size_t)i;
				return SeedResult::Resident;
			}
			if (stopping_) {
				// Shutting down: no new builds. Answered below, unlocked.
				refused = makeWaiter(++nextWaiter_);
			}
			else {
				// Being built, or queued: wait for that build instead of
				// starting another one.
				std::shared_ptr<BuildRequest> request = findRequest(seedHex);
				if (!request) {
					request = std::make_shared<BuildRequest>();
					request->seed = seed;
					request->seedHex = seedHex;
					queue_.push_back(request);
					queued = true;
				}
				uint64_t waiter = ++nextWaiter_;
				request->waiters[waiter] = makeWaiter(waiter);
			}
		}
		if (refused) {
			refused(false);
		}
		if (queued) {
			work_.notify_one();
		}
		return SeedResult::Pending;
	}

	void SeedSlots::cancelWaiter(uint64_t waiter) {
		// Destroyed unlocked: it may hold the last reference to its
		// request's state.
		SeedCallback removed;
		std::lock_guard<std::mutex> lock(mutex_);
		auto take = [&](const std::shared_ptr<BuildRequest>& request) {
			auto it = request->waiters.find(waiter);
			if (it == request->waiters.end()) {
				return false;
			}
			removed.swap(it->second);
			request->waiters.erase(it);
			return true;
		};
		if (building_ && take(building_)) {
			return;
		}
		for (const auto& queued : queue_) {
			if (take(queued)) {
				return;
			}
		}
	}

	size_t SeedSlots::waiting() {
		std::lock_guard<std::mutex> lock(mutex_);
		size_t count = building_ ? building_->waiters.size() : 0;
		for (const auto& queued : queue_) {
			count += queued->waiters.size();
		}
		return count;
	}

	size_t SeedSlots::chooseVictim() const {
		// An empty slot first, so the first N seeds never evict each other;
		// otherwise the least recently used one. No slot is Building here:
		// builds run one at a time and this is called before marking one.
		size_t victim = 0;
		uint64_t oldest = UINT64_MAX;
		for (size_t i = 0; i < slots_.size(); ++i) {
			if (slots_[i].state == State::Empty) {
				return i;
			}
			if (slots_[i].lastUsed < oldest) {
				oldest = slots_[i].lastUsed;
				victim = i;
			}
		}
		return victim;
	}

	void SeedSlots::builderMain() {
		std::unique_lock<std::mutex> lock(mutex_);
		for (;;) {
			work_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
			if (stopping_) {
				break;
			}
			std::shared_ptr<BuildRequest> request = queue_.front();
			queue_.pop_front();

			Waiters waiters;
			int resident = findReady(request->seedHex);
			if (resident >= 0) {
				// Cannot normally happen (seed() never queues a resident
				// seed, and a seed has at most one request queued or
				// building), but costs nothing to handle.
				current_ = (size_t)resident;
				waiters.swap(request->waiters);
				lock.unlock();
				for (auto& waiter : waiters) {
					waiter.second(true);
				}
				waiters.clear();
				lock.lock();
				continue;
			}

			building_ = request;
			size_t victim = chooseVictim();
			Slot& slot = slots_[victim];
			// The empty seed is a valid seed, so whether the slot held one is
			// kept apart from the seed it held.
			bool evicting = slot.state == State::Ready;
			std::string replaced = evicting ? slot.seedHex : std::string();
			// From here on no new hash can pin the victim, and requests for
			// its old seed get 422.
			slot.state = State::Building;
			slot.seedHex = request->seedHex;
			auto drainStart = std::chrono::steady_clock::now();
			drained_.wait(lock, [&] { return slot.pins == 0; });
			uint64_t drainMs = millisSince(drainStart);
			BuildHook hook = hook_;
			lock.unlock();

			{
				std::ostringstream msg;
				msg << "seed slot " << victim << ": building seed " << describeSeed(request->seedHex)
					<< (evicting ? " (evicting " + describeSeed(replaced) + ")" : std::string(" into an empty slot"))
					<< ", waited " << drainMs << " ms for in-flight hashes";
				logLine(msg.str());
			}
			auto buildStart = std::chrono::steady_clock::now();
			bool ok = true;
			try {
				int nice = prepareBuildNice();
				if (hook) {
					hook(victim, request->seedHex);
				}
				build(victim, request->seed, nice);
			}
			catch (const std::exception& e) {
				ok = false;
				logLine("seed slot " + std::to_string(victim) + ": build failed: " + e.what());
			}
			uint64_t buildMs = millisSince(buildStart);

			lock.lock();
			if (ok) {
				slot.state = State::Ready;
				++slot.generation;
				slot.lastUsed = ++clock_;
				current_ = victim;
				initialized_ = true;
				++builds_;
				lastBuildMs_ = buildMs;
			}
			else {
				// The cache may be half written: never serve it.
				slot.state = State::Empty;
				slot.seedHex.clear();
			}
			building_.reset();
			waiters.swap(request->waiters);
			lock.unlock();

			if (ok) {
				std::ostringstream msg;
				msg << "seed slot " << victim << ": seed " << describeSeed(request->seedHex) << " ready after "
					<< buildMs << " ms (" << (fullMemory() ? "cache and dataset" : "cache only, light mode") << ")";
				logLine(msg.str());
			}
			for (auto& waiter : waiters) {
				waiter.second(ok);
			}
			waiters.clear();
			lock.lock();
		}
	}

	void SeedSlots::build(size_t index, const std::string& seed, int nice) {
		// Only the builder thread touches this slot's memory, and only while
		// the slot is Building with no pins.
		randomx_cache* cache = slots_[index].cache;
		randomx_dataset* dataset = slots_[index].dataset;
		randomx_init_cache(cache, seed.data(), seed.size());
		if (!fullMemory()) {
			return;
		}
		uint32_t itemCount = randomx_dataset_item_count();
		size_t threads = buildThreads_;
		if (threads <= 1) {
			randomx_init_dataset(dataset, cache, 0, itemCount);
			return;
		}
		uint32_t perThread = itemCount / (uint32_t)threads;
		uint32_t remainder = itemCount % (uint32_t)threads;
		std::vector<std::thread> workers;
		bool setNice = nice != kKeepNice;
		uint32_t startItem = 0;
		try {
			for (size_t i = 0; i < threads; ++i) {
				uint32_t count = perThread + (i == threads - 1 ? remainder : 0);
				workers.push_back(std::thread(&initDatasetPart, dataset, cache, startItem, count, setNice, nice));
				startItem += count;
			}
		}
		catch (...) {
			for (auto& worker : workers) {
				worker.join();
			}
			throw;
		}
		for (auto& worker : workers) {
			worker.join();
		}
	}

	SeedSlots::Snapshot SeedSlots::snapshot() {
		Snapshot snap;
		std::lock_guard<std::mutex> lock(mutex_);
		if (slots_[current_].state == State::Ready) {
			snap.hasCurrent = true;
			snap.currentSeed = slots_[current_].seedHex;
		}
		std::vector<size_t> order;
		for (size_t i = 0; i < slots_.size(); ++i) {
			const Slot& slot = slots_[i];
			SlotInfo info;
			info.state = slot.state;
			info.seedHex = slot.seedHex;
			info.lastUsed = slot.lastUsed;
			snap.slots.push_back(info);
			if (slot.state == State::Ready) {
				order.push_back(i);
			}
		}
		std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
			return slots_[a].lastUsed > slots_[b].lastUsed;
		});
		for (size_t i : order) {
			snap.seeds.push_back(slots_[i].seedHex);
		}
		snap.builds = builds_;
		snap.lastBuildMs = lastBuildMs_;
		return snap;
	}

}
