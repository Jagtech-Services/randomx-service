//
// Copyright (c) 2019 Yuji Hirose. All rights reserved.
// Copyright (c) 2020 tevador <tevador@gmail.com>
// 
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
// 
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
// 
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#ifndef CPPHTTPLIB_HTTPLIB_H
#define CPPHTTPLIB_HTTPLIB_H

/*
 * Configuration
 */
#define CPPHTTPLIB_KEEPALIVE_TIMEOUT_SECOND 5
#define CPPHTTPLIB_KEEPALIVE_TIMEOUT_USECOND 0
#define CPPHTTPLIB_KEEPALIVE_MAX_COUNT 5000
#define CPPHTTPLIB_READ_TIMEOUT_SECOND 5
#define CPPHTTPLIB_READ_TIMEOUT_USECOND 0
#define CPPHTTPLIB_REQUEST_URI_MAX_LENGTH 256
// Longest request line or header line read at all, and most header fields
// in a message; anything beyond is a 414 (request line) or 400.
#define CPPHTTPLIB_HEADER_MAX_LENGTH 8192
#define CPPHTTPLIB_HEADER_MAX_COUNT 100
// Most bytes of a request before its body: the request line, the header
// lines and the blank line after them; more is a 431. Without it the two
// limits above let every connection hold 100 lines of 8192 bytes until
// its request deadline, and the number of connections is not limited.
#define CPPHTTPLIB_REQUEST_HEAD_MAX_LENGTH (16u * 1024u)
#define CPPHTTPLIB_REDIRECT_MAX_COUNT 20
#define CPPHTTPLIB_PAYLOAD_MAX_LENGTH (20000u)
#define CPPHTTPLIB_WRITE_TIMEOUT_SECOND 5
#define CPPHTTPLIB_RECV_BUFSIZ size_t(4096u)
// Server threads that read requests and write responses (hashing happens
// elsewhere, see Response::defer).
#define CPPHTTPLIB_IO_THREAD_COUNT 4
// Most bytes an I/O thread reads from one connection in a turn. A client
// that sends without a pause then goes to the back of the queue, behind the
// other connections that have something to read.
#define CPPHTTPLIB_READ_MAX_PER_TURN (64u * 1024u)
// How long the server stops accepting after accept() ran out of file
// descriptors or memory, before it tries again.
#define CPPHTTPLIB_ACCEPT_BACKOFF_MSECOND 100
// How often the server looks whether the clients of the deferred responses
// it was asked to watch are still there (Response::close_when_client_gone),
// and how long such a response has waited at least before its connection
// is closed: the same second after which a queued hash is dropped.
#define CPPHTTPLIB_WATCH_INTERVAL_MSECOND 250
#define CPPHTTPLIB_WATCH_AFTER_MSECOND 1000
#define CPPHTTPLIB_USE_POLL
#if defined(__linux__) && !defined(CPPHTTPLIB_NO_EPOLL)
#define CPPHTTPLIB_USE_EPOLL
#endif

#ifdef _WIN32
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif //_CRT_SECURE_NO_WARNINGS

#ifndef _CRT_NONSTDC_NO_DEPRECATE
#define _CRT_NONSTDC_NO_DEPRECATE
#endif //_CRT_NONSTDC_NO_DEPRECATE

#if defined(_MSC_VER)
#ifdef _WIN64
typedef __int64 ssize_t;
#else
typedef int ssize_t;
#endif

#if _MSC_VER < 1900
#define snprintf _snprintf_s
#endif
#endif // _MSC_VER

#ifndef S_ISREG
#define S_ISREG(m) (((m)&S_IFREG) == S_IFREG)
#endif // S_ISREG

#ifndef S_ISDIR
#define S_ISDIR(m) (((m)&S_IFDIR) == S_IFDIR)
#endif // S_ISDIR

#ifndef NOMINMAX
#define NOMINMAX
#endif // NOMINMAX

#include <io.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#ifndef WSA_FLAG_NO_HANDLE_INHERIT
#define WSA_FLAG_NO_HANDLE_INHERIT 0x80
#endif

#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif

#ifndef strcasecmp
#define strcasecmp _stricmp
#endif // strcasecmp

typedef SOCKET socket_t;
#ifdef CPPHTTPLIB_USE_POLL
#define poll(fds, nfds, timeout) WSAPoll(fds, nfds, timeout)
#endif

#else // not _WIN32

#include <arpa/inet.h>
#include <cstring>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#ifdef CPPHTTPLIB_USE_POLL
#include <poll.h>
#endif
#ifdef CPPHTTPLIB_USE_EPOLL
#include <sys/epoll.h>
#include <sys/eventfd.h>
#endif
#include <pthread.h>
#include <signal.h>
#ifdef __linux__
#include <linux/sockios.h>
#include <sys/ioctl.h>
#endif
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

typedef int socket_t;
#define INVALID_SOCKET (-1)
#endif //_WIN32

#include <assert.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <regex>
#include <string>
#include <sys/stat.h>
#include <thread>

#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

// #if OPENSSL_VERSION_NUMBER < 0x1010100fL
// #error Sorry, OpenSSL versions prior to 1.1.1 are not supported
// #endif

#if OPENSSL_VERSION_NUMBER < 0x10100000L
#include <openssl/crypto.h>
inline const unsigned char *ASN1_STRING_get0_data(const ASN1_STRING *asn1) {
  return M_ASN1_STRING_data(asn1);
}
#endif
#endif

#ifdef CPPHTTPLIB_ZLIB_SUPPORT
#include <zlib.h>
#endif

namespace httplib {

namespace detail {

struct ci {
  bool operator()(const std::string &s1, const std::string &s2) const {
    return std::lexicographical_compare(
        s1.begin(), s1.end(), s2.begin(), s2.end(),
        [](char c1, char c2) { return ::tolower(c1) < ::tolower(c2); });
  }
};

} // namespace detail

enum class HttpVersion { v1_0 = 0, v1_1 };

typedef std::multimap<std::string, std::string, detail::ci> Headers;

typedef std::multimap<std::string, std::string> Params;
typedef std::smatch Match;

typedef std::function<void(const char *data, size_t data_len)> DataSink;

typedef std::function<void()> Done;

typedef std::function<void(size_t offset, size_t length, DataSink sink,
                           Done done)>
    ContentProvider;

typedef std::function<bool(const char *data, size_t data_length, size_t offset,
                           uint64_t content_length)>
    ContentReceiver;

typedef std::function<bool(uint64_t current, uint64_t total)> Progress;

namespace detail {
class ServerExchange;
} // namespace detail

struct Response;
typedef std::function<bool(const Response &response)> ResponseHandler;

struct MultipartFile {
  std::string filename;
  std::string content_type;
  size_t offset = 0;
  size_t length = 0;
};
typedef std::multimap<std::string, MultipartFile> MultipartFiles;

struct MultipartFormData {
  std::string name;
  std::string content;
  std::string filename;
  std::string content_type;
};
typedef std::vector<MultipartFormData> MultipartFormDataItems;

typedef std::pair<ssize_t, ssize_t> Range;
typedef std::vector<Range> Ranges;

struct Request {
  std::string method;
  std::string path;
  Headers headers;
  std::string body;
  std::string remote_addr;

  // for server
  std::string version;
  std::string target;
  Params params;
  MultipartFiles files;
  Ranges ranges;
  Match matches;

  // for client
  size_t redirect_count = CPPHTTPLIB_REDIRECT_MAX_COUNT;
  ResponseHandler response_handler;
  ContentReceiver content_receiver;
  Progress progress;

#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
  const SSL *ssl;
#endif

  bool has_header(const char *key) const;
  std::string get_header_value(const char *key, size_t id = 0) const;
  size_t get_header_value_count(const char *key) const;
  void set_header(const char *key, const char *val);
  void set_header(const char *key, const std::string &val);

  bool has_param(const char *key) const;
  std::string get_param_value(const char *key, size_t id = 0) const;
  size_t get_param_value_count(const char *key) const;

  bool has_file(const char *key) const;
  MultipartFile get_file_value(const char *key) const;
};

struct Response {
  std::string version;
  int status;
  Headers headers;
  std::string body;

  bool has_header(const char *key) const;
  std::string get_header_value(const char *key, size_t id = 0) const;
  size_t get_header_value_count(const char *key) const;
  void set_header(const char *key, const char *val);
  void set_header(const char *key, const std::string &val);

  void set_redirect(const char *uri);
  void set_content(const char *s, size_t n, const char *content_type);
  void set_content(const std::string &s, const char *content_type);

  void set_content_provider(
      size_t length,
      std::function<void(size_t offset, size_t length, DataSink sink)> provider,
      std::function<void()> resource_releaser = [] {});

  void set_chunked_content_provider(
      std::function<void(size_t offset, DataSink sink, Done done)> provider,
      std::function<void()> resource_releaser = [] {});

  // Lets a server handler answer later, from another thread, without holding
  // its I/O thread. defer() returns a function that sends the response: fill
  // in this Response, then call that function (only the first call counts).
  // The Request and this Response stay valid until then. If the function is
  // destroyed without being called, the connection is closed unanswered.
  // Only valid inside a Server handler.
  std::function<void()> defer();
  bool is_deferred() const { return deferred_; }
  // Whether the client has closed or reset the connection since its request
  // was read, so it will not read this response. A client that had already
  // closed its sending side when the request was read (a half-close that
  // marks the end of its requests, pipelined or not) is not counted; one
  // whose half-close arrives later cannot be told apart from a client that
  // has gone away. Only valid inside a Server handler, or for a deferred
  // response until it is sent; may be called from any thread.
  bool client_gone() const;
  // For a deferred response that may wait long with nobody looking after
  // its client: from now on the server closes the connection once the
  // client has gone (as client_gone() tells) and the response has waited
  // CPPHTTPLIB_WATCH_AFTER_MSECOND. The function defer() returned may
  // still be called afterwards and then sends nothing. on_closed, if
  // given, runs when the connection is closed for that reason (on the
  // server's polling thread, with no lock of the server held, right before
  // the socket is closed), so the caller can drop whatever it keeps for the
  // response: nobody will read it. It does not run if the response is
  // completed first. Only valid inside a Server handler, after defer().
  void close_when_client_gone(std::function<void()> on_closed = nullptr);

  Response()
      : status(-1), content_provider_resource_length(0), exchange_(nullptr),
        deferred_(false) {}

  ~Response() {
    if (content_provider_resource_releaser) {
      content_provider_resource_releaser();
    }
  }

  size_t content_provider_resource_length;
  ContentProvider content_provider;
  std::function<void()> content_provider_resource_releaser;

  // Set by the server while a handler runs; see defer().
  detail::ServerExchange *exchange_;
  bool deferred_;
};

class Stream {
public:
  virtual ~Stream() {}
  virtual int read(char *ptr, size_t size) = 0;
  virtual int write(const char *ptr, size_t size1) = 0;
  virtual int write(const char *ptr) = 0;
  virtual int write(const std::string &s) = 0;
  virtual std::string get_remote_addr() const = 0;

  template <typename... Args>
  int write_format(const char *fmt, const Args &... args);
};

class SocketStream : public Stream {
public:
  SocketStream(socket_t sock,
               time_t read_timeout_sec = CPPHTTPLIB_READ_TIMEOUT_SECOND,
               time_t read_timeout_usec = CPPHTTPLIB_READ_TIMEOUT_USECOND);
  virtual ~SocketStream();

  virtual int read(char *ptr, size_t size);
  virtual int write(const char *ptr, size_t size);
  virtual int write(const char *ptr);
  virtual int write(const std::string &s);
  virtual std::string get_remote_addr() const;

private:
  socket_t sock_;
  time_t read_timeout_sec_;
  time_t read_timeout_usec_;
};

class BufferStream : public Stream {
public:
  BufferStream() {}
  virtual ~BufferStream() {}

  virtual int read(char *ptr, size_t size);
  virtual int write(const char *ptr, size_t size);
  virtual int write(const char *ptr);
  virtual int write(const std::string &s);
  virtual std::string get_remote_addr() const;

  const std::string &get_buffer() const;

private:
  std::string buffer;
};

namespace detail {
struct ServerConnection;
class Poller;
} // namespace detail

// HTTP/1.1 server.
//
// Connections and request handling are decoupled, and no thread ever waits
// for a client. The thread that calls listen() accepts connections and waits
// until one of them is ready: connections are parked there (epoll on Linux,
// poll() elsewhere) and cost no thread while they wait for their next
// request, for the rest of a request, or for room to send a response. A
// connection that becomes ready is handed to one of a small pool of I/O
// threads, which takes the bytes that have arrived without waiting for more
// (see RequestParser), runs the handler once a request is complete, and
// sends what the socket takes of the response. Whatever is still missing,
// the connection is parked again with a deadline: 5 s for the next request on
// a keep-alive connection (CPPHTTPLIB_KEEPALIVE_TIMEOUT_SECOND), 5 s for a
// request from its first byte (CPPHTTPLIB_READ_TIMEOUT_SECOND) and 5 s for
// a response (CPPHTTPLIB_WRITE_TIMEOUT_SECOND). A connection whose deadline
// passes is closed. Ready connections are served in the order they became
// ready, one request per turn, so no number of busy or slow connections can
// starve another one.
//
// A handler that has to wait for work done elsewhere calls Response::defer()
// instead of blocking its I/O thread. The connection then waits without a
// thread until the deferred response is completed, and an I/O thread writes
// it.
class Server {
public:
  typedef std::function<void(const Request &, Response &)> Handler;
  typedef std::function<void(const Request &, const Response &)> Logger;

  Server();

  virtual ~Server();

  virtual bool is_valid() const;

  Server &Get(const char *pattern, Handler handler);
  Server &Post(const char *pattern, Handler handler);
  Server &Options(const char *pattern, Handler handler);

  bool set_base_dir(const char *path);
  void set_file_request_handler(Handler handler);

  void set_error_handler(Handler handler);
  void set_logger(Logger logger);
  // Receives one line about a server-side problem that is not tied to a
  // request (for example accept() running out of file descriptors).
  // Default: standard error.
  void set_error_logger(std::function<void(const std::string &)> logger);

  void set_keep_alive_max_count(size_t count);
  // How long an idle keep-alive connection waits for its next request
  // before it is closed (default CPPHTTPLIB_KEEPALIVE_TIMEOUT_SECOND). Set
  // it before listen().
  void set_keep_alive_timeout(time_t sec);
  void set_payload_max_length(size_t length);
  // accept() calls that failed for lack of descriptors or memory since the
  // server last accepted a connection: 0 while it accepts. Any thread.
  unsigned long accept_failures() const;
  // Number of threads that read requests, run handlers and write responses
  // (default CPPHTTPLIB_IO_THREAD_COUNT). Takes effect at the next listen().
  void set_io_thread_count(size_t count);

  int bind_to_any_port(const char *host, int socket_flags = 0);
  bool listen_after_bind();

  bool listen(const char *host, int port, int socket_flags = 0);

  bool is_running() const;
  void stop();

private:
  friend class detail::ServerExchange;
  typedef std::vector<std::pair<std::regex, Handler>> Handlers;

  socket_t create_server_socket(const char *host, int port,
                                int socket_flags) const;
  int bind_internal(const char *host, int port, int socket_flags);
  bool listen_internal();
  bool poll_loop();
  bool accept_connections();
  void io_thread();
  void serve(detail::ServerConnection *conn);
  void handle(detail::ServerConnection *conn, int status);
  void finish(detail::ServerExchange &ex);
  void send_and_continue(detail::ServerConnection *conn);
  void complete(std::shared_ptr<detail::ServerExchange> ex);
  void park(detail::ServerConnection *conn, bool output,
            std::chrono::steady_clock::time_point deadline);
  void park_for_request(detail::ServerConnection *conn);
  void make_readable(detail::ServerConnection *conn);
  void expire_parked_connections();
  void close_connection(detail::ServerConnection *conn);
  void close_expired_connection(detail::ServerConnection *conn);
  void watch(const std::shared_ptr<detail::ServerExchange> &ex);
  void close_watched_connections();
  int next_timeout_ms();
  void log_error(const std::string &message);

  bool routing(Request &req, Response &res);
  bool handle_file_request(Request &req, Response &res);
  bool dispatch_request(Request &req, Response &res, Handlers &handlers);

  bool write_response(Stream &strm, bool last_connection, const Request &req,
                      Response &res);
  bool write_content_with_provider(Stream &strm, const Request &req,
                                   Response &res, const std::string &boundary,
                                   const std::string &content_type);

  size_t keep_alive_max_count_;
  time_t keep_alive_timeout_sec_;
  size_t payload_max_length_;
  size_t io_thread_count_;

  std::atomic<bool> is_running_;
  std::atomic<bool> stop_requested_;
  std::atomic<socket_t> svr_sock_;
  std::unique_ptr<detail::Poller> poller_;

  // Parked connections by deadline, earliest first. A connection is in
  // this map exactly while it is armed in the poller.
  std::mutex park_mutex_;
  std::multimap<std::chrono::steady_clock::time_point,
                detail::ServerConnection *>
      parked_;

  // Work for the I/O threads: completed deferred responses, which are
  // written first, then connections that became ready (readable, or
  // writable while a response waits), oldest first.
  std::mutex work_mutex_;
  std::condition_variable work_cond_;
  bool io_running_;
  std::deque<std::shared_ptr<detail::ServerExchange>> completed_;
  std::deque<detail::ServerConnection *> readable_;

  // Deferred exchanges whose connection is closed when the client has
  // gone (Response::close_when_client_gone). The polling thread looks at
  // them every CPPHTTPLIB_WATCH_INTERVAL_MSECOND while there are any.
  std::mutex watch_mutex_;
  std::list<std::weak_ptr<detail::ServerExchange>> watched_;
  std::atomic<bool> watching_;
  // Used by the polling thread only.
  std::chrono::steady_clock::time_point next_watch_;

  // accept() backoff, used by the polling thread only (accept_failures_
  // is also read by accept_failures()).
  bool accept_paused_;
  std::chrono::steady_clock::time_point accept_resume_;
  std::atomic<unsigned long> accept_failures_;
  std::function<void(const std::string &)> error_logger_;

  std::string base_dir_;
  Handler file_request_handler_;
  Handlers get_handlers_;
  Handlers post_handlers_;
  Handlers options_handlers_;
  Handler error_handler_;
  Logger logger_;
};

class Client {
public:
  Client(const char *host, int port = 80, time_t timeout_sec = 300);

  virtual ~Client();

  virtual bool is_valid() const;

  std::shared_ptr<Response> Get(const char *path);

  std::shared_ptr<Response> Get(const char *path, const Headers &headers);

  std::shared_ptr<Response> Get(const char *path, Progress progress);

  std::shared_ptr<Response> Get(const char *path, const Headers &headers,
                                Progress progress);

  std::shared_ptr<Response> Get(const char *path,
                                ContentReceiver content_receiver);

  std::shared_ptr<Response> Get(const char *path, const Headers &headers,
                                ContentReceiver content_receiver);

  std::shared_ptr<Response>
  Get(const char *path, ContentReceiver content_receiver, Progress progress);

  std::shared_ptr<Response> Get(const char *path, const Headers &headers,
                                ContentReceiver content_receiver,
                                Progress progress);

  std::shared_ptr<Response> Get(const char *path, const Headers &headers,
                                ResponseHandler response_handler,
                                ContentReceiver content_receiver);

  std::shared_ptr<Response> Get(const char *path, const Headers &headers,
                                ResponseHandler response_handler,
                                ContentReceiver content_receiver,
                                Progress progress);

  std::shared_ptr<Response> Head(const char *path);

  std::shared_ptr<Response> Head(const char *path, const Headers &headers);

  std::shared_ptr<Response> Post(const char *path, const std::string &body,
                                 const char *content_type);

  std::shared_ptr<Response> Post(const char *path, const Headers &headers,
                                 const std::string &body,
                                 const char *content_type);

  std::shared_ptr<Response> Post(const char *path, const Params &params);

  std::shared_ptr<Response> Post(const char *path, const Headers &headers,
                                 const Params &params);

  std::shared_ptr<Response> Post(const char *path,
                                 const MultipartFormDataItems &items);

  std::shared_ptr<Response> Post(const char *path, const Headers &headers,
                                 const MultipartFormDataItems &items);

