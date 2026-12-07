## RandomX Service API

### GET /info

Returns information about the service instance, in JSON format:
* service version
* `algorithm`: the RandomX variant used for requests that don't name one with the `RandomX-Algorithm` header (`rx/0` unless the service was started with `-algo rx/2`)
* `algorithms`: every variant a request may select (`rx/0` is RandomX v1, `rx/2` is RandomX v2)
* `threads`: the maximum number of parallel requests the service can support
* `seed`: the most recently activated RandomX seed (in hex format), or `null` if there is none
* `seeds`: every seed currently held in a seed slot, most recently used first
* `seed_slots`: the number of seeds the service can hold at once (`-seeds`)
* `hashes`: the total number of hashes the service has calculated

#### Example

```
curl http://localhost:39093/info
```
```json
{
	"randomx_service": "v1.1.0",
	"algorithm": "rx/0",
	"algorithms": ["rx/0", "rx/2"],
	"threads": 2,
	"seed": "74657374206b657920303030",
	"seeds": ["74657374206b657920303030"],
	"seed_slots": 3,
	"hashes": 1
}
```

### POST /seed

Makes the provided seed value available for hashing. The seed is extracted from the request body based on the `Content-Type` header.

The service holds up to `-seeds` seeds at once (3 by default), each in its own slot with its own cache and dataset. If the seed is already held, the request only marks it as the most recently used one and returns immediately. Otherwise the cache and dataset of an empty slot, or of the least recently used one, are initialized with the new seed; the seed that slot held before is no longer available.

Initializing a slot is exclusive - it will block until all preceding requests have completed and all subsequent requests to the service will be paused until the reseeding process is complete. This ensures that all hashes are always calculated with a well-defined seed value.

A seed serves both RandomX variants: the cache and dataset do not depend on the algorithm.

#### Headers

##### Content-Type: `application/x.randomx+bin`
* the POST body is interpreted as a binary literal

##### Content-Type: `application/x.randomx+hex`
* the POST body is interpreted as a base16 (hex) encoded value

#### Responses
##### 204 No Content
* the request was successful; the seed is held in a slot, and hashes requested without a `RandomX-Seed` header will be calculated with it

##### 400 Bad Request
* the request body is malformed

##### 413 Payload Too Large
* the provided seed value is larger than 60 bytes

##### 415 Unsupported Media Type
* the `Content-Type` header is missing or has an unsupported value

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
* it is recommended to provide this header to avoid invalid hashes caused by reseeding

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
* the RandomX cache and dataset have not been initialized (the `/seed` method must be called first)

##### 413 Payload Too Large
* the POST body is larger than 20000 bytes

##### 415 Unsupported Media Type
* the `Content-Type` header is missing or has an unsupported value

##### 422 Unprocessable Entity
* the `RandomX-Seed` header was provided and the service does not currently hold that seed; send it with `POST /seed` and retry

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
* it is recommended to provide this header to avoid invalid hashes caused by reseeding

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
* the RandomX cache and dataset have not been initialized (the `/seed` method must be called first)

##### 413 Payload Too Large
* the POST body is larger than 20000 bytes or the batch contains more than 256 inputs

##### 415 Unsupported Media Type
* the `Content-Type` header is missing or has an unsupported value

##### 422 Unprocessable Entity
* the `RandomX-Seed` header was provided and the service does not currently hold that seed; send it with `POST /seed` and retry

#### Example

```
curl -X POST http://localhost:39093/batch -H "Content-Type: application/x.randomx.batch+hex" -d "74657374203031 74657374203032 74657374203033 74657374203034"
```
```
59fd4ca6eec3c2e60f67cd7605568c2da650b5e2beea5c563a7d0383b42e26b1 3a630fc27de8badc347aac4400fcfb261b1b0e0e75b393f50b1d5dc2603d5bef 600062e17f1b5aa6a907a94b9f787f465ab8ad142fb08261fc6ea12befa1bb97 aacdfc478af56ce1574db920ff48b88c0ab531b6090ffb44ac03bccb4f0d0fa8
```