# TCP_server

A small multithreaded TCP server library in C++20, with an echo server, a load
generator and a GoogleTest suite. Runs on Windows (Winsock) and POSIX
(Linux/macOS) from the same source.

```cpp
#include "tcp/tcp_server.hpp"

tcp::ServerConfig cfg;
cfg.port = 9000;
cfg.worker_threads = 8;

tcp::TcpServer server(cfg, [](tcp::Socket& conn) {
    char buf[4096];
    for (std::size_t n; (n = conn.recv_some(buf, sizeof buf)) > 0;)
        conn.send_all(buf, n);           // echo
});
server.start();   // returns immediately; serving happens on background threads
// ...
server.stop();    // graceful: wakes blocked connections, joins all threads
```

## Design

```
            accept (poll 50 ms)          try_post()           one worker per
 clients ──► acceptor thread ──► bounded task queue ──► connection, for its
                   │              (max_pending)          whole lifetime
                   └─ queue full → close + rejected()++
```

- **`tcp::Socket`**: a move-only RAII wrapper over the OS socket. It throws
  `std::system_error` with the OS error code. `send_all` and `recv_exact` loop
  over partial I/O. `TCP_NODELAY` is on for every connection.
- **`tcp::ThreadPool`**: fixed workers and a FIFO queue that can be bounded.
  `try_post` never throws and returns `false` when the queue is full, which is
  how the server applies backpressure. `submit` returns a `std::future` that
  carries any exception the task throws. `shutdown` finishes queued tasks and
  then joins the workers.
- **`tcp::TcpServer`**:
  - One acceptor thread hands each connection to the pool. A worker owns that
    connection until the handler returns.
  - If more than `max_pending` connections are already waiting for a worker,
    new connections are closed at once instead of queuing without limit.
  - An exception from a handler closes only that connection.
  - `stop()` stops accepting and wakes every handler blocked in `recv()`, so
    it never waits on idle clients. POSIX does this with `shutdown()`; Windows
    also needs `CancelIoEx`. It then drains the queue and joins all threads.

**Trade-off.** This is the blocking *thread-per-active-connection* model with a
cap on threads. It is simple, and its latency is good for tens to a few hundred
concurrent connections. Each connection holds a worker for as long as it
stays open, though. With more persistent connections than `worker_threads`,
the extra ones wait in the queue until a worker frees up. For thousands of
mostly idle connections, use an event loop instead (epoll, kqueue or IOCP).

## Build and test

You need CMake 3.20 or newer and a C++20 compiler (GCC 11+, Clang 14+ or
MSVC 2022). CMake uses an installed GoogleTest if it finds one; otherwise it
downloads v1.15.2.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

On Windows with MSYS2 UCRT64:
`pacman -S mingw-w64-ucrt-x86_64-{cmake,ninja,gtest}`.

There are 30 tests: 10 for `ThreadPool`, 13 for `TcpServer` and 7 for
logging. They cover:

- echo round trips, a 4 MiB payload, and 32 concurrent clients × 200 messages
- proof that handlers really run in parallel (each one blocks until all N are
  running at the same time)
- the bounded queue rejecting connections, and the queued connection being
  served once a worker frees up
- `stop()` returning quickly while clients are connected but idle
- bind failure, double start, and an exception in a handler
- log level filtering, line format, whole lines under concurrent writers, and
  the server logging each lifecycle event (start, accept, reject, error,
  close, stop)

The tests use ephemeral ports and receive timeouts, so a bug fails a test
instead of hanging the run. The suite passed 30 shuffled repeats in a row
(`--gtest_repeat=30 --gtest_shuffle`). Logging is off during tests. To watch
the server's flow while they run, set `TCP_LOG_LEVEL=debug`.

## Logging

`tcp::Logger` ([logger.hpp](include/tcp/logger.hpp)) is a small, thread-safe,
process-wide logger. Every line carries a timestamp, the level, a short thread
id and, on worker threads, the connection id. To follow one connection, filter
on its id (`grep 'conn#2 '`):

```
20:23:19.667 INFO  [t1] server started on 127.0.0.1:49159 (workers=1, max_pending=1)
20:23:19.668 INFO  [t7] conn#1 accepted from 127.0.0.1:49161
20:23:19.668 DEBUG [t8] conn#1 picked up by worker after 44 us in queue
20:23:19.669 INFO  [t7] conn#2 accepted from 127.0.0.1:49162
20:23:19.681 WARN  [t7] conn#3 from 127.0.0.1:49163 rejected: 1 connections already waiting
20:23:19.695 INFO  [t8] conn#1 closed (peer closed) after 26 ms
20:23:19.695 DEBUG [t8] conn#2 picked up by worker after 26071 us in queue
20:23:19.697 INFO  [t8] conn#2 closed (server shutdown) after 1 ms
20:23:19.741 INFO  [t1] server stopped (accepted=3, rejected=1)
```

(The date is trimmed here. Real lines start with `2026-12-07`. `t7` is the
acceptor thread, `t8` the single worker.)

