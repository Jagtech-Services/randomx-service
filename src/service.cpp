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

#include "httplib.h"
#include "service.h"
#include "service_worker.h"
#include "service_private.h"
#include "thread_pool.h"
#include "utility.h"
#include "hex.h"
#include "log.h"
#include <stdexcept>
#include <locale>
#include <iostream>
#include <array>
#include <sstream>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>

namespace randomx {

#define SERVICE_MAX_BATCH_SIZE (256u)
#define SERVICE_MAX_SEED_SIZE (60u)
#define HEADER_ACCEPT "Accept"
#define HEADER_CONTENT "Content-Type"
#define HEADER_RANDOMX_SEED "RandomX-Seed"
#define HEADER_RANDOMX_ALGORITHM "RandomX-Algorithm"
#define HEADER_ORIGIN "Origin"
#define HEADER_REFERER "Referer"
#define BINARY_FORMAT "application/x.randomx+bin"
#define HEX_FORMAT "application/x.randomx+hex"
#define BINARY_FORMAT_BATCH "application/x.randomx.batch+bin"
#define HEX_FORMAT_BATCH "application/x.randomx.batch+hex"

	using RandomxHash = std::array<char, RANDOMX_HASH_SIZE>;

	bool Service::run(const char* hostname, int port) {
		return data_->server_.listen(hostname, port);
	}

	void Service::stop() {
		data_->server_.stop();
	}

	Service::~Service() {
		// Answer what is still waiting while the server object still
		// exists: /seed requests waiting for a build (with an error), then
		// the queued hashes. Any connection left is closed by the server.
		data_->slots_.stop();
		data_->pool_.reset();
	}

	randomx_vm* Service::createMachine(int algorithm) const {
		int flags = data_->slots_.flags();
		if (algorithm == AlgorithmRx2) {
			flags |= RANDOMX_FLAG_V2;
		}
		// No seed has been built yet. The library takes a cache only if it
		// is initialized: none in full-memory mode, and in light mode the
		// one SeedSlots has initialized for this purpose.
		randomx_cache* cache = data_->slots_.machineCache();
		randomx_dataset* dataset = data_->slots_.machineDataset();
		auto* machine = randomx_create_vm((randomx_flags)flags, cache, dataset);
		if (machine == nullptr && (flags & RANDOMX_FLAG_LARGE_PAGES)) {
			// The scratchpad could not be placed in large pages (the pool
			// is typically sized for the datasets only). Fall back to
			// regular pages for this machine instead of refusing to start.
			flags &= ~RANDOMX_FLAG_LARGE_PAGES;
			machine = randomx_create_vm((randomx_flags)flags, cache, dataset);
		}
		if (machine == nullptr) {
			throw std::runtime_error("randomx_create_vm failed");
		}
		return machine;
	}

	int Service::parseAlgorithm(const std::string& name) {
		std::string lower(name);
		for (char& c : lower) {
			c = (char)std::tolower((unsigned char)c);
		}
		if (lower == "rx/0") {
			return AlgorithmRx0;
		}
		if (lower == "rx/2") {
			return AlgorithmRx2;
		}
		return -1;
	}

	const char* Service::algorithmName(int algorithm) {
		return algorithm == AlgorithmRx2 ? "rx/2" : "rx/0";
	}

	void Service::destroyMachine(randomx_vm* machine) const {
		if (machine != nullptr) {
			randomx_destroy_vm(machine);
		}
	}

	void Service::setOrigin(const std::string& origin) {
		data_->origin_ = origin;
	}

	int Service::getFlags() const {
		return data_->slots_.flags();
	}

	bool Service::fullMemory() const {
		return data_->slots_.fullMemory();
	}

#ifndef RANDOMX_SERVICE_BUILD
#define RANDOMX_SERVICE_BUILD "unknown"
#endif
#ifndef RANDOMX_SERVICE_RANDOMX
#define RANDOMX_SERVICE_RANDOMX "unknown"
#endif

