# proxygen / proxygen-coro (HttpArena engine entries)

Two `type: engine` entries for [proxygen](https://github.com/facebook/proxygen),
Meta's C++ HTTP library:

| Entry           | Server API                                  | Protocols                 |
|-----------------|---------------------------------------------|---------------------------|
| `proxygen`      | `proxygen::HTTPServer` + HQServer (H3)       | HTTP/1.1, HTTP/2 (TLS), HTTP/3 (QUIC) |
| `proxygen-coro` | `proxygen::coro::HTTPServer`                 | HTTP/1.1, HTTP/2 (TLS + cleartext), HTTP/3 (QUIC) |

The classic entry serves H1/H2 with `proxygen::HTTPServer` and adds H3 via the
`HQServer` sample (`proxygen::proxygenhqserver`); both paths reuse the same
`BaselineHandler` (H3 wraps it in `RequestHandlerAdaptor`). The coro entry does
all protocols from one `proxygen::coro::HTTPServer` config.

Both share one Dockerfile and one set of sources (`src/`), selected at build
time with `--build-arg TARGET=classic|coro`. `proxygen-coro/build.sh` reuses this
directory as its build context (the `sark-h3 -> sark` pattern).

## Endpoints

Both implement the connection-level baseline contract:

- `GET|POST /baseline11`, `/baseline2` -> `text/plain` sum of integer query
  params, plus the integer body value for POST.
- `GET|POST /pipeline` -> `text/plain` `ok`.
- Any other method -> `405`.

## Ports

- `8080` HTTP/1.1
- `8082` HTTP/2 cleartext, prior-knowledge (coro only)
- `8443/tcp` HTTP/2 over TLS (both entries)
- `8443/udp` HTTP/3 over QUIC (both entries)

TLS cert/key are read from `/certs/server.crt` and `/certs/server.key` (mounted
by the runner).

## Tuning

Both servers apply the settings from `proxygen/lib/http/coro/benchmark`:

- **QUIC** (`maxNumPTOs=1000`, `maxCwndInMss=kLargeMaxCwndInMss`, GSO batching
  with `maxBatchSize=48`, `ContinuousMemory` data path,
  `writeConnectionDataPacketsLimit=48`) — set on the coro `QuicConfig` and on the
  classic `HQServerParams`.
- **HTTP/2** flow control raised from the 64 KB default to 1 MB stream / 10 MB
  connection, and `MAX_CONCURRENT_STREAMS` to 1024.

## Build notes

- The image builds proxygen + folly/fizz/wangle/mvfst from source via
  `getdeps.py` (~30-60 min, multi-GB). Pin `PROXYGEN_REF` in the Dockerfile to a
  specific commit/tag for reproducible rounds.
- The runtime `apt` package list and the copied `.so` set were modeled on
  `moxygen/docker/Dockerfile`; expect to adjust exact lib names once after the
  first full CI build.

## Local commands

```bash
./scripts/validate.sh proxygen
./scripts/validate.sh proxygen-coro
./scripts/benchmark.sh proxygen baseline
./scripts/benchmark.sh proxygen-coro baseline-h3
```
