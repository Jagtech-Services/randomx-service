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

// Empty inputs are valid RandomX inputs. Check real HTTP responses against
// direct RandomX, then confirm the server remains responsive.

#include "test_support.h"

#include <cstring>
#include <iostream>
#include <string>

using namespace testsupport;

namespace {

	int port = 0;

	// The service still answers, and still hashes correctly.
	void expectAlive(const std::string& after) {
		Response info = oneShot(port, httpGet("/info", false), 30);
		check(info.status == 200, "GET /info after " + after + ": status " + std::to_string(info.status));
		Response hash = oneShot(port, hashRequest(kKeyA), 30);
		check(hash.status == 200 && hash.body == kHashA, "hash after " + after + ": status " + std::to_string(hash.status));
	}

	void expectStatus(const std::string& request, int want, const std::string& what) {
		Response res = oneShot(port, request, 30);
		check(res.status == want, what + ": status " + std::to_string(res.status) + ", want " + std::to_string(want));
		expectAlive(what);
	}

	std::string chunkedHead(const std::string& path = "/hash") {
		return "POST " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n"
			"RandomX-Seed: " + toHex(kKeyA) + "\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
	}

	std::string hexSize(size_t n) {
		static const char* digits = "0123456789abcdef";
		std::string out;
		do {
			out.insert(out.begin(), digits[n & 15]);
			n >>= 4;
		} while (n != 0);
		return out;
	}

	std::string chunk(const std::string& data) {
		return hexSize(data.size()) + "\r\n" + data + "\r\n";
	}

	std::string postWithLength(const std::string& length, const std::string& body) {
		return "POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n"
			"RandomX-Seed: " + toHex(kKeyA) + "\r\nContent-Length: " + length + "\r\nConnection: close\r\n\r\n" + body;
	}

	void chunkedBodies() {
		const std::string input = kInput;
		{
			Response res = oneShot(port, chunkedHead() + chunk(input.substr(0, 10)) + chunk(input.substr(10)) + "0\r\n\r\n", 30);
			check(res.status == 200 && res.body == kHashA, "chunked body: status " + std::to_string(res.status) + ", body " + res.body);
		}
		{
			Response res = oneShot(port, chunkedHead() + hexSize(input.size()) + ";name=value\r\n" + input + "\r\n0\r\n\r\n", 30);
			check(res.status == 200 && res.body == kHashA, "chunked body with an extension: status " + std::to_string(res.status));
		}
		expectStatus(chunkedHead() + "zz\r\nabc\r\n0\r\n\r\n", 400, "chunk size 'zz'");
		expectStatus(chunkedHead() + "\r\n", 400, "empty chunk size");
		expectStatus(chunkedHead() + "-1\r\n", 400, "chunk size '-1'");
		expectStatus(chunkedHead() + "12zz\r\n", 400, "chunk size '12zz'");
		expectStatus(chunkedHead() + "fffffffffffffffffffff\r\n", 400, "chunk size beyond 64 bits");
		expectStatus(chunkedHead() + "3\r\nabcX\r\n0\r\n\r\n", 400, "chunk without its CRLF");
		expectStatus(chunkedHead() + std::string(4096, '1') + "\r\n", 400, "overlong chunk-size line");
		expectStatus("POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n"
			"Transfer-Encoding: gzip\r\nConnection: close\r\n\r\nabc", 400, "unsupported transfer coding");
	}

	void contentLengths() {
		expectStatus(postWithLength("abc", "abc"), 400, "Content-Length 'abc'");
		expectStatus(postWithLength("-1", "abc"), 400, "Content-Length '-1'");
		expectStatus(postWithLength("3x", "abc"), 400, "Content-Length '3x'");
		expectStatus(postWithLength("99999999999999999999999", "abc"), 400, "Content-Length beyond 64 bits");
		{
			std::string request = "POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n"
				"Content-Length: 3\r\nContent-Length: 4\r\nConnection: close\r\n\r\nabcd";
			expectStatus(request, 400, "two different Content-Length headers");
		}
		expectStatus(postWithLength("30000", std::string(30000, 'x')), 413, "Content-Length 30000");
		Response res = oneShot(port, postWithLength(std::to_string(std::string(kInput).size()), kInput), 30);
		check(res.status == 200 && res.body == kHashA, "Content-Length body: status " + std::to_string(res.status));
	}

	Response postWithoutLength(const std::string& body) {
		RawConn conn;
		if (!conn.open(port, 30)) {
			return Response();
		}
		std::string request = "POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n"
			"RandomX-Seed: " + toHex(kKeyA) + "\r\nConnection: close\r\n\r\n" + body;
		conn.send(request);
		shutdown(conn.fd(), SHUT_WR);
		return conn.read();
	}

	void bodyLimits() {
		std::string chunks;
		for (int i = 0; i < 64; ++i) {
			chunks += chunk(std::string(1024, 'x'));
		}
		expectStatus(chunkedHead() + chunks + "0\r\n\r\n", 413, "chunked body of 64 KiB in 1 KiB chunks");
		expectStatus(chunkedHead() + chunk(std::string(30000, 'x')) + "0\r\n\r\n", 413, "one chunk of 30000 bytes");
		expectStatus(chunkedHead() + "ffffffff\r\n" + std::string(30000, 'x'), 413, "chunk declaring 4 GiB");
		{
			std::string body;
			for (int i = 0; i < 20; ++i) {
				body += chunk(std::string(1000, 'x'));
			}
			Response res = oneShot(port, chunkedHead() + body + "0\r\n\r\n", 30);
			check(res.status == 200 && res.body.size() == 64, "chunked body of exactly 20000 bytes: status " + std::to_string(res.status));
		}
		{
			Response res = postWithoutLength(std::string(30000, 'x'));
			check(res.status == 413, "body of 30000 bytes without Content-Length: status " + std::to_string(res.status));
			expectAlive("body of 30000 bytes without Content-Length");
		}
		{
			Response res = postWithoutLength(kInput);
			check(res.status == 200 && res.body == kHashA, "small body without Content-Length: status " + std::to_string(res.status));
		}
	}