	const char* Service::buildId() {
		return RANDOMX_SERVICE_BUILD;
	}

	const char* Service::randomxVersion() {
		return RANDOMX_SERVICE_RANDOMX;
	}

	static const char* slotStateName(SeedSlots::State state) {
		switch (state) {
		case SeedSlots::State::Ready:
			return "ready";
		case SeedSlots::State::Building:
			return "building";
		default:
			return "empty";
		}
	}

	void Service::setBuildHook(std::function<void(size_t, const std::string&)> hook) {
		data_->slots_.setBuildHook(hook);
	}

	void Service::setBuildNice(int nice) {
		data_->slots_.setBuildNice(nice);
	}

	void Service::setHashHook(std::function<void()> hook) {
		std::lock_guard<std::mutex> lock(data_->hashHookMutex_);
		data_->hashHook_ = hook;
		data_->hashHookSet_ = static_cast<bool>(hook);
	}

	void Service::setKeepAliveTimeout(int seconds) {
		data_->server_.set_keep_alive_timeout(seconds);
	}

	size_t Service::waitingSeedRequests() const {
		return data_->slots_.waiting();
	}

	unsigned long Service::acceptFailures() const {
		return data_->server_.accept_failures();
	}

	int Service::getDefaultBuildNice() {
		return SeedSlots::defaultBuildNice();
	}

	bool Service::buildNiceSupported() {
		return SeedSlots::buildNiceSupported();
	}

	bool Service::allowCors(const char* method, const httplib::Request& req, httplib::Response& res) {
		if (req.has_header(HEADER_ORIGIN) && req.get_header_value(HEADER_ORIGIN) == data_->origin_) {
			res.set_header("Access-Control-Allow-Origin", data_->origin_);
			res.set_header("Access-Control-Allow-Methods", method);
			res.set_header("Access-Control-Allow-Headers", HEADER_ACCEPT ", " HEADER_CONTENT ", " HEADER_RANDOMX_SEED ", " HEADER_RANDOMX_ALGORITHM);
			res.set_header("Access-Control-Expose-Headers", HEADER_RANDOMX_ALGORITHM);
			res.set_header("Access-Control-Max-Age", "120");
			return true;
		}
		return false;
	}

	int Service::getAutoFlags() {
		return ServicePrivate::AutoFlags;
	}

	int Service::getMachineThreads() {
		return std::thread::hardware_concurrency();
	}

	size_t Service::getDefaultSeedSlots() {
		return ServicePrivate::DefaultSeedSlots;
	}

	bool readRequestBody(const httplib::Request& req, httplib::Response& res, std::vector<char>& body) {
		if (!req.has_header(HEADER_CONTENT)) {
			res.status = 415;
			return false;
		}
		const auto ct = req.get_header_value(HEADER_CONTENT);
		const auto& input = req.body;
		if (ct == HEX_FORMAT) {
			body.resize(input.size() / 2);
			if (!hex2bin(input.data(), input.size(), body.data())) {
				res.status = 400;
				return false;
			}
			return true;
		}
		if (ct == BINARY_FORMAT) {
			// assign, not memcpy: an empty body has no data() to copy to,
			// and memcpy to a null pointer is undefined even for 0 bytes.
			body.assign(input.begin(), input.end());
			return true;
		}
		res.status = 415;
		return false;
	}