  std::shared_ptr<Response> Put(const char *path, const std::string &body,
                                const char *content_type);

  std::shared_ptr<Response> Put(const char *path, const Headers &headers,
                                const std::string &body,
                                const char *content_type);

  std::shared_ptr<Response> Patch(const char *path, const std::string &body,
                                  const char *content_type);

  std::shared_ptr<Response> Patch(const char *path, const Headers &headers,
                                  const std::string &body,
                                  const char *content_type);

  std::shared_ptr<Response> Delete(const char *path);

  std::shared_ptr<Response> Delete(const char *path, const std::string &body,
                                   const char *content_type);

  std::shared_ptr<Response> Delete(const char *path, const Headers &headers);

  std::shared_ptr<Response> Delete(const char *path, const Headers &headers,
                                   const std::string &body,
                                   const char *content_type);

  std::shared_ptr<Response> Options(const char *path);

  std::shared_ptr<Response> Options(const char *path, const Headers &headers);

  bool send(const Request &req, Response &res);

  bool send(const std::vector<Request> &requests,
            std::vector<Response> &responses);

  void set_keep_alive_max_count(size_t count);

  void follow_location(bool on);

protected:
  bool process_request(Stream &strm, const Request &req, Response &res,
                       bool last_connection, bool &connection_close);

  const std::string host_;
  const int port_;
  time_t timeout_sec_;
  const std::string host_and_port_;
  size_t keep_alive_max_count_;
  size_t follow_location_;

private:
  socket_t create_client_socket() const;
  bool read_response_line(Stream &strm, Response &res);
  void write_request(Stream &strm, const Request &req, bool last_connection);
  bool redirect(const Request &req, Response &res);

  virtual bool process_and_close_socket(
      socket_t sock, size_t request_count,
      std::function<bool(Stream &strm, bool last_connection,
                         bool &connection_close)>
          callback);

  virtual bool is_ssl() const;
};

inline void Get(std::vector<Request> &requests, const char *path,
                const Headers &headers) {
  Request req;
  req.method = "GET";
  req.path = path;
  req.headers = headers;
  requests.emplace_back(std::move(req));
}

inline void Get(std::vector<Request> &requests, const char *path) {
  Get(requests, path, Headers());
}

inline void Post(std::vector<Request> &requests, const char *path,
                 const Headers &headers, const std::string &body,
                 const char *content_type) {
  Request req;
  req.method = "POST";
  req.path = path;
  req.headers = headers;
  req.headers.emplace("Content-Type", content_type);
  req.body = body;
  requests.emplace_back(std::move(req));
}

inline void Post(std::vector<Request> &requests, const char *path,
                 const std::string &body, const char *content_type) {
  Post(requests, path, Headers(), body, content_type);
}

#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
class SSLSocketStream : public Stream {
public:
  SSLSocketStream(socket_t sock, SSL *ssl);
  virtual ~SSLSocketStream();

  virtual int read(char *ptr, size_t size);
  virtual int write(const char *ptr, size_t size);
  virtual int write(const char *ptr);
  virtual int write(const std::string &s);
  virtual std::string get_remote_addr() const;

private:
  socket_t sock_;
  SSL *ssl_;
};

class SSLServer : public Server {
public:
  SSLServer(const char *cert_path, const char *private_key_path,
            const char *client_ca_cert_file_path = nullptr,
            const char *client_ca_cert_dir_path = nullptr);

  virtual ~SSLServer();

  virtual bool is_valid() const;

private:
  virtual bool process_and_close_socket(socket_t sock);

  SSL_CTX *ctx_;
  std::mutex ctx_mutex_;
};

class SSLClient : public Client {
public:
  SSLClient(const char *host, int port = 443, time_t timeout_sec = 300,
            const char *client_cert_path = nullptr,
            const char *client_key_path = nullptr);

  virtual ~SSLClient();

  virtual bool is_valid() const;

  void set_ca_cert_path(const char *ca_ceert_file_path,
                        const char *ca_cert_dir_path = nullptr);
  void enable_server_certificate_verification(bool enabled);

  long get_openssl_verify_result() const;

  SSL_CTX* ssl_context() const noexcept;

private:
  virtual bool process_and_close_socket(
      socket_t sock, size_t request_count,
      std::function<bool(Stream &strm, bool last_connection,
                         bool &connection_close)>
          callback);
  virtual bool is_ssl() const;

  bool verify_host(X509 *server_cert) const;
  bool verify_host_with_subject_alt_name(X509 *server_cert) const;
  bool verify_host_with_common_name(X509 *server_cert) const;
  bool check_host_name(const char *pattern, size_t pattern_len) const;

  SSL_CTX *ctx_;
  std::mutex ctx_mutex_;
  std::vector<std::string> host_components_;
  std::string ca_cert_file_path_;
  std::string ca_cert_dir_path_;
  bool server_certificate_verification_ = false;
  long verify_result_ = 0;
};
#endif

/*
 * Implementation
 */
namespace detail {

inline bool is_hex(char c, int &v) {
  if (0x20 <= c && isdigit(c)) {
    v = c - '0';
    return true;
  } else if ('A' <= c && c <= 'F') {
    v = c - 'A' + 10;
    return true;
  } else if ('a' <= c && c <= 'f') {
    v = c - 'a' + 10;
    return true;
  }
  return false;
}

inline bool from_hex_to_i(const std::string &s, size_t i, size_t cnt,
                          int &val) {
  if (i >= s.size()) { return false; }

  val = 0;
  for (; cnt; i++, cnt--) {
    if (!s[i]) { return false; }
    int v = 0;
    if (is_hex(s[i], v)) {
      val = val * 16 + v;
    } else {
      return false;
    }
  }
  return true;
}

inline std::string from_i_to_hex(size_t n) {
  const char *charset = "0123456789abcdef";
  std::string ret;
  do {
    ret = charset[n & 15] + ret;
    n >>= 4;
  } while (n > 0);
  return ret;
}

inline size_t to_utf8(int code, char *buff) {
  if (code < 0x0080) {
    buff[0] = (code & 0x7F);
    return 1;
  } else if (code < 0x0800) {
    buff[0] = (0xC0 | ((code >> 6) & 0x1F));
    buff[1] = (0x80 | (code & 0x3F));
    return 2;
  } else if (code < 0xD800) {
    buff[0] = (0xE0 | ((code >> 12) & 0xF));
    buff[1] = (0x80 | ((code >> 6) & 0x3F));
    buff[2] = (0x80 | (code & 0x3F));
    return 3;
  } else if (code < 0xE000) { // D800 - DFFF is invalid...
    return 0;
  } else if (code < 0x10000) {
    buff[0] = (0xE0 | ((code >> 12) & 0xF));
    buff[1] = (0x80 | ((code >> 6) & 0x3F));
    buff[2] = (0x80 | (code & 0x3F));
    return 3;
  } else if (code < 0x110000) {
    buff[0] = (0xF0 | ((code >> 18) & 0x7));
    buff[1] = (0x80 | ((code >> 12) & 0x3F));
    buff[2] = (0x80 | ((code >> 6) & 0x3F));
    buff[3] = (0x80 | (code & 0x3F));
    return 4;
  }

  // NOTREACHED
  return 0;
}

// NOTE: This code came up with the following stackoverflow post:
// https://stackoverflow.com/questions/180947/base64-decode-snippet-in-c
inline std::string base64_encode(const std::string &in) {
  static const auto lookup =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

  std::string out;
  out.reserve(in.size());

  int val = 0;
  int valb = -6;

  for (uint8_t c : in) {
    val = (val << 8) + c;
    valb += 8;
    while (valb >= 0) {
      out.push_back(lookup[(val >> valb) & 0x3F]);
      valb -= 6;
    }
  }

  if (valb > -6) { out.push_back(lookup[((val << 8) >> (valb + 8)) & 0x3F]); }

  while (out.size() % 4) {
    out.push_back('=');
  }

  return out;
}

inline bool is_file(const std::string &path) {
  struct stat st;
  return stat(path.c_str(), &st) >= 0 && S_ISREG(st.st_mode);
}

inline bool is_dir(const std::string &path) {
  struct stat st;
  return stat(path.c_str(), &st) >= 0 && S_ISDIR(st.st_mode);
}

inline bool is_valid_path(const std::string &path) {
  size_t level = 0;
  size_t i = 0;

  // Skip slash
  while (i < path.size() && path[i] == '/') {
    i++;
  }

  while (i < path.size()) {
    // Read component
    auto beg = i;
    while (i < path.size() && path[i] != '/') {
      i++;
    }

    auto len = i - beg;
    assert(len > 0);

    if (!path.compare(beg, len, ".")) {
      ;
    } else if (!path.compare(beg, len, "..")) {
      if (level == 0) { return false; }
      level--;
    } else {
      level++;
    }

    // Skip slash
    while (i < path.size() && path[i] == '/') {
      i++;
    }
  }

  return true;
}

inline void read_file(const std::string &path, std::string &out) {
  std::ifstream fs(path, std::ios_base::binary);
  fs.seekg(0, std::ios_base::end);
  auto size = fs.tellg();
  fs.seekg(0);
  out.resize(static_cast<size_t>(size));
  fs.read(&out[0], size);
}

inline std::string file_extension(const std::string &path) {
  std::smatch m;
  auto pat = std::regex("\\.([a-zA-Z0-9]+)$");
  if (std::regex_search(path, m, pat)) { return m[1].str(); }
  return std::string();
}

template <class Fn> void split(const char *b, const char *e, char d, Fn fn) {
  int i = 0;
  int beg = 0;

  while (e ? (b + i != e) : (b[i] != '\0')) {
    if (b[i] == d) {
      fn(&b[beg], &b[i]);
      beg = i + 1;
    }
    i++;
  }

  if (i) { fn(&b[beg], &b[i]); }
}

// NOTE: until the read size reaches `fixed_buffer_size`, use `fixed_buffer`
// to store data. The call can set memory on stack for performance.
class stream_line_reader {
public:
  // max_line_length: getline() fails on a longer line (exceeded() then
  // tells it apart from end of stream). The default is no limit.
  stream_line_reader(Stream &strm, char *fixed_buffer, size_t fixed_buffer_size,
                     size_t max_line_length =
                         std::numeric_limits<size_t>::max())
      : strm_(strm), fixed_buffer_(fixed_buffer),
        fixed_buffer_size_(fixed_buffer_size), fixed_buffer_used_size_(0),
        max_line_length_(max_line_length), exceeded_(false) {
    fixed_buffer_[0] = '\0';
  }

  bool exceeded() const { return exceeded_; }

  const char *ptr() const {
    if (glowable_buffer_.empty()) {
      return fixed_buffer_;
    } else {
      return glowable_buffer_.data();
    }
  }

  size_t size() const {
    if (glowable_buffer_.empty()) {
      return fixed_buffer_used_size_;
    } else {
      return glowable_buffer_.size();
    }
  }

  bool getline() {
    fixed_buffer_used_size_ = 0;
    fixed_buffer_[0] = '\0';
    glowable_buffer_.clear();

    for (size_t i = 0;; i++) {
      char byte;
      auto n = strm_.read(&byte, 1);

      if (n < 0) {
        return false;
      } else if (n == 0) {
        if (i == 0) {
          return false;
        } else {
          break;
        }
      }

      if (i >= max_line_length_) {
        exceeded_ = true;
        return false;
      }

      append(byte);

      if (byte == '\n') { break; }
    }

    return true;
  }

private:
  void append(char c) {
    if (fixed_buffer_used_size_ < fixed_buffer_size_ - 1) {
      fixed_buffer_[fixed_buffer_used_size_++] = c;
      fixed_buffer_[fixed_buffer_used_size_] = '\0';
    } else {
      if (glowable_buffer_.empty()) {
        assert(fixed_buffer_[fixed_buffer_used_size_] == '\0');
        glowable_buffer_.assign(fixed_buffer_, fixed_buffer_used_size_);
      }
      glowable_buffer_ += c;
    }
  }

  Stream &strm_;
  char *fixed_buffer_;
  const size_t fixed_buffer_size_;
  size_t fixed_buffer_used_size_;
  const size_t max_line_length_;
  bool exceeded_;
  std::string glowable_buffer_;
};

inline int close_socket(socket_t sock) {
#ifdef _WIN32
  return closesocket(sock);
#else
  return close(sock);
#endif
}

inline int select_read(socket_t sock, time_t sec, time_t usec) {
#ifdef CPPHTTPLIB_USE_POLL
  struct pollfd pfd_read;
  pfd_read.fd = sock;
  pfd_read.events = POLLIN;

  auto timeout = static_cast<int>(sec * 1000 + usec / 1000);

  return poll(&pfd_read, 1, timeout);
#else
  fd_set fds;
  FD_ZERO(&fds);
  FD_SET(sock, &fds);

  timeval tv;
  tv.tv_sec = static_cast<long>(sec);
  tv.tv_usec = static_cast<long>(usec);

  return select(static_cast<int>(sock + 1), &fds, nullptr, nullptr, &tv);
#endif
}

inline bool wait_until_socket_is_ready(socket_t sock, time_t sec, time_t usec) {
#ifdef CPPHTTPLIB_USE_POLL
  struct pollfd pfd_read;
  pfd_read.fd = sock;
  pfd_read.events = POLLIN | POLLOUT;

  auto timeout = static_cast<int>(sec * 1000 + usec / 1000);

  if (poll(&pfd_read, 1, timeout) > 0 &&
      pfd_read.revents & (POLLIN | POLLOUT)) {
    int error = 0;
    socklen_t len = sizeof(error);
    return getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &len) >= 0 &&
           !error;
  }
  return false;
#else
  fd_set fdsr;
  FD_ZERO(&fdsr);
  FD_SET(sock, &fdsr);

  auto fdsw = fdsr;
  auto fdse = fdsr;

  timeval tv;
  tv.tv_sec = static_cast<long>(sec);
  tv.tv_usec = static_cast<long>(usec);

  if (select(static_cast<int>(sock + 1), &fdsr, &fdsw, &fdse, &tv) > 0 &&
      (FD_ISSET(sock, &fdsr) || FD_ISSET(sock, &fdsw))) {
    int error = 0;
    socklen_t len = sizeof(error);
    return getsockopt(sock, SOL_SOCKET, SO_ERROR, (char *)&error, &len) >= 0 &&
           !error;
  }
  return false;
#endif
}

template <typename T>
inline bool process_and_close_socket(bool is_client_request, socket_t sock,
                                     size_t keep_alive_max_count, T callback,
                                     time_t read_timeout_sec =
                                         CPPHTTPLIB_READ_TIMEOUT_SECOND) {
  assert(keep_alive_max_count > 0);

  bool ret = false;

  if (keep_alive_max_count > 1) {
    auto count = keep_alive_max_count;
    while (count > 0 &&
           (is_client_request ||
            detail::select_read(sock, CPPHTTPLIB_KEEPALIVE_TIMEOUT_SECOND,
                                CPPHTTPLIB_KEEPALIVE_TIMEOUT_USECOND) > 0)) {
      SocketStream strm(sock, read_timeout_sec, 0);
      auto last_connection = count == 1;
      auto connection_close = false;

      ret = callback(strm, last_connection, connection_close);
      if (!ret || connection_close) { break; }

      count--;
    }
  } else {
    SocketStream strm(sock, read_timeout_sec, 0);
    auto dummy_connection_close = false;
    ret = callback(strm, true, dummy_connection_close);
  }

  close_socket(sock);
  return ret;
}

inline int shutdown_socket(socket_t sock) {
#ifdef _WIN32
  return shutdown(sock, SD_BOTH);
#else
  return shutdown(sock, SHUT_RDWR);
#endif
}

template <typename Fn>
socket_t create_socket(const char *host, int port, Fn fn,
                       int socket_flags = 0) {
#ifdef _WIN32
#define SO_SYNCHRONOUS_NONALERT 0x20
#define SO_OPENTYPE 0x7008

  int opt = SO_SYNCHRONOUS_NONALERT;
  setsockopt(INVALID_SOCKET, SOL_SOCKET, SO_OPENTYPE, (char *)&opt,
             sizeof(opt));
#endif

  // Get address info
  struct addrinfo hints;
  struct addrinfo *result;

  memset(&hints, 0, sizeof(struct addrinfo));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = socket_flags;
  hints.ai_protocol = 0;

  auto service = std::to_string(port);

  if (getaddrinfo(host, service.c_str(), &hints, &result)) {
    return INVALID_SOCKET;
  }

  for (auto rp = result; rp; rp = rp->ai_next) {
    // Create a socket
#ifdef _WIN32
    auto sock = WSASocketW(rp->ai_family, rp->ai_socktype, rp->ai_protocol,
                           nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
#else
    auto sock = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
#endif
    if (sock == INVALID_SOCKET) { continue; }

#ifndef _WIN32
    if (fcntl(sock, F_SETFD, FD_CLOEXEC) == -1) { continue; }
#endif

    // Make 'reuse address' option available
    int yes = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<char*>(&yes), sizeof(yes));
#ifdef SO_REUSEPORT
    setsockopt(sock, SOL_SOCKET, SO_REUSEPORT, reinterpret_cast<char*>(&yes), sizeof(yes));
#endif

    // bind or connect
    if (fn(sock, *rp)) {
      freeaddrinfo(result);
      return sock;
    }

    close_socket(sock);
  }

  freeaddrinfo(result);
  return INVALID_SOCKET;
}

inline void set_nonblocking(socket_t sock, bool nonblocking) {
#ifdef _WIN32
  auto flags = nonblocking ? 1UL : 0UL;
  ioctlsocket(sock, FIONBIO, &flags);
#else
  auto flags = fcntl(sock, F_GETFL, 0);
  fcntl(sock, F_SETFL,
        nonblocking ? (flags | O_NONBLOCK) : (flags & (~O_NONBLOCK)));
#endif
}

inline bool is_connection_error() {
#ifdef _WIN32
  return WSAGetLastError() != WSAEWOULDBLOCK;
#else
  return errno != EINPROGRESS;
#endif
}

inline std::string get_remote_addr(socket_t sock) {
  struct sockaddr_storage addr;
  socklen_t len = sizeof(addr);

  if (!getpeername(sock, reinterpret_cast<struct sockaddr *>(&addr), &len)) {
    char ipstr[NI_MAXHOST];

    if (!getnameinfo(reinterpret_cast<struct sockaddr *>(&addr), len, ipstr, sizeof(ipstr),
                     nullptr, 0, NI_NUMERICHOST)) {
      return ipstr;
    }
  }

  return std::string();
}

inline const char *find_content_type(const std::string &path) {
  auto ext = file_extension(path);
  if (ext == "txt") {
    return "text/plain";
  } else if (ext == "html") {
    return "text/html";
  } else if (ext == "css") {
    return "text/css";
  } else if (ext == "jpeg" || ext == "jpg") {
    return "image/jpg";
  } else if (ext == "png") {
    return "image/png";
  } else if (ext == "gif") {
    return "image/gif";
  } else if (ext == "svg") {
    return "image/svg+xml";
  } else if (ext == "ico") {
    return "image/x-icon";
  } else if (ext == "json") {
    return "application/json";
  } else if (ext == "pdf") {
    return "application/pdf";
  } else if (ext == "js") {
    return "application/javascript";
  } else if (ext == "xml") {
    return "application/xml";
  } else if (ext == "xhtml") {
    return "application/xhtml+xml";
  }
  return nullptr;
}

// The reason phrase of each status the server may send, as RFC 9110 names
// it (413 and 422 keep their older names, which the API docs use). Any
// other status is sent without one, which RFC 9112 allows, rather than with
// a wrong one: a 411 used to go out as "411 Internal Server Error".
inline const char *status_message(int status) {
  switch (status) {
  case 200: return "OK";
  case 201: return "Created";
  case 204: return "No Content";
  case 206: return "Partial Content";
  case 301: return "Moved Permanently";
  case 302: return "Found";
  case 303: return "See Other";
  case 304: return "Not Modified";
  case 400: return "Bad Request";
  case 401: return "Unauthorized";
  case 403: return "Forbidden";
  case 404: return "Not Found";
  case 405: return "Method Not Allowed";
  case 409: return "Conflict";
  case 411: return "Length Required";
  case 413: return "Payload Too Large";
  case 414: return "URI Too Long";
  case 415: return "Unsupported Media Type";
  case 416: return "Range Not Satisfiable";
  case 422: return "Unprocessable Entity";
  case 423: return "Locked";
  case 431: return "Request Header Fields Too Large";
  case 500: return "Internal Server Error";
  case 503: return "Service Unavailable";
  default: return "";
  }
}

#ifdef CPPHTTPLIB_ZLIB_SUPPORT
inline bool can_compress(const std::string &content_type) {
  return !content_type.find("text/") || content_type == "image/svg+xml" ||
         content_type == "application/javascript" ||
         content_type == "application/json" ||
         content_type == "application/xml" ||
         content_type == "application/xhtml+xml";
}

inline bool compress(std::string &content) {
  z_stream strm;
  strm.zalloc = Z_NULL;
  strm.zfree = Z_NULL;
  strm.opaque = Z_NULL;

  auto ret = deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 31, 8,
                          Z_DEFAULT_STRATEGY);
  if (ret != Z_OK) { return false; }

