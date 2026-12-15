# RandomX Service

RandomX Service provides a simple HTTP API to calculate [RandomX](https://github.com/tevador/RandomX) proof of work (PoW).

This is a fork of [tevador/randomx-service](https://github.com/tevador/randomx-service) with two additions:

* **RandomX v2.** Both `rx/0` (RandomX v1) and `rx/2` (RandomX v2) are served by the same instance. A request picks the variant with the `RandomX-Algorithm` header; `-algo` sets the one used when the header is absent.
* **Several seeds at once.** The service keeps up to `-seeds` seeds initialized (3 by default) and a request picks one with the `RandomX-Seed` header, so verifying against the previous and the current seed no longer reinitializes the dataset each time. Each seed slot has its own cache and, in the default full-memory mode, its own 2080 MiB dataset: plan for about 2.3 GiB of memory per slot.

## Use cases

* Fast PoW verification for Node.js based pools
* Web-mining with explicit user consent (see below)
* Access to RandomX for clients who cannot link directly to librandomx

## Building

### Linux
Prerequisites: CMake 3.10 or newer, make, gcc
```
git clone --recursive https://github.com/Jagtech-Services/randomx-service
cd randomx-service
./build.sh
```

### Windows
Prerequisites: CMake 3.10 or newer, Visual Studio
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
  -origin <string>   Allow cross-origin requests from a specific web page
  -log               Log all HTTP requests to stdout
  -help              Display this message
```

`-flags` takes the sum of the `randomx_flags` values from [randomx.h](RandomX/src/randomx.h) that describe memory and CPU features. `RANDOMX_FLAG_V2` (128) is ignored there: the variant is chosen per request.

## Testing

```
cd build
ctest --output-on-failure
```

The tests start the real HTTP server in-process in cache-only mode, so they need no dataset memory. `algorithm_reference_vectors` checks the RandomX v1 and v2 reference vectors for every way of selecting a variant; `reseed_deadlock_regression` covers concurrent `/seed` requests.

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