	bool readRequestBatch(const httplib::Request& req, httplib::Response& res, std::vector<std::vector<char>>& batch) {
		if (!req.has_header(HEADER_CONTENT)) {
			res.status = 415;
			return false;
		}
		const auto ct = req.get_header_value(HEADER_CONTENT);
		const auto& input = req.body;
		size_t pos = 0;
		if (ct == HEX_FORMAT_BATCH) {
			while (pos < input.size()) {
				std::vector<char> body;
				auto space = input.find(' ', pos);
				if (space == std::string::npos) {
					space = input.size();
				}
				auto segmentSize = space - pos;
				body.resize(segmentSize / 2);
				if (!hex2bin(input.data() + pos, segmentSize, body.data())) {
					res.status = 400;
					return false;
				}
				batch.push_back(body);
				pos = space + 1;
			}
		}
		else if (ct == BINARY_FORMAT_BATCH) {
			while (pos < input.size()) {
				std::vector<char> body;
				int segmentSize = input[pos];
				if (segmentSize < 0) {
					res.status = 400;
					return false;
				}
				pos++;
				if (pos + segmentSize > input.size()) {
					res.status = 400;
					return false;
				}
				// A zero-length entry is valid; see readRequestBody.
				body.assign(input.data() + pos, input.data() + pos + segmentSize);
				batch.push_back(body);
				pos += segmentSize;
			}
		}
		else {
			res.status = 415;
			return false;
		}
		if (batch.empty()) {
			res.status = 400;
			return false;
		}
		if (batch.size() > SERVICE_MAX_BATCH_SIZE) {
			res.status = 413;
			return false;
		}
		return true;
	}

	// The RandomX-Seed header of a /hash or /batch request, lowercased, if
	// there is one. Without it the request uses the most recently activated
	// seed.
	static bool readSeedHeader(const httplib::Request& req, std::string& seedHex) {
		if (!req.has_header(HEADER_RANDOMX_SEED)) {
			return false;
		}
		seedHex = req.get_header_value(HEADER_RANDOMX_SEED);
		for (char& c : seedHex) {
			c = (char)std::tolower((unsigned char)c);
		}
		return true;
	}

	randomx_vm* Service::bindWorkerToSlot(ServiceWorker& worker, int algorithm, int slot, uint64_t generation) const {
		randomx_vm* vm = worker.vms_[algorithm];
		if (worker.vmSlot_[algorithm] == slot && worker.vmGeneration_[algorithm] == generation) {
			return vm;
		}
		if (data_->slots_.fullMemory()) {
			randomx_vm_set_dataset(vm, data_->slots_.dataset(slot));
		} else {
			randomx_vm_set_cache(vm, data_->slots_.cache(slot));
		}
		worker.vmSlot_[algorithm] = slot;
		worker.vmGeneration_[algorithm] = generation;
		return vm;
	}

	// Picks the RandomX variant for a /hash or /batch request: the
	// RandomX-Algorithm header if present, the service default otherwise.
	// Responds 400 and returns -1 for a variant this service doesn't know,
	// so a client asking for something else never gets a hash of the wrong
	// kind back. The chosen variant is echoed in the response header.
	static int resolveAlgorithm(const httplib::Request& req, httplib::Response& res, int defaultAlgorithm) {
		int algorithm = defaultAlgorithm;
		if (req.has_header(HEADER_RANDOMX_ALGORITHM)) {
			algorithm = Service::parseAlgorithm(req.get_header_value(HEADER_RANDOMX_ALGORITHM));
			if (algorithm < 0) {
				res.status = 400;
				return -1;
			}
		}
		res.set_header(HEADER_RANDOMX_ALGORITHM, Service::algorithmName(algorithm));
		return algorithm;
	}

	// Text from a request as it goes into the access log, between double
	// quotes: every byte that could end the quoted field or the line is
	// written as \xHH (control characters, bytes above 0x7e, the double
	// quote and the backslash). The path is logged percent-decoded, so a
	// "%0d%0a" in a request target used to start a log line of the client's
	// choosing, and a double quote in a Referer to end its field.
	static std::string logQuoted(const std::string& text) {
		static const char* digits = "0123456789abcdef";
		std::string out;
		out.reserve(text.size());
		for (unsigned char c : text) {
			if (c < 0x20 || c > 0x7e || c == '"' || c == '\\') {
				out += "\\x";
				out += digits[c >> 4];
				out += digits[c & 15];
			}
			else {
				out += (char)c;
			}
		}
		return out;
	}