  strm.avail_in = content.size();
  strm.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(content.data()));

  std::string compressed;

  const auto bufsiz = 16384;
  char buff[bufsiz];
  do {
    strm.avail_out = bufsiz;
    strm.next_out = reinterpret_cast<Bytef*>(buff);
    ret = deflate(&strm, Z_FINISH);
    assert(ret != Z_STREAM_ERROR);
    compressed.append(buff, bufsiz - strm.avail_out);
  } while (strm.avail_out == 0);

  assert(ret == Z_STREAM_END);
  assert(strm.avail_in == 0);

  content.swap(compressed);

  deflateEnd(&strm);
  return true;
}

class decompressor {
public:
  decompressor() {
    strm.zalloc = Z_NULL;
    strm.zfree = Z_NULL;
    strm.opaque = Z_NULL;

    // 15 is the value of wbits, which should be at the maximum possible value
    // to ensure that any gzip stream can be decoded. The offset of 16 specifies
    // that the stream to decompress will be formatted with a gzip wrapper.
    is_valid_ = inflateInit2(&strm, 16 + 15) == Z_OK;
  }

  ~decompressor() { inflateEnd(&strm); }

  bool is_valid() const { return is_valid_; }

  template <typename T>
  bool decompress(const char *data, size_t data_length, T callback) {
    int ret = Z_OK;

    strm.avail_in = data_length;
    strm.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef *>(data));

    const auto bufsiz = 16384;
    char buff[bufsiz];
    do {
      strm.avail_out = bufsiz;
      strm.next_out = reinterpret_cast<Bytef*>(buff);

      ret = inflate(&strm, Z_NO_FLUSH);
      assert(ret != Z_STREAM_ERROR);
      switch (ret) {
      case Z_NEED_DICT:
      case Z_DATA_ERROR:
      case Z_MEM_ERROR: inflateEnd(&strm); return false;
      }

      if (!callback(buff, bufsiz - strm.avail_out)) { return false; }
    } while (strm.avail_out == 0);

    return ret == Z_STREAM_END;
  }

private:
  bool is_valid_;
  z_stream strm;
};
#endif

inline bool has_header(const Headers &headers, const char *key) {
  return headers.find(key) != headers.end();
}

inline const char *get_header_value(const Headers &headers, const char *key,
                                    size_t id = 0, const char *def = nullptr) {
  auto it = headers.find(key);
  std::advance(it, id);
  if (it != headers.end()) { return it->second.c_str(); }
  return def;
}

inline uint64_t get_header_value_uint64(const Headers &headers, const char *key,
                                        int def = 0) {
  auto it = headers.find(key);
  if (it != headers.end()) {
    return std::strtoull(it->second.data(), nullptr, 10);
  }
  return def;
}

inline bool is_header_space(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' ||
         c == '\f';
}

// Splits "Name: value\r\n" into a name and a value without surrounding
// white space. The value may be empty (a header that is present but empty
// is not the same as a missing one: an empty RandomX-Algorithm is a 400). A
// line with no colon after the first character yields nothing and is
// ignored, as before. This replaces a std::regex match whose recursion depth
// grew with the line length. Used for the headers of responses the client
// reads; the server reads those of requests with parse_request_header_line.
inline bool parse_header_line(const char *line, size_t len, std::string &key,
                              std::string &val) {
  if (len < 2 || line[len - 2] != '\r' || line[len - 1] != '\n') {
    return false;
  }
  len -= 2;
  size_t colon = 1;
  while (colon < len && line[colon] != ':') {
    ++colon;
  }
  if (colon >= len) { return false; }
  size_t begin = colon + 1;
  while (begin < len && is_header_space(line[begin])) {
    ++begin;
  }
  size_t end = len;
  while (end > begin && is_header_space(line[end - 1])) {
    --end;
  }
  key.assign(line, colon);
  val.assign(line + begin, end - begin);
  return true;
}

// The characters a header name may hold (tchar, RFC 9110 section 5.6.2).
inline bool is_token_char(char c) {
  if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
      (c >= '0' && c <= '9')) {
    return true;
  }
  switch (c) {
  case '!': case '#': case '$': case '%': case '&': case '\'':
  case '*': case '+': case '-': case '.': case '^': case '_':
  case '`': case '|': case '~': return true;
  default: return false;
  }
}

// A header line of a request, read strictly (RFC 9112 section 5, RFC 9110
// section 5): a name of token characters with the colon right after it, a
// value without control characters other than HTAB, and CRLF. Any other
// line makes the request a 400: a line without a colon or with an empty
// name, white space (or anything else a name cannot hold) before the
// colon, a line that starts with white space (obs-fold, a continuation of
// the line before it), a line that ends in a bare LF, and CR or NUL in a
// value. Such lines used to be skipped, so the service could read the
// headers differently from a proxy in front of it ("Content-Length : 5").
// The client keeps reading responses with parse_header_line.
inline bool parse_request_header_line(const char *line, size_t len,
                                      std::string &key, std::string &val) {
  if (len < 2 || line[len - 2] != '\r' || line[len - 1] != '\n') {
    return false;
  }
  len -= 2;
  size_t colon = 0;
  while (colon < len && is_token_char(line[colon])) {
    ++colon;
  }
  if (colon == 0 || colon >= len || line[colon] != ':') { return false; }
  for (size_t i = colon + 1; i < len; ++i) {
    auto c = static_cast<unsigned char>(line[i]);
    if (c != '\t' && (c < 0x20 || c == 0x7f)) { return false; }
  }
  size_t begin = colon + 1;
  while (begin < len && (line[begin] == ' ' || line[begin] == '\t')) {
    ++begin;
  }
  size_t end = len;
  while (end > begin && (line[end - 1] == ' ' || line[end - 1] == '\t')) {
    --end;
  }
  key.assign(line, colon);
  val.assign(line + begin, end - begin);
  return true;
}

// Fails on end of stream, on a line longer than CPPHTTPLIB_HEADER_MAX_LENGTH
// and on more than CPPHTTPLIB_HEADER_MAX_COUNT lines.
inline bool read_headers(Stream &strm, Headers &headers) {
  const auto bufsiz = 2048;
  char buf[bufsiz];

  stream_line_reader reader(strm, buf, bufsiz, CPPHTTPLIB_HEADER_MAX_LENGTH);

  for (size_t lines = 0;; ++lines) {
    if (!reader.getline()) { return false; }
    if (!strcmp(reader.ptr(), "\r\n")) { break; }
    if (lines >= CPPHTTPLIB_HEADER_MAX_COUNT) { return false; }
    std::string key, val;
    if (parse_header_line(reader.ptr(), reader.size(), key, val)) {
      headers.emplace(std::move(key), std::move(val));
    }
  }

  return true;
}

typedef std::function<bool(const char *data, size_t data_length)>
    ContentReceiverCore;

inline bool read_content_with_length(Stream &strm, uint64_t len,
                                     Progress progress,
                                     ContentReceiverCore out) {
  char buf[CPPHTTPLIB_RECV_BUFSIZ];

  uint64_t r = 0;
  while (r < len) {
    auto read_len = static_cast<size_t>(len - r);
    auto n = strm.read(buf, std::min(read_len, CPPHTTPLIB_RECV_BUFSIZ));
    if (n <= 0) { return false; }

    if (!out(buf, n)) { return false; }

    r += n;

    if (progress) {
      if (!progress(r, len)) { return false; }
    }
  }

  return true;
}

inline void skip_content_with_length(Stream &strm, uint64_t len) {
  char buf[CPPHTTPLIB_RECV_BUFSIZ];
  uint64_t r = 0;
  while (r < len) {
    auto read_len = static_cast<size_t>(len - r);
    auto n = strm.read(buf, std::min(read_len, CPPHTTPLIB_RECV_BUFSIZ));
    if (n <= 0) { return; }
    r += n;
  }
}

inline bool read_content_without_length(Stream &strm, ContentReceiverCore out) {
  char buf[CPPHTTPLIB_RECV_BUFSIZ];
  for (;;) {
    auto n = strm.read(buf, CPPHTTPLIB_RECV_BUFSIZ);
    if (n < 0) {
      return false;
    } else if (n == 0) {
      return true;
    }
    if (!out(buf, n)) { return false; }
  }

  return true;
}

// Parses a chunk-size line: hex digits, optionally followed by chunk
// extensions (";name=value"), then CRLF. Returns false for anything else,
// including a size that does not fit in 64 bits; never throws.
inline bool parse_chunk_size(const char *line, size_t len, uint64_t &size) {
  size_t i = 0;
  uint64_t value = 0;
  for (; i < len; ++i) {
    auto c = line[i];
    int digit;
    if (c >= '0' && c <= '9') {
      digit = c - '0';
    } else if (c >= 'a' && c <= 'f') {
      digit = c - 'a' + 10;
    } else if (c >= 'A' && c <= 'F') {
      digit = c - 'A' + 10;
    } else {
      break;
    }
    if (value > (std::numeric_limits<uint64_t>::max() >> 4)) { return false; }
    value = (value << 4) | static_cast<uint64_t>(digit);
  }
  if (i == 0) { return false; }
  while (i < len && (line[i] == ' ' || line[i] == '\t')) {
    ++i;
  }
  if (i < len && line[i] == ';') {
    while (i < len && line[i] != '\r') {
      ++i;
    }
  }
  if (len - i != 2 || line[i] != '\r' || line[i + 1] != '\n') { return false; }
  size = value;
  return true;
}

// Chunk-size and other lines in a chunked body longer than this are
// malformed.
#define CPPHTTPLIB_CHUNK_LINE_MAX_LENGTH 1024

inline bool read_content_chunked(Stream &strm, ContentReceiverCore out) {
  const auto bufsiz = 16;
  char buf[bufsiz];

  stream_line_reader reader(strm, buf, bufsiz, CPPHTTPLIB_CHUNK_LINE_MAX_LENGTH);

  uint64_t chunk_len = 0;
  if (!reader.getline() ||
      !parse_chunk_size(reader.ptr(), reader.size(), chunk_len)) {
    return false;
  }

  while (chunk_len > 0) {
    if (!read_content_with_length(strm, chunk_len, nullptr, out)) {
      return false;
    }

    // The CRLF that ends the chunk's data.
    if (!reader.getline() || strcmp(reader.ptr(), "\r\n")) { return false; }

    if (!reader.getline() ||
        !parse_chunk_size(reader.ptr(), reader.size(), chunk_len)) {
      return false;
    }
  }

  // The CRLF after the last (empty) chunk.
  if (!reader.getline() || strcmp(reader.ptr(), "\r\n")) { return false; }

  return true;
}

// Whether the Connection header lists option: it holds a comma-separated
// list of case-insensitive tokens, possibly over several header lines (RFC
// 9110 section 7.6.1), so "Connection: Close" and "Connection: TE, close"
// both ask to close.
inline bool has_connection_option(const Headers &headers, const char *option) {
  auto option_len = strlen(option);
  auto range = headers.equal_range("Connection");
  for (auto it = range.first; it != range.second; ++it) {
    const auto &value = it->second;
    size_t begin = 0;
    while (begin <= value.size()) {
      auto comma = value.find(',', begin);
      if (comma == std::string::npos) { comma = value.size(); }
      auto b = begin;
      auto e = comma;
      while (b < e && (value[b] == ' ' || value[b] == '\t')) {
        ++b;
      }
      while (e > b && (value[e - 1] == ' ' || value[e - 1] == '\t')) {
        --e;
      }
      if (e - b == option_len) {
        size_t i = 0;
        while (i < option_len && ::tolower(static_cast<unsigned char>(value[b + i])) ==
                                     ::tolower(static_cast<unsigned char>(option[i]))) {
          ++i;
        }
        if (i == option_len) { return true; }
      }
      begin = comma + 1;
    }
  }
  return false;
}

inline bool is_chunked_transfer_encoding(const Headers &headers) {
  return !strcasecmp(get_header_value(headers, "Transfer-Encoding", 0, ""),
                     "chunked");
}

// Whether a Content-Encoding header names a coding: anything in its
// comma-separated list (RFC 9110 section 8.4), over all its header lines,
// other than "identity", which means none. Coding names are
// case-insensitive.
inline bool has_content_coding(const Headers &headers) {
  auto range = headers.equal_range("Content-Encoding");
  for (auto it = range.first; it != range.second; ++it) {
    const auto &value = it->second;
    size_t begin = 0;
    while (begin <= value.size()) {
      auto comma = value.find(',', begin);
      if (comma == std::string::npos) { comma = value.size(); }
      auto b = begin;
      auto e = comma;
      while (b < e && (value[b] == ' ' || value[b] == '\t')) {
        ++b;
      }
      while (e > b && (value[e - 1] == ' ' || value[e - 1] == '\t')) {
        --e;
      }
      if (e > b && strcasecmp(value.substr(b, e - b).c_str(), "identity")) {
        return true;
      }
      begin = comma + 1;
    }
  }
  return false;
}

// Every Content-Length header of a message: one or more equal decimal
// numbers that fit in 64 bits. Never throws.
inline bool parse_content_length(const Headers &headers, uint64_t &len) {
  auto range = headers.equal_range("Content-Length");
  bool found = false;
  for (auto it = range.first; it != range.second; ++it) {
    const auto &text = it->second;
    if (text.empty()) { return false; }
    uint64_t value = 0;
    for (auto c : text) {
      if (c < '0' || c > '9') { return false; }
      auto digit = static_cast<uint64_t>(c - '0');
      if (value > (std::numeric_limits<uint64_t>::max() - digit) / 10) {
        return false;
      }
      value = value * 10 + digit;
    }
    if (found && value != len) { return false; }
    len = value;
    found = true;
  }
  return found;
}

template <typename T>
bool read_content(Stream &strm, T &x, size_t payload_max_length, int &status,
                  Progress progress, ContentReceiverCore receiver) {

  ContentReceiverCore out = [&](const char *buf, size_t n) {
    return receiver(buf, n);
  };

#ifdef CPPHTTPLIB_ZLIB_SUPPORT
  detail::decompressor decompressor;

  if (!decompressor.is_valid()) {
    status = 500;
    return false;
  }

  if (x.get_header_value("Content-Encoding") == "gzip") {
    out = [&](const char *buf, size_t n) {
      return decompressor.decompress(
          buf, n, [&](const char *buf, size_t n) { return receiver(buf, n); });
    };
  }
#else
  if (x.get_header_value("Content-Encoding") == "gzip") {
    status = 415;
    return false;
  }
#endif

  auto ret = true;
  auto exceed_payload_max_length = false;

  // The limit applies to the body as received, however it is delimited:
  // a chunked body or one without Content-Length used to be read without
  // any bound.
  size_t received = 0;
  ContentReceiverCore limited = [&](const char *buf, size_t n) {
    if (n > payload_max_length - received) {
      exceed_payload_max_length = true;
      return false;
    }
    received += n;
    return out(buf, n);
  };

  uint64_t len = 0;
  if (has_header(x.headers, "Transfer-Encoding")) {
    // The only transfer coding this server reads is chunked; a body in
    // any other coding cannot be delimited, so the request is malformed.
    if (x.get_header_value_count("Transfer-Encoding") != 1 ||
        !is_chunked_transfer_encoding(x.headers)) {
      status = 400;
      return false;
    }
    ret = read_content_chunked(strm, limited);
  } else if (!has_header(x.headers, "Content-Length")) {
    ret = read_content_without_length(strm, limited);
  } else if (!parse_content_length(x.headers, len)) {
    // Not a decimal number, out of range, or several that disagree:
    // where the body ends is unknown.
    status = 400;
    return false;
  } else {
    if (len > payload_max_length) {
      exceed_payload_max_length = true;
      skip_content_with_length(strm, len);
      ret = false;
    } else if (len > 0) {
      ret = read_content_with_length(strm, len, progress, limited);
    }
  }

  if (!ret) { status = exceed_payload_max_length ? 413 : 400; }

  return ret;
}

template <typename T>
inline int write_headers(Stream &strm, const T &info, const Headers &headers) {
  auto write_len = 0;
  for (const auto &x : info.headers) {
    auto len =
        strm.write_format("%s: %s\r\n", x.first.c_str(), x.second.c_str());
    if (len < 0) { return len; }
    write_len += len;
  }
  for (const auto &x : headers) {
    auto len =
        strm.write_format("%s: %s\r\n", x.first.c_str(), x.second.c_str());
    if (len < 0) { return len; }
    write_len += len;
  }
  auto len = strm.write("\r\n");
  if (len < 0) { return len; }
  write_len += len;
  return write_len;
}

inline ssize_t write_content(Stream &strm, ContentProvider content_provider,
                             size_t offset, size_t length) {
  size_t begin_offset = offset;
  size_t end_offset = offset + length;
  while (offset < end_offset) {
    ssize_t written_length = 0;
    content_provider(
        offset, end_offset - offset,
        [&](const char *d, size_t l) {
          offset += l;
          written_length = strm.write(d, l);
        },
        [&](void) { written_length = -1; });
    if (written_length < 0) { return written_length; }
  }
  return static_cast<ssize_t>(offset - begin_offset);
}

inline ssize_t write_content_chunked(Stream &strm,
                                     ContentProvider content_provider) {
  size_t offset = 0;
  auto data_available = true;
  ssize_t total_written_length = 0;
  while (data_available) {
    ssize_t written_length = 0;
    content_provider(
        offset, 0,
        [&](const char *d, size_t l) {
          data_available = l > 0;
          offset += l;

          // Emit chunked response header and footer for each chunk
          auto chunk = from_i_to_hex(l) + "\r\n" + std::string(d, l) + "\r\n";
          written_length = strm.write(chunk);
        },
        [&](void) {
          data_available = false;
          written_length = strm.write("0\r\n\r\n");
        });

    if (written_length < 0) { return written_length; }
    total_written_length += written_length;
  }
  return total_written_length;
}

template <typename T>
inline bool redirect(T &cli, const Request &req, Response &res,
                     const std::string &path) {
  Request new_req;
  new_req.method = req.method;
  new_req.path = path;
  new_req.headers = req.headers;
  new_req.body = req.body;
  new_req.redirect_count = req.redirect_count - 1;
  new_req.response_handler = req.response_handler;
  new_req.content_receiver = req.content_receiver;
  new_req.progress = req.progress;

  Response new_res;
  auto ret = cli.send(new_req, new_res);
  if (ret) { res = new_res; }
  return ret;
}

inline std::string encode_url(const std::string &s) {
  std::string result;

  for (auto i = 0; s[i]; i++) {
    switch (s[i]) {
    case ' ': result += "%20"; break;
    case '+': result += "%2B"; break;
    case '\r': result += "%0D"; break;
    case '\n': result += "%0A"; break;
    case '\'': result += "%27"; break;
    case ',': result += "%2C"; break;
    case ':': result += "%3A"; break;
    case ';': result += "%3B"; break;
    default:
      auto c = static_cast<uint8_t>(s[i]);
      if (c >= 0x80) {
        result += '%';
        char hex[4];
        size_t len = snprintf(hex, sizeof(hex) - 1, "%02X", c);
        assert(len == 2);
        result.append(hex, len);
      } else {
        result += s[i];
      }
      break;
    }
  }

  return result;
}

