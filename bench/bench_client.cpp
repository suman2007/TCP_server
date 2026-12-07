// Load generator for the echo server.
//
//   bench_client [--host H] [--port N] [--connections C] [--messages M]
//                [--size BYTES] [--mode echo|churn]
//
// echo:  C connections each send M messages and wait for every reply.
// churn: C threads each open a connection, send one message and close it, M times.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "tcp/socket.hpp"

using Clock = std::chrono::steady_clock;

static double micros_since(Clock::time_point start) {
    return std::chrono::duration<double, std::micro>(Clock::now() - start).count();
}

static double percentile(const std::vector<double>& sorted, double p) {
    if (sorted.empty()) return 0;
    std::size_t i = (std::size_t)(p / 100 * (sorted.size() - 1) + 0.5);
    return sorted[i];
}

// Sends msg, waits for the echo and checks it. Returns false on a bad reply.
static bool round_trip(tcp::Socket& s, const std::string& msg) {
    s.send_all(msg);
    std::string reply(msg.size(), '\0');
    return s.recv_exact(&reply[0], reply.size()) && reply == msg;
}

static void usage() {
    std::cerr << "usage: bench_client [--host H] [--port N] [--connections C] [--messages M]"
                 " [--size BYTES] [--mode echo|churn]\n";
    std::exit(2);
}

int main(int argc, char** argv) {
    std::string host = "127.0.0.1";
    std::string mode = "echo";
    int port = 9000;
    int connections = 16;
    int messages = 10000;
    int size = 64;

    for (int i = 1; i + 1 < argc; i += 2) {
        std::string arg = argv[i];
        std::string value = argv[i + 1];
        if (arg == "--host") host = value;
        else if (arg == "--port") port = std::stoi(value);
        else if (arg == "--connections") connections = std::stoi(value);
        else if (arg == "--messages") messages = std::stoi(value);
        else if (arg == "--size") size = std::stoi(value);
        else if (arg == "--mode") mode = value;
        else usage();
    }
    if (argc % 2 == 0 || (mode != "echo" && mode != "churn")) usage();
    if (connections < 1 || messages < 1 || size < 1) usage();
    bool churn = (mode == "churn");

    std::vector<std::vector<double>> latencies(connections);
    std::atomic<int> errors{0};
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};

    std::vector<std::thread> threads;
    for (int c = 0; c < connections; c++) {
        threads.emplace_back([&, c] {
            std::string msg(size, 'a' + c % 26);
            tcp::Socket conn;
            if (!churn) {
                try {
                    conn = tcp::Socket::connect(host, (std::uint16_t)port);
                } catch (const std::exception& e) {
                    std::cerr << "connect failed: " << e.what() << "\n";
                    errors++;
                }
            }

            // Wait so all threads start at the same moment.
            ready++;
            while (!go) std::this_thread::yield();
            if (!churn && !conn.valid()) return;

            for (int m = 0; m < messages; m++) {
                try {
                    auto start = Clock::now();
                    if (churn) {
                        tcp::Socket s = tcp::Socket::connect(host, (std::uint16_t)port);
                        if (!round_trip(s, msg)) {
                            errors++;
                            continue;
                        }
                    } else if (!round_trip(conn, msg)) {
                        errors++;
                        return;
                    }
                    latencies[c].push_back(micros_since(start));
                } catch (const std::exception&) {
                    errors++;
                    if (!churn) return;
                }
            }
        });
    }

    while (ready < connections) std::this_thread::yield();
    auto start = Clock::now();
    go = true;
    for (auto& t : threads) t.join();
    double seconds = micros_since(start) / 1e6;

    std::vector<double> all;
    for (auto& v : latencies) all.insert(all.end(), v.begin(), v.end());
    std::sort(all.begin(), all.end());
    double done = (double)all.size();

    std::printf("mode=%s connections=%d messages/conn=%d size=%dB\n", mode.c_str(), connections,
                messages, size);
    std::printf("completed=%zu errors=%d elapsed=%.1fs\n", all.size(), errors.load(), seconds);
    if (churn) {
        std::printf("throughput: %.1f connections/s\n", done / seconds);
    } else {
        double mib = done * size * 2 / (1024 * 1024) / seconds;
        std::printf("throughput: %.1f req/s, %.2f MiB/s (both directions)\n", done / seconds, mib);
    }
    std::printf("latency us: p50=%.1f p90=%.1f p99=%.1f p99.9=%.1f max=%.1f\n",
                percentile(all, 50), percentile(all, 90), percentile(all, 99),
                percentile(all, 99.9), all.empty() ? 0.0 : all.back());
    return errors == 0 ? 0 : 1;
}