| Level | What is logged |
|---|---|
| `error` | Nothing yet. This level is reserved for faults that stop the server. |
| `warn` | Connections rejected because the queue is full, handler exceptions (with the message), and accept failures |
| `info` (default) | Server start and stop with totals, plus one line when each connection is accepted and one when it closes, with the reason (`peer closed` / `server shutdown`) and how long it lasted |
| `debug` | How long each connection waited in the queue, and bytes echoed per connection |

Set the level with `echo_server --log-level debug|info|warn|error|off`, or
call `tcp::Logger::set_level()` in code. To send logs somewhere other than
stderr, such as a file or your own framework, call `tcp::Logger::set_sink(fn)`.

You can use the same logging in your own handlers:
`TCP_LOG(Info, "user " << name << " logged in")`. Any line logged from a
handler is tagged with its connection automatically. When a level is
disabled, the message is never built, so a disabled log line costs one
atomic load.

## Run

```sh
./build/echo_server --port 9000 --threads 12          # Ctrl+C to stop
./build/echo_server --port 9000 --log-level debug     # watch the full flow
./build/bench_client --port 9000 --connections 12 --messages 20000 --size 64
./build/bench_client --port 9000 --mode churn --connections 8 --messages 500
```

`bench_client` has two modes:

- **echo**: each connection sends `size` bytes, waits for the full echo, and
  repeats with no pause. Payloads are checked byte for byte.
- **churn**: each request is connect, one round trip, close.

## Performance

**Setup.** Intel Core i5-1235U laptop (10 cores / 12 threads, 16 GB),
Windows 11, GCC 16.1 (MSYS2 UCRT64), `-O3` Release build.

- The server and client ran as separate processes on the same machine, over
  loopback, so they compete for the same 12 CPU threads.
- Each row shows the median of 3 runs, with the min–max range in brackets.
  Latency is the full round-trip time seen by the client.
- Every run finished with 0 errors and every payload checked out.

| Scenario | Server threads | Throughput (median [range]) | p50 RTT | p99 RTT |
|---|---:|---|---:|---:|
| 1 connection, 64 B | 12 | 33.2 k req/s [23.7 – 41.7 k] | 24 µs | 114 µs |
| 12 connections, 64 B | 12 | 165 k req/s [146 – 191 k] | 50 µs | 170 µs |
| 64 connections, 64 B | 64 | 179 k req/s [171 – 198 k] | 52 µs | 9.1 ms ¹ |
| 12 connections, 16 KiB | 12 | 130 k req/s, **4.0 GB/s** ² [3.9 – 4.8] | 64 µs | 282 µs |
| Connection churn (8 clients) | 12 | 5.2 k conn/s [4.0 – 10.6 k] | 1.45 ms | 3.0 ms |

¹ This run uses 64 server threads and 64 client threads on 12 hardware
threads. Throughput holds up, but tail latency becomes scheduler noise: p99
was 0.15 ms, 9.1 ms and 12.2 ms across the three runs.
² Counts bytes in both directions.

**What the numbers say**

- One connection is limited by round-trip time (about 24 µs on loopback), not
  by the server. Adding connections up to the core count raises throughput
  about 5×.
- Going past the core count adds little throughput and hurts tail latency,
  which is the expected cost of blocking I/O with one thread per connection.
- Bulk transfer reaches about 4 GB/s through the 16 KiB echo buffer.
- The churn rate is limited by Windows TCP connection setup and teardown, and
  by TIME_WAIT building up across runs, which is why it fell from run 1 to
  run 3.
- The laptop's turbo and power management cause about ±20% variance between
  runs. Treat the numbers as rough sizes, not exact figures, and expect higher
  numbers on Linux or with client and server on separate machines.

To reproduce, start `echo_server --threads N` and run `bench_client` with the
settings in each row above (`--messages` was 50000, 20000, 5000, 20000 and
500 respectively).

**Cost of logging.** The table above was measured before logging existed.
Measured after it was added:

- **Persistent connections:** no measurable cost at the default `info` level,
  because nothing is logged per message. With 12 connections: 140–190k req/s
  with logging at `info`, 156–183k with it `off`.
- **Connection churn:** `info` writes two lines per connection, which costs
  roughly 10–40%. Alternating runs gave 11.6k → 6.8k and 5.3k → 4.7k
  connections/s (`off` → `info`).

For connection-heavy benchmarks, use `--log-level warn`.

**Windows port exhaustion.** Back-to-back churn runs leave closed client ports
in TIME_WAIT for about 2 minutes. After roughly 16k connections, Windows runs
out of client ports and `connect` starts failing. If `bench_client` reports
errors, check `netstat -an | grep -c TIME_WAIT` and wait for it to drop.

## Layout

```
include/tcp/   socket.hpp, thread_pool.hpp, tcp_server.hpp, logger.hpp   public API
src/           implementations
apps/          echo_server.cpp
bench/         bench_client.cpp
tests/         thread_pool_test.cpp, tcp_server_test.cpp, logger_test.cpp   (GoogleTest)
```