inline std::string decode_url(const std::string &s) {
  std::string result;

  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '%' && i + 1 < s.size()) {
      if (s[i + 1] == 'u') {
        int val = 0;
        if (from_hex_to_i(s, i + 2, 4, val)) {
          // 4 digits Unicode codes
          char buff[4];
          size_t len = to_utf8(val, buff);
          if (len > 0) { result.append(buff, len); }
          i += 5; // 'u0000'
        } else {
          result += s[i];
        }
      } else {
        int val = 0;
        if (from_hex_to_i(s, i + 1, 2, val)) {
          // 2 digits hex codes
          result += val;
          i += 2; // '00'
        } else {
          result += s[i];
        }
      }
    } else if (s[i] == '+') {
      result += ' ';
    } else {
      result += s[i];
    }
  }

  return result;
}

inline void parse_query_text(const std::string &s, Params &params) {
  split(&s[0], &s[s.size()], '&', [&](const char *b, const char *e) {
    std::string key;
    std::string val;
    split(b, e, '=', [&](const char *b, const char *e) {
      if (key.empty()) {
        key.assign(b, e);
      } else {
        val.assign(b, e);
      }
    });
    params.emplace(key, decode_url(val));
  });
}

inline bool parse_multipart_boundary(const std::string &content_type,
                                     std::string &boundary) {
  auto pos = content_type.find("boundary=");
  if (pos == std::string::npos) { return false; }

  boundary = content_type.substr(pos + 9);
  return true;
}

inline bool parse_multipart_formdata(const std::string &boundary,
                                     const std::string &body,
                                     MultipartFiles &files) {
  static std::string dash = "--";
  static std::string crlf = "\r\n";

  static std::regex re_content_type("Content-Type: (.*?)",
                                    std::regex_constants::icase);

  static std::regex re_content_disposition(
      "Content-Disposition: form-data; name=\"(.*?)\"(?:; filename=\"(.*?)\")?",
      std::regex_constants::icase);

  auto dash_boundary = dash + boundary;

  auto pos = body.find(dash_boundary);
  if (pos != 0) { return false; }

  pos += dash_boundary.size();

  auto next_pos = body.find(crlf, pos);
  if (next_pos == std::string::npos) { return false; }

  pos = next_pos + crlf.size();

  while (pos < body.size()) {
    next_pos = body.find(crlf, pos);
    if (next_pos == std::string::npos) { return false; }

    std::string name;
    MultipartFile file;

    auto header = body.substr(pos, (next_pos - pos));

    while (pos != next_pos) {
      std::smatch m;
      if (std::regex_match(header, m, re_content_type)) {
        file.content_type = m[1];
      } else if (std::regex_match(header, m, re_content_disposition)) {
        name = m[1];
        file.filename = m[2];
      }

      pos = next_pos + crlf.size();

      next_pos = body.find(crlf, pos);
      if (next_pos == std::string::npos) { return false; }

      header = body.substr(pos, (next_pos - pos));
    }

    pos = next_pos + crlf.size();

    next_pos = body.find(crlf + dash_boundary, pos);

    if (next_pos == std::string::npos) { return false; }

    file.offset = pos;
    file.length = next_pos - pos;

    pos = next_pos + crlf.size() + dash_boundary.size();

    next_pos = body.find(crlf, pos);
    if (next_pos == std::string::npos) { return false; }

    files.emplace(name, file);

    pos = next_pos + crlf.size();
  }

  return true;
}

inline bool parse_range_header(const std::string &s, Ranges &ranges) {
  try {
    static auto re = std::regex(R"(bytes=(\d*-\d*(?:,\s*\d*-\d*)*))");
    std::smatch m;
    if (std::regex_match(s, m, re)) {
      auto pos = m.position(1);
      auto len = m.length(1);
      detail::split(&s[pos], &s[pos + len], ',',
                    [&](const char *b, const char *e) {
                      static auto re = std::regex(R"(\s*(\d*)-(\d*))");
                      std::cmatch m;
                      if (std::regex_match(b, e, m, re)) {
                        ssize_t first = -1;
                        if (!m.str(1).empty()) {
                          first = static_cast<ssize_t>(std::stoll(m.str(1)));
                        }

                        ssize_t last = -1;
                        if (!m.str(2).empty()) {
                          last = static_cast<ssize_t>(std::stoll(m.str(2)));
                        }

                        if (first != -1 && last != -1 && first > last) {
                          throw std::runtime_error("invalid range error");
                        }
                        ranges.emplace_back(std::make_pair(first, last));
                      }
                    });
      return true;
    }
    return false;
  } catch (...) { return false; }
}

inline std::string to_lower(const char *beg, const char *end) {
  std::string out;
  auto it = beg;
  while (it != end) {
    out += ::tolower(*it);
    it++;
  }
  return out;
}

inline std::string make_multipart_data_boundary() {
  static const char data[] =
      "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

  std::random_device seed_gen;
  std::mt19937 engine(seed_gen());

  std::string result = "--cpp-httplib-multipart-data-";

  for (auto i = 0; i < 16; i++) {
    result += data[engine() % (sizeof(data) - 1)];
  }

  return result;
}

inline std::pair<size_t, size_t>
get_range_offset_and_length(const Request &req, size_t content_length,
                            size_t index) {
  auto r = req.ranges[index];

  if (r.first == -1 && r.second == -1) {
    return std::make_pair(0, content_length);
  }

  if (r.first == -1) {
    r.first = content_length - r.second;
    r.second = content_length - 1;
  }

  if (r.second == -1) { r.second = content_length - 1; }

  return std::make_pair(r.first, r.second - r.first + 1);
}

inline std::string make_content_range_header_field(size_t offset, size_t length,
                                                   size_t content_length) {
  std::string field = "bytes ";
  field += std::to_string(offset);
  field += "-";
  field += std::to_string(offset + length - 1);
  field += "/";
  field += std::to_string(content_length);
  return field;
}

template <typename SToken, typename CToken, typename Content>
bool process_multipart_ranges_data(const Request &req, Response &res,
                                   const std::string &boundary,
                                   const std::string &content_type,
                                   SToken stoken, CToken ctoken,
                                   Content content) {
  for (size_t i = 0; i < req.ranges.size(); i++) {
    ctoken("--");
    stoken(boundary);
    ctoken("\r\n");
    if (!content_type.empty()) {
      ctoken("Content-Type: ");
      stoken(content_type);
      ctoken("\r\n");
    }

    auto offsets = detail::get_range_offset_and_length(req, res.body.size(), i);
    auto offset = offsets.first;
    auto length = offsets.second;

    ctoken("Content-Range: ");
    stoken(make_content_range_header_field(offset, length, res.body.size()));
    ctoken("\r\n");
    ctoken("\r\n");
    if (!content(offset, length)) { return false; }
    ctoken("\r\n");
  }

  ctoken("--");
  stoken(boundary);
  ctoken("--\r\n");

  return true;
}

inline std::string make_multipart_ranges_data(const Request &req, Response &res,
                                              const std::string &boundary,
                                              const std::string &content_type) {
  std::string data;

  process_multipart_ranges_data(
      req, res, boundary, content_type,
      [&](const std::string &token) { data += token; },
      [&](const char *token) { data += token; },
      [&](size_t offset, size_t length) {
        data += res.body.substr(offset, length);
        return true;
      });

  return data;
}

inline size_t
get_multipart_ranges_data_length(const Request &req, Response &res,
                                 const std::string &boundary,
                                 const std::string &content_type) {
  size_t data_length = 0;

  process_multipart_ranges_data(
      req, res, boundary, content_type,
      [&](const std::string &token) { data_length += token.size(); },
      [&](const char *token) { data_length += strlen(token); },
      [&](size_t /*offset*/, size_t length) {
        data_length += length;
        return true;
      });

  return data_length;
}

inline bool write_multipart_ranges_data(Stream &strm, const Request &req,
                                        Response &res,
                                        const std::string &boundary,
                                        const std::string &content_type) {
  return process_multipart_ranges_data(
      req, res, boundary, content_type,
      [&](const std::string &token) { strm.write(token); },
      [&](const char *token) { strm.write(token); },
      [&](size_t offset, size_t length) {
        return detail::write_content(strm, res.content_provider, offset,
                                     length) >= 0;
      });
}

inline std::pair<size_t, size_t>
get_range_offset_and_length(const Request &req, const Response &res,
                            size_t index) {
  auto r = req.ranges[index];

  if (r.second == -1) { r.second = res.content_provider_resource_length - 1; }

  return std::make_pair(r.first, r.second - r.first + 1);
}

#ifdef _WIN32
class WSInit {
public:
  WSInit() {
    WSADATA wsaData;
    WSAStartup(0x0002, &wsaData);
  }

  ~WSInit() { WSACleanup(); }
};

static WSInit wsinit_;
#endif

} // namespace detail

// Header utilities
inline std::pair<std::string, std::string> make_range_header(Ranges ranges) {
  std::string field = "bytes=";
  auto i = 0;
  for (auto r : ranges) {
    if (i != 0) { field += ", "; }
    if (r.first != -1) { field += std::to_string(r.first); }
    field += '-';
    if (r.second != -1) { field += std::to_string(r.second); }
    i++;
  }
  return std::make_pair("Range", field);
}

inline std::pair<std::string, std::string>
make_basic_authentication_header(const std::string &username,
                                 const std::string &password) {
  auto field = "Basic " + detail::base64_encode(username + ":" + password);
  return std::make_pair("Authorization", field);
}

// Request implementation
inline bool Request::has_header(const char *key) const {
  return detail::has_header(headers, key);
}

inline std::string Request::get_header_value(const char *key, size_t id) const {
  return detail::get_header_value(headers, key, id, "");
}

inline size_t Request::get_header_value_count(const char *key) const {
  auto r = headers.equal_range(key);
  return std::distance(r.first, r.second);
}

inline void Request::set_header(const char *key, const char *val) {
  headers.emplace(key, val);
}

inline void Request::set_header(const char *key, const std::string &val) {
  headers.emplace(key, val);
}

inline bool Request::has_param(const char *key) const {
  return params.find(key) != params.end();
}

inline std::string Request::get_param_value(const char *key, size_t id) const {
  auto it = params.find(key);
  std::advance(it, id);
  if (it != params.end()) { return it->second; }
  return std::string();
}

inline size_t Request::get_param_value_count(const char *key) const {
  auto r = params.equal_range(key);
  return std::distance(r.first, r.second);
}

inline bool Request::has_file(const char *key) const {
  return files.find(key) != files.end();
}

inline MultipartFile Request::get_file_value(const char *key) const {
  auto it = files.find(key);
  if (it != files.end()) { return it->second; }
  return MultipartFile();
}

// Response implementation
inline bool Response::has_header(const char *key) const {
  return headers.find(key) != headers.end();
}

inline std::string Response::get_header_value(const char *key,
                                              size_t id) const {
  return detail::get_header_value(headers, key, id, "");
}

inline size_t Response::get_header_value_count(const char *key) const {
  auto r = headers.equal_range(key);
  return std::distance(r.first, r.second);
}

inline void Response::set_header(const char *key, const char *val) {
  headers.emplace(key, val);
}

inline void Response::set_header(const char *key, const std::string &val) {
  headers.emplace(key, val);
}

inline void Response::set_redirect(const char *url) {
  set_header("Location", url);
  status = 302;
}

inline void Response::set_content(const char *s, size_t n,
                                  const char *content_type) {
  body.assign(s, n);
  set_header("Content-Type", content_type);
}

inline void Response::set_content(const std::string &s,
                                  const char *content_type) {
  body = s;
  set_header("Content-Type", content_type);
}

inline void Response::set_content_provider(
    size_t length,
    std::function<void(size_t offset, size_t length, DataSink sink)> provider,
    std::function<void()> resource_releaser) {
  assert(length > 0);
  content_provider_resource_length = length;
  content_provider = [provider](size_t offset, size_t length, DataSink sink,
                                Done) { provider(offset, length, sink); };
  content_provider_resource_releaser = resource_releaser;
}

inline void Response::set_chunked_content_provider(
    std::function<void(size_t offset, DataSink sink, Done done)> provider,
    std::function<void()> resource_releaser) {
  content_provider_resource_length = 0;
  content_provider = [provider](size_t offset, size_t, DataSink sink,
                                Done done) { provider(offset, sink, done); };
  content_provider_resource_releaser = resource_releaser;
}

// Rstream implementation
template <typename... Args>
inline int Stream::write_format(const char *fmt, const Args &... args) {
  const auto bufsiz = 2048;
  char buf[bufsiz];

#if defined(_MSC_VER) && _MSC_VER < 1900
  auto n = _snprintf_s(buf, bufsiz, bufsiz - 1, fmt, args...);
#else
  auto n = snprintf(buf, bufsiz - 1, fmt, args...);
#endif
  if (n <= 0) { return n; }

  if (n >= bufsiz - 1) {
    std::vector<char> glowable_buf(bufsiz);

    while (n >= static_cast<int>(glowable_buf.size() - 1)) {
      glowable_buf.resize(glowable_buf.size() * 2);
#if defined(_MSC_VER) && _MSC_VER < 1900
      n = _snprintf_s(&glowable_buf[0], glowable_buf.size(),
                      glowable_buf.size() - 1, fmt, args...);
#else
      n = snprintf(&glowable_buf[0], glowable_buf.size() - 1, fmt, args...);
#endif
    }
    return write(&glowable_buf[0], n);
  } else {
    return write(buf, n);
  }
}

// Socket stream implementation
inline SocketStream::SocketStream(socket_t sock, time_t read_timeout_sec,
                                  time_t read_timeout_usec)
    : sock_(sock), read_timeout_sec_(read_timeout_sec),
      read_timeout_usec_(read_timeout_usec) {}

inline SocketStream::~SocketStream() {}

inline int SocketStream::read(char *ptr, size_t size) {
  if (detail::select_read(sock_, read_timeout_sec_, read_timeout_usec_) > 0) {
    return recv(sock_, ptr, static_cast<int>(size), 0);
  }
  return -1;
}

inline int SocketStream::write(const char *ptr, size_t size) {
  return send(sock_, ptr, static_cast<int>(size), 0);
}

inline int SocketStream::write(const char *ptr) {
  return write(ptr, strlen(ptr));
}

inline int SocketStream::write(const std::string &s) {
  return write(s.data(), s.size());
}

inline std::string SocketStream::get_remote_addr() const {
  return detail::get_remote_addr(sock_);
}

// Buffer stream implementation
inline int BufferStream::read(char *ptr, size_t size) {
#if defined(_MSC_VER) && _MSC_VER < 1900
  return static_cast<int>(buffer._Copy_s(ptr, size, size));
#else
  return static_cast<int>(buffer.copy(ptr, size));
#endif
}

inline int BufferStream::write(const char *ptr, size_t size) {
  buffer.append(ptr, size);
  return static_cast<int>(size);
}

inline int BufferStream::write(const char *ptr) {
  return write(ptr, strlen(ptr));
}

inline int BufferStream::write(const std::string &s) {
  return write(s.data(), s.size());
}

inline std::string BufferStream::get_remote_addr() const { return ""; }

inline const std::string &BufferStream::get_buffer() const { return buffer; }

// HTTP server implementation

namespace detail {

inline int socket_error() {
#ifdef _WIN32
  return WSAGetLastError();
#else
  return errno;
#endif
}

inline bool is_would_block(int err) {
#ifdef _WIN32
  return err == WSAEWOULDBLOCK;
#else
  return err == EAGAIN || err == EWOULDBLOCK;
#endif
}

inline bool is_interrupted(int err) {
#ifdef _WIN32
  return err == WSAEINTR;
#else
  return err == EINTR;
#endif
}

// The request line, for example "POST /hash HTTP/1.1\r\n": a method, the
// request target and the version, with one space between them (RFC 9112
// section 3). The target holds visible ASCII characters only (0x21 to
// 0x7e, RFC 3986: anything else is percent-encoded), so the line holds
// nothing but those and its two spaces. A target used to take anything up
// to the LF: a request whose lines ended in a bare CR was read as one
// request with a long target, where a proxy that ends lines at a CR sees
// several. The query may be empty ("/info?"), which used to be refused.
inline bool parse_request_line(const char *s, size_t len, Request &req) {
  if (len < 2 || s[len - 2] != '\r' || s[len - 1] != '\n') { return false; }
  for (size_t i = 0; i + 2 < len; ++i) {
    auto c = static_cast<unsigned char>(s[i]);
    if (c < 0x20 || c > 0x7e) { return false; }
  }

  static std::regex re("(GET|HEAD|POST|PUT|PATCH|DELETE|OPTIONS) "
                       "(([^? ]+)(?:\\?([^ ]*))?) (HTTP/1\\.[01])\r\n");

  std::cmatch m;
  if (std::regex_match(s, s + len, m, re)) {
    req.version = std::string(m[5]);
    req.method = std::string(m[1]);
    req.target = std::string(m[2]);
    req.path = detail::decode_url(m[3]);

    // Parse query text
    if (m[4].length() > 0) { detail::parse_query_text(m[4], req.params); }

    return true;
  }

  return false;
}

// Reads one request incrementally, from whatever bytes have arrived so far.
// The server's I/O threads never wait for a client: they hand every byte
// they have to parse(), and if the request is not complete yet, the
// connection goes back to the poller with what has been parsed so far,
// until more bytes arrive or the request's deadline passes. Every limit is
// checked as soon as the bytes that break it are there.
//
// The limits and answers are those of the blocking reader this replaces
// (read_headers and read_content, still used by the client), except where
// noted:
//  - request line: at most CPPHTTPLIB_REQUEST_URI_MAX_LENGTH bytes with its
//    CRLF, else 414 once the headers are read; a line with no LF in its
//    first CPPHTTPLIB_HEADER_MAX_LENGTH bytes is a 414 at once. New: up to
//    four empty lines (CRLF) before it are skipped; more are a 400
//  - header lines: at most CPPHTTPLIB_HEADER_MAX_LENGTH bytes each and
//    CPPHTTPLIB_HEADER_MAX_COUNT of them, else 400
//  - new: the request line and the header lines together hold at most
//    CPPHTTPLIB_REQUEST_HEAD_MAX_LENGTH bytes, else 431, as soon as the
//    bytes that break the limit are there
//  - new: a malformed header line is a 400 (see parse_request_header_line;
//    it used to be skipped), and so is a bare LF anywhere: every line ends
//    in CRLF, the blank one after the headers included
//  - POST, PUT and PATCH bodies: Content-Length or Transfer-Encoding:
//    chunked, at most payload_max_length bytes of content, else 413. New: a
//    declared length over the limit is a 413 at once; the body is not read
//    (it used to be read and discarded first, however long it was).
//  - new: both Transfer-Encoding and Content-Length is a 400 (RFC 9112
//    section 6.1: the framing is ambiguous, a request smuggled in the body
//    must not be served), and so is Transfer-Encoding in an HTTP/1.0
//    request
//  - new: the framing headers are checked for every method, and a GET,
//    HEAD, OPTIONS or DELETE with a body (Transfer-Encoding, or a
//    Content-Length other than 0) is a 400. Their bodies used to be left
//    unread, to be parsed as the next request.
//  - new: neither is a 411 Length Required. RFC 9112 gives such a request an
//    empty body; every POST of this service needs one, and taking what
//    follows as the next request would turn a client's body into a bogus
//    request. It used to be read until the client closed its side, holding
//    an I/O thread for up to 5 s.
// Every failure closes the connection after the answer.
class RequestParser {
public:
  enum Result { NeedMore, Complete, Failed };

  RequestParser() { reset(); }

  void reset() {
    req = Request();
    state_ = RequestLine;
    status_ = -1;
    uri_too_long_ = false;
    empty_lines_ = 0;
    header_lines_ = 0;
    head_bytes_ = 0;
    remaining_ = 0;
    received_ = 0;
    consumed_ = 0;
  }

  // The status to answer after Failed.
  int status() const { return status_; }

  // Whether any byte of this request has been consumed.
  bool started() const { return consumed_ > 0; }

  // The client closed its side before the request was complete: the status
  // to answer, or 0 to close without answering (nothing of a request was
  // sent). `buffered` tells whether unparsed bytes of it are waiting.
  int status_at_end_of_stream(bool buffered) const {
    if (!started() && !buffered) { return 0; }
    return uri_too_long_ ? 414 : 400;
  }

