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

// A GET, HEAD, OPTIONS or DELETE that comes with a body is a 400 and the
// connection is closed, and the framing headers (Content-Length and
// Transfer-Encoding) are checked for every method. The parser used to read
// a body only for POST, PUT and PATCH: the body of any other request was
// left unread and parsed as the next request on the connection. Behind a
// proxy that frames that request by its Content-Length, whatever the body
// holds is a request smuggled past the proxy: here a POST /seed that builds
// a seed. A GET with "Content-Length: 0" is still served, and the
// connection stays open.

#include "test_support.h"

#include <iostream>
#include <string>

using namespace testsupport;

namespace {

	int port = 0;

	const std::string kSmuggled = "GET /info HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";

	long long counter(const std::string& name) {
		Response res = oneShot(port, httpGet("/info", false), 30);
		size_t p = res.body.find("\"" + name + "\": ");
		if (res.status != 200 || p == std::string::npos) {
			check(false, "/info has " + name + ": " + res.body);
			return -1;
		}
		return atoll(res.body.c_str() + p + name.size() + 4);
	}

	// Sends request on a fresh keep-alive connection: it must be answered
	// with a 400, and nothing else may be answered on that connection,
	// which the server closes.
	void expectRefused(const std::string& request, const std::string& what) {
		RawConn conn;
		check(conn.open(port, 5), what + ": connect");
		Response first = conn.request(request);
		check(first.status == 400, what + ": status " + std::to_string(first.status) + ", want 400");
		Response second = conn.read();
		check(second.status == -1, what + ": the request in its body was served too, status " +
			std::to_string(second.status));
		check(conn.peerClosed(2000), what + ": the connection is closed after the 400");
	}

	std::string withLength(const std::string& requestLine, const std::string& body) {
		return requestLine + "\r\nHost: 127.0.0.1\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
	}

	void bodiesOfMethodsWithoutOne() {
		expectRefused(withLength("GET /info HTTP/1.1", kSmuggled), "GET with a Content-Length body");
		expectRefused(withLength("HEAD /info HTTP/1.1", kSmuggled), "HEAD with a Content-Length body");
		expectRefused(withLength("OPTIONS /hash HTTP/1.1", kSmuggled), "OPTIONS with a Content-Length body");
		expectRefused(withLength("DELETE /info HTTP/1.1", kSmuggled), "DELETE with a Content-Length body");
		expectRefused("GET /info HTTP/1.1\r\nHost: 127.0.0.1\r\nTransfer-Encoding: chunked\r\n\r\n"
			"0\r\n\r\n" + kSmuggled, "GET with a chunked body");
		// c829c5c made Transfer-Encoding with Content-Length a 400 for a POST
		// only.
		{
			const std::string body = "0\r\n\r\n" + kSmuggled;
			expectRefused("GET /info HTTP/1.1\r\nHost: 127.0.0.1\r\nTransfer-Encoding: chunked\r\nContent-Length: " +
				std::to_string(body.size()) + "\r\n\r\n" + body, "GET with Transfer-Encoding and Content-Length");
		}
		// Malformed framing headers are a 400 whatever the method.
		expectRefused("GET /info HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: abc\r\n\r\n" + kSmuggled,
			"GET with Content-Length 'abc'");
		expectRefused("GET /info HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 0\r\nContent-Length: 39\r\n\r\n" + kSmuggled,
			"GET with two different Content-Length headers");
		expectRefused("GET /info HTTP/1.1\r\nHost: 127.0.0.1\r\nTransfer-Encoding: gzip\r\n\r\n" + kSmuggled,
			"GET with Transfer-Encoding gzip");
	}

	// The side effect a smuggled request can have: a POST /seed in the
	// body of a GET built a seed.
	void seedSmuggledInGetBody() {
		const std::string seedHexB = toHex(kKeyB);
		long long buildsBefore = counter("builds");
		const std::string body = kKeyB;
		const std::string smuggled = "POST /seed HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n"
			"Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
		expectRefused(withLength("GET /info HTTP/1.1", smuggled), "GET carrying a POST /seed");
		Response info = oneShot(port, httpGet("/info", false), 30);
		check(info.status == 200 && info.body.find(seedHexB) == std::string::npos,
			"seed B was built from a POST /seed in the body of a GET: " + info.body);
		check(counter("builds") == buildsBefore, "a build ran for the POST /seed in the body of a GET");
	}

	// Requests without a body are served as before: with "Content-Length: 0"
	// as well, on a connection that stays open.
	void requestsWithoutBody() {
		RawConn conn;
		check(conn.open(port, 30), "connect for requests without a body");
		Response info = conn.request("GET /info HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 0\r\n\r\n");
		check(info.status == 200, "GET with Content-Length 0: status " + std::to_string(info.status));
		Response options = conn.request("OPTIONS /hash HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
		check(options.status == 403, "OPTIONS without a body (no allowed origin): status " + std::to_string(options.status) +
			", want 403");
		Response hash = conn.request(hashRequest(kKeyA));
		check(hash.status == 200 && hash.body == kHashA, "hash on the same connection: status " + std::to_string(hash.status));
	}

}

int main() {
	startWatchdog(120, "request_smuggling");
	Server server(1, lightFlags(), 2);
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	port = server.port();
	check(oneShot(port, seedRequest(kKeyA)).status == 204, "POST /seed A");

	bodiesOfMethodsWithoutOne();
	seedSmuggledInGetBody();
	requestsWithoutBody();

	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
