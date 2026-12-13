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

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace randomx {

	class Service;
	struct ServiceWorker;

	// The hash pool: -threads workers, each with its own virtual machines.
	// /hash and /batch requests are queued here (first in, first out) by
	// the HTTP I/O threads; a worker takes one, computes it and hands the
	// response back. Connections are never tied to a worker, so the number
	// of open (keep-alive) connections does not depend on -threads.
	class ThreadPool {
	public:
		typedef std::function<void(ServiceWorker&)> Job;

		// Creates every worker's virtual machines first, so a failure
		// throws before any thread is started.
		ThreadPool(const Service& svc, size_t workers);
		// Runs the jobs still queued, then joins the workers.
		~ThreadPool();

		ThreadPool(const ThreadPool&) = delete;
		ThreadPool& operator=(const ThreadPool&) = delete;

		void submit(Job job);
		void shutdown();

		size_t size() const { return workers_.size(); }
		// Jobs waiting for a worker.
		size_t queued();

	private:
		void run(ServiceWorker& worker);

		std::vector<std::unique_ptr<ServiceWorker>> workers_;
		std::vector<std::thread> threads_;
		std::deque<Job> jobs_;
		bool shutdown_;
		std::mutex mutex_;
		std::condition_variable cond_;
	};

}