  // Consumes what it can of data[pos, size), advancing pos.
  Result parse(const char *data, size_t size, size_t &pos,
               size_t payload_max_length) {
    for (;;) {
      const char *p = data + pos;
      size_t avail = size - pos;
      size_t len = 0;
      switch (state_) {
      case RequestLine: {
        // Empty lines before a request line are skipped, as RFC 9112
        // section 2.2 asks (a client may end a POST body with an extra
        // CRLF), but only a few, and they do not start a request.
        if (avail > 0 && p[0] == '\r') {
          if (avail < 2) { return NeedMore; }
          if (p[1] == '\n') {
            if (++empty_lines_ > kMaxEmptyLines) { return fail(400); }
            pos += 2;
            break;
          }
        }
        auto line = find_line(p, avail, CPPHTTPLIB_HEADER_MAX_LENGTH, len);
        if (line == LineIncomplete) { return NeedMore; }
        if (line == LineTooLong) { return fail(414); }
        consume(pos, len);
        head_bytes_ = len;
        if (len > CPPHTTPLIB_REQUEST_URI_MAX_LENGTH) {
          // Answered once the headers have been read (and ignored).
          uri_too_long_ = true;
        } else {
          if (!parse_request_line(p, len, req)) { return fail(400); }
        }
        state_ = Headers;
        break;
      }
      case Headers: {
        auto line = find_line(p, avail, CPPHTTPLIB_HEADER_MAX_LENGTH, len);
        if (line == LineTooLong) { return fail(uri_too_long_ ? 414 : 400); }
        // What has arrived of a line that is not complete yet counts too:
        // the answer does not wait for the rest of it.
        if ((line == LineFound ? len : avail) >
            CPPHTTPLIB_REQUEST_HEAD_MAX_LENGTH - head_bytes_) {
          return fail(uri_too_long_ ? 414 : 431);
        }
        if (line == LineIncomplete) { return NeedMore; }
        consume(pos, len);
        head_bytes_ += len;
        if (len == 2 && p[0] == '\r') {
          if (uri_too_long_) { return fail(414); }
          auto result = start_body(payload_max_length);
          if (result != NeedMore) { return result; }
          break;
        }
        if (header_lines_ >= CPPHTTPLIB_HEADER_MAX_COUNT) {
          return fail(uri_too_long_ ? 414 : 400);
        }
        ++header_lines_;
        std::string key, val;
        if (!parse_request_header_line(p, len, key, val)) {
          return fail(uri_too_long_ ? 414 : 400);
        }
        if (!uri_too_long_) {
          req.headers.emplace(std::move(key), std::move(val));
        }
        break;
      }
      case Body:
      case ChunkData: {
        if (avail == 0) { return NeedMore; }
        auto n = static_cast<size_t>(std::min<uint64_t>(avail, remaining_));
        req.body.append(p, n);
        consume(pos, n);
        received_ += n;
        remaining_ -= n;
        if (remaining_ > 0) { return NeedMore; }
        if (state_ == Body) { return complete(); }
        state_ = ChunkDataEnd;
        break;
      }
      case ChunkSize: {
        auto line = find_line(p, avail, CPPHTTPLIB_CHUNK_LINE_MAX_LENGTH, len);
        if (line == LineIncomplete) { return NeedMore; }
        if (line == LineTooLong) { return fail(400); }
        consume(pos, len);
        uint64_t chunk_len = 0;
        if (!parse_chunk_size(p, len, chunk_len)) { return fail(400); }
        if (chunk_len == 0) {
          state_ = LastChunkEnd;
        } else if (chunk_len > payload_max_length - received_) {
          return fail(413);
        } else {
          remaining_ = chunk_len;
          state_ = ChunkData;
        }
        break;
      }
      case ChunkDataEnd:
      case LastChunkEnd: {
        // Exactly CRLF: after a chunk's data, and after the last (empty)
        // chunk, where trailer fields are not accepted.
        if (avail == 0) { return NeedMore; }
        if (p[0] != '\r') { return fail(400); }
        if (avail == 1) { return NeedMore; }
        if (p[1] != '\n') { return fail(400); }
        consume(pos, 2);
        if (state_ == LastChunkEnd) { return complete(); }
        state_ = ChunkSize;
        break;
      }
      case Done: return Complete;
      }
    }
  }

  // The request being read; complete after Complete.
  Request req;

private:
  enum State {
    RequestLine,
    Headers,
    Body,
    ChunkSize,
    ChunkData,
    ChunkDataEnd,
    LastChunkEnd,
    Done
  };
  enum LineResult { LineFound, LineIncomplete, LineTooLong };

  // A line ends at its LF, which must be within the first max bytes.
  static LineResult find_line(const char *p, size_t avail, size_t max,
                              size_t &len) {
    auto lf = static_cast<const char *>(memchr(p, '\n', std::min(avail, max)));
    if (lf != nullptr) {
      len = static_cast<size_t>(lf - p) + 1;
      return LineFound;
    }
    return avail > max ? LineTooLong : LineIncomplete;
  }

  void consume(size_t &pos, size_t n) {
    pos += n;
    consumed_ += n;
  }

  Result complete() {
    state_ = Done;
    return Complete;
  }

  Result fail(int status) {
    state_ = Done;
    status_ = status;
    return Failed;
  }

  // Called at the blank line that ends the headers. The framing headers
  // are checked whatever the method: a proxy in front of the service frames
  // every request by them.
  Result start_body(size_t payload_max_length) {
    bool chunked = has_header(req.headers, "Transfer-Encoding");
    bool length = has_header(req.headers, "Content-Length");
    // The only transfer coding this server reads is chunked; a body in any
    // other coding cannot be delimited, and with Content-Length as well the
    // framing is ambiguous. HTTP/1.0 has no transfer codings: such a request
    // is framed faultily (RFC 9112 section 6.1), whatever it sends.
    if (chunked && (length || req.version == "HTTP/1.0" ||
                    req.get_header_value_count("Transfer-Encoding") != 1 ||
                    !is_chunked_transfer_encoding(req.headers))) {
      return fail(400);
    }
    uint64_t len = 0;
    if (length && !parse_content_length(req.headers, len)) {
      // Not a decimal number, out of range, or several that disagree:
      // where the body ends is unknown.
      return fail(400);
    }
    if (req.method != "POST" && req.method != "PUT" && req.method != "PATCH") {
      // GET, HEAD, OPTIONS and DELETE take no body here. One that comes
      // with a body anyway would have it read as the next request: a
      // request smuggled past a proxy that frames by Content-Length or
      // Transfer-Encoding (RFC 9112 section 11.2).
      if (chunked || len > 0) { return fail(400); }
      return complete();
    }
    // The body is used as it is sent and never decoded, so one in a
    // content coding is refused. Only "gzip" spelled exactly so used to
    // be: with "GZIP", "deflate" or "gzip, identity" the encoded bytes
    // were taken for the content.
    if (has_content_coding(req.headers)) { return fail(415); }
    if (chunked) {
      state_ = ChunkSize;
      return NeedMore;
    }
    if (!length) { return fail(411); }
    if (len > payload_max_length) { return fail(413); }
    remaining_ = len;
    if (len == 0) { return complete(); }
    req.body.reserve(static_cast<size_t>(len));
    state_ = Body;
    return NeedMore;
  }

  // Empty lines skipped before a request line, at most kMaxEmptyLines.
  static const int kMaxEmptyLines = 4;

  State state_;
  int status_;
  bool uri_too_long_;
  int empty_lines_;
  size_t header_lines_;
  // Bytes of the request line and the header lines read so far.
  size_t head_bytes_;
  // Body bytes still to come: of the body, or of the current chunk.
  uint64_t remaining_;
  // Body bytes received so far (chunked).
  uint64_t received_;
  size_t consumed_;
};

// One accepted connection. It has exactly one owner at a time: the poller
// (while parked), the I/O work queue, the I/O thread serving it, or the
// ServerExchange of a request being handled.
struct ServerConnection {
  explicit ServerConnection(socket_t s)
      : sock(s), in_pos(0), out_pos(0), requests(0), registered(false),
        end_of_stream(false), close_after_output(false),
        request_started(false), parked(false) {}

  bool has_buffered_input() const { return in_pos < in.size(); }
  bool has_pending_output() const { return out_pos < out.size(); }

  socket_t sock;
  std::string remote_addr;
  // Received bytes that have not been parsed yet (the rest of a request,
  // or a pipelined one).
  std::string in;
  size_t in_pos;
  // A response, of which the first out_pos bytes have been sent.
  std::string out;
  size_t out_pos;
  // Requests answered on this connection so far.
  size_t requests;
  // Whether the poller knows this socket.
  bool registered;
  // The client has closed its sending side: no more bytes will come.
  bool end_of_stream;
  // Close once `out` has been sent.
  bool close_after_output;
  // The request being read.
  RequestParser parser;
  // Whether bytes of the request being read have arrived, and by when it
  // must be complete.
  bool request_started;
  std::chrono::steady_clock::time_point request_deadline;
  // By when `out` must have been sent.
  std::chrono::steady_clock::time_point output_deadline;
  // Guarded by Server::park_mutex_.
  bool parked;
  std::multimap<std::chrono::steady_clock::time_point,
                ServerConnection *>::iterator park_pos;
};

// Collects a response in the connection's output buffer; send_output sends
// it.
class OutputStream : public Stream {
public:
  explicit OutputStream(ServerConnection &conn) : conn_(conn) {}
  virtual ~OutputStream() {}

  virtual int read(char *, size_t) { return -1; }

  virtual int write(const char *ptr, size_t size) {
    conn_.out.append(ptr, size);
    return static_cast<int>(size);
  }

  virtual int write(const char *ptr) { return write(ptr, strlen(ptr)); }

  virtual int write(const std::string &s) { return write(s.data(), s.size()); }

  virtual std::string get_remote_addr() const { return conn_.remote_addr; }

private:
  ServerConnection &conn_;
};

enum class SendResult { Sent, WouldBlock, Failed };

// Sends as much of the connection's pending output as the socket takes
// without waiting.
inline SendResult send_output(ServerConnection &conn) {
#ifdef MSG_NOSIGNAL
  const int flags = MSG_NOSIGNAL;
#else
  const int flags = 0;
#endif
  while (conn.has_pending_output()) {
    auto n = send(conn.sock, conn.out.data() + conn.out_pos,
                  static_cast<int>(conn.out.size() - conn.out_pos), flags);
    if (n > 0) {
      conn.out_pos += static_cast<size_t>(n);
      continue;
    }
    auto err = socket_error();
    if (n < 0 && is_interrupted(err)) { continue; }
    if (n < 0 && is_would_block(err)) { return SendResult::WouldBlock; }
    return SendResult::Failed;
  }
  conn.out.clear();
  conn.out_pos = 0;
  return SendResult::Sent;
}

// Whether the kernel still holds bytes of this socket that the peer has not
// acknowledged. Known on Linux only; false elsewhere.
inline bool has_unsent_output(socket_t sock) {
#if defined(__linux__) && defined(SIOCOUTQ)
  int queued = 0;
  return ioctl(sock, SIOCOUTQ, &queued) == 0 && queued > 0;
#else
  (void)sock;
  return false;
#endif
}

// Makes the next close of the socket reset the connection and discard what
// has not been sent, instead of leaving that to the kernel to deliver.
inline void set_abortive_close(socket_t sock) {
  struct linger no_linger;
  no_linger.l_onoff = 1;
  no_linger.l_linger = 0;
  setsockopt(sock, SOL_SOCKET, SO_LINGER,
             reinterpret_cast<const char *>(&no_linger), sizeof(no_linger));
}

// Whether the client has closed its side of the connection or reset it.
// Does not consume anything.
inline bool peer_closed(socket_t sock) {
  char c;
#ifdef MSG_DONTWAIT
  auto n = recv(sock, &c, 1, MSG_PEEK | MSG_DONTWAIT);
#else
  auto n = recv(sock, &c, 1, MSG_PEEK);
#endif
  if (n > 0) { return false; }
  if (n == 0) { return true; }
  auto err = socket_error();
  return !is_would_block(err) && !is_interrupted(err);
}

// Readiness notification for the listening socket and for parked
// connections. Connections are registered one-shot: a connection is reported
// once, the next time it is readable (or the peer closed it) or, when it was
// armed for output, writable (or failed), and then not again until rearm().
// Only the server's poller thread calls wait(); the other members may be
// called from any thread.
class Poller {
public:
#ifdef CPPHTTPLIB_USE_EPOLL
  Poller()
      : epfd_(epoll_create1(EPOLL_CLOEXEC)),
        wakefd_(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)),
        listener_(INVALID_SOCKET) {
    if (epfd_ >= 0 && wakefd_ >= 0) {
      struct epoll_event ev;
      memset(&ev, 0, sizeof(ev));
      ev.events = EPOLLIN;
      ev.data.ptr = &wakefd_;
      epoll_ctl(epfd_, EPOLL_CTL_ADD, wakefd_, &ev);
    }
  }

  ~Poller() {
    if (wakefd_ >= 0) { ::close(wakefd_); }
    if (epfd_ >= 0) { ::close(epfd_); }
  }

  bool is_valid() const { return epfd_ >= 0 && wakefd_ >= 0; }

  bool watch_listener(socket_t sock) {
    listener_ = sock;
    return ctl(EPOLL_CTL_ADD, sock, EPOLLIN, &listener_);
  }

  void unwatch_listener() {
    if (listener_ != INVALID_SOCKET) {
      epoll_ctl(epfd_, EPOLL_CTL_DEL, listener_, nullptr);
      listener_ = INVALID_SOCKET;
    }
  }

  void set_listener_enabled(bool enabled) {
    ctl(EPOLL_CTL_MOD, listener_, enabled ? (uint32_t)EPOLLIN : 0u, &listener_);
  }

  bool add(socket_t sock, void *ptr, bool output) {
    return ctl(EPOLL_CTL_ADD, sock, events(output), ptr);
  }

  bool rearm(socket_t sock, void *ptr, bool output) {
    return ctl(EPOLL_CTL_MOD, sock, events(output), ptr);
  }

  void remove(socket_t sock) { epoll_ctl(epfd_, EPOLL_CTL_DEL, sock, nullptr); }

  // Returns false on a poller failure (errno is set).
  bool wait(int timeout_ms, std::vector<void *> &ready, bool &listener_ready) {
    struct epoll_event events[256];
    auto n = epoll_wait(epfd_, events, 256, timeout_ms);
    if (n < 0) { return errno == EINTR; }
    for (int i = 0; i < n; ++i) {
      void *ptr = events[i].data.ptr;
      if (ptr == &wakefd_) {
        uint64_t value;
        while (::read(wakefd_, &value, sizeof(value)) > 0) {}
      } else if (ptr == &listener_) {
        listener_ready = true;
      } else {
        ready.push_back(ptr);
      }
    }
    return true;
  }

  void wake() {
    uint64_t one = 1;
    auto ret = ::write(wakefd_, &one, sizeof(one));
    (void)ret;
  }

private:
  // A connection waiting for output only needs to become writable; a peer
  // that closed its sending side may still read the answer. Errors and
  // hangups are always reported.
  static uint32_t events(bool output) {
    return output ? (uint32_t)(EPOLLOUT | EPOLLONESHOT)
                  : (uint32_t)(EPOLLIN | EPOLLRDHUP | EPOLLONESHOT);
  }

  bool ctl(int op, socket_t sock, uint32_t events, void *ptr) {
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = events;
    ev.data.ptr = ptr;
    return epoll_ctl(epfd_, op, sock, &ev) == 0;
  }

  int epfd_;
  int wakefd_;
  socket_t listener_;
#else
  // poll() fallback. A loopback UDP socket connected to itself wakes the
  // poller when a connection is re-armed or the server stops.
  Poller() : wake_(INVALID_SOCKET), listener_(INVALID_SOCKET), listener_enabled_(true) {
    socket_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == INVALID_SOCKET) { return; }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    socklen_t len = sizeof(addr);
    if (::bind(s, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0 ||
        getsockname(s, reinterpret_cast<struct sockaddr *>(&addr), &len) != 0 ||
        ::connect(s, reinterpret_cast<struct sockaddr *>(&addr), len) != 0) {
      close_socket(s);
      return;
    }
    set_nonblocking(s, true);
    wake_ = s;
  }

  ~Poller() {
    if (wake_ != INVALID_SOCKET) { close_socket(wake_); }
  }

  bool is_valid() const { return wake_ != INVALID_SOCKET; }

  bool watch_listener(socket_t sock) {
    std::lock_guard<std::mutex> lock(mutex_);
    listener_ = sock;
    listener_enabled_ = true;
    return true;
  }

  void unwatch_listener() {
    std::lock_guard<std::mutex> lock(mutex_);
    listener_ = INVALID_SOCKET;
  }

  void set_listener_enabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    listener_enabled_ = enabled;
  }

  bool add(socket_t sock, void *ptr, bool output) {
    return rearm(sock, ptr, output);
  }

  bool rearm(socket_t sock, void *ptr, bool output) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      armed_[sock] = std::make_pair(ptr, output);
    }
    wake();
    return true;
  }

  void remove(socket_t sock) {
    std::lock_guard<std::mutex> lock(mutex_);
    armed_.erase(sock);
  }

  bool wait(int timeout_ms, std::vector<void *> &ready, bool &listener_ready) {
    std::vector<struct pollfd> fds;
    std::vector<void *> ptrs;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      fds.reserve(armed_.size() + 2);
      struct pollfd pfd;
      pfd.fd = wake_;
      pfd.events = POLLIN;
      pfd.revents = 0;
      fds.push_back(pfd);
      ptrs.push_back(nullptr);
      if (listener_ != INVALID_SOCKET && listener_enabled_) {
        pfd.fd = listener_;
        fds.push_back(pfd);
        ptrs.push_back(nullptr);
      }
      for (const auto &x : armed_) {
        pfd.fd = x.first;
        pfd.events = x.second.second ? POLLOUT : POLLIN;
        fds.push_back(pfd);
        ptrs.push_back(x.second.first);
      }
    }
    auto n = poll(fds.data(), static_cast<unsigned long>(fds.size()), timeout_ms);
    if (n < 0) { return is_interrupted(socket_error()); }
    if (n == 0) { return true; }
    if (fds[0].revents) {
      char buf[64];
      while (recv(wake_, buf, sizeof(buf), 0) > 0) {}
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (size_t i = 1; i < fds.size(); ++i) {
      if (!fds[i].revents) { continue; }
      if (ptrs[i] == nullptr) {
        listener_ready = true;
        continue;
      }
      auto it = armed_.find(fds[i].fd);
      if (it != armed_.end() && it->second.first == ptrs[i]) {
        armed_.erase(it);
        ready.push_back(ptrs[i]);
      }
    }
    return true;
  }

  void wake() {
    char c = 0;
    auto ret = send(wake_, &c, 1, 0);
    (void)ret;
  }

private:
  std::mutex mutex_;
  socket_t wake_;
  socket_t listener_;
  bool listener_enabled_;
  // Armed connections: their pointer, and whether they wait for output.
  std::map<socket_t, std::pair<void *, bool>> armed_;
#endif
};

// One request and its response, from the moment the request has been read
// until the response has been written. It owns the connection meanwhile. A
// handler that defers its response keeps the exchange alive through the
// function Response::defer() returns; if that function is destroyed without
// being called, the exchange closes the connection instead of answering.
class ServerExchange : public std::enable_shared_from_this<ServerExchange> {
public:
  ServerExchange(Server &server, ServerConnection *c)
      : server(server), conn(c), client_left(false), last_connection(false),
        connection_close(false), completed(false) {}

  ~ServerExchange() {
    if (conn != nullptr) { server.close_connection(conn); }
  }

  static void complete(const std::shared_ptr<ServerExchange> &ex) {
    if (ex->completed.exchange(true)) { return; }
    ex->server.complete(ex);
  }

  static void watch(const std::shared_ptr<ServerExchange> &ex) {
    ex->server.watch(ex);
  }

