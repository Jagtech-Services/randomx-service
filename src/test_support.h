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

// Helpers shared by the service tests that drive the real HTTP server over
// raw sockets (POSIX only). A raw client is used instead of httplib::Client
// so a test controls exactly what goes over the wire and when a connection
// is reused.

#pragma once

#include "service.h"
#include "test_free_port.h"
#include "../RandomX/src/randomx.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace testsupport {

	const char* const kBin = "application/x.randomx+bin";
	const char* const kHex = "application/x.randomx+hex";

	// RandomX/src/tests/tests.cpp, test_a (v1).
	const char* const kKeyA = "test key 000";
	const char* const kKeyB = "test key 001";
	const char* const kInput = "sed do eiusmod tempor incididunt ut labore et dolore magna aliqua";
	const char* const kHashA = "c36d4ed4191e617309867ed66a443be4075014e2b061bcdaf9ce7b721d2b77a8";
	const char* const kHashB = "e9ff4503201c0c2cca26d285c93ae883f9b1d30c9eb240b820756f2d5a7905fc";

	inline std::atomic<int>& failures() {
		static std::atomic<int> count(0);
		return count;
	}

	inline void check(bool ok, const std::string& what) {
		if (!ok) {
			++failures();
			std::cerr << "FAIL: " << what << std::endl;
		}
	}

	inline long long millisSince(std::chrono::steady_clock::time_point start) {
		return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - start).count();
	}

	// The tests wait for what they can observe (a counter, a connection's
	// state, a test hook), never for a fixed time. Each wait still gives up
	// after this long, so that a defect fails the test instead of hanging
	// it; it is far above the time any of these waits takes (milliseconds,
	// seconds under a sanitizer on a busy machine).
	const long long kSafetyNetMs = 60000;

	// The service's own deadlines: a request must arrive within 5 s of its
	// first byte, an idle keep-alive connection is closed after 5 s, and a
	// response must be taken within 5 s. What a test wants "at once" it
	// wants before such a deadline, timed from before the action that
	// starts it: a service that waits for the deadline cannot pass then,
	// however fast the machine, and a correct one has seconds to spare.
	const long long kServiceDeadlineMs = 5000;

	// Waits until done() is true, looking every 5 ms, for at most limitMs.
	// Returns done().
	template <typename Done>
	bool waitUntil(Done done, long long limitMs = kSafetyNetMs) {
		auto start = std::chrono::steady_clock::now();
		while (!done()) {
			if (millisSince(start) >= limitMs) {
				return done();
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		return true;
	}

	// The open descriptors of this process.
	inline std::vector<int> openFds() {
		std::vector<int> fds;
		DIR* dir = opendir("/proc/self/fd");
		if (dir == nullptr && errno == ENOENT) {
			dir = opendir("/dev/fd");
		}
		if (dir == nullptr) {
			check(false, "cannot enumerate open descriptors: " + std::string(strerror(errno)));
			return fds;
		}
		int own = dirfd(dir);
		while (dirent* entry = readdir(dir)) {
			char* end = nullptr;
			long fd = strtol(entry->d_name, &end, 10);
			if (end != entry->d_name && *end == '\0' && fd != own) {
				fds.push_back((int)fd);
			}
		}
		closedir(dir);
		return fds;
	}

	// Count the service's sockets on this local port except the listener.
	// A client reset can make getpeername fail before the server cancels
	// the waiter and closes its descriptor. Count that socket until close.
	inline int serverConnections(int port) {
		int count = 0;
		for (int fd : openFds()) {
			sockaddr_in local;
			socklen_t len = sizeof(local);
			int listening = 0;
			socklen_t optLen = sizeof(listening);
			if (getsockname(fd, (sockaddr*)&local, &len) == 0 && local.sin_family == AF_INET &&
				ntohs(local.sin_port) == port && getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &listening, &optLen) == 0 &&
				listening == 0) {
				++count;
			}
		}
		return count;
	}

	// Waits until the server holds exactly want connections on port.
	inline bool waitServerConnections(int port, int want, int& last, long long limitMs = kSafetyNetMs) {
		return waitUntil([&] { last = serverConnections(port); return last == want; }, limitMs);
	}

	// The server's end of the connection whose client end is fd. The
	// service runs in this process, so that is one of its own sockets: the
	// one whose peer is fd's local address. -1 if there is none (yet).
	inline int serverEndOf(int fd) {
		sockaddr_in local;
		socklen_t len = sizeof(local);
		if (getsockname(fd, (sockaddr*)&local, &len) != 0) {
			return -1;
		}
		for (int other : openFds()) {
			sockaddr_in peer;
			socklen_t peerLen = sizeof(peer);
			if (other != fd && getpeername(other, (sockaddr*)&peer, &peerLen) == 0 && peer.sin_family == AF_INET &&
				peer.sin_port == local.sin_port && peer.sin_addr.s_addr == local.sin_addr.s_addr) {
				return other;
			}
		}
		return -1;
	}

#ifdef __linux__
	// A socket's TCP state (TCP_ESTABLISHED, TCP_CLOSE_WAIT, ...), -1 if it
	// cannot be read.
	inline int tcpState(int fd) {
		tcp_info info;
		socklen_t len = sizeof(info);
		if (getsockopt(fd, IPPROTO_TCP, TCP_INFO, &info, &len) != 0) {
			return -1;
		}
		return info.tcpi_state;
	}
#endif

	// Whether the peer of a connected socket has closed or reset the
	// connection (what has arrived before is not read). On Linux from the
	// socket's TCP state, which is exact also while unread data is queued;
	// elsewhere from poll.
	inline bool peerHasClosed(int fd) {
#ifdef __linux__
		return tcpState(fd) != TCP_ESTABLISHED;
#else
		pollfd p;
		p.fd = fd;
		p.events = POLLIN;
		p.revents = 0;
		return poll(&p, 1, 0) > 0 && (p.revents & (POLLHUP | POLLERR)) != 0;
#endif
	}

	inline std::string toHex(const std::string& s) {
		static const char* digits = "0123456789abcdef";
		std::string out;
		for (unsigned char c : s) {
			out += digits[c >> 4];
			out += digits[c & 15];
		}
		return out;
	}

	// Ends the process if the test hangs, so ctest reports a failure
	// instead of waiting for its own timeout.
	inline void startWatchdog(int seconds, const char* name) {
		std::thread([seconds, name] {
			std::this_thread::sleep_for(std::chrono::seconds(seconds));
			std::cerr << "FAIL: " << name << ": watchdog fired after " << seconds << " s" << std::endl;
			std::_Exit(3);
		}).detach();
	}

	// A loopback port that is free right now, chosen by the kernel.
	inline int freePort() {
		return testport::freePort();
	}

	inline std::string httpPost(const std::string& path, const std::string& body, const std::string& contentType,
		const std::vector<std::pair<std::string, std::string>>& headers = std::vector<std::pair<std::string, std::string>>(),
		bool keepAlive = true) {
		std::string r = "POST " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\n";
		if (!contentType.empty()) {
			r += "Content-Type: " + contentType + "\r\n";
		}
		for (const auto& h : headers) {
			r += h.first + ": " + h.second + "\r\n";
		}
		r += keepAlive ? "Connection: Keep-Alive\r\n" : "Connection: close\r\n";
		r += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
		return r;
	}

	inline std::string httpGet(const std::string& path, bool keepAlive = true) {
		return "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\n" +
			std::string(keepAlive ? "Connection: Keep-Alive\r\n" : "Connection: close\r\n") + "\r\n";
	}

	inline std::string hashRequest(const char* key, const std::string& input = kInput) {
		std::vector<std::pair<std::string, std::string>> headers;
		headers.push_back(std::make_pair(std::string("RandomX-Seed"), toHex(key)));
		return httpPost("/hash", input, kBin, headers);
	}

	inline std::string seedRequest(const char* key) {
		return httpPost("/seed", key, kBin);
	}

	struct Response {
		int status = -1;
		std::string headers;
		std::string body;
	};

	// A blocking client connection with a receive timeout.
	class RawConn {
	public:
		RawConn() : fd_(-1) {}
		~RawConn() { close(); }
		RawConn(const RawConn&) = delete;
		RawConn& operator=(const RawConn&) = delete;

		bool open(int port, int timeoutSec) {
			close();
			fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
			if (fd_ < 0) {
				return false;
			}
			sockaddr_in addr;
			memset(&addr, 0, sizeof(addr));
			addr.sin_family = AF_INET;
			addr.sin_port = htons((uint16_t)port);
			addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			if (!setReceiveTimeout(timeoutSec)) {
				close();
				return false;
			}
			timeval tv;
			tv.tv_sec = timeoutSec;
			tv.tv_usec = 0;
			setsockopt(fd_, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
			int one = 1;
			setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
			if (::connect(fd_, (sockaddr*)&addr, sizeof(addr)) != 0) {
				close();
				return false;
			}
			return true;
		}

		void close() {
			if (fd_ >= 0) {
				::close(fd_);
				fd_ = -1;
			}
			buf_.clear();
		}

		bool isOpen() const { return fd_ >= 0; }
		int fd() const { return fd_; }

		bool setReceiveTimeout(int seconds) {
			timeval tv = { seconds, 0 };
			return setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0;
		}

		bool send(const std::string& data) {
			size_t off = 0;
			while (off < data.size()) {
				ssize_t n = ::send(fd_, data.data() + off, data.size() - off, MSG_NOSIGNAL);
				if (n <= 0) {
					return false;
				}
				off += (size_t)n;
			}
			return true;
		}

		// Reads one response with a Content-Length body. status is -1 on
		// end of stream, timeout or garbage.
		Response read() {
			Response res;
			size_t end;
			while ((end = buf_.find("\r\n\r\n")) == std::string::npos) {
				if (!fill()) {
					return res;
				}
			}
			std::string head = buf_.substr(0, end + 4);
			buf_.erase(0, end + 4);
			if (head.compare(0, 9, "HTTP/1.1 ") != 0 && head.compare(0, 9, "HTTP/1.0 ") != 0) {
				return res;
			}
			size_t length = 0;
			size_t p = head.find("Content-Length: ");
			if (p != std::string::npos) {
				length = (size_t)strtoull(head.c_str() + p + 16, nullptr, 10);
			}
			while (buf_.size() < length) {
				if (!fill()) {
					return res;
				}
			}
			res.status = atoi(head.c_str() + 9);
			res.headers = head;
			res.body = buf_.substr(0, length);
			buf_.erase(0, length);
			return res;
		}

		// Sends data and reads the response. The response is read even if
		// sending failed: a server may answer and close before reading
		// all of an oversized request.
		Response request(const std::string& data) {
			send(data);
			return read();
		}

		// True once the server has closed the connection (end of stream
		// without data within timeoutMs). A server that closes with bytes of
		// ours still unread resets the connection instead, which counts too
		// (ECONNRESET, or EPIPE once the end of the stream had arrived).
		bool peerClosed(int timeoutMs = (int)kSafetyNetMs) {
			if (!buf_.empty()) {
				return false;
			}
			timeval tv;
			tv.tv_sec = timeoutMs / 1000;
			tv.tv_usec = (timeoutMs % 1000) * 1000;
			setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
			char c;
			ssize_t n = ::recv(fd_, &c, 1, 0);
			return n == 0 || (n < 0 && (errno == ECONNRESET || errno == EPIPE));
		}

	private:
		bool fill() {
			char tmp[16384];
			ssize_t n = ::recv(fd_, tmp, sizeof(tmp), 0);
			if (n <= 0) {
				return false;
			}
			buf_.append(tmp, (size_t)n);
			return true;
		}

		int fd_;
		std::string buf_;
	};

	// Whether the server closed the connection at once, not at one of its
	// deadlines: the stream ends (or is reset) before kServiceDeadlineMs
	// has passed since sent, taken before the request was sent.
	inline bool closedAtOnce(RawConn& conn, std::chrono::steady_clock::time_point sent) {
		return conn.peerClosed() && millisSince(sent) < kServiceDeadlineMs;
	}

	// Whether the server closed the connection right after the response
	// res to the request sent at sent: it said so (Connection: close), a
	// request sent after it is not answered, and the stream ends at once.
	// A server that kept the connection open would answer that request.
	inline bool closedAfter(RawConn& conn, const Response& res, std::chrono::steady_clock::time_point sent) {
		if (res.headers.find("Connection: close\r\n") == std::string::npos) {
			return false;
		}
		const std::string probe = "GET /info HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
		::send(conn.fd(), probe.data(), probe.size(), MSG_NOSIGNAL);
		return closedAtOnce(conn, sent);
	}

	// One request on a fresh connection.
	inline Response oneShot(int port, const std::string& data, int timeoutSec = 120) {
		RawConn conn;
		if (!conn.open(port, timeoutSec)) {
			return Response();
		}
		return conn.request(data);
	}

	// Light (cache-only) mode with JIT and hardware AES where available:
	// fast hashes without any dataset memory.
	inline int lightFlags() {
		return (int)randomx_get_flags();
	}

	// The hash of input with key, computed directly with the RandomX
	// library (light mode), to check seeds that have no published vector.
	inline std::string referenceHash(const std::string& key, const std::string& input) {
		randomx_flags flags = randomx_get_flags();
		randomx_cache* cache = randomx_alloc_cache(flags);
		if (cache == nullptr) {
			return std::string();
		}
		randomx_init_cache(cache, key.data(), key.size());
		randomx_vm* vm = randomx_create_vm(flags, cache, nullptr);
		std::string out;
		if (vm != nullptr) {
			char hash[RANDOMX_HASH_SIZE];
			randomx_calculate_hash(vm, input.data(), input.size(), hash);
			out = toHex(std::string(hash, sizeof(hash)));
			randomx_destroy_vm(vm);
		}
		randomx_release_cache(cache);
		return out;
	}

	// The service under test, serving on its own thread. Stopped and
	// destroyed (in that order) at the end of the test, so the shutdown
	// path runs under the sanitizers as well.
	class Server {
	public:
		Server(size_t threads, int flags, size_t slots) :
			port_(-1),
			svc_(new randomx::Service(threads, flags, slots, 0)),
			returned_(false)
		{
		}

		~Server() {
			stop();
			delete svc_;
		}

		Server(const Server&) = delete;
		Server& operator=(const Server&) = delete;

		randomx::Service& service() { return *svc_; }
		int port() const { return port_; }

		// Whether run() returned (the server stopped serving).
		bool returned() const { return returned_.load(); }

		// Serves on a free port; tries another one if binding fails (the
		// port may have been taken since it was chosen).
		bool start() {
			for (int attempt = 0; attempt < 5; ++attempt) {
				port_ = freePort();
				if (port_ <= 0) {
					continue;
				}
				returned_ = false;
				int port = port_;
				thread_ = std::thread([this, port] {
					if (!svc_->run("127.0.0.1", port)) {
						std::cerr << "run() returned false on port " << port << std::endl;
					}
					returned_ = true;
				});
				auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
				while (std::chrono::steady_clock::now() < deadline && !returned_.load()) {
					if (oneShot(port_, httpGet("/info", false), 5).status == 200) {
						return true;
					}
					std::this_thread::sleep_for(std::chrono::milliseconds(20));
				}
				if (!returned_.load()) {
					// Bound but not answering: give up.
					stop();
					return false;
				}
				// Could not bind: run() has returned; try another port.
				thread_.join();
			}
			return false;
		}

		void stop() {
			if (thread_.joinable()) {
				svc_->stop();
				thread_.join();
			}
		}

	private:
		int port_;
		randomx::Service* svc_;
		std::atomic<bool> returned_;
		std::thread thread_;
	};

}
