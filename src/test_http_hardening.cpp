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

// Malformed or oversized requests are answered with an error status and
// never take the service down. Each case is checked by sending raw bytes
// and then confirming the service still answers GET /info and hashes.
//
// Ported from the reproducers of the production readiness review.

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
		// A well-formed chunked body is read and hashed.
		{
			Response res = oneShot(port, chunkedHead() + chunk(input.substr(0, 10)) + chunk(input.substr(10)) + "0\r\n\r\n", 30);
			check(res.status == 200 && res.body == kHashA, "chunked body: status " + std::to_string(res.status) + ", body " + res.body);
		}
		// A chunk-size line with an extension is still well formed.
		{
			Response res = oneShot(port, chunkedHead() + hexSize(input.size()) + ";name=value\r\n" + input + "\r\n0\r\n\r\n", 30);
			check(res.status == 200 && res.body == kHashA, "chunked body with a chunk extension: status " + std::to_string(res.status));
		}
		// Used to throw std::invalid_argument from std::stoi and abort.
		expectStatus(chunkedHead() + "zz\r\nabc\r\n0\r\n\r\n", 400, "chunk size 'zz'");
		expectStatus(chunkedHead() + "\r\n", 400, "empty chunk size");
		expectStatus(chunkedHead() + "-1\r\n", 400, "chunk size '-1'");
		expectStatus(chunkedHead() + "12zz\r\n", 400, "chunk size '12zz'");
		// Used to throw std::out_of_range.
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
		// Unchanged: a declared length over 20000 bytes is a 413.
		expectStatus(postWithLength("30000", std::string(30000, 'x')), 413, "Content-Length 30000");
		Response res = oneShot(port, postWithLength(std::to_string(std::string(kInput).size()), kInput), 30);
		check(res.status == 200 && res.body == kHashA, "Content-Length body: status " + std::to_string(res.status));
	}

	// "At once" below means before the request's deadline
	// (kServiceDeadlineMs after its first byte): an error answer needs no
	// more of the request, and a server that waited for more would answer,
	// if at all, only at the deadline. The time is taken before the request
	// is sent, so such a server cannot pass however fast the machine is.

	// A POST without Content-Length or Transfer-Encoding. With halfClose the
	// client closes its sending side after the body, as a client relying on
	// that to end its body would.
	Response postWithoutLength(const std::string& body, bool halfClose, long long& ms) {
		RawConn conn;
		if (!conn.open(port, 30)) {
			return Response();
		}
		std::string request = "POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n"
			"RandomX-Seed: " + toHex(kKeyA) + "\r\n\r\n" + body;
		auto start = std::chrono::steady_clock::now();
		conn.send(request);
		if (halfClose) {
			shutdown(conn.fd(), SHUT_WR);
		}
		Response res = conn.read();
		ms = millisSince(start);
		if (res.status != -1) {
			check(closedAfter(conn, res, start), "the connection is closed after a request without a length");
		}
		return res;
	}

	void bodyLimits() {
		// 20000 bytes in total is the limit, however the body is sent.
		{
			std::string body;
			for (int i = 0; i < 64; ++i) {
				body += chunk(std::string(1024, 'x'));
			}
			expectStatus(chunkedHead() + body + "0\r\n\r\n", 413, "chunked body of 64 KiB in 1 KiB chunks");
		}
		expectStatus(chunkedHead() + chunk(std::string(30000, 'x')) + "0\r\n\r\n", 413, "one chunk of 30000 bytes");
		// A chunk that declares 4 GiB is refused once the limit is
		// reached, not read to its end.
		expectStatus(chunkedHead() + "ffffffff\r\n" + std::string(30000, 'x'), 413, "chunk declaring 4 GiB");
		{
			std::string body;
			for (int i = 0; i < 20; ++i) {
				body += chunk(std::string(1000, 'x'));
			}
			Response res = oneShot(port, chunkedHead() + body + "0\r\n\r\n", 30);
			check(res.status == 200 && res.body.size() == 64, "chunked body of exactly 20000 bytes: status " + std::to_string(res.status));
		}
		// Without Content-Length or Transfer-Encoding a body cannot be
		// delimited: 411 at once. Such bodies used to be read until the
		// client closed its side, holding an I/O thread for up to 5 s (then a
		// 400) when it did not.
		const char* const cases[] = { "", "small body", "body of 30000 bytes" };
		const std::string bodies[] = { std::string(), std::string(kInput), std::string(30000, 'x') };
		for (int i = 0; i < 3; ++i) {
			for (int halfClose = 0; halfClose < 2; ++halfClose) {
				long long ms = 0;
				Response res = postWithoutLength(bodies[i], halfClose != 0, ms);
				std::string what = std::string(i == 0 ? "no body" : cases[i]) + " without Content-Length" +
					(halfClose ? ", sending side closed" : "");
				check(res.status == 411 && ms < kServiceDeadlineMs, what + ": status " + std::to_string(res.status) + " after " +
					std::to_string(ms) + " ms, want 411 before the request's deadline");
			}
		}
		expectAlive("bodies without Content-Length");
	}

	// RFC 9112 section 6.1: a request with both Transfer-Encoding and
	// Content-Length is ambiguous, and whatever a proxy that frames by
	// Content-Length forwards after it must not be served as a request.
	void ambiguousFraming() {
		std::string head = "POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n"
			"RandomX-Seed: " + toHex(kKeyA) + "\r\nTransfer-Encoding: chunked\r\n";
		std::string smuggled = "GET /info HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
		std::string body = "0\r\n\r\n" + smuggled;
		RawConn conn;
		check(conn.open(port, 10), "connect for TE+CL");
		Response res = conn.request(head + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
		check(res.status == 400, "Transfer-Encoding and Content-Length: status " + std::to_string(res.status));
		Response next = conn.read();
		check(next.status == -1, "the request in the body is not served: status " + std::to_string(next.status));
		expectAlive("Transfer-Encoding and Content-Length");
		// HTTP/1.0 has no transfer codings: a chunked body there is framed
		// faultily (RFC 9112 section 6.1), even if it is well formed.
		{
			const std::string input = kInput;
			std::string request = "POST /hash HTTP/1.0\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n"
				"RandomX-Seed: " + toHex(kKeyA) + "\r\nTransfer-Encoding: chunked\r\n\r\n" + chunk(input) + "0\r\n\r\n" +
				smuggled;
			RawConn conn10;
			check(conn10.open(port, 10), "connect for HTTP/1.0 with Transfer-Encoding");
			auto sent = std::chrono::steady_clock::now();
			Response first = conn10.request(request);
			check(first.status == 400, "HTTP/1.0 request with Transfer-Encoding: status " + std::to_string(first.status));
			Response after = conn10.read();
			check(after.status == -1, "a request after an HTTP/1.0 chunked body is not served: status " +
				std::to_string(after.status));
			check(closedAtOnce(conn10, sent), "the connection is closed after HTTP/1.0 with Transfer-Encoding");
		}
		expectAlive("HTTP/1.0 with Transfer-Encoding");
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

	// The head of a hash request for kInput (its request line, header
	// lines and the blank line after them), padded with header lines to
	// exactly `size` bytes.
	std::string headOfSize(size_t size) {
		std::string head = "POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n"
			"RandomX-Seed: " + toHex(kKeyA) + "\r\nConnection: close\r\nContent-Length: " +
			std::to_string(std::string(kInput).size()) + "\r\n";
		// A padding line is "X-Pad: ", its value and CRLF: 9 bytes or more.
		size_t left = size - head.size() - 2;
		while (left > 0) {
			size_t line = left < 8000 ? left : 8000;
			if (left - line > 0 && left - line < 9) {
				line -= 9;
			}
			head += "X-Pad: " + std::string(line - 9, 'a') + "\r\n";
			left -= line;
		}
		return head + "\r\n";
	}

	// The status at once, and the connection is closed after it.
	void expectClosedWith(const std::string& request, int want, const std::string& what) {
		RawConn conn;
		check(conn.open(port, 10), what + ": connect");
		auto start = std::chrono::steady_clock::now();
		Response res = conn.request(request);
		long long ms = millisSince(start);
		check(res.status == want && ms < kServiceDeadlineMs, what + ": status " + std::to_string(res.status) + " after " +
			std::to_string(ms) + " ms, want " + std::to_string(want) + " at once");
		check(closedAfter(conn, res, start), what + ": the connection is closed after the " + std::to_string(want));
	}

	// The request line and the header lines together may hold 16 KiB: more
	// is a 431. Only each line (8 KiB) and their number (100) used to be
	// limited, so a connection could hold 100 lines of 8 KiB, 40 times a
	// body, until its request deadline.
	void headLimit() {
		{
			std::string head = headOfSize(16384);
			check(head.size() == 16384, "a head of 16384 bytes");
			Response res = oneShot(port, head + kInput, 30);
			check(res.status == 200 && res.body == kHashA, "head of 16384 bytes: status " + std::to_string(res.status));
		}
		expectClosedWith(headOfSize(16385) + kInput, 431, "head of 16385 bytes");
		expectClosedWith(hashWithHeader("X-Pad", std::string(8180, 'a') + "\r\nX-Pad2: " + std::string(8180, 'b')), 431,
			"two header lines of 8 KiB");
		{
			std::string request = "POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\n";
			for (int i = 0; i < 98; ++i) {
				request += "X-Pad: " + std::string(8192 - 9, 'a') + "\r\n";
			}
			expectClosedWith(request + "Content-Length: 0\r\n\r\n", 431, "98 header lines of 8192 bytes");
		}
		// Answered when the bytes over the limit are there, not when the
		// line they belong to is complete (or the request deadline passes).
		expectClosedWith("POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Pad: " + std::string(8000, 'a') + "\r\nX-Pad2: " +
			std::string(8000, 'b') + "\r\nX-Pad3: " + std::string(1000, 'c'), 431, "head over 16 KiB that stops in a header line");
		// A request line too long as well is still a 414.
		expectClosedWith("GET /" + std::string(1000, 'a') + " HTTP/1.1\r\nX-Pad: " + std::string(8000, 'a') + "\r\nX-Pad2: " +
			std::string(8000, 'b') + "\r\n\r\n", 414, "request line over 256 bytes with a head over 16 KiB");
		expectAlive("heads over 16 KiB");
	}

	void headerLimits() {
		{
			std::vector<std::pair<std::string, std::string>> headers;
			headers.push_back(std::make_pair(std::string("RandomX-Seed"), toHex(kKeyA)));
			headers.push_back(std::make_pair(std::string("RandomX-Algorithm"), std::string()));
			Response res = oneShot(port, httpPost("/hash", kInput, kBin, headers, false), 30);
			check(res.status == 400, "empty RandomX-Algorithm header: status " + std::to_string(res.status));
		}
		// Used to overflow the stack in std::regex (SIGSEGV) at ~100 KB.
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
		// Header values keep their meaning: surrounding white space is
		// trimmed, names are case-insensitive, and an empty value is still
		// a header (an empty RandomX-Algorithm is a 400).
		{
			std::string request = "POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\ncontent-type:application/x.randomx+bin\r\n"
				"randomx-seed: \t" + toHex(kKeyA) + " \t\r\nX-Empty:\r\nConnection: close\r\nContent-Length: " +
				std::to_string(std::string(kInput).size()) + "\r\n\r\n" + kInput;
			Response res = oneShot(port, request, 30);
			check(res.status == 200 && res.body == kHashA, "headers without spaces, in lower case, with an empty one: status " +
				std::to_string(res.status));
		}
		// Unchanged: the request line ("GET <target> HTTP/1.1" and its CRLF)
		// may hold 256 bytes; a longer one is a 414, and so is one too long
		// to read at all.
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

	// A hash request with extra header lines, as sent: its body is kInput.
	std::string hashWithLines(const std::string& lines, const std::string& end = "\r\n") {
		return "POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n" + lines +
			"RandomX-Seed: " + toHex(kKeyA) + "\r\nContent-Length: " + std::to_string(std::string(kInput).size()) +
			"\r\n" + end + kInput;
	}

	// A 400 at once, and the connection is closed after it (the rest of
	// it cannot be read as requests).
	void expectRefusedLine(const std::string& request, const std::string& what) {
		RawConn conn;
		check(conn.open(port, 10), what + ": connect");
		auto start = std::chrono::steady_clock::now();
		Response res = conn.request(request);
		long long ms = millisSince(start);
		check(res.status == 400 && ms < kServiceDeadlineMs, what + ": status " + std::to_string(res.status) + " after " +
			std::to_string(ms) + " ms, want 400 at once");
		check(closedAfter(conn, res, start), what + ": the connection is closed after the 400");
	}

	// Malformed header lines are a 400; they used to be skipped, so the
	// service could read the headers differently from a proxy in front of
	// it. Bare LF line ends are refused everywhere, as they already were
	// in the request line and in chunked bodies.
	void malformedHeaderLines() {
		expectRefusedLine(hashWithLines("X-No-Colon\r\n"), "header line without a colon");
		expectRefusedLine(hashWithLines(": no name\r\n"), "header line with an empty name");
		expectRefusedLine(hashWithLines("X-Space : v\r\n"), "space before the colon");
		expectRefusedLine(hashWithLines("X-Tab\t: v\r\n"), "tab before the colon");
		expectRefusedLine(hashWithLines("X(A): v\r\n"), "header name that is not a token");
		expectRefusedLine(hashWithLines("X-A: v\r\n continued\r\n"), "obs-fold continuation line (space)");
		expectRefusedLine(hashWithLines("X-A: v\r\n\tcontinued\r\n"), "obs-fold continuation line (tab)");
		expectRefusedLine("POST /hash HTTP/1.1\r\n Host: 127.0.0.1\r\n\r\n", "white space before the first header line");
		expectRefusedLine(hashWithLines("X-A: v\n"), "header line ending in a bare LF");
		expectRefusedLine("POST /hash HTTP/1.1\r\nHost: 127.0.0.1\nContent-Type: application/x.randomx+bin\n"
			"Content-Length: 3\n\nabc", "every header line ending in a bare LF");
		expectRefusedLine(hashWithLines("", "\n"), "blank line of a bare LF");
		expectRefusedLine(hashWithLines("X-A: a\rb\r\n"), "CR in a header value");
		expectRefusedLine(hashWithLines(std::string("X-A: a") + '\0' + "b\r\n"), "NUL in a header value");
		expectRefusedLine(hashWithLines("X-A: a\x01" "b\r\n"), "control character in a header value");
		expectRefusedLine("GET /info HTTP/1.1\n\r\n", "request line ending in a bare LF");
		// A framing header the service skipped while a proxy may not.
		expectRefusedLine("POST /hash HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x.randomx+bin\r\n"
			"RandomX-Seed: " + toHex(kKeyA) + "\r\nTransfer-Encoding : chunked\r\nContent-Length: 3\r\n\r\nabc",
			"Transfer-Encoding with a space before the colon");
		// Still fine: a value with tabs and bytes over 0x7f, and an empty one.
		{
			Response res = oneShot(port, hashWithLines("X-Text: caf\xc3\xa9\tand\ttabs\r\nX-Empty:\r\n"), 30);
			check(res.status == 200 && res.body == kHashA, "header values with tabs and UTF-8: status " +
				std::to_string(res.status));
		}
		expectAlive("malformed header lines");
	}

	// A body is hashed as it is sent, so one in a content coding is a 415.
	// Only "Content-Encoding: gzip" in exactly that spelling used to be:
	// with any other coding or spelling a client that compresses its
	// bodies got a 200 with the hash of the compressed bytes.
	void contentCodings() {
		const char* const refused[] = { "Content-Encoding: gzip\r\n", "Content-Encoding: GZIP\r\n", "Content-Encoding: x-gzip\r\n",
			"Content-Encoding: deflate\r\n", "Content-Encoding: br\r\n", "Content-Encoding: zstd\r\n",
			"Content-Encoding: gzip, identity\r\n", "Content-Encoding: identity,br\r\n",
			"Content-Encoding: identity\r\nContent-Encoding: \tcompress \r\n", "content-encoding:gzip\r\n" };
		for (const char* lines : refused) {
			std::string what = std::string("hash with ") + lines;
			for (size_t p = what.find("\r\n"); p != std::string::npos; p = what.find("\r\n")) {
				what.replace(p, 2, p + 2 == what.size() ? "" : " and ");
			}
			expectClosedWith(hashWithLines(lines), 415, what);
		}
		// "identity" is no coding, and neither is an empty list.
		const char* const accepted[] = { "Content-Encoding: identity\r\n", "Content-Encoding: Identity\r\n",
			"Content-Encoding: identity , IDENTITY\r\n", "Content-Encoding:\r\n", "Content-Encoding: ,\r\n" };
		RawConn conn;
		check(conn.open(port, 30), "connect for bodies without a coding");
		for (const char* lines : accepted) {
			Response res = conn.request(hashWithLines(lines));
			check(res.status == 200 && res.body == kHashA, std::string("hash with ") + std::string(lines, strlen(lines) - 2) +
				": status " + std::to_string(res.status));
		}
		expectAlive("content codings");
	}

	// RFC 9112 section 2.2: a server should skip an empty line (CRLF) before
	// a request line, which some clients send after a POST body. Up to four
	// are skipped; they used to make the request line a 400.
	void emptyLinesBeforeRequest() {
		{
			Response res = oneShot(port, "\r\nGET /info HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n", 30);
			check(res.status == 200, "GET /info after an empty line: status " + std::to_string(res.status));
		}
		{
			RawConn conn;
			check(conn.open(port, 30), "connect for a hash with an extra CRLF");
			Response first = conn.request(hashRequest(kKeyA) + "\r\n");
			check(first.status == 200 && first.body == kHashA, "hash followed by an extra CRLF: status " +
				std::to_string(first.status));
			Response second = conn.request(hashRequest(kKeyA));
			check(second.status == 200 && second.body == kHashA, "the next hash on that connection: status " +
				std::to_string(second.status));
		}
		{
			Response res = oneShot(port, "\r\n\r\n\r\n\r\nGET /info HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n", 30);
			check(res.status == 200, "GET /info after four empty lines: status " + std::to_string(res.status));
		}
		expectRefusedLine("\r\n\r\n\r\n\r\n\r\nGET /info HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", "five empty lines before a request");
		expectRefusedLine("\nGET /info HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", "a bare LF before a request");
		expectAlive("empty lines before a request");
	}

	// The request line is a method, a target and a version with one space
	// between them, and the target holds visible ASCII only. A target used
	// to take any byte up to the LF: lines ending in a bare CR made one
	// request with a long target here (a 404, connection kept) where a
	// proxy that ends lines at a CR sees two requests.
	void requestTargets() {
		const std::string rest = " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
		expectRefusedLine("GET /info HTTP/1.1\rHost: 127.0.0.1\r\rGET /info HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n",
			"request whose first lines end in a bare CR");
		expectRefusedLine("GET /in\rfo" + rest, "CR in the request target");
		expectRefusedLine("GET /in fo" + rest, "space in the request target");
		expectRefusedLine("GET /in\tfo" + rest, "tab in the request target");
		expectRefusedLine("GET /in\x7f" "fo" + rest, "DEL in the request target");
		expectRefusedLine("GET /in\x80" "fo" + rest, "byte 0x80 in the request target");
		expectRefusedLine("GET /in\xc3\xa9" + rest, "UTF-8 in the request target");
		expectRefusedLine(std::string("GET /in") + '\0' + "fo" + rest, "NUL in the request target");
		expectRefusedLine("GET /info?a=\x01" + rest, "control character in the query");
		expectRefusedLine("GET /info?a=b c" + rest, "space in the query");
		expectRefusedLine("GET  /info" + rest, "two spaces after the method");
		expectRefusedLine("GET /info  HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", "two spaces before the version");
		expectRefusedLine("GET /info HTTP/1.1 \r\nHost: 127.0.0.1\r\n\r\n", "space after the version");
		expectRefusedLine("GET ?a=b" + rest, "request target without a path");
		// Still fine: percent-encoded bytes, and a query, also an empty one
		// (which used to be a 400).
		{
			RawConn conn;
			check(conn.open(port, 30), "connect for well-formed targets");
			const char* const targets[] = { "/info", "/inf%6f", "/info?", "/info?a=b&c=%20d", "/info?a=b?c" };
			for (const char* target : targets) {
				Response res = conn.request(httpGet(target));
				check(res.status == 200, std::string("GET ") + target + ": status " + std::to_string(res.status));
			}
			Response res = conn.request(httpGet("/in%0d%0afo"));
			check(res.status == 404, "GET /in%0d%0afo: status " + std::to_string(res.status) + ", want 404");
			res = conn.request(httpGet("/info"));
			check(res.status == 200, "GET /info on the same connection: status " + std::to_string(res.status));
		}
		expectAlive("request targets");
	}

	// The Connection header is a list of case-insensitive tokens (RFC 9110
	// section 7.6.1). Only "close" and "Keep-Alive" written exactly so used
	// to count.
	void connectionTokens() {
		const std::string head = "GET /info HTTP/1.1\r\nHost: 127.0.0.1\r\n";
		const char* const closing[] = { "Connection: Close\r\n", "Connection: TE, close\r\n",
			"Connection: keep-alive\r\nConnection: CLOSE\r\n" };
		for (const char* header : closing) {
			std::string what = std::string("GET /info with ") + header;
			for (size_t p = what.find("\r\n"); p != std::string::npos; p = what.find("\r\n")) {
				what.replace(p, 2, p + 2 == what.size() ? "" : " and ");
			}
			RawConn conn;
			check(conn.open(port, 10), what + ": connect");
			auto sent = std::chrono::steady_clock::now();
			Response res = conn.request(head + header + "\r\n");
			check(res.status == 200 && res.headers.find("Connection: close\r\n") != std::string::npos,
				what + ": status " + std::to_string(res.status) + ", want 200 with Connection: close");
			check(closedAfter(conn, res, sent), what + ": the connection is closed after the response");
		}
		// HTTP/1.0 keeps the connection only when asked to, in any case.
		{
			RawConn conn;
			check(conn.open(port, 10), "connect for HTTP/1.0 with keep-alive");
			Response first = conn.request("GET /info HTTP/1.0\r\nConnection: keep-alive\r\n\r\n");
			check(first.status == 200, "HTTP/1.0 GET /info with keep-alive: status " + std::to_string(first.status));
			Response second = conn.request("GET /info HTTP/1.0\r\nConnection: keep-alive\r\n\r\n");
			check(second.status == 200, "a second HTTP/1.0 GET /info on that connection: status " +
				std::to_string(second.status));
		}
		{
			RawConn conn;
			check(conn.open(port, 10), "connect for HTTP/1.0 without keep-alive");
			auto sent = std::chrono::steady_clock::now();
			Response res = conn.request("GET /info HTTP/1.0\r\n\r\n");
			check(res.status == 200, "HTTP/1.0 GET /info: status " + std::to_string(res.status));
			check(closedAfter(conn, res, sent), "the connection is closed after an HTTP/1.0 response");
		}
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

	emptyInputs();
	chunkedBodies();
	contentLengths();
	bodyLimits();
	ambiguousFraming();
	headerLimits();
	headLimit();
	malformedHeaderLines();
	contentCodings();
	emptyLinesBeforeRequest();
	requestTargets();
	connectionTokens();

	server.stop();
	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