  Server &server;
  // The connection, until the response is written to it. Once the handler
  // has deferred its response, conn_mutex guards it and client_left: the
  // polling thread may close the connection of a watched exchange (see
  // Server::close_watched_connections) while a thread completes it or asks
  // whether the client has gone.
  std::mutex conn_mutex;
  ServerConnection *conn;
  // The connection was closed because the client had gone.
  bool client_left;
  std::chrono::steady_clock::time_point watched_since;
  // See Response::close_when_client_gone. Set before the exchange is
  // watched; then used by the polling thread only.
  std::function<void()> on_client_left;
  Request req;
  Response res;
  bool last_connection;
  bool connection_close;
  std::atomic<bool> completed;
};

} // namespace detail

inline bool Response::client_gone() const {
  if (exchange_ == nullptr) { return false; }
  std::lock_guard<std::mutex> lock(exchange_->conn_mutex);
  auto conn = exchange_->conn;
  if (conn == nullptr) { return exchange_->client_left; }
  return !conn->end_of_stream && detail::peer_closed(conn->sock);
}

inline void Response::close_when_client_gone(std::function<void()> on_closed) {
  assert(exchange_ != nullptr && deferred_);
  exchange_->on_client_left = std::move(on_closed);
  detail::ServerExchange::watch(exchange_->shared_from_this());
}

inline std::function<void()> Response::defer() {
  assert(exchange_ != nullptr);
  deferred_ = true;
  std::shared_ptr<detail::ServerExchange> ex = exchange_->shared_from_this();
  return [ex]() { detail::ServerExchange::complete(ex); };
}

inline Server::Server()
    : keep_alive_max_count_(CPPHTTPLIB_KEEPALIVE_MAX_COUNT),
      keep_alive_timeout_sec_(CPPHTTPLIB_KEEPALIVE_TIMEOUT_SECOND),
      payload_max_length_(CPPHTTPLIB_PAYLOAD_MAX_LENGTH),
      io_thread_count_(CPPHTTPLIB_IO_THREAD_COUNT), is_running_(false),
      stop_requested_(false), svr_sock_(INVALID_SOCKET),
      poller_(new detail::Poller()), io_running_(false), watching_(false),
      accept_paused_(false), accept_failures_(0) {
#ifndef _WIN32
  signal(SIGPIPE, SIG_IGN);
#endif
}

inline Server::~Server() {}

inline Server &Server::Get(const char *pattern, Handler handler) {
  get_handlers_.push_back(std::make_pair(std::regex(pattern), handler));
  return *this;
}

inline Server &Server::Post(const char *pattern, Handler handler) {
  post_handlers_.push_back(std::make_pair(std::regex(pattern), handler));
  return *this;
}

inline Server &Server::Options(const char *pattern, Handler handler) {
  options_handlers_.push_back(std::make_pair(std::regex(pattern), handler));
  return *this;
}

inline bool Server::set_base_dir(const char *path) {
  if (detail::is_dir(path)) {
    base_dir_ = path;
    return true;
  }
  return false;
}

inline void Server::set_file_request_handler(Handler handler) {
  file_request_handler_ = handler;
}

inline void Server::set_error_handler(Handler handler) {
  error_handler_ = handler;
}

inline void Server::set_logger(Logger logger) { logger_ = logger; }

inline void
Server::set_error_logger(std::function<void(const std::string &)> logger) {
  error_logger_ = logger;
}

inline void Server::set_keep_alive_max_count(size_t count) {
  keep_alive_max_count_ = count;
}

inline void Server::set_keep_alive_timeout(time_t sec) {
  keep_alive_timeout_sec_ = sec;
}

inline unsigned long Server::accept_failures() const {
  return accept_failures_.load();
}

inline void Server::set_payload_max_length(size_t length) {
  payload_max_length_ = length;
}

inline void Server::set_io_thread_count(size_t count) {
  io_thread_count_ = count > 0 ? count : 1;
}

inline int Server::bind_to_any_port(const char *host, int socket_flags) {
  return bind_internal(host, 0, socket_flags);
}

inline bool Server::listen_after_bind() { return listen_internal(); }

inline bool Server::listen(const char *host, int port, int socket_flags) {
  if (bind_internal(host, port, socket_flags) < 0) return false;
  return listen_internal();
}

inline bool Server::is_running() const { return is_running_; }

inline void Server::stop() {
  stop_requested_ = true;
  poller_->wake();
}

inline bool Server::write_response(Stream &strm, bool last_connection,
                                   const Request &req, Response &res) {
  assert(res.status != -1);

  if (400 <= res.status && error_handler_) { error_handler_(req, res); }

  // Response line
  if (!strm.write_format("HTTP/1.1 %d %s\r\n", res.status,
                         detail::status_message(res.status))) {
    return false;
  }

  // Headers
  if (last_connection ||
      detail::has_connection_option(req.headers, "close")) {
    res.set_header("Connection", "close");
  }

  if (!last_connection &&
      detail::has_connection_option(req.headers, "keep-alive")) {
    res.set_header("Connection", "Keep-Alive");
  }

  if (res.status != 204 && !res.has_header("Content-Type")) {
    res.set_header("Content-Type", "text/plain");
  }

  //Elekto: disable ranges
  /*if (!res.has_header("Accept-Ranges")) {
    res.set_header("Accept-Ranges", "bytes");
  }*/

  std::string content_type;
  std::string boundary;

  if (req.ranges.size() > 1) {
    boundary = detail::make_multipart_data_boundary();

    auto it = res.headers.find("Content-Type");
    if (it != res.headers.end()) {
      content_type = it->second;
      res.headers.erase(it);
    }

    res.headers.emplace("Content-Type",
                        "multipart/byteranges; boundary=" + boundary);
  }

  if (res.body.empty()) {
    if (res.content_provider_resource_length > 0) {
      size_t length = 0;
      if (req.ranges.empty()) {
        length = res.content_provider_resource_length;
      } else if (req.ranges.size() == 1) {
        auto offsets = detail::get_range_offset_and_length(
            req, res.content_provider_resource_length, 0);
        auto offset = offsets.first;
        length = offsets.second;
        auto content_range = detail::make_content_range_header_field(
            offset, length, res.content_provider_resource_length);
        res.set_header("Content-Range", content_range);
      } else {
        length = detail::get_multipart_ranges_data_length(req, res, boundary,
                                                          content_type);
      }
      res.set_header("Content-Length", std::to_string(length));
    } else {
      if (res.content_provider) {
        res.set_header("Transfer-Encoding", "chunked");
      } else if (res.status != 204) {
        res.set_header("Content-Length", "0");
      }
    }
  } else {
    if (req.ranges.empty()) {
      ;
    } else if (req.ranges.size() == 1) {
      auto offsets =
          detail::get_range_offset_and_length(req, res.body.size(), 0);
      auto offset = offsets.first;
      auto length = offsets.second;
      auto content_range = detail::make_content_range_header_field(
          offset, length, res.body.size());
      res.set_header("Content-Range", content_range);
      res.body = res.body.substr(offset, length);
    } else {
      res.body =
          detail::make_multipart_ranges_data(req, res, boundary, content_type);
    }

#ifdef CPPHTTPLIB_ZLIB_SUPPORT
    // TODO: 'Accpet-Encoding' has gzip, not gzip;q=0
    const auto &encodings = req.get_header_value("Accept-Encoding");
    if (encodings.find("gzip") != std::string::npos &&
        detail::can_compress(res.get_header_value("Content-Type"))) {
      if (detail::compress(res.body)) {
        res.set_header("Content-Encoding", "gzip");
      }
    }
#endif

    auto length = std::to_string(res.body.size());
    res.set_header("Content-Length", length);
  }

  if (!detail::write_headers(strm, res, Headers())) { return false; }

  // Body
  if (req.method != "HEAD") {
    if (!res.body.empty()) {
      if (!strm.write(res.body)) { return false; }
    } else if (res.content_provider) {
      if (!write_content_with_provider(strm, req, res, boundary,
                                       content_type)) {
        return false;
      }
    }
  }

  // Log
  if (logger_) { logger_(req, res); }

  return true;
}

inline bool
Server::write_content_with_provider(Stream &strm, const Request &req,
                                    Response &res, const std::string &boundary,
                                    const std::string &content_type) {
  if (res.content_provider_resource_length) {
    if (req.ranges.empty()) {
      if (detail::write_content(strm, res.content_provider, 0,
                                res.content_provider_resource_length) < 0) {
        return false;
      }
    } else if (req.ranges.size() == 1) {
      auto offsets = detail::get_range_offset_and_length(
          req, res.content_provider_resource_length, 0);
      auto offset = offsets.first;
      auto length = offsets.second;
      if (detail::write_content(strm, res.content_provider, offset, length) <
          0) {
        return false;
      }
    } else {
      if (!detail::write_multipart_ranges_data(strm, req, res, boundary,
                                               content_type)) {
        return false;
      }
    }
  } else {
    if (detail::write_content_chunked(strm, res.content_provider) < 0) {
      return false;
    }
  }
  return true;
}

inline bool Server::handle_file_request(Request &req, Response &res) {
  if (!base_dir_.empty() && detail::is_valid_path(req.path)) {
    std::string path = base_dir_ + req.path;

    if (!path.empty() && path.back() == '/') { path += "index.html"; }

    if (detail::is_file(path)) {
      detail::read_file(path, res.body);
      auto type = detail::find_content_type(path);
      if (type) { res.set_header("Content-Type", type); }
      res.status = 200;
      //if (file_request_handler_) { file_request_handler_(req, res); }
      return true;
    }
  }

  return false;
}

inline socket_t Server::create_server_socket(const char *host, int port,
                                             int socket_flags) const {
  return detail::create_socket(
      host, port,
      [](socket_t sock, struct addrinfo &ai) -> bool {
        if (::bind(sock, ai.ai_addr, static_cast<int>(ai.ai_addrlen))) {
          return false;
        }
        // The kernel caps the backlog at net.core.somaxconn. A backlog of
        // 5 dropped connection attempts (each costing the client a 1 s,
        // then 3 s SYN retransmit) whenever more than a handful of clients
        // connected at once, for example after a restart.
        if (::listen(sock, SOMAXCONN)) { return false; }
        return true;
      },
      socket_flags);
}

inline int Server::bind_internal(const char *host, int port, int socket_flags) {
  if (!is_valid()) { return -1; }

  svr_sock_ = create_server_socket(host, port, socket_flags);
  if (svr_sock_ == INVALID_SOCKET) { return -1; }

  if (port == 0) {
    struct sockaddr_storage address;
    socklen_t len = sizeof(address);
    if (getsockname(svr_sock_, reinterpret_cast<struct sockaddr *>(&address),
                    &len) == -1) {
      return -1;
    }
    if (address.ss_family == AF_INET) {
      return ntohs(reinterpret_cast<struct sockaddr_in *>(&address)->sin_port);
    } else if (address.ss_family == AF_INET6) {
      return ntohs(
          reinterpret_cast<struct sockaddr_in6 *>(&address)->sin6_port);
    } else {
      return -1;
    }
  } else {
    return port;
  }
}

inline bool Server::is_valid() const { return poller_->is_valid(); }

inline bool Server::listen_internal() {
  socket_t listener = svr_sock_;
  detail::set_nonblocking(listener, true);
  if (!poller_->watch_listener(listener)) {
    detail::close_socket(svr_sock_.exchange(INVALID_SOCKET));
    return false;
  }

  is_running_ = true;
  accept_paused_ = false;
  accept_failures_ = 0;

  std::vector<std::thread> threads;
  {
    std::lock_guard<std::mutex> lock(work_mutex_);
    io_running_ = true;
  }
  auto stop_io_threads = [&]() {
    {
      std::lock_guard<std::mutex> lock(work_mutex_);
      io_running_ = false;
    }
    work_cond_.notify_all();
    for (auto &t : threads) { t.join(); }
  };

  bool ret = true;
  try {
    for (size_t i = 0; i < io_thread_count_; ++i) {
      threads.emplace_back(&Server::io_thread, this);
    }
    ret = poll_loop();
  } catch (...) {
    stop_io_threads();
    poller_->unwatch_listener();
    detail::close_socket(svr_sock_.exchange(INVALID_SOCKET));
    is_running_ = false;
    stop_requested_ = false;
    throw;
  }

  poller_->unwatch_listener();
  detail::close_socket(svr_sock_.exchange(INVALID_SOCKET));
  stop_io_threads();

  // Close whatever the I/O threads left behind. Deferred responses that are
  // still pending close their connections when they complete (see complete).
  std::deque<std::shared_ptr<detail::ServerExchange>> completed;
  std::deque<detail::ServerConnection *> readable;
  {
    std::lock_guard<std::mutex> lock(work_mutex_);
    completed.swap(completed_);
    readable.swap(readable_);
  }
  completed.clear();
  for (auto conn : readable) { close_connection(conn); }
  std::vector<detail::ServerConnection *> parked;
  {
    std::lock_guard<std::mutex> lock(park_mutex_);
    for (auto &x : parked_) {
      x.second->parked = false;
      parked.push_back(x.second);
    }
    parked_.clear();
  }
  for (auto conn : parked) { close_connection(conn); }
  {
    std::lock_guard<std::mutex> lock(watch_mutex_);
    watched_.clear();
    watching_ = false;
  }

  is_running_ = false;
  stop_requested_ = false;
  return ret;
}

inline int Server::next_timeout_ms() {
  int timeout = watching_ ? CPPHTTPLIB_WATCH_INTERVAL_MSECOND : 1000;
  if (accept_paused_) {
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                    accept_resume_ - std::chrono::steady_clock::now())
                    .count() +
                1;
    if (left < timeout) { timeout = left > 0 ? static_cast<int>(left) : 0; }
  }
  std::lock_guard<std::mutex> lock(park_mutex_);
  if (!parked_.empty()) {
    auto expiry = parked_.begin()->first;
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                    expiry - std::chrono::steady_clock::now())
                    .count() +
                1;
    if (left < timeout) { timeout = left > 0 ? static_cast<int>(left) : 0; }
  }
  return timeout;
}

inline bool Server::poll_loop() {
  std::vector<void *> ready;
  for (;;) {
    if (stop_requested_) { return true; }

    if (accept_paused_ && std::chrono::steady_clock::now() >= accept_resume_) {
      accept_paused_ = false;
      poller_->set_listener_enabled(true);
    }

    ready.clear();
    bool listener_ready = false;
    if (!poller_->wait(next_timeout_ms(), ready, listener_ready)) {
      return false;
    }
    if (stop_requested_) { return true; }

    for (auto ptr : ready) {
      auto conn = static_cast<detail::ServerConnection *>(ptr);
      {
        std::lock_guard<std::mutex> lock(park_mutex_);
        assert(conn->parked);
        parked_.erase(conn->park_pos);
        conn->parked = false;
      }
      make_readable(conn);
    }

    if (listener_ready && !accept_connections()) { return false; }

    expire_parked_connections();
    close_watched_connections();
  }
}

inline bool Server::accept_connections() {
  for (;;) {
#ifdef __linux__
    socket_t sock =
        accept4(svr_sock_, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
#else
    socket_t sock = accept(svr_sock_, nullptr, nullptr);
#endif
    if (sock == INVALID_SOCKET) {
      auto err = detail::socket_error();
      if (detail::is_would_block(err)) { return true; }
#ifndef _WIN32
      if (err == EMFILE || err == ENFILE || err == ENOBUFS || err == ENOMEM) {
        // Out of file descriptors or memory. The connection stays in the
        // kernel's queue; stop polling the listener for a moment instead
        // of spinning on it, and never close it: the service keeps
        // serving its open connections and accepts again once
        // descriptors are free. Logged once per episode.
        if (accept_failures_++ == 0) {
          log_error(std::string("accept() failed: ") + strerror(err) +
                    "; not accepting new connections for " +
                    std::to_string(CPPHTTPLIB_ACCEPT_BACKOFF_MSECOND) +
                    " ms at a time until it succeeds again (raise the "
                    "open file limit, for example LimitNOFILE)");
        }
        accept_paused_ = true;
        accept_resume_ =
            std::chrono::steady_clock::now() +
            std::chrono::milliseconds(CPPHTTPLIB_ACCEPT_BACKOFF_MSECOND);
        poller_->set_listener_enabled(false);
        return true;
      }
      if (err == EBADF || err == EINVAL || err == ENOTSOCK || err == EFAULT ||
          err == EOPNOTSUPP) {
        // The listening socket itself is unusable.
        log_error(std::string("accept() failed: ") + strerror(err) +
                  "; the server stops");
        return false;
      }
      // ECONNABORTED, EINTR, EPROTO, EPERM and the network errors accept(2)
      // says to treat like EAGAIN: try the next connection.
      continue;
#else
      return false;
#endif
    }
    if (accept_failures_ > 0) {
      log_error("accepting connections again after " +
                std::to_string(accept_failures_.load()) + " failed attempts");
      accept_failures_ = 0;
    }
#ifndef __linux__
#ifndef _WIN32
    fcntl(sock, F_SETFD, FD_CLOEXEC);
#endif
    detail::set_nonblocking(sock, true);
#endif
    int yes = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char *>(&yes),
               sizeof(yes));
#ifdef SO_NOSIGPIPE
    setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, reinterpret_cast<char *>(&yes),
               sizeof(yes));
#endif
    auto conn = new detail::ServerConnection(sock);
    conn->remote_addr = detail::get_remote_addr(sock);
    park_for_request(conn);
  }
}

inline void Server::park(detail::ServerConnection *conn, bool output,
                         std::chrono::steady_clock::time_point deadline) {
  bool ok;
  bool earliest;
  {
    std::lock_guard<std::mutex> lock(park_mutex_);
    conn->parked = true;
    conn->park_pos = parked_.emplace(deadline, conn);
    earliest = conn->park_pos == parked_.begin();
    // Armed while the lock is held, so the poller cannot see the event
    // before the connection is in the map.
    ok = conn->registered ? poller_->rearm(conn->sock, conn, output)
                          : poller_->add(conn->sock, conn, output);
    conn->registered = true;
    if (!ok) {
      parked_.erase(conn->park_pos);
      conn->parked = false;
    }
  }
  if (!ok) {
    close_connection(conn);
  } else if (earliest) {
    // The poller may be waiting with a timeout computed for a later
    // deadline.
    poller_->wake();
  }
}

// Parks a connection until its next request, or the rest of the one being
// read, arrives.
inline void Server::park_for_request(detail::ServerConnection *conn) {
  auto deadline =
      conn->request_started
          ? conn->request_deadline
          : std::chrono::steady_clock::now() +
                std::chrono::seconds(keep_alive_timeout_sec_) +
                std::chrono::microseconds(CPPHTTPLIB_KEEPALIVE_TIMEOUT_USECOND);
  park(conn, false, deadline);
}

inline void Server::make_readable(detail::ServerConnection *conn) {
  {
    std::lock_guard<std::mutex> lock(work_mutex_);
    if (io_running_) {
      readable_.push_back(conn);
      work_cond_.notify_one();
      return;
    }
  }
  close_connection(conn);
}

// Closes the parked connections whose deadline has passed: idle keep-alive
// connections, requests that did not arrive in time, and responses the
// client did not take in time.
inline void Server::expire_parked_connections() {
  auto now = std::chrono::steady_clock::now();
  std::vector<detail::ServerConnection *> expired;
  {
    std::lock_guard<std::mutex> lock(park_mutex_);
    while (!parked_.empty() && parked_.begin()->first <= now) {
      auto conn = parked_.begin()->second;
      parked_.erase(parked_.begin());
      conn->parked = false;
      expired.push_back(conn);
    }
  }
  for (auto conn : expired) { close_expired_connection(conn); }
}

// Closes a connection whose deadline has passed. If bytes of a response
// are still to be sent then, the client has not taken them in time: the
// rest of a response the socket had no room for, or responses the kernel
// holds while the connection waited for its next request (the client
// pipelined its requests and does not read). The connection is then reset.
// An ordinary close would leave the unsent bytes to the kernel, which keeps
// them, megabytes if the send buffer has grown, and keeps offering them to
// the client for about 100 s without telling it anything. An idle
// connection whose client has read everything is closed as before.
inline void Server::close_expired_connection(detail::ServerConnection *conn) {
  if (conn->has_pending_output() || detail::has_unsent_output(conn->sock)) {
    detail::set_abortive_close(conn->sock);
  }
  close_connection(conn);
}