	void Service::enableLog() {
		data_->server_.set_logger([](const httplib::Request& req, const httplib::Response& res) {
			// Responses are written by several I/O threads: build the line
			// first and write it in one go.
			std::ostringstream line;
			line << req.remote_addr << " \"" << req.method << " " << logQuoted(req.path) << "\"" << " " << res.status << " " << res.body.size() << " ";
			if (req.has_header(HEADER_REFERER)) {
				line << "\"" << logQuoted(req.get_header_value(HEADER_REFERER)) << "\"";
			}
			else {
				line << "\"-\"";
			}
			line << "\n";
			static std::mutex logMutex;
			std::lock_guard<std::mutex> lock(logMutex);
			std::cout << line.str() << std::flush;
		});
	}

	inline void outputContentType(bool outputHex, httplib::Response& res) {
		res.set_header(HEADER_CONTENT, outputHex ? HEX_FORMAT : BINARY_FORMAT);
	}

	template<bool separator>
	void outputSingleHash(bool outputHex, const RandomxHash& hash, httplib::Response& res) {
		if (outputHex) {
			res.body += bin2hex(hash.data(), hash.size());
			if (separator) {
				res.body += ' ';
			}
		}
		else {
			if (separator) {
				res.body += (char)(hash.size() & 0xff);
			}
			res.body += std::string(hash.data(), hash.size());
		}
	}

	bool getOutputFormat(const httplib::Request& req, const char* binary) {
		bool outputHex = true;
		size_t accepts;
		if (accepts = req.get_header_value_count(HEADER_ACCEPT)) {
			for (size_t i = 0; i < accepts; ++i) {
				if (req.get_header_value(HEADER_ACCEPT, i) == binary) {
					outputHex = false;
					break;
				}
			}
		}
		return outputHex;
	}

	void outputBody(const httplib::Request& req, httplib::Response& res, RandomxHash& hash) {
		bool outputHex = getOutputFormat(req, BINARY_FORMAT);
		outputContentType(outputHex, res);
		outputSingleHash<false>(outputHex, hash, res);
	}

	void outputBody(const httplib::Request& req, httplib::Response& res, std::vector<RandomxHash>& batch) {
		bool outputHex = getOutputFormat(req, BINARY_FORMAT_BATCH);
		outputContentType(outputHex, res);
		for (const auto& hash : batch) {
			outputSingleHash<true>(outputHex, hash, res);
		}
	}

	// A /hash or /batch request waiting for a hash worker, or running on
	// one. The request and response belong to the deferred exchange, which
	// stays alive until done() has been called or dropped (dropping it
	// closes the connection unanswered).
	struct HashJob {
		const httplib::Request* req = nullptr;
		httplib::Response* res = nullptr;
		std::function<void()> done;
		std::chrono::steady_clock::time_point received = std::chrono::steady_clock::now();
		int algorithm = 0;
		bool hasSeed = false;
		bool isBatch = false;
		std::string seedHex;
		std::vector<char> input;
		std::vector<std::vector<char>> batch;
	};

	// A queued request whose client has gone away is not computed: a client
	// that timed out (go-xmr-lib gives up after 10 s) would otherwise leave
	// its work in the queue, and every later request would wait behind
	// hashes nobody reads. Only requests at least this old are dropped, so
	// a client that closes its sending side right after a request it does
	// read is still answered when its request is served promptly.
	static const std::chrono::milliseconds kAbandonAfter(1000);
	// A /batch checks again after every this many inputs.
	static const size_t kAbandonCheckInterval = 16;

	static bool abandoned(const HashJob& job) {
		return std::chrono::steady_clock::now() - job.received >= kAbandonAfter && job.res->client_gone();
	}