	// Empty inputs are valid RandomX inputs. They used to reach memcpy with
	// a null destination, which aborts a build with UndefinedBehaviorSanitizer
	// (CI runs this test under it).
	void emptyInputs() {
		const std::string emptyHash = referenceHash(kKeyA, "");
		check(emptyHash.size() == 64, "reference hash of the empty input");
		std::vector<std::pair<std::string, std::string>> seed;
		seed.push_back(std::make_pair(std::string("RandomX-Seed"), toHex(kKeyA)));
		{
			Response res = oneShot(port, httpPost("/hash", "", kBin, seed, false), 30);
			check(res.status == 200 && res.body == emptyHash, "empty binary /hash body: status " + std::to_string(res.status) +
				", body " + res.body);
		}
		{
			Response res = oneShot(port, httpPost("/hash", "", kHex, seed, false), 30);
			check(res.status == 200 && res.body == emptyHash, "empty hex /hash body: status " + std::to_string(res.status));
		}
		{
			// One binary batch entry of length 0, then one of 3 bytes.
			std::string batch = std::string(1, '\0') + std::string(1, '\3') + "abc";
			Response res = oneShot(port, httpPost("/batch", batch, "application/x.randomx.batch+bin", seed, false), 30);
			check(res.status == 200 && res.body == emptyHash + " " + referenceHash(kKeyA, "abc") + " ",
				"binary batch with a zero-length entry: status " + std::to_string(res.status) + ", body " + res.body);
		}
		expectAlive("empty inputs");
	}

	std::string hashWithHeader(const std::string& name, const std::string& value) {
		std::vector<std::pair<std::string, std::string>> headers;
		headers.push_back(std::make_pair(std::string("RandomX-Seed"), toHex(kKeyA)));
		headers.push_back(std::make_pair(name, value));
		return httpPost("/hash", kInput, kBin, headers, false);
	}

	void headerLimits() {
		{
			std::vector<std::pair<std::string, std::string>> headers;
			headers.push_back(std::make_pair(std::string("RandomX-Seed"), toHex(kKeyA)));
			headers.push_back(std::make_pair(std::string("RandomX-Algorithm"), std::string()));
			Response res = oneShot(port, httpPost("/hash", kInput, kBin, headers, false), 30);
			check(res.status == 400, "empty RandomX-Algorithm header: status " + std::to_string(res.status));
		}
		expectStatus(hashWithHeader("X-Pad", std::string(100000, 'a')), 400, "header line of 100000 bytes");
		expectStatus(hashWithHeader("X-Pad", std::string(1000000, 'a')), 400, "header line of 1000000 bytes");
		expectStatus(hashWithHeader("X-Pad", std::string(9000, 'a')), 400, "header line of 9000 bytes");
		{
			Response res = oneShot(port, hashWithHeader("X-Pad", std::string(8000, 'a')), 30);
			check(res.status == 200 && res.body == kHashA, "header line of 8000 bytes: status " + std::to_string(res.status));
		}
		{
			std::vector<std::pair<std::string, std::string>> headers;
			for (int i = 0; i < 1000; ++i) {
				headers.push_back(std::make_pair("X-H" + std::to_string(i), std::string("v")));
			}
			expectStatus(httpPost("/hash", kInput, kBin, headers, false), 400, "1000 header fields");
		}
		{
			std::string request = "POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\ncontent-type:application/x.randomx+bin\r\n"
				"randomx-seed: \t" + toHex(kKeyA) + " \t\r\nX-Empty:\r\nConnection: close\r\nContent-Length: " +
				std::to_string(std::string(kInput).size()) + "\r\n\r\n" + kInput;
			Response res = oneShot(port, request, 30);
			check(res.status == 200 && res.body == kHashA, "headers without spaces, in lower case, with an empty one: status " +
				std::to_string(res.status));
		}
		{
			std::string target = "/info?p=" + std::string(233, 'a');
			std::string line = "GET " + target + " HTTP/1.1\r\n";
			check(line.size() == 256, "request line of 256 bytes");
			Response res = oneShot(port, httpGet(target, false), 30);
			check(res.status == 200, "request line of 256 bytes: status " + std::to_string(res.status));
			expectStatus(httpGet(target + "a", false), 414, "request line of 257 bytes");
		}
		expectStatus(httpGet("/" + std::string(1000, 'a'), false), 414, "URI of 1000 bytes");
		expectStatus(httpGet("/" + std::string(100000, 'a'), false), 414, "URI of 100000 bytes");
	}

}

int main() {
	startWatchdog(240, "http_hardening");
	Server server(2, lightFlags(), 1);
	if (!server.start()) {
		std::cerr << "FAIL: server never came up" << std::endl;
		return 2;
	}
	port = server.port();
	check(oneShot(port, seedRequest(kKeyA)).status == 204, "POST /seed A");

	chunkedBodies();
	contentLengths();
	bodyLimits();
	emptyInputs();
	headerLimits();

	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
