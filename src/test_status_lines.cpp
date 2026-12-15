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

// Every status the service sends goes out with its own reason phrase. A
// 411 used to be sent as "411 Internal Server Error": the reason phrases
// fell back to that one for any status they did not list. The statuses the
// service can be made to send are checked on the wire; the others the HTTP
// layer knows are checked directly.

#include "test_support.h"
#include "httplib.h"

#include <iostream>
#include <stdexcept>
#include <string>

using namespace testsupport;

namespace {

	int port = 0;

	const char* const kKeyFail = "test key 009";

	std::string statusLine(const Response& res) {
		return res.headers.substr(0, res.headers.find("\r\n"));
	}

	void expectLine(const std::string& request, const std::string& want, const std::string& what) {
		Response res = oneShot(port, request, 60);
		check(statusLine(res) == want, what + ": status line \"" + statusLine(res) + "\", want \"" + want + "\"");
	}

	std::string postWithoutType(const std::string& path) {
		return "POST " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nRandomX-Seed: " + toHex(kKeyA) +
			"\r\nContent-Length: 3\r\nConnection: close\r\n\r\nabc";
	}

}

int main() {
	startWatchdog(120, "status_lines");
	Server server(1, lightFlags(), 2);
	server.service().setBuildHook([](size_t, const std::string& seedHex) {
		if (seedHex == toHex(kKeyFail)) {
			throw std::runtime_error("build failed on purpose");
		}
	});
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	port = server.port();

	expectLine(hashRequest(kKeyA), "HTTP/1.1 403 Forbidden", "hash before any seed");
	expectLine(seedRequest(kKeyA), "HTTP/1.1 204 No Content", "POST /seed");
	expectLine(httpGet("/info", false), "HTTP/1.1 200 OK", "GET /info");
	expectLine("BREW /pot HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", "HTTP/1.1 400 Bad Request", "unknown method");
	expectLine(httpGet("/nothing-here", false), "HTTP/1.1 404 Not Found", "unknown path");
	expectLine("POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nRandomX-Seed: " + toHex(kKeyA) + "\r\n\r\n",
		"HTTP/1.1 411 Length Required", "POST without a length");
	expectLine("POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\nContent-Length: 30000\r\n\r\n",
		"HTTP/1.1 413 Payload Too Large", "body over the limit");
	expectLine(httpGet("/" + std::string(1000, 'a'), false), "HTTP/1.1 414 URI Too Long", "URI over the limit");
	expectLine(postWithoutType("/hash"), "HTTP/1.1 415 Unsupported Media Type", "hash without a Content-Type");
	expectLine(hashRequest(kKeyB), "HTTP/1.1 422 Unprocessable Entity", "hash with a seed that is not held");
	expectLine("GET /info HTTP/1.1\r\nHost: 127.0.0.1\r\nX-A: " + std::string(8000, 'a') + "\r\nX-B: " + std::string(8000, 'b') +
		"\r\nX-C: " + std::string(1000, 'c') + "\r\n\r\n", "HTTP/1.1 431 Request Header Fields Too Large", "headers over the limit");
	expectLine(seedRequest(kKeyFail), "HTTP/1.1 500 Internal Server Error", "POST /seed whose build fails");

	// Known to the HTTP layer, not sent by the service today.
	check(std::string(httplib::detail::status_message(405)) == "Method Not Allowed", "reason phrase of 405");
	check(std::string(httplib::detail::status_message(503)) == "Service Unavailable", "reason phrase of 503");
	// A status without a known reason phrase gets none, not a wrong one.
	check(std::string(httplib::detail::status_message(599)).empty(), "no reason phrase for an unknown status");

	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