	// Holds a pin on a slot for the duration of one computation.
	class PinGuard {
	public:
		PinGuard(SeedSlots& slots, const SeedSlots::Pin& pin) : slots_(slots), pin_(pin) {}
		~PinGuard() { slots_.release(pin_); }
		PinGuard(const PinGuard&) = delete;
		PinGuard& operator=(const PinGuard&) = delete;
	private:
		SeedSlots& slots_;
		SeedSlots::Pin pin_;
	};

	// Runs on a hash worker: computes a /hash or /batch request and hands
	// the response back to the server, or drops it if its client is gone.
	void Service::computeHashJob(ServiceWorker& w, HashJob& job) {
		httplib::Response& out = *job.res;
		if (abandoned(job)) {
			// Dropping the deferred response closes the connection.
			data_->abandoned_.fetch_add(1);
			job.done = nullptr;
			return;
		}
		if (data_->hashHookSet_.load()) {
			std::function<void()> hook;
			{
				std::lock_guard<std::mutex> lock(data_->hashHookMutex_);
				hook = data_->hashHook_;
			}
			if (hook) {
				hook();
			}
		}
		SeedSlots::Pin pin;
		if (!data_->slots_.acquire(job.hasSeed ? &job.seedHex : nullptr, pin)) {
			out.status = 422;
			job.done();
			return;
		}
		if (!job.isBatch) {
			RandomxHash hash;
			{
				PinGuard guard(data_->slots_, pin);
				randomx_vm* vm = bindWorkerToSlot(w, job.algorithm, pin.slot, pin.generation);
				randomx_calculate_hash(vm, job.input.data(), job.input.size(), hash.data());
			}
			data_->hashes_.fetch_add(1);
			out.status = 200;
			outputBody(*job.req, out, hash);
			job.done();
			return;
		}
		const auto& batch = job.batch;
		std::vector<RandomxHash> hashes;
		hashes.resize(batch.size());
		// The hashes finished, also of a batch dropped part way: they were
		// calculated, and count in GET /info.
		size_t computed = batch.size();
		{
			PinGuard guard(data_->slots_, pin);
			randomx_vm* vm = bindWorkerToSlot(w, job.algorithm, pin.slot, pin.generation);
			randomx_calculate_hash_first(vm, batch[0].data(), batch[0].size());
			for (size_t i = 1; i < batch.size(); ++i) {
				if (i % kAbandonCheckInterval == 0 && abandoned(job)) {
					// Hashes 0 to i - 2 are done; hash i - 1 was only started.
					computed = i - 1;
					break;
				}
				randomx_calculate_hash_next(vm, batch[i].data(), batch[i].size(), hashes[i - 1].data());
			}
			if (computed == batch.size()) {
				randomx_calculate_hash_last(vm, hashes.back().data());
			}
		}
		data_->hashes_.fetch_add(computed);
		if (computed < batch.size()) {
			data_->abandoned_.fetch_add(1);
			job.done = nullptr;
			return;
		}
		out.status = 200;
		outputBody(*job.req, out, hashes);
		job.done();
	}

