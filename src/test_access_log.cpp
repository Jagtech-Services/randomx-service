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

// The access log (-log) holds one line for each request, whatever the
// request holds. The path is logged percent-decoded and the Referer as
// sent, both between double quotes: a "%0d%0a" in a request target used to
// start a second line with a text of the client's choosing (for example a
// "POST /seed" answered 204 from another address), and a double quote to
// end the field early.

#include "test_support.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

using namespace testsupport;

namespace {

	// addr "METHOD path" status size "referer": printable ASCII only, and
	// no double quote other than the four around the two quoted fields.
	bool wellFormed(const std::string& line) {
		if (line.empty()) { return false; }
		int quotes = 0;
		for (unsigned char c : line) {
			if (c < 0x20 || c > 0x7e) {
				return false;
			}
			if (c == '"') {
				++quotes;
			}
		}
		return quotes == 4 && line.compare(0, 11, "127.0.0.1 \"") == 0 && line[line.size() - 1] == '"';
	}

	bool startsWith(const std::string& line, const std::string& prefix) {
		return line.compare(0, prefix.size(), prefix) == 0;
	}

	bool endsWith(const std::string& line, const std::string& suffix) {
		return line.size() >= suffix.size() && line.compare(line.size() - suffix.size(), suffix.size(), suffix) == 0;
	}

	bool anyStartsWith(const std::vector<std::string>& lines, const std::string& prefix) {
		for (const auto& line : lines) {
			if (startsWith(line, prefix)) {
				return true;
			}
		}
		return false;
	}

	bool anyEndsWith(const std::vector<std::string>& lines, const std::string& suffix) {
		for (const auto& line : lines) {
			if (endsWith(line, suffix)) {
				return true;
			}
		}
		return false;
	}

}

int main() {
	startWatchdog(120, "access_log");

	// The log goes to standard output: that is a file while the service runs.
	const char* dir = getenv("TMPDIR");
	std::string path = std::string(dir != nullptr && dir[0] != '\0' ? dir : "/tmp") + "/randomx-service-access-log-XXXXXX";
	int file = mkstemp(&path[0]);
	if (file < 0) {
		std::cerr << "FAIL: cannot create " << path << std::endl;
		return 2;
	}
	std::cout.flush();
	fflush(stdout);
	int saved = dup(STDOUT_FILENO);
	dup2(file, STDOUT_FILENO);

	int requests = 0;
	{
		Server server(1, lightFlags(), 1);
		server.service().enableLog();
		if (!server.start()) {
			dup2(saved, STDOUT_FILENO);
			unlink(path.c_str());
			std::cerr << "FAIL: server never came up" << std::endl;
			return 2;
		}
		int port = server.port();
		RawConn conn;
		check(conn.open(port, 30), "connect");

		// A line break and a made-up log line in the path.
		Response res = conn.request(httpGet("/seed%0d%0a10.9.9.9%20%22POST%20/seed%22%20204%200%20%22-%22"));
		check(res.status == 404, "GET with a line break in its path: status " + std::to_string(res.status));
		++requests;
		// A backslash, so that what is logged can be told from an escape.
		res = conn.request(httpGet("/a\\x0ab%5c"));
		check(res.status == 404, "GET with backslashes in its path: status " + std::to_string(res.status));
		++requests;
		// NUL and a byte above 0x7f in the path.
		res = conn.request(httpGet("/a%00b%ff"));
		check(res.status == 404, "GET with NUL in its path: status " + std::to_string(res.status));
		++requests;
		// A Referer that ends its field and goes on; tabs and bytes above
		// 0x7f are allowed in a header value.
		res = conn.request("GET /info HTTP/1.1\r\nHost: 127.0.0.1\r\nReferer: http://a/\" 200 0 \"b\tc\xc3\xa9\\\r\n\r\n");
		check(res.status == 200, "GET /info with quotes in its Referer: status " + std::to_string(res.status));
		++requests;
		res = conn.request("GET /info HTTP/1.1\r\nHost: 127.0.0.1\r\nReferer: http://example.com/page?a=b\r\n\r\n");
		check(res.status == 200, "GET /info with a Referer: status " + std::to_string(res.status));
		++requests;
		res = conn.request(seedRequest(kKeyA));
		check(res.status == 204, "POST /seed: status " + std::to_string(res.status));
		++requests;
		server.stop();
	}

	std::cout.flush();
	fflush(stdout);
	dup2(saved, STDOUT_FILENO);
	close(saved);
	close(file);

	std::vector<std::string> lines;
	{
		std::ifstream in(path.c_str(), std::ios::binary);
		std::stringstream all;
		all << in.rdbuf();
		std::string text = all.str();
		check(!text.empty() && text[text.size() - 1] == '\n', "the log ends with a line end");
		size_t start = 0;
		for (size_t end = text.find('\n'); end != std::string::npos; end = text.find('\n', start)) {
			lines.push_back(text.substr(start, end - start));
			start = end + 1;
		}
	}
	unlink(path.c_str());

	// One line for each request: those above, and the GET /info requests
	// the test waited for the service with.
	int others = 0;
	std::string seen;
	for (const auto& line : lines) {
		check(wellFormed(line), "log line is not one well-formed entry (in hex): " + toHex(line));
		if (!startsWith(line, "127.0.0.1 \"GET /info\" 200 ") || !endsWith(line, " \"-\"")) {
			++others;
			seen += "\n  " + toHex(line);
		}
	}
	check(others == requests, std::to_string(others) + " log lines for " + std::to_string(requests) + " requests (in hex):" + seen);
	check(anyStartsWith(lines, "127.0.0.1 \"GET /seed\\x0d\\x0a10.9.9.9 \\x22POST /seed\\x22 204 0 \\x22-\\x22\" 404 "),
		"the path with a line break is logged escaped");
	check(anyStartsWith(lines, "127.0.0.1 \"GET /a\\x5cx0ab\\x5c\" 404 "), "backslashes in a path are logged escaped");
	check(anyStartsWith(lines, "127.0.0.1 \"GET /a\\x00b\\xff\" 404 "), "NUL and 0xff in a path are logged escaped");
	check(anyEndsWith(lines, " \"http://a/\\x22 200 0 \\x22b\\x09c\\xc3\\xa9\\x5c\""), "the Referer with quotes is logged escaped");
	check(anyStartsWith(lines, "127.0.0.1 \"POST /seed\" 204 0 \"-\""), "POST /seed is logged as before");
	check(anyEndsWith(lines, " \"http://example.com/page?a=b\""), "an ordinary Referer is logged as before");

	if (failures() != 0) {
		std::cerr << "FAIL: " << failures() << " check(s) failed" << std::endl;
		return 1;
	}
	std::cout << "PASS" << std::endl;
	return 0;
}