inline void Server::watch(const std::shared_ptr<detail::ServerExchange> &ex) {
  ex->watched_since = std::chrono::steady_clock::now();
  std::lock_guard<std::mutex> lock(watch_mutex_);
  watched_.push_back(ex);
  watching_ = true;
}

// Closes the connections of watched exchanges whose clients have gone. A
// deferred response is otherwise looked at again only when it is completed,
// and until then its connection stays open: with clients that give up
// sooner than their responses take, and ask again on a new connection,
// those add up to the descriptor limit. The exchange itself stays with
// whoever completes it, and its response is then sent nowhere, unless the
// exchange's on_client_left lets its owner drop it. Runs on the polling
// thread.
inline void Server::close_watched_connections() {
  if (!watching_) { return; }
  auto now = std::chrono::steady_clock::now();
  if (now < next_watch_) { return; }
  next_watch_ =
      now + std::chrono::milliseconds(CPPHTTPLIB_WATCH_INTERVAL_MSECOND);
  std::vector<detail::ServerConnection *> gone;
  std::vector<std::shared_ptr<detail::ServerExchange>> left;
  {
    std::lock_guard<std::mutex> lock(watch_mutex_);
    for (auto it = watched_.begin(); it != watched_.end();) {
      bool keep = false;
      // Not watched any more once it is completed (its response is about
      // to be written) or was dropped unanswered.
      auto ex = it->lock();
      if (ex && !ex->completed) {
        std::lock_guard<std::mutex> conn_lock(ex->conn_mutex);
        auto conn = ex->conn;
        if (conn != nullptr) {
          if (now - ex->watched_since >=
                  std::chrono::milliseconds(CPPHTTPLIB_WATCH_AFTER_MSECOND) &&
              !conn->end_of_stream && detail::peer_closed(conn->sock)) {
            ex->conn = nullptr;
            ex->client_left = true;
            gone.push_back(conn);
            if (ex->on_client_left) { left.push_back(ex); }
          } else {
            keep = true;
          }
        }
      }
      it = keep ? std::next(it) : watched_.erase(it);
    }
    if (watched_.empty()) { watching_ = false; }
  }
  // Their owners let go of the exchanges first (which are held here, so
  // that none is destroyed inside its own callback): once a connection is
  // seen closed, what was kept for its response is gone too.
  for (auto &ex : left) {
    std::function<void()> on_closed;
    on_closed.swap(ex->on_client_left);
    on_closed();
  }
  for (auto conn : gone) { close_connection(conn); }
}

inline void Server::log_error(const std::string &message) {
  if (error_logger_) {
    error_logger_(message);
  } else {
    fprintf(stderr, "%s\n", message.c_str());
  }
}

inline void Server::close_connection(detail::ServerConnection *conn) {
  if (conn->registered) { poller_->remove(conn->sock); }
  detail::close_socket(conn->sock);
  delete conn;
}

inline void Server::io_thread() {
  for (;;) {
    std::shared_ptr<detail::ServerExchange> ex;
    detail::ServerConnection *conn = nullptr;
    {
      std::unique_lock<std::mutex> lock(work_mutex_);
      work_cond_.wait(lock, [&] {
        return !io_running_ || !completed_.empty() || !readable_.empty();
      });
      if (!io_running_) { return; }
      if (!completed_.empty()) {
        ex = std::move(completed_.front());
        completed_.pop_front();
      } else {
        conn = readable_.front();
        readable_.pop_front();
      }
    }
    // Nothing thrown while serving one connection may end the thread (and
    // with it the process). The connection is closed instead.
    try {
      if (ex) {
        finish(*ex);
      } else {
        serve(conn);
      }
    } catch (const std::exception &e) {
      log_error(std::string("closing a connection after an error: ") +
                e.what());
    } catch (...) {
      log_error("closing a connection after an unknown error");
    }
  }
}

// Serves a connection that became ready: sends the rest of a response, or
// reads what has arrived of a request and handles it once it is complete.
// Never waits for the client.
inline void Server::serve(detail::ServerConnection *conn) {
  if (conn->has_pending_output()) {
    send_and_continue(conn);
    return;
  }

  int status = -1;
  try {
    auto &parser = conn->parser;
    char buf[16384];
    size_t read_this_turn = 0;
    for (;;) {
      auto now = std::chrono::steady_clock::now();
      if (!conn->request_started &&
          (parser.started() || conn->has_buffered_input())) {
        conn->request_started = true;
        conn->request_deadline =
            now + std::chrono::seconds(CPPHTTPLIB_READ_TIMEOUT_SECOND) +
            std::chrono::microseconds(CPPHTTPLIB_READ_TIMEOUT_USECOND);
      }
      auto result = parser.parse(conn->in.data(), conn->in.size(),
                                 conn->in_pos, payload_max_length_);
      if (result == detail::RequestParser::Failed) {
        status = parser.status();
        break;
      }
      if (result == detail::RequestParser::Complete) {
        // A client that closes its sending side right after its request
        // still reads the answer; note that now, so it is not taken for
        // a client that went away later (see Response::client_gone). Also
        // when more requests of it are buffered: it pipelined them before
        // its end of stream, and reads every answer.
        if (!conn->end_of_stream && detail::peer_closed(conn->sock)) {
          conn->end_of_stream = true;
        }
        break;
      }
      if (conn->end_of_stream) {
        // The client stopped sending in the middle of a request (or
        // before one).
        status = parser.status_at_end_of_stream(conn->has_buffered_input());
        if (status == 0) {
          close_connection(conn);
          return;
        }
        break;
      }
      // The deadline holds however fast the client sends: a connection
      // that always has more to read never gets back to the poller, where
      // parked connections expire.
      if (conn->request_started && now >= conn->request_deadline) {
        close_expired_connection(conn);
        return;
      }
      // Keep only the unparsed bytes, then take whatever has arrived.
      if (conn->in_pos > 0) {
        conn->in.erase(0, conn->in_pos);
        conn->in_pos = 0;
      }
      if (read_this_turn >= CPPHTTPLIB_READ_MAX_PER_TURN) {
        // Let the other connections have their turn first.
        make_readable(conn);
        return;
      }
      // No further than the turn's budget, which a short read before
      // could otherwise overshoot by up to a buffer.
      auto n = recv(conn->sock, buf,
                    std::min(sizeof(buf), static_cast<size_t>(
                                              CPPHTTPLIB_READ_MAX_PER_TURN -
                                              read_this_turn)),
                    0);
      if (n > 0) {
        conn->in.append(buf, static_cast<size_t>(n));
        read_this_turn += static_cast<size_t>(n);
        continue;
      }
      if (n == 0) {
        conn->end_of_stream = true;
        continue;
      }
      auto err = detail::socket_error();
      if (detail::is_interrupted(err)) { continue; }
      if (detail::is_would_block(err)) {
        park_for_request(conn);
      } else {
        close_connection(conn);
      }
      return;
    }
  } catch (...) {
    close_connection(conn);
    throw;
  }
  handle(conn, status);
}

// Answers the request the connection's parser has read: runs its handler,
// or answers `status` when the request could not be read.
inline void Server::handle(detail::ServerConnection *conn, int status) {
  std::shared_ptr<detail::ServerExchange> ex;
  try {
    ex = std::make_shared<detail::ServerExchange>(*this, conn);
  } catch (...) {
    close_connection(conn);
    throw;
  }
  // From here on the exchange owns the connection: it closes it if
  // anything below throws.
  auto &req = ex->req;
  auto &res = ex->res;
  req = std::move(conn->parser.req);
  conn->parser.reset();
  conn->request_started = false;

  ex->last_connection = conn->requests + 1 >= keep_alive_max_count_;
  res.version = "HTTP/1.1";
  req.remote_addr = conn->remote_addr;
  if (status != -1) {
    // The rest of the connection cannot be read as requests.
    res.status = status;
    ex->connection_close = true;
  } else {
    if (detail::has_connection_option(req.headers, "close")) {
      ex->connection_close = true;
    }
    if (req.version == "HTTP/1.0" &&
        !detail::has_connection_option(req.headers, "keep-alive")) {
      ex->connection_close = true;
    }
  }

  if (res.status == -1) {
    res.exchange_ = ex.get();
    try {
      if (routing(req, res)) {
        if (!res.deferred_ && res.status == -1) { res.status = 200; }
      } else if (!res.deferred_) {
        res.status = 404;
      }
    } catch (...) {
      // A handler that deferred its response before throwing still owns
      // it; otherwise answer here.
      if (!res.deferred_) {
        res.status = 500;
        ex->connection_close = true;
      }
    }
  }
  if (!res.deferred_) { finish(*ex); }
}

inline void Server::finish(detail::ServerExchange &ex) {
  detail::ServerConnection *conn;
  {
    std::lock_guard<std::mutex> lock(ex.conn_mutex);
    conn = ex.conn;
    ex.conn = nullptr;
  }
  // Already answered, or closed because the client had gone.
  if (conn == nullptr) { return; }

  auto &res = ex.res;
  if (res.status == -1) { res.status = 200; }

  bool close = ex.connection_close || ex.last_connection;
  bool ok;
  try {
    detail::OutputStream strm(*conn);
    ok = write_response(strm, close, ex.req, res);
  } catch (...) {
    close_connection(conn);
    throw;
  }
  conn->requests++;
  if (!ok) {
    close_connection(conn);
    return;
  }
  conn->close_after_output = close;
  conn->output_deadline =
      std::chrono::steady_clock::now() +
      std::chrono::seconds(CPPHTTPLIB_WRITE_TIMEOUT_SECOND);
  send_and_continue(conn);
}

// Sends what the socket takes of the connection's response; once all of it
// is sent, goes on with the connection: closes it, serves a pipelined
// request, or parks it until the next request.
inline void Server::send_and_continue(detail::ServerConnection *conn) {
  switch (detail::send_output(*conn)) {
  case detail::SendResult::Failed: close_connection(conn); return;
  case detail::SendResult::WouldBlock:
    park(conn, true, conn->output_deadline);
    return;
  case detail::SendResult::Sent: break;
  }
  if (conn->close_after_output) {
    close_connection(conn);
  } else if (conn->has_buffered_input()) {
    // A pipelined request is already here; queue it behind the others.
    make_readable(conn);
  } else if (conn->end_of_stream) {
    close_connection(conn);
  } else {
    park_for_request(conn);
  }
}

inline void Server::complete(std::shared_ptr<detail::ServerExchange> ex) {
  {
    std::lock_guard<std::mutex> lock(work_mutex_);
    if (io_running_) {
      completed_.push_back(std::move(ex));
      work_cond_.notify_one();
      return;
    }
  }
  // The server has stopped; ~ServerExchange closes the connection.
}

inline bool Server::routing(Request &req, Response &res) {
  if (req.method == "GET" && handle_file_request(req, res)) { return true; }

  if (req.method == "GET" || req.method == "HEAD") {
    return dispatch_request(req, res, get_handlers_);
  } else if (req.method == "POST") {
    return dispatch_request(req, res, post_handlers_);
  } else if (req.method == "OPTIONS") {
    return dispatch_request(req, res, options_handlers_);
  }
  return false;
}

inline bool Server::dispatch_request(Request &req, Response &res,
                                     Handlers &handlers) {
  for (const auto &x : handlers) {
    const auto &pattern = x.first;
    const auto &handler = x.second;

    if (std::regex_match(req.path, req.matches, pattern)) {
      handler(req, res);
      return true;
    }
  }
  return false;
}

// HTTP client implementation
inline Client::Client(const char *host, int port, time_t timeout_sec)
    : host_(host), port_(port), timeout_sec_(timeout_sec),
      host_and_port_(host_ + ":" + std::to_string(port_)),
      keep_alive_max_count_(CPPHTTPLIB_KEEPALIVE_MAX_COUNT),
      follow_location_(false) {}

inline Client::~Client() {}

inline bool Client::is_valid() const { return true; }

inline socket_t Client::create_client_socket() const {
  return detail::create_socket(
      host_.c_str(), port_, [=](socket_t sock, struct addrinfo &ai) -> bool {
        detail::set_nonblocking(sock, true);

        auto ret = connect(sock, ai.ai_addr, static_cast<int>(ai.ai_addrlen));
        if (ret < 0) {
          // create_socket closes the socket when this returns false;
          // closing it here as well closed whatever descriptor reused
          // the number in between (in a test, the server's listener).
          if (detail::is_connection_error() ||
              !detail::wait_until_socket_is_ready(sock, timeout_sec_, 0)) {
            return false;
          }
        }

        detail::set_nonblocking(sock, false);
        return true;
      });
}

inline bool Client::read_response_line(Stream &strm, Response &res) {
  const auto bufsiz = 2048;
  char buf[bufsiz];

  detail::stream_line_reader reader(strm, buf, bufsiz);

  if (!reader.getline()) { return false; }

  const static std::regex re("(HTTP/1\\.[01]) (\\d+?) .*\r\n");

  std::cmatch m;
  if (std::regex_match(reader.ptr(), m, re)) {
    res.version = std::string(m[1]);
    res.status = std::stoi(std::string(m[2]));
  }

  return true;
}

inline bool Client::send(const Request &req, Response &res) {
  if (req.path.empty()) { return false; }

  auto sock = create_client_socket();
  if (sock == INVALID_SOCKET) { return false; }

  auto ret = process_and_close_socket(
      sock, 1, [&](Stream &strm, bool last_connection, bool &connection_close) {
        return process_request(strm, req, res, last_connection,
                               connection_close);
      });

  if (ret && follow_location_ && (300 < res.status && res.status < 400)) {
    ret = redirect(req, res);
  }

  return ret;
}

inline bool Client::send(const std::vector<Request> &requests,
                         std::vector<Response> &responses) {
  size_t i = 0;
  while (i < requests.size()) {
    auto sock = create_client_socket();
    if (sock == INVALID_SOCKET) { return false; }

    if (!process_and_close_socket(
            sock, requests.size() - i,
            [&](Stream &strm, bool last_connection, bool &connection_close) -> bool {
              auto &req = requests[i];
              auto res = Response();
              i++;

              if (req.path.empty()) { return false; }
              auto ret = process_request(strm, req, res, last_connection,
                                         connection_close);

              if (ret && follow_location_ &&
                  (300 < res.status && res.status < 400)) {
                ret = redirect(req, res);
              }

              if (ret) { responses.emplace_back(std::move(res)); }

              return ret;
            })) {
      return false;
    }
  }

  return true;
}

inline bool Client::redirect(const Request &req, Response &res) {
  if (req.redirect_count == 0) { return false; }

  auto location = res.get_header_value("location");
  if (location.empty()) { return false; }

  std::regex re(
      R"(^(?:([^:/?#]+):)?(?://([^/?#]*))?([^?#]*(?:\?[^#]*)?)(?:#.*)?)");

  auto scheme = is_ssl() ? "https" : "http";

  std::smatch m;
  if (regex_match(location, m, re)) {
    auto next_scheme = m[1].str();
    auto next_host = m[2].str();
    auto next_path = m[3].str();
    if (next_host.empty()) { next_host = host_; }
    if (next_path.empty()) { next_path = "/"; }

    if (next_scheme == scheme && next_host == host_) {
      return detail::redirect(*this, req, res, next_path);
    } else {
      if (next_scheme == "https") {
#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
        SSLClient cli(next_host.c_str());
        cli.follow_location(true);
        return detail::redirect(cli, req, res, next_path);
#else
        return false;
#endif
      } else {
        Client cli(next_host.c_str());
        cli.follow_location(true);
        return detail::redirect(cli, req, res, next_path);
      }
    }
  }
  return false;
}

inline void Client::write_request(Stream &strm, const Request &req,
                                  bool last_connection) {
  BufferStream bstrm;

  // Request line
  auto path = detail::encode_url(req.path);

  bstrm.write_format("%s %s HTTP/1.1\r\n", req.method.c_str(), path.c_str());

  // Additonal headers
  Headers headers;
  if (last_connection) { headers.emplace("Connection", "close"); }

  if (!req.has_header("Host")) {
    if (is_ssl()) {
      if (port_ == 443) {
        headers.emplace("Host", host_);
      } else {
        headers.emplace("Host", host_and_port_);
      }
    } else {
      if (port_ == 80) {
        headers.emplace("Host", host_);
      } else {
        headers.emplace("Host", host_and_port_);
      }
    }
  }

  if (!req.has_header("Accept")) { headers.emplace("Accept", "*/*"); }

  if (!req.has_header("User-Agent")) {
    headers.emplace("User-Agent", "cpp-httplib/0.2");
  }

  if (req.body.empty()) {
    if (req.method == "POST" || req.method == "PUT" || req.method == "PATCH") {
      headers.emplace("Content-Length", "0");
    }
  } else {
    if (!req.has_header("Content-Type")) {
      headers.emplace("Content-Type", "text/plain");
    }

    if (!req.has_header("Content-Length")) {
      auto length = std::to_string(req.body.size());
      headers.emplace("Content-Length", length);
    }
  }

  detail::write_headers(bstrm, req, headers);

  // Body
  if (!req.body.empty()) { bstrm.write(req.body); }

  // Flush buffer
  auto &data = bstrm.get_buffer();
  strm.write(data.data(), data.size());
}

inline bool Client::process_request(Stream &strm, const Request &req,
                                    Response &res, bool last_connection,
                                    bool &connection_close) {
  // Send request
  write_request(strm, req, last_connection);

  // Receive response and headers
  if (!read_response_line(strm, res) ||
      !detail::read_headers(strm, res.headers)) {
    return false;
  }

  if (res.get_header_value("Connection") == "close" ||
      res.version == "HTTP/1.0") {
    connection_close = true;
  }

  if (req.response_handler) {
    if (!req.response_handler(res)) { return false; }
  }

  // Body
  if (req.method != "HEAD") {
    detail::ContentReceiverCore out = [&](const char *buf, size_t n) {
      if (res.body.size() + n > res.body.max_size()) { return false; }
      res.body.append(buf, n);
      return true;
    };

    if (req.content_receiver) {
      auto offset = std::make_shared<size_t>();
      auto length = get_header_value_uint64(res.headers, "Content-Length", 0);
      auto receiver = req.content_receiver;
      out = [offset, length, receiver](const char *buf, size_t n) {
        auto ret = receiver(buf, n, *offset, length);
        (*offset) += n;
        return ret;
      };
    }

    int dummy_status;
    if (!detail::read_content(strm, res, std::numeric_limits<size_t>::max(),
                              dummy_status, req.progress, out)) {
      return false;
    }
  }

  return true;
}

inline bool Client::process_and_close_socket(
    socket_t sock, size_t request_count,
    std::function<bool(Stream &strm, bool last_connection,
                       bool &connection_close)>
        callback) {
  request_count = std::min(request_count, keep_alive_max_count_);
  // The client's timeout also bounds each wait for response data, so a
  // caller can wait longer than CPPHTTPLIB_READ_TIMEOUT_SECOND for a slow
  // response (for example POST /seed while a dataset is built).
  return detail::process_and_close_socket(true, sock, request_count, callback,
                                          timeout_sec_);
}

inline bool Client::is_ssl() const { return false; }

inline std::shared_ptr<Response> Client::Get(const char *path) {
  Progress dummy;
  return Get(path, Headers(), dummy);
}

inline std::shared_ptr<Response> Client::Get(const char *path,
                                             Progress progress) {
  return Get(path, Headers(), progress);
}

inline std::shared_ptr<Response> Client::Get(const char *path,
                                             const Headers &headers) {
  Progress dummy;
  return Get(path, headers, dummy);
}

inline std::shared_ptr<Response>
Client::Get(const char *path, const Headers &headers, Progress progress) {
  Request req;
  req.method = "GET";
  req.path = path;
  req.headers = headers;
  req.progress = progress;

  auto res = std::make_shared<Response>();
  return send(req, *res) ? res : nullptr;
}

inline std::shared_ptr<Response> Client::Get(const char *path,
                                             ContentReceiver content_receiver) {
  Progress dummy;
  return Get(path, Headers(), nullptr, content_receiver, dummy);
}

inline std::shared_ptr<Response> Client::Get(const char *path,
                                             ContentReceiver content_receiver,
                                             Progress progress) {
  return Get(path, Headers(), nullptr, content_receiver, progress);
}

