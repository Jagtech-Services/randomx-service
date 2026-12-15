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

#include "thread_pool.h"
#include "service_worker.h"
#include "log.h"
#include <exception>

namespace randomx {

	ThreadPool::ThreadPool(const Service& svc, size_t workers) :
		shutdown_(false)
	{
		if (workers == 0) {
			workers = 1;
		}
		workers_.reserve(workers);
		for (size_t i = 0; i < workers; ++i) {
			workers_.push_back(std::unique_ptr<ServiceWorker>(new ServiceWorker(svc, (unsigned)i)));
		}
		threads_.reserve(workers);
		try {
			for (size_t i = 0; i < workers; ++i) {
				threads_.push_back(std::thread(&ThreadPool::run, this, std::ref(*workers_[i])));
			}
		}
		catch (...) {
			shutdown();
			throw;
		}
	}

	ThreadPool::~ThreadPool() {
		shutdown();
	}

	void ThreadPool::submit(Job job) {
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (!shutdown_) {
				jobs_.push_back(std::move(job));
				job = nullptr;
			}
		}
		if (job) {
			// Shutting down: the job is dropped here, outside the lock.
			// A deferred response it held is closed with its connection.
			job = nullptr;
			return;
		}
		cond_.notify_one();
	}

	size_t ThreadPool::queued() {
		std::lock_guard<std::mutex> lock(mutex_);
		return jobs_.size();
	}

	void ThreadPool::shutdown() {
		{
			std::lock_guard<std::mutex> lock(mutex_);
			shutdown_ = true;
		}
		cond_.notify_all();
		for (auto& thread : threads_) {
			if (thread.joinable()) {
				thread.join();
			}
		}
		threads_.clear();
	}

	void ThreadPool::run(ServiceWorker& worker) {
		for (;;) {
			Job job;
			{
				std::unique_lock<std::mutex> lock(mutex_);
				cond_.wait(lock, [&] { return shutdown_ || !jobs_.empty(); });
				if (jobs_.empty()) {
					return;
				}
				job = std::move(jobs_.front());
				jobs_.pop_front();
			}
			try {
				job(worker);
			}
			catch (const std::exception& e) {
				// Jobs answer their own errors; this only keeps a bug from
				// killing the worker thread (and the process with it).
				logLine(std::string("hash worker ") + std::to_string(worker.id_) + ": " + e.what());
			}
			catch (...) {
				logLine("hash worker " + std::to_string(worker.id_) + ": unknown exception");
			}
		}
	}

}