	Service::Service(size_t threads, int flags, size_t seedSlots, int defaultAlgorithm) :
		data_(new ServicePrivate(threads == 0 ? 1 : threads, flags, seedSlots == 0 ? ServicePrivate::DefaultSeedSlots : seedSlots,
			defaultAlgorithm == AlgorithmRx2 ? AlgorithmRx2 : AlgorithmRx0))
	{
		// Every worker's virtual machines are created here, before the
		// service listens: a failure stops the service at startup.
		data_->pool_.reset(new ThreadPool(*this, data_->threads_));
		data_->slots_.start();
		data_->server_.set_error_logger([](const std::string& message) {
			logLine("http: " + message);
		});

		auto options = [this](const httplib::Request& req, httplib::Response& res) {
			if (!allowCors("POST", req, res)) {
				res.status = 403;
			}
			else {
				res.status = 204;
			}
		};

		// Validation that does not need a hash worker happens on the I/O
		// thread, so a request that cannot be served (no seed yet, unknown
		// seed or algorithm, bad body) never waits behind queued hashes.
		auto startHash = [this](const httplib::Request& req, httplib::Response& res) -> bool {
			allowCors("POST", req, res);
			// No seed was ever built: 403 (the client should POST /seed
			// first), also while the first build is under way.
			if (!data_->slots_.initialized()) {
				res.status = 403;
				return false;
			}
			return true;
		};
		auto prepareHash = [this](const httplib::Request& req, httplib::Response& res, HashJob& job) -> bool {
			job.algorithm = resolveAlgorithm(req, res, data_->defaultAlgorithm_);
			if (job.algorithm < 0) {
				return false;
			}
			job.hasSeed = readSeedHeader(req, job.seedHex);
			job.req = &req;
			job.res = &res;
			return true;
		};
		// A request whose seed is resident goes to the hash workers. Any
		// other is a 422 at once, also while its seed is being built or
		// queued for a build (and, without a RandomX-Seed header, while the
		// most recently activated slot is rebuilt): a hash never waits for a
		// build. The client sends the seed with POST /seed, which joins the
		// build and is answered when it is done, and retries; go-xmr-lib
		// does that by itself, within its 10 s bound for /hash.
		auto dispatch = [this](httplib::Response& res, const std::shared_ptr<HashJob>& job) {
			if (!data_->slots_.isResident(job->hasSeed ? &job->seedHex : nullptr)) {
				res.status = 422;
				return;
			}
			job->done = res.defer();
			// The worker checks the seed again: its slot may be rebuilt
			// before the job runs.
			data_->pool_->submit([this, job](ServiceWorker& w) { computeHashJob(w, *job); });
		};
		data_->server_
			.Get("/info", [this](const httplib::Request& req, httplib::Response& res) {
				allowCors("GET", req, res);
				SeedSlots::Snapshot snap = data_->slots_.snapshot();
				std::stringstream info;
				info << "{\n";
				info << "	\"randomx_service\": \"v" RANDOMX_SERVICE_VERSION "\",\n";
				info << "	\"build\": \"" << buildId() << "\",\n";
				info << "	\"randomx\": \"" << randomxVersion() << "\",\n";
				// "algorithm" is the variant used when a request doesn't
				// name one; "algorithms" is everything a request may ask
				// for with the RandomX-Algorithm header. Clients that
				// predate rx/2 only read the former.
				info << "	\"algorithm\": \"" << algorithmName(data_->defaultAlgorithm_) << "\",\n";
				info << "	\"algorithms\": [\"rx/0\", \"rx/2\"],\n";
				info << "	\"threads\": " << data_->threads_ << ",\n";
				// "light" is cache-only: every hash computes dataset items
				// on the fly, several times slower than "full-memory".
				info << "	\"mode\": \"" << (data_->slots_.fullMemory() ? "full-memory" : "light") << "\",\n";
				info << "	\"flags\": " << (int)data_->slots_.flags() << ",\n";
				// Backward-compatible: "seed" keeps reporting a single hex
				// string (the most-recently-activated slot's seed) or null,
				// exactly like the pre-multi-slot wire format. A slot being
				// rebuilt right now is reported as null.
				info << "	\"seed\": ";
				if (snap.hasCurrent) {
					info << "\"" << snap.currentSeed << "\"";
				}
				else {
					info << "null";
				}
				// Every seed that can be hashed with right now, most
				// recently used first.
				info << ",\n	\"seeds\": [";
				for (size_t i = 0; i < snap.seeds.size(); ++i) {
					if (i > 0) {
						info << ", ";
					}
					info << "\"" << snap.seeds[i] << "\"";
				}
				info << "],\n";
				info << "	\"seed_slots\": " << snap.slots.size() << ",\n";
				// Every slot: "ready" (hashes with its seed are served),
				// "building" (its seed is being built, and hashes with it are
				// a 422 until the build is done, or a 403 while no seed has
				// been built yet; the seed it held before is gone, so hashes
				// with that one are a 422 too) or "empty".
				info << "	\"slots\": [";
				for (size_t i = 0; i < snap.slots.size(); ++i) {
					const SeedSlots::SlotInfo& slot = snap.slots[i];
					info << (i > 0 ? ",\n" : "\n") << "		{\"slot\": " << i << ", \"state\": \"" << slotStateName(slot.state)
						<< "\", \"seed\": ";
					if (slot.state == SeedSlots::State::Empty) {
						info << "null}";
					}
					else {
						info << "\"" << slot.seedHex << "\"}";
					}
				}
				info << "\n	],\n";
				// Completed slot builds since startup, and how long the
				// last one took.
				info << "	\"builds\": " << snap.builds << ",\n";
				info << "	\"last_build_ms\": " << snap.lastBuildMs << ",\n";
				// Hash requests waiting for a hash worker right now.
				info << "	\"queued_hashes\": " << data_->pool_->queued() << ",\n";
				// Hash requests dropped unanswered because their client had
				// gone away before they were computed (a /batch: before it
				// was computed to the end; the hashes it had done count in
				// "hashes").
				info << "	\"abandoned_requests\": " << data_->abandoned_.load() << ",\n";
				// "hashes" stays last: clients match "hashes": N followed
				// by a newline.
				info << "	\"hashes\": " << data_->hashes_.load() << "\n";
				info << "}\n";
				res.set_content(info.str(), "application/json");
			})
			.Post("/seed", [this](const httplib::Request& req, httplib::Response& res) {
				allowCors("POST", req, res);
				std::vector<char> body;
				if (!readRequestBody(req, res, body)) {
					return;
				}
				if (body.size() > SERVICE_MAX_SEED_SIZE) {
					res.status = 413;
					return;
				}
				httplib::Response* out = &res;
				SeedSlots* slots = &data_->slots_;
				// A seed that is not resident is built by the slot builder;
				// this request is answered when that build is done (or
				// joins a build of the same seed already queued or
				// running). No thread waits for it.
				auto result = data_->slots_.seed(std::string(body.data(), body.size()), [out, slots](uint64_t waiter) -> SeedSlots::SeedCallback {
					std::function<void()> done = out->defer();
					// A build can take longer than a client waits (go-xmr-lib
					// 1.1.0 gives up after 10 s and sends the seed again
					// with its next call): the connection of a client that
					// has gone is closed then, not when the build is done,
					// and the request is dropped from the build's waiters,
					// so that clients that keep coming and going hold
					// neither descriptors nor memory until it is done. The
					// build itself goes on.
					out->close_when_client_gone([slots, waiter]() { slots->cancelWaiter(waiter); });
					return [out, done](bool ok) {
						out->status = ok ? 204 : 500;
						done();
					};
				});
				if (result == SeedSlots::SeedResult::Resident) {
					res.status = 204;
				}
			})
			.Post("/hash", [startHash, prepareHash, dispatch](const httplib::Request& req, httplib::Response& res) {
				if (!startHash(req, res)) {
					return;
				}
				std::shared_ptr<HashJob> job = std::make_shared<HashJob>();
				if (!readRequestBody(req, res, job->input) || !prepareHash(req, res, *job)) {
					return;
				}
				dispatch(res, job);
			})
			.Post("/batch", [startHash, prepareHash, dispatch](const httplib::Request& req, httplib::Response& res) {
				if (!startHash(req, res)) {
					return;
				}
				std::shared_ptr<HashJob> job = std::make_shared<HashJob>();
				job->isBatch = true;
				if (!readRequestBatch(req, res, job->batch) || !prepareHash(req, res, *job)) {
					return;
				}
				dispatch(res, job);
			})
			.Options("/seed", options)
			.Options("/hash", options)
			.Options("/batch", options);
	}
}
