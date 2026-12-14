## RandomX Service API

### Connections

The service speaks HTTP/1.1 with keep-alive. A connection stays open for up to 5 seconds without a request and for up to 5000 requests; send `Connection: close` (in any letter case, also among other tokens) to close it after a response. A client that keeps connections for reuse should drop them after less than 5 seconds without a request, or send a request again when it fails on a reused connection before any byte of an answer has arrived: a request sent in the moment the service closes an idle connection is lost, as with any HTTP server that closes idle connections, and an HTTP client library does not always repeat a `POST` by itself (Go's does not, unless the request carries an `Idempotency-Key` header). Every request of this API can be sent again safely. Any number of connections may be open at once: they hold no thread while idle, while a request is still arriving or while a response waits for the client to read it. Hash requests are computed by `threads` workers in the order they arrive.

Deadlines:
* a request must arrive in full within 5 seconds of its first byte, however fast the client keeps sending, and the client must read each response in full within 5 seconds of when it is ready; otherwise the service closes the connection: without an answer when the request is late, and by resetting it when a response has not been read in time (what is left of the response is discarded). A response after which the service closes the connection anyway is the exception: the 5000th on a connection, the answer to a request with `Connection: close` or to an HTTP/1.0 request without keep-alive, and the error answers after which the connection is closed (see below). The service closes such a connection as soon as it has handed all of the response to the operating system (if that takes longer than 5 seconds, the connection is reset as above); the operating system then delivers what the client has not read yet for as long as its own TCP settings allow, with no 5-second limit (a client that sent more than the service read gets a reset at once instead, as with any server that closes with input unread)
* a `/hash` or `/batch` request that has waited at least 1 second and whose client has closed or reset its connection by the time a hash worker gets to it is not computed (the connection is closed; see `abandoned_requests` in `GET /info`). A client that keeps its connection open is answered however long its request waits
* a `POST /seed` that waits for a build and whose client has closed or reset its connection is given up the same way: once it has waited at least 1 second, the service closes its connection and forgets the request within about a second of the client leaving, instead of keeping either until the build is done. The build goes on, so a later `POST /seed` for that seed joins it or finds the seed ready
* a client may close only its sending side (a half-close) after its last request and still read every answer, including those of requests it pipelined before it, provided the end of its stream has already arrived when the service has read that last request, as it has when both come in one TCP segment. An end of stream that arrives later cannot be told apart from a client that has gone away: the request is then dropped as above (a hash if it has waited 1 second when a hash worker gets to it, a waiting `POST /seed` after 1 second). A client that wants its answers should keep its sending side open until it has them

Limits that apply to every request:
* the request line is a method (`GET`, `HEAD`, `POST`, `PUT`, `PATCH`, `DELETE` or `OPTIONS`; any other, such as `TRACE` or `CONNECT`, is a `400 Bad Request`), the request target and `HTTP/1.1` or `HTTP/1.0`, with one space between them. The target holds visible ASCII characters only (anything else percent-encoded, as RFC 3986 asks): a space, a control character (a bare CR too) or a byte above 0x7e in it is a `400 Bad Request`
* the request line (method, URI, version and the CRLF that ends it) may hold at most 256 bytes; otherwise `414 URI Too Long`
* up to four empty lines (CRLF) before a request line are skipped, as some clients send one after a body; more are a `400 Bad Request`
* a header line may hold at most 8 KiB and a request at most 100 header fields; otherwise `400 Bad Request`
* the request line and the header lines together (with the empty line that ends them) may hold at most 16 KiB; otherwise `431 Request Header Fields Too Large`
* every line ends in CRLF, and a header line is a name (letters, digits and ``!#$%&'*+-.^_`|~``), the colon right after it and a value without control characters other than tab; a bare LF, a header line without a colon, with white space before the colon or starting with white space (a continuation line), or any other malformed header line is a `400 Bad Request`
* a request with a body (`POST`) must announce its length with `Content-Length` or send it chunked (`Transfer-Encoding: chunked`); otherwise `411 Length Required`
* the request body may hold at most 20000 bytes either way; otherwise `413 Payload Too Large`. A `Content-Length` over the limit is answered at once, without reading the body
* a malformed `Content-Length` or chunk size, a `Transfer-Encoding` other than `chunked`, a request with both `Transfer-Encoding` and `Content-Length`, or an HTTP/1.0 request with `Transfer-Encoding`, is a `400 Bad Request`
* a chunked body ends with its last (empty) chunk: trailer fields after it are a `400 Bad Request`
* a `GET`, `HEAD`, `OPTIONS` or `DELETE` request has no body: one with `Transfer-Encoding`, or with a `Content-Length` other than 0, is a `400 Bad Request`
* a request body is used as it is sent and never decoded: one with a `Content-Encoding` header that names a coding (`gzip`, `deflate`, ... in any letter case; anything but `identity`) is a `415 Unsupported Media Type`
* `Expect: 100-continue` is not answered with an interim response: send the body without waiting for one. A client that waits for it sends no body, and its connection is closed when the request's 5 seconds are over

After a `400`, `411`, `413`, `414`, `415` or `431` caused by these limits the service closes the connection.

### GET /info

Returns information about the service instance, in JSON format. It answers at once, also while a seed slot is being built.
* `randomx_service`: service version
* `build`: `git describe` of the service source the binary was built from
* `randomx`: `git describe` of the RandomX library it was built with
* `algorithm`: the RandomX variant used for requests that don't name one with the `RandomX-Algorithm` header (`rx/0` unless the service was started with `-algo rx/2`)
* `algorithms`: every variant a request may select (`rx/0` is RandomX v1, `rx/2` is RandomX v2)
* `threads`: the number of hash workers, i.e. the number of hashes the service computes at once; it does not limit the number of connections or of requests in flight
* `mode`: `full-memory` (a dataset per seed slot) or `light` (cache only, every hash is several times slower; see the README for when the service falls back to it)
* `flags`: the RandomX flags in effect (the sum of `randomx_flags` values, without `RANDOMX_FLAG_V2`)
* `seed`: the most recently activated RandomX seed (in hex format), or `null` if there is none or its slot is being rebuilt
* `seeds`: every seed that can be hashed with right now, most recently used first
* `seed_slots`: the number of seeds the service can hold at once (`-seeds`)
* `slots`: every seed slot with its `state` and `seed`: `ready` (hashes with this seed are served), `building` (this seed is being built into the slot, and hashes with it get `422` until the build is done, or `403` while no seed has been built yet; the seed the slot held before is gone, so hashes with that one get `422` too) or `empty` (`seed` is `null`)
* `builds`: the number of slot builds completed since the service started
* `last_build_ms`: how long the last slot build took, in milliseconds
* `queued_hashes`: the number of `/hash` and `/batch` requests waiting for a hash worker
* `abandoned_requests`: the number of `/hash` and `/batch` requests not computed, or for a `/batch` not to the end, because their client had gone away (see Deadlines above)
* `hashes`: the total number of hashes the service has calculated, including those of a `/batch` dropped part way; always the last field

#### Example

```
curl http://localhost:39093/info
```
```json
{
	"randomx_service": "v1.2.0",
	"build": "v1.2.0",
	"randomx": "v2.0.1-24-g9d3e606",
	"algorithm": "rx/0",
	"algorithms": ["rx/0", "rx/2"],
	"threads": 2,
	"mode": "full-memory",
	"flags": 110,
	"seed": "74657374206b657920303030",
	"seeds": ["74657374206b657920303030"],
	"seed_slots": 3,
	"slots": [
		{"slot": 0, "state": "ready", "seed": "74657374206b657920303030"},
		{"slot": 1, "state": "building", "seed": "74657374206b657920303031"},
		{"slot": 2, "state": "empty", "seed": null}
	],
	"builds": 1,
	"last_build_ms": 15873,
	"queued_hashes": 0,
	"abandoned_requests": 0,
	"hashes": 1
}
```

### POST /seed

Makes the provided seed value available for hashing. The seed is extracted from the request body based on the `Content-Type` header.

The service holds up to `-seeds` seeds at once (3 by default), each in its own slot with its own cache and dataset. If the seed is already held, the request only marks it as the most recently used one and returns immediately. Otherwise the request is answered once the seed has been built into a slot: an empty slot, or else the least recently used one. The seed that slot held before is no longer available from the moment the build starts.

Slots are built one at a time, and a build never pauses the other slots:
* before it overwrites a slot, the service waits only for the hashes that are being computed with that slot at that moment;
* while it builds, hashes with the seeds in the other slots are served as usual; hashes with the seed being built, with a seed waiting to be built, or with the seed the slot held before are answered `422` at once, or `403` while no seed has been built yet (no hash waits for a build: send the seed with `POST /seed` and retry);
* a `POST /seed` for a seed that is already being built, or waiting to be built, waits for that build and does not start another one; a `POST /seed` for a different new seed is built after the builds before it.

On Linux a build runs at a lower CPU priority than hashing (`-build-nice`, 10 by default; see Build priority in the README). On an idle machine a full-memory build takes about 15 to 30 seconds; while hashing keeps every CPU busy it can take several times longer, and a `POST /seed` that waits for it waits that long.

Every hash is still calculated with a well-defined seed: a slot is never rebuilt while a hash uses it.

A seed serves both RandomX variants: the cache and dataset do not depend on the algorithm.

#### Headers

##### Content-Type: `application/x.randomx+bin`
* the POST body is interpreted as a binary literal

##### Content-Type: `application/x.randomx+hex`
* the POST body is interpreted as a base16 (hex) encoded value

#### Responses
##### 204 No Content
* the request was successful; the seed is held in a slot, and hashes requested without a `RandomX-Seed` header will be calculated with it (until another seed is sent or built)

##### 400 Bad Request
* the request body is malformed

##### 413 Payload Too Large
* the provided seed value is larger than 60 bytes

##### 415 Unsupported Media Type
* the `Content-Type` header is missing or has an unsupported value

##### 500 Internal Server Error
* the seed could not be built (the slot is left empty), or the service is shutting down

#### Example

```
curl -X POST http://localhost:39093/seed -H "Content-Type: application/x.randomx+bin" -d "test key 000"
```

### POST /hash

Calculates a RandomX hash value of the provided input. The input is extracted from the request body based on the `Content-Type` header.

#### Headers

##### `Content-Type: application/x.randomx+bin`
* the POST body is interpreted as a binary literal

##### `Content-Type: application/x.randomx+hex`
* the POST body is interpreted as a base16 (hex) encoded value

##### `Accept: application/x.randomx+bin`
* the hash will be provided in binary format
* this header is optional

##### `RandomX-Seed: [base16]`
* selects the seed this hash is calculated with; it must be one of the seeds currently held by the service (see `seeds` in `GET /info`)
* the seed value must be in base16 (hex) format
* this header is optional; without it, the most recently activated seed is used
* it is recommended to provide this header to avoid hashes with an unintended seed after another seed was activated

##### `RandomX-Algorithm: rx/0` or `RandomX-Algorithm: rx/2`
* selects the RandomX variant: `rx/0` is RandomX v1, `rx/2` is RandomX v2
* this header is optional; without it, the variant reported as `algorithm` by `GET /info` is used
* the response carries the same header with the variant that was actually used; a service that predates this header ignores it and returns an `rx/0` hash without the response header, so a client that needs `rx/2` should check the response

#### Responses
##### 200 OK
* the request was successful; the response body contains the hash value, encoded as a base16 (hex) string (64 characters)
* if the `Accept` header was set to `application/x.randomx+bin`, the hash is provided as a binary value (32 bytes)

##### 400 Bad Request
* the request body is malformed, or the `RandomX-Algorithm` header names an unsupported variant

##### 403 Forbidden
* no seed has been built yet, also while the first one is being built (send it with `POST /seed`, which returns once it is built, and retry)

##### 413 Payload Too Large
* the POST body is larger than 20000 bytes

##### 415 Unsupported Media Type
* the `Content-Type` header is missing or has an unsupported value

##### 422 Unprocessable Entity
* the service does not hold the seed named by the `RandomX-Seed` header right now (or, without the header, the most recently activated seed's slot is being rebuilt), including while that seed is being built or waiting to be built: the request does not wait for a build. Send the seed with `POST /seed`, which joins a build of it in progress (or starts one) and returns once the seed is ready, and retry; go-xmr-lib does this by itself

#### Example

```
curl -X POST http://localhost:39093/hash -H "Content-Type: application/x.randomx+bin" -d "This is a test"
```
```
639183aae1bf4c9a35884cb46b09cad9175f04efd7684e7262a0ac1c2f0b4e3f
```

The same input with RandomX v2:

```
curl -X POST http://localhost:39093/hash -H "Content-Type: application/x.randomx+bin" -H "RandomX-Algorithm: rx/2" -d "This is a test"
```
```
22ec6b861b3eb23686b2efbad69513c967ecfce80983df66c9c5b4fbfb4cdb6f
```

### POST /batch

Calculates up to 256 RandomX hashes at once. The list of input values is provided in the request body and interpreted based on the `Content-Type` header.

#### Headers
##### `Content-Type: application/x.randomx.batch+bin`
* the POST body is interpreted as a binary sequence of length-prefixed inputs; the length of each input may not exceed 127 bytes (the length prefix is a single byte)

##### `Content-Type: application/x.randomx.batch+hex`
* the POST body is interpreted as a list of base16 (hex) encoded inputs separated by a single space character

##### `Accept: application/x.randomx.batch+bin`
* the hashes will be provided in binary format
* this header is optional

##### `RandomX-Seed: [base16]`
* selects the seed this batch of hashes is calculated with; it must be one of the seeds currently held by the service (see `seeds` in `GET /info`)
* the seed value must be in base16 (hex) format
* this header is optional; without it, the most recently activated seed is used
* it is recommended to provide this header to avoid hashes with an unintended seed after another seed was activated

##### `RandomX-Algorithm: rx/0` or `RandomX-Algorithm: rx/2`
* selects the RandomX variant: `rx/0` is RandomX v1, `rx/2` is RandomX v2
* this header is optional; without it, the variant reported as `algorithm` by `GET /info` is used
* the response carries the same header with the variant that was actually used; a service that predates this header ignores it and returns an `rx/0` hash without the response header, so a client that needs `rx/2` should check the response

#### Responses
##### 200 OK
* the request was successful; the response body contains the hashes of the requested inputs
* by default, the hashes are provided in hex format (64 characters) separated by a single space character
* if the `Accept` header was set to `application/x.randomx.batch+bin`, the hashes are provided in binary length-prefixed format (each hash is 32 bytes, so the prefix is `0x20`, which is conincidentally also a space character)

##### 400 Bad Request
* the request body is empty or malformed, or the `RandomX-Algorithm` header names an unsupported variant

##### 403 Forbidden
* no seed has been built yet, also while the first one is being built (send it with `POST /seed`, which returns once it is built, and retry)

##### 413 Payload Too Large
* the POST body is larger than 20000 bytes or the batch contains more than 256 inputs

##### 415 Unsupported Media Type
* the `Content-Type` header is missing or has an unsupported value

##### 422 Unprocessable Entity
* the service does not hold the seed named by the `RandomX-Seed` header right now (or, without the header, the most recently activated seed's slot is being rebuilt), including while that seed is being built or waiting to be built: the request does not wait for a build. Send the seed with `POST /seed`, which joins a build of it in progress (or starts one) and returns once the seed is ready, and retry; go-xmr-lib does this by itself

#### Example

```
curl -X POST http://localhost:39093/batch -H "Content-Type: application/x.randomx.batch+hex" -d "74657374203031 74657374203032 74657374203033 74657374203034"
```
```
59fd4ca6eec3c2e60f67cd7605568c2da650b5e2beea5c563a7d0383b42e26b1 3a630fc27de8badc347aac4400fcfb261b1b0e0e75b393f50b1d5dc2603d5bef 600062e17f1b5aa6a907a94b9f787f465ab8ad142fb08261fc6ea12befa1bb97 aacdfc478af56ce1574db920ff48b88c0ab531b6090ffb44ac03bccb4f0d0fa8
```