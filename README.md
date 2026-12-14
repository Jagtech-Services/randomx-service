# RandomX Service

RandomX Service provides a simple HTTP API to calculate [RandomX](https://github.com/tevador/RandomX) proof of work (PoW).

This is a fork of [tevador/randomx-service](https://github.com/tevador/randomx-service) with these additions:

* **RandomX v2.** Both `rx/0` (RandomX v1) and `rx/2` (RandomX v2) are served by the same instance. A request picks the variant with the `RandomX-Algorithm` header; `-algo` sets the one used when the header is absent.
* **Several seeds at once.** The service keeps up to `-seeds` seeds initialized (3 by default) and a request picks one with the `RandomX-Seed` header, so verifying against the previous and the current seed no longer reinitializes the dataset each time. Each seed slot has its own cache and, in the default full-memory mode, its own 2080 MiB dataset: plan for about 2.3 GiB of memory per slot.
* **Reseeding one slot at a time, without stopping the others.** A new seed is built into one slot while hashes with the seeds in the other slots keep being served.
* **Connections are not tied to threads.** Any number of keep-alive connections can be open, and clients that send slowly or do not read their responses hold no thread; `-threads` only sets how many hashes are computed at once.

## How it works

### Connections and threads

* One thread waits for network events (epoll on Linux, poll elsewhere) and accepts connections. An idle keep-alive connection costs no thread: it waits there until its next request arrives, for up to 5 seconds, and is closed after 5000 requests. So does a connection whose request is still arriving, or whose response the client is not reading yet: a request must arrive in full within 5 seconds of its first byte, and a response must be taken within 5 seconds, or the connection is closed.
* Four I/O threads read requests from what has arrived and write responses as far as the socket takes them; they never wait for a client, and take at most 64 KiB from one connection before they serve the next one waiting. `GET /info`, every error answer and `POST /seed` for a seed that is already held are answered right there.
* `-threads` hash workers, each with its own RandomX virtual machines, compute `/hash` and `/batch` requests first come, first served. A worker is busy only while it computes; it never waits for a client. A request that has waited at least a second and whose client has closed its connection (it timed out) is skipped instead of computed, or for a `/batch` stopped part way; `abandoned_requests` in `GET /info` counts these.
* One builder thread builds seed slots, one at a time; in full-memory mode it spreads each dataset over `-threads` threads. On Linux these run at a lower priority than hashing (see Build priority below).

So `-threads` does not have to match the number of clients or connections: set it to the number of CPU threads you want to spend on hashing (by default all of them). When more hashes are requested than workers are free, they wait in a queue in arrival order; `queued_hashes` in `GET /info` shows how many are waiting. In light mode a hash takes tens of milliseconds, in full-memory mode a few milliseconds.

### Seed slots and reseeding

Each slot is `empty`, `building` or `ready`, and holds one seed. `POST /seed` with a seed that is held returns at once. Otherwise the builder takes an empty slot, or the least recently used one, waits only for the hashes that are being computed with that slot at that moment, and rebuilds it. While it builds:

* hashes with the seeds in the other slots are served as usual;
* a hash with the seed being built (or waiting to be built), or with the seed the slot held before, is answered `422` at once: no hash waits for a build. Before the first seed has been built every hash is answered `403`, also while that first build is under way;
* another `POST /seed` with the same seed waits for that build instead of starting a second one; a `POST /seed` with yet another seed is built after it. A client that gives up on a waiting `POST /seed` does not stop the build; its connection is closed and its request forgotten about a second after it has left, not kept until the build ends.

A client that gets a `403` or `422` sends the seed with `POST /seed`, which joins the build in progress (or starts one) and returns once the seed is ready, and then retries the hash. go-xmr-lib does this by itself from version 1.2.0, which gives a `POST /seed` 2 minutes and a hash 10 seconds.

go-xmr-lib 1.1.0 gives every request 10 seconds, `POST /seed` included, which is less than a full-memory build takes: its first `POST /seed` for a seed that has to be built times out while the build goes on, its calls fail in the meantime, and a later `POST /seed` joins the build and succeeds. It sends the seed by itself after a `403` only: a `422` for a seed that was evicted it returns as an error until its seed changes or it is restarted. Prefer 1.2.0 or later with this service.

A full-memory build takes about 15 to 30 seconds on an idle 4-core machine, depending on `-threads` (see `last_build_ms` in `GET /info`); a light-mode build takes about a second.

With `-seeds 2` or more, a pool can send the next seed with `POST /seed` before it is needed (in Monero the next RandomX seed is known 64 blocks, about two hours, before it takes effect), so the switch costs no wait: the current seed keeps being served while the next one builds. The default of 3 slots also keeps the previous seed for late shares.

### Build priority

On Linux, builds run at a lower CPU priority than hashing: the builder thread and the threads that initialize a dataset get a nice value 10 higher than the rest of the service (`-build-nice`, from 0 to 19; the result is at most 19). When hashing leaves CPU time free, a build uses it and takes as long as on an idle machine. When hashing keeps every CPU busy, the scheduler gives a build thread about a tenth of the CPU time of a hashing thread (nice 10 against nice 0), so hashes with the seeds already held keep their throughput and latency, and the build takes longer: at full hashing load several times longer, which for a full-memory build on a 4-core machine can be a few minutes.

That suits the ways a build happens in a pool:

* pre-warming the next seed, which is known about two hours ahead: nobody waits for that build;
* a seed that is not held, after a restart or at an epoch change without pre-warming: its hashes are answered `403` or `422` at once and cost almost no CPU, so the build gets the CPU that hashing gives up.

The case to watch is a seed still in use that was evicted while hashing with the other seeds keeps every CPU busy: its clients wait in `POST /seed` for the whole build, and go-xmr-lib gives up on a `POST /seed` after 2 minutes (1.1.0 after 10 seconds). Keep `-seeds` at 3 or more so that the seeds in use are not evicted, or lower `-build-nice`; `-build-nice 0` builds at the priority of hashing, as before this option. On other systems the option has no effect. The startup output shows the value in use (`Build nice: 10`).

Other programs count as well. A nice value works against every busy thread the scheduler keeps in the same group as the service, not only against the service's own hashing: that group is the service's control group where CPU control is on for it (a container, or a systemd unit with `CPUWeight=` set), otherwise its session where autogroups are on (`kernel.sched_autogroup_enabled`, the default in most distributions), otherwise the whole machine. A pool process or a monerod that keeps the CPUs busy at normal priority in that group slows a build exactly as hashing does, also while the service has nothing to hash, and after a restart that is the time during which every hash is answered `403`. On a 4-core machine with four busy loops of another program, a light-mode build took 7 seconds instead of 0.6 when they ran in the service's session, and 1 second when they ran in sessions of their own. A service started as its own systemd unit has a session of its own, so with autogroups on only its own hashing competes with its builds. Where the service shares its group with other busy programs, run it with `-build-nice 0`.

### Memory

Each slot holds a 256 MiB cache and, in full-memory mode, a 2080 MiB dataset: plan for about 2.3 GiB per slot plus a few MiB per hash worker. With the automatic flags (the default), if a slot's dataset cannot be allocated, the service falls back to light mode for all slots, releases the datasets it already allocated, and says so on standard error (`WARNING: full-memory mode is not available ...`), in its startup output (`Mode: LIGHT ...`) and in `GET /info` (`"mode": "light"`). Light mode works but every hash is several times slower. Flags given with `-flags` are used as given for every slot: if a slot's cache or dataset cannot be allocated with them, the service does not start and says which slot failed.

### Limits

* A request body may hold at most 20000 bytes (`413` otherwise) and must be sent with `Content-Length` or chunked (`411` otherwise); a request line at most 256 bytes (`414` otherwise), a header line at most 8 KiB, a request at most 100 header fields, and the request line and headers together at most 16 KiB (`431` otherwise). See [doc/API.md](doc/API.md) for the details.
* Every connection uses a file descriptor. When the service runs out of them it stops accepting for 100 ms at a time, logs it once, and keeps serving the connections it has. Raise the open file limit (for example `LimitNOFILE=65536` in a systemd unit) to at least the number of connections you expect plus a few dozen.

## Use cases

* Fast PoW verification for Node.js based pools
* Web-mining with explicit user consent (see below)
* Access to RandomX for clients who cannot link directly to librandomx

## Building

### Linux
Prerequisites: cmake, make, gcc
```
git clone --recursive https://github.com/Jagtech-Services/randomx-service
cd randomx-service
./build.sh
```

### Windows
Prerequisites: cmake, Visual Studio
```
git clone --recursive https://github.com/Jagtech-Services/randomx-service
cd randomx-service
build.cmd
```

## Usage

```
Usage: ./randomx-service [OPTIONS]
Supported options:
  -host <string>     Bind to a specific address (default: localhost)
  -port <number>     Bind to a specific port (default: 39093)
  -threads <number>  Use a specific number of threads (default: all CPU threads)
  -flags <number>    Use specific RandomX flags (default: auto)
  -seeds <number>    Number of concurrently-held seed/cache/dataset slots (default: 3)
  -algo <string>     Algorithm for requests that do not name one: rx/0 or rx/2 (default: rx/0)
  -build-nice <n>    Build seeds at a lower priority than hashing: nice +n, 0 to 19 (default: 10; Linux only)
  -origin <string>   Allow cross-origin requests from a specific web page
  -log               Log all HTTP requests to stdout
  -help              Display this message
```

The service keeps no state and handles no signals: `SIGTERM` or `SIGINT` ends it at once, also in the middle of a build. A signal that is ignored when the service starts stays ignored: a program a non-interactive shell starts in the background (`randomx-service &` in a script) inherits `SIGINT` ignored, so stop that one with `SIGTERM`. Requests in flight then end with a connection error, a waiting `POST /seed` included, and a restarted service holds no seed until one is sent (every hash is a `403` until then). Clients are expected to retry; go-xmr-lib sends the seed again after a `403`.

`-log` writes one line for each request: the client's address, the method and the path (percent-decoded) in double quotes, the status, the size of the response body and the `Referer` in double quotes. In the two quoted fields every byte outside printable ASCII, the double quote and the backslash are written as `\xHH`, so a request cannot add a line to the log or end a field early.

`-threads` is the number of hash workers (hashes computed at once) and of threads that initialize a dataset; it does not limit the number of connections. `-flags` takes the sum of the `randomx_flags` values from [randomx.h](RandomX/src/randomx.h) that describe memory and CPU features; they are used as given, without the fallbacks of the automatic flags (see Memory above). `RANDOMX_FLAG_V2` (128) is ignored there: the variant is chosen per request.

## Testing

```
cd build
ctest --output-on-failure
```

The tests start the real HTTP server in-process in cache-only (light) mode, so they need no dataset memory. They do not depend on how fast the machine is: they wait for what they can observe (a counter in `GET /info`, the state and queues of the server's sockets, which are in the test's own process, or a build or hash held by a test hook of `randomx::Service`; the hooks are not reachable over HTTP), and a wait gives up only after a safety net of a minute or more. Something that must happen at once must happen while a build or hash is still held, or before one of the service's 5-second deadlines, timed from before the request was sent. Each server listens on a port the kernel chose. The tests are:

* `algorithm_reference_vectors`: the RandomX v1 and v2 reference vectors for every way of selecting a variant;
* `reseed_deadlock_regression`: concurrent `/seed` requests for different new seeds;
* `reseed_keepalive`: a client hashing over one keep-alive connection is served without interruption while another seed is built;
* `many_connections`: 1024 concurrent keep-alive connections with 2 hash workers;
* `slot_builds`: what is served while a slot builds, `/seed` requests joining a build, a failed build, and least-recently-used eviction;
* `seed_being_built`: hashes for a seed that is being built are answered `403` or `422` at once and leave no connection behind, and a client that then sends the seed and retries gets its hash from a single build;
* `http_hardening`: malformed, ambiguous and oversized requests (chunk sizes, `Content-Length`, `Transfer-Encoding`, long request lines and headers, malformed request lines and header lines, bare CRs and LFs, content codings, bodies over 20000 bytes, empty inputs);
* `oversized_bodies`: a declared body over 20000 bytes is a `413` at once, and clients that keep sending one are cut off without the body being read;
* `status_lines`: every status the service sends has its own reason phrase (`411 Length Required`, `414 URI Too Long`, `431 Request Header Fields Too Large`, ...);
* `request_smuggling`: a `GET`, `HEAD`, `OPTIONS` or `DELETE` with a body is a `400` and closes the connection, so a request hidden in that body is never served;
* `fd_exhaustion`: running out of file descriptors;
* `light_fallback`: the fallback from full-memory to light mode with the automatic flags, and no fallback with explicit flags;
* `slow_clients`: clients that send their requests slowly, never finish them, or do not read their responses do not delay anyone else, and the connection of one that does not read is reset after 5 seconds;
* `build_nice`: a build runs at the nice value set with `-build-nice` (10 above the rest of the service by default, unchanged with 0), and no other thread's priority changes;
* `empty_seed`: the empty seed, also as the first seed, is hashed like any other (in light mode with the JIT compiler it used to get wrong hashes);
* `access_log`: the access log holds one well-formed line for each request, whatever its path and `Referer` hold;
* `seed_waiters`: the connections of clients that gave up on a waiting `POST /seed` are closed while the build still runs, and the clients that wait are answered from that one build;
* `abandoned_requests`: queued hashes of clients that went away are skipped, and clients still connected are answered, also when they closed their sending side together with their last request (pipelined or not).

CI also runs them under ThreadSanitizer, under AddressSanitizer with UndefinedBehaviorSanitizer, and in an optimized build with assertions enabled (the Release build compiles them out, RandomX's included). To do the same locally, configure a separate build directory, for example:

```
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_C_FLAGS=-fsanitize=thread -DCMAKE_CXX_FLAGS=-fsanitize=thread -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread
cmake --build build-tsan --parallel
ctest --test-dir build-tsan --output-on-failure -E algorithm_reference_vectors
```

(The reference vector suite runs interpreted virtual machines, which take minutes under ThreadSanitizer.) For assertions:

```
cmake -S . -B build-assert -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  "-DCMAKE_C_FLAGS_RELWITHDEBINFO=-O2 -g" "-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=-O2 -g"
cmake --build build-assert --parallel
ctest --test-dir build-assert --output-on-failure
```

## RandomX Service API

The service provides the following API methods:

* `GET /info`
* `POST /seed`
* `POST /hash`
* `POST /batch`

Refer to [doc/API.md](doc/API.md).

## Web-mining

To allow requests from the browser, use the `-origin` command line option. For example, to allow the site https://example.com to access the service, this command line option should be used:

```
./randomx-service -origin https://example.com
```

Web-mining demo/benchmark page: https://tevador.github.io/

### Notes
* using the `/batch` API, web-miners are able to reach similar performance as native miners
* HTTP requests to localhost from HTTPS websites are currently blocked by [Safari](https://bugs.webkit.org/show_bug.cgi?id=171934), but this behavior may change in the future (refer to the linked bugtracker).

## Donations

XMR:
```
845xHUh5GvfHwc2R8DVJCE7BT2sd4YEcmjG8GNSdmeNsP5DTEjXd1CNgxTcjHjiFuthRHAoVEJjM7GyKzQKLJtbd56xbh7V
```