inline std::shared_ptr<Response> Client::Get(const char *path,
                                             const Headers &headers,
                                             ContentReceiver content_receiver) {
  Progress dummy;
  return Get(path, headers, nullptr, content_receiver, dummy);
}

inline std::shared_ptr<Response> Client::Get(const char *path,
                                             const Headers &headers,
                                             ContentReceiver content_receiver,
                                             Progress progress) {
  return Get(path, headers, nullptr, content_receiver, progress);
}

inline std::shared_ptr<Response> Client::Get(const char *path,
                                             const Headers &headers,
                                             ResponseHandler response_handler,
                                             ContentReceiver content_receiver) {
  Progress dummy;
  return Get(path, headers, response_handler, content_receiver, dummy);
}

inline std::shared_ptr<Response> Client::Get(const char *path,
                                             const Headers &headers,
                                             ResponseHandler response_handler,
                                             ContentReceiver content_receiver,
                                             Progress progress) {
  Request req;
  req.method = "GET";
  req.path = path;
  req.headers = headers;
  req.response_handler = response_handler;
  req.content_receiver = content_receiver;
  req.progress = progress;

  auto res = std::make_shared<Response>();
  return send(req, *res) ? res : nullptr;
}

inline std::shared_ptr<Response> Client::Head(const char *path) {
  return Head(path, Headers());
}

inline std::shared_ptr<Response> Client::Head(const char *path,
                                              const Headers &headers) {
  Request req;
  req.method = "HEAD";
  req.headers = headers;
  req.path = path;

  auto res = std::make_shared<Response>();

  return send(req, *res) ? res : nullptr;
}

inline std::shared_ptr<Response> Client::Post(const char *path,
                                              const std::string &body,
                                              const char *content_type) {
  return Post(path, Headers(), body, content_type);
}

inline std::shared_ptr<Response> Client::Post(const char *path,
                                              const Headers &headers,
                                              const std::string &body,
                                              const char *content_type) {
  Request req;
  req.method = "POST";
  req.headers = headers;
  req.path = path;

  req.headers.emplace("Content-Type", content_type);
  req.body = body;

  auto res = std::make_shared<Response>();

  return send(req, *res) ? res : nullptr;
}

inline std::shared_ptr<Response> Client::Post(const char *path,
                                              const Params &params) {
  return Post(path, Headers(), params);
}

inline std::shared_ptr<Response>
Client::Post(const char *path, const Headers &headers, const Params &params) {
  std::string query;
  for (auto it = params.begin(); it != params.end(); ++it) {
    if (it != params.begin()) { query += "&"; }
    query += it->first;
    query += "=";
    query += detail::encode_url(it->second);
  }

  return Post(path, headers, query, "application/x-www-form-urlencoded");
}

inline std::shared_ptr<Response>
Client::Post(const char *path, const MultipartFormDataItems &items) {
  return Post(path, Headers(), items);
}

inline std::shared_ptr<Response>
Client::Post(const char *path, const Headers &headers,
             const MultipartFormDataItems &items) {
  Request req;
  req.method = "POST";
  req.headers = headers;
  req.path = path;

  auto boundary = detail::make_multipart_data_boundary();

  req.headers.emplace("Content-Type",
                      "multipart/form-data; boundary=" + boundary);

  for (const auto &item : items) {
    req.body += "--" + boundary + "\r\n";
    req.body += "Content-Disposition: form-data; name=\"" + item.name + "\"";
    if (!item.filename.empty()) {
      req.body += "; filename=\"" + item.filename + "\"";
    }
    req.body += "\r\n";
    if (!item.content_type.empty()) {
      req.body += "Content-Type: " + item.content_type + "\r\n";
    }
    req.body += "\r\n";
    req.body += item.content + "\r\n";
  }

  req.body += "--" + boundary + "--\r\n";

  auto res = std::make_shared<Response>();

  return send(req, *res) ? res : nullptr;
}

inline std::shared_ptr<Response> Client::Put(const char *path,
                                             const std::string &body,
                                             const char *content_type) {
  return Put(path, Headers(), body, content_type);
}

inline std::shared_ptr<Response> Client::Put(const char *path,
                                             const Headers &headers,
                                             const std::string &body,
                                             const char *content_type) {
  Request req;
  req.method = "PUT";
  req.headers = headers;
  req.path = path;

  req.headers.emplace("Content-Type", content_type);
  req.body = body;

  auto res = std::make_shared<Response>();

  return send(req, *res) ? res : nullptr;
}

inline std::shared_ptr<Response> Client::Patch(const char *path,
                                               const std::string &body,
                                               const char *content_type) {
  return Patch(path, Headers(), body, content_type);
}

inline std::shared_ptr<Response> Client::Patch(const char *path,
                                               const Headers &headers,
                                               const std::string &body,
                                               const char *content_type) {
  Request req;
  req.method = "PATCH";
  req.headers = headers;
  req.path = path;

  req.headers.emplace("Content-Type", content_type);
  req.body = body;

  auto res = std::make_shared<Response>();

  return send(req, *res) ? res : nullptr;
}

inline std::shared_ptr<Response> Client::Delete(const char *path) {
  return Delete(path, Headers(), std::string(), nullptr);
}

inline std::shared_ptr<Response> Client::Delete(const char *path,
                                                const std::string &body,
                                                const char *content_type) {
  return Delete(path, Headers(), body, content_type);
}

inline std::shared_ptr<Response> Client::Delete(const char *path,
                                                const Headers &headers) {
  return Delete(path, headers, std::string(), nullptr);
}

inline std::shared_ptr<Response> Client::Delete(const char *path,
                                                const Headers &headers,
                                                const std::string &body,
                                                const char *content_type) {
  Request req;
  req.method = "DELETE";
  req.headers = headers;
  req.path = path;

  if (content_type) { req.headers.emplace("Content-Type", content_type); }
  req.body = body;

  auto res = std::make_shared<Response>();

  return send(req, *res) ? res : nullptr;
}

inline std::shared_ptr<Response> Client::Options(const char *path) {
  return Options(path, Headers());
}

inline std::shared_ptr<Response> Client::Options(const char *path,
                                                 const Headers &headers) {
  Request req;
  req.method = "OPTIONS";
  req.path = path;
  req.headers = headers;

  auto res = std::make_shared<Response>();

  return send(req, *res) ? res : nullptr;
}

inline void Client::set_keep_alive_max_count(size_t count) {
  keep_alive_max_count_ = count;
}

inline void Client::follow_location(bool on) { follow_location_ = on; }

/*
 * SSL Implementation
 */
#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
namespace detail {

template <typename U, typename V, typename T>
inline bool process_and_close_socket_ssl(bool is_client_request, socket_t sock,
                                         size_t keep_alive_max_count,
                                         SSL_CTX *ctx, std::mutex &ctx_mutex,
                                         U SSL_connect_or_accept, V setup,
                                         T callback) {
  assert(keep_alive_max_count > 0);

  SSL *ssl = nullptr;
  {
    std::lock_guard<std::mutex> guard(ctx_mutex);
    ssl = SSL_new(ctx);
  }

  if (!ssl) {
    close_socket(sock);
    return false;
  }

  auto bio = BIO_new_socket(static_cast<int>(sock), BIO_NOCLOSE);
  SSL_set_bio(ssl, bio, bio);

  if (!setup(ssl)) {
    SSL_shutdown(ssl);
    {
      std::lock_guard<std::mutex> guard(ctx_mutex);
      SSL_free(ssl);
    }

    close_socket(sock);
    return false;
  }

  bool ret = false;

  if (SSL_connect_or_accept(ssl) == 1) {
    if (keep_alive_max_count > 1) {
      auto count = keep_alive_max_count;
      while (count > 0 &&
             (is_client_request ||
              detail::select_read(sock, CPPHTTPLIB_KEEPALIVE_TIMEOUT_SECOND,
                                  CPPHTTPLIB_KEEPALIVE_TIMEOUT_USECOND) > 0)) {
        SSLSocketStream strm(sock, ssl);
        auto last_connection = count == 1;
        auto connection_close = false;

        ret = callback(ssl, strm, last_connection, connection_close);
        if (!ret || connection_close) { break; }

        count--;
      }
    } else {
      SSLSocketStream strm(sock, ssl);
      auto dummy_connection_close = false;
      ret = callback(ssl, strm, true, dummy_connection_close);
    }
  }

  SSL_shutdown(ssl);
  {
    std::lock_guard<std::mutex> guard(ctx_mutex);
    SSL_free(ssl);
  }

  close_socket(sock);

  return ret;
}

#if OPENSSL_VERSION_NUMBER < 0x10100000L
static std::shared_ptr<std::vector<std::mutex>> openSSL_locks_;

class SSLThreadLocks {
public:
  SSLThreadLocks() {
    openSSL_locks_ =
        std::make_shared<std::vector<std::mutex>>(CRYPTO_num_locks());
    CRYPTO_set_locking_callback(locking_callback);
  }

  ~SSLThreadLocks() { CRYPTO_set_locking_callback(nullptr); }

private:
  static void locking_callback(int mode, int type, const char * /*file*/,
                               int /*line*/) {
    auto &locks = *openSSL_locks_;
    if (mode & CRYPTO_LOCK) {
      locks[type].lock();
    } else {
      locks[type].unlock();
    }
  }
};

#endif

class SSLInit {
public:
  SSLInit() {
    SSL_load_error_strings();
    SSL_library_init();
  }

  ~SSLInit() { ERR_free_strings(); }

private:
#if OPENSSL_VERSION_NUMBER < 0x10100000L
  SSLThreadLocks thread_init_;
#endif
};

static SSLInit sslinit_;

} // namespace detail

// SSL socket stream implementation
inline SSLSocketStream::SSLSocketStream(socket_t sock, SSL *ssl)
    : sock_(sock), ssl_(ssl) {}

inline SSLSocketStream::~SSLSocketStream() {}

inline int SSLSocketStream::read(char *ptr, size_t size) {
  if (SSL_pending(ssl_) > 0 ||
      detail::select_read(sock_, CPPHTTPLIB_READ_TIMEOUT_SECOND,
                          CPPHTTPLIB_READ_TIMEOUT_USECOND) > 0) {
    return SSL_read(ssl_, ptr, static_cast<int>(size));
  }
  return -1;
}

inline int SSLSocketStream::write(const char *ptr, size_t size) {
  return SSL_write(ssl_, ptr, static_cast<int>(size));
}

inline int SSLSocketStream::write(const char *ptr) {
  return write(ptr, strlen(ptr));
}

inline int SSLSocketStream::write(const std::string &s) {
  return write(s.data(), s.size());
}

inline std::string SSLSocketStream::get_remote_addr() const {
  return detail::get_remote_addr(sock_);
}

// SSL HTTP server implementation
inline SSLServer::SSLServer(const char *cert_path, const char *private_key_path,
                            const char *client_ca_cert_file_path,
                            const char *client_ca_cert_dir_path) {
  ctx_ = SSL_CTX_new(SSLv23_server_method());

  if (ctx_) {
    SSL_CTX_set_options(ctx_,
                        SSL_OP_ALL | SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3 |
                            SSL_OP_NO_COMPRESSION |
                            SSL_OP_NO_SESSION_RESUMPTION_ON_RENEGOTIATION);

    // auto ecdh = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
    // SSL_CTX_set_tmp_ecdh(ctx_, ecdh);
    // EC_KEY_free(ecdh);

    if (SSL_CTX_use_certificate_chain_file(ctx_, cert_path) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx_, private_key_path, SSL_FILETYPE_PEM) !=
            1) {
      SSL_CTX_free(ctx_);
      ctx_ = nullptr;
    } else if (client_ca_cert_file_path || client_ca_cert_dir_path) {
      // if (client_ca_cert_file_path) {
      //   auto list = SSL_load_client_CA_file(client_ca_cert_file_path);
      //   SSL_CTX_set_client_CA_list(ctx_, list);
      // }

      SSL_CTX_load_verify_locations(ctx_, client_ca_cert_file_path,
                                    client_ca_cert_dir_path);

      SSL_CTX_set_verify(
          ctx_,
          SSL_VERIFY_PEER |
              SSL_VERIFY_FAIL_IF_NO_PEER_CERT, // SSL_VERIFY_CLIENT_ONCE,
          nullptr);
    }
  }
}

inline SSLServer::~SSLServer() {
  if (ctx_) { SSL_CTX_free(ctx_); }
}

inline bool SSLServer::is_valid() const { return ctx_; }

inline bool SSLServer::process_and_close_socket(socket_t sock) {
  return detail::process_and_close_socket_ssl(
      false, sock, keep_alive_max_count_, ctx_, ctx_mutex_, SSL_accept,
      [](SSL * /*ssl*/) { return true; },
      [this](SSL *ssl, Stream &strm, bool last_connection,
             bool &connection_close) {
        return process_request(strm, last_connection, connection_close,
                               [&](Request &req) { req.ssl = ssl; });
      });
}

// SSL HTTP client implementation
inline SSLClient::SSLClient(const char *host, int port, time_t timeout_sec,
                            const char *client_cert_path,
                            const char *client_key_path)
    : Client(host, port, timeout_sec) {
  ctx_ = SSL_CTX_new(SSLv23_client_method());

  detail::split(&host_[0], &host_[host_.size()], '.',
                [&](const char *b, const char *e) {
                  host_components_.emplace_back(std::string(b, e));
                });
  if (client_cert_path && client_key_path) {
    if (SSL_CTX_use_certificate_file(ctx_, client_cert_path,
                                     SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx_, client_key_path, SSL_FILETYPE_PEM) !=
            1) {
      SSL_CTX_free(ctx_);
      ctx_ = nullptr;
    }
  }
}

inline SSLClient::~SSLClient() {
  if (ctx_) { SSL_CTX_free(ctx_); }
}

inline bool SSLClient::is_valid() const { return ctx_; }

inline void SSLClient::set_ca_cert_path(const char *ca_cert_file_path,
                                        const char *ca_cert_dir_path) {
  if (ca_cert_file_path) { ca_cert_file_path_ = ca_cert_file_path; }
  if (ca_cert_dir_path) { ca_cert_dir_path_ = ca_cert_dir_path; }
}

inline void SSLClient::enable_server_certificate_verification(bool enabled) {
  server_certificate_verification_ = enabled;
}

inline long SSLClient::get_openssl_verify_result() const {
  return verify_result_;
}

inline SSL_CTX* SSLClient::ssl_context() const noexcept {
	return ctx_;
}

inline bool SSLClient::process_and_close_socket(
    socket_t sock, size_t request_count,
    std::function<bool(Stream &strm, bool last_connection,
                       bool &connection_close)>
        callback) {

  request_count = std::min(request_count, keep_alive_max_count_);

  return is_valid() &&
         detail::process_and_close_socket_ssl(
             true, sock, request_count, ctx_, ctx_mutex_,
             [&](SSL *ssl) {
               if (ca_cert_file_path_.empty()) {
                 SSL_CTX_set_verify(ctx_, SSL_VERIFY_NONE, nullptr);
               } else {
                 if (!SSL_CTX_load_verify_locations(
                         ctx_, ca_cert_file_path_.c_str(), nullptr)) {
                   return false;
                 }
                 SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER, nullptr);
               }

               if (SSL_connect(ssl) != 1) { return false; }

               if (server_certificate_verification_) {
                 verify_result_ = SSL_get_verify_result(ssl);

                 if (verify_result_ != X509_V_OK) { return false; }

                 auto server_cert = SSL_get_peer_certificate(ssl);

                 if (server_cert == nullptr) { return false; }

                 if (!verify_host(server_cert)) {
                   X509_free(server_cert);
                   return false;
                 }
                 X509_free(server_cert);
               }

               return true;
             },
             [&](SSL *ssl) {
               SSL_set_tlsext_host_name(ssl, host_.c_str());
               return true;
             },
             [&](SSL * /*ssl*/, Stream &strm, bool last_connection,
                 bool &connection_close) {
               return callback(strm, last_connection, connection_close);
             });
}

inline bool SSLClient::is_ssl() const { return true; }

inline bool SSLClient::verify_host(X509 *server_cert) const {
  /* Quote from RFC2818 section 3.1 "Server Identity"

     If a subjectAltName extension of type dNSName is present, that MUST
     be used as the identity. Otherwise, the (most specific) Common Name
     field in the Subject field of the certificate MUST be used. Although
     the use of the Common Name is existing practice, it is deprecated and
     Certification Authorities are encouraged to use the dNSName instead.

     Matching is performed using the matching rules specified by
     [RFC2459].  If more than one identity of a given type is present in
     the certificate (e.g., more than one dNSName name, a match in any one
     of the set is considered acceptable.) Names may contain the wildcard
     character * which is considered to match any single domain name
     component or component fragment. E.g., *.a.com matches foo.a.com but
     not bar.foo.a.com. f*.com matches foo.com but not bar.com.

     In some cases, the URI is specified as an IP address rather than a
     hostname. In this case, the iPAddress subjectAltName must be present
     in the certificate and must exactly match the IP in the URI.

  */
  return verify_host_with_subject_alt_name(server_cert) ||
         verify_host_with_common_name(server_cert);
}

inline bool
SSLClient::verify_host_with_subject_alt_name(X509 *server_cert) const {
  auto ret = false;

  auto type = GEN_DNS;

  struct in6_addr addr6;
  struct in_addr addr;
  size_t addr_len = 0;

#ifndef __MINGW32__
  if (inet_pton(AF_INET6, host_.c_str(), &addr6)) {
    type = GEN_IPADD;
    addr_len = sizeof(struct in6_addr);
  } else if (inet_pton(AF_INET, host_.c_str(), &addr)) {
    type = GEN_IPADD;
    addr_len = sizeof(struct in_addr);
  }
#endif

  auto alt_names = static_cast<const struct stack_st_GENERAL_NAME *>(
      X509_get_ext_d2i(server_cert, NID_subject_alt_name, nullptr, nullptr));

  if (alt_names) {
    auto dsn_matched = false;
    auto ip_mached = false;

    auto count = sk_GENERAL_NAME_num(alt_names);

    for (auto i = 0; i < count && !dsn_matched; i++) {
      auto val = sk_GENERAL_NAME_value(alt_names, i);
      if (val->type == type) {
        auto name = (const char *)ASN1_STRING_get0_data(val->d.ia5);
        auto name_len = (size_t)ASN1_STRING_length(val->d.ia5);

        if (strlen(name) == name_len) {
          switch (type) {
          case GEN_DNS: dsn_matched = check_host_name(name, name_len); break;

          case GEN_IPADD:
            if (!memcmp(&addr6, name, addr_len) ||
                !memcmp(&addr, name, addr_len)) {
              ip_mached = true;
            }
            break;
          }
        }
      }
    }

    if (dsn_matched || ip_mached) { ret = true; }
  }

  GENERAL_NAMES_free((STACK_OF(GENERAL_NAME) *)alt_names);

  return ret;
}

inline bool SSLClient::verify_host_with_common_name(X509 *server_cert) const {
  const auto subject_name = X509_get_subject_name(server_cert);

  if (subject_name != nullptr) {
    char name[BUFSIZ];
    auto name_len = X509_NAME_get_text_by_NID(subject_name, NID_commonName,
                                              name, sizeof(name));

    if (name_len != -1) { return check_host_name(name, name_len); }
  }

  return false;
}

inline bool SSLClient::check_host_name(const char *pattern,
                                       size_t pattern_len) const {
  if (host_.size() == pattern_len && host_ == pattern) { return true; }

  // Wildcard match
  // https://bugs.launchpad.net/ubuntu/+source/firefox-3.0/+bug/376484
  std::vector<std::string> pattern_components;
  detail::split(&pattern[0], &pattern[pattern_len], '.',
                [&](const char *b, const char *e) {
                  pattern_components.emplace_back(std::string(b, e));
                });

  if (host_components_.size() != pattern_components.size()) { return false; }

  auto itr = pattern_components.begin();
  for (const auto &h : host_components_) {
    auto &p = *itr;
    if (p != h && p != "*") {
      auto partial_match = (p.size() > 0 && p[p.size() - 1] == '*' &&
                            !p.compare(0, p.size() - 1, h));
      if (!partial_match) { return false; }
    }
    ++itr;
  }

  return true;
}
#endif

} // namespace httplib

#endif // CPPHTTPLIB_HTTPLIB_H
