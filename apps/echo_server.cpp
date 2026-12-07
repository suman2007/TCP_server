// Echo server. Runs until Ctrl+C.
//
//   echo_server [--bind ADDR] [--port N] [--threads N] [--max-pending N]
//               [--log-level debug|info|warn|error|off]

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

#include "tcp/logger.hpp"
#include "tcp/tcp_server.hpp"

static std::atomic<bool> g_stop{false};

static void on_signal(int) {
    g_stop = true;
}

static void usage() {
    std::cerr << "usage: echo_server [--bind ADDR] [--port N] [--threads N] [--max-pending N]"
                 " [--log-level debug|info|warn|error|off]\n";
    std::exit(2);
}

int main(int argc, char** argv) {
    tcp::ServerConfig cfg;
    cfg.port = 9000;

    for (int i = 1; i + 1 < argc; i += 2) {
        std::string arg = argv[i];
        std::string value = argv[i + 1];
        if (arg == "--bind") {
            cfg.bind_address = value;
        } else if (arg == "--port") {
            cfg.port = (std::uint16_t)std::stoi(value);
        } else if (arg == "--threads") {
            cfg.worker_threads = std::stoul(value);
        } else if (arg == "--max-pending") {
            cfg.max_pending = std::stoul(value);
        } else if (arg == "--log-level") {
            auto level = tcp::parse_log_level(value);
            if (!level) usage();
            tcp::Logger::set_level(*level);
        } else {
            usage();
        }
    }
    if (argc % 2 == 0) usage();  // an option without a value

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    try {
        tcp::TcpServer server(cfg, tcp::echo_handler());
        server.start();
        std::cout << "echo_server listening on " << cfg.bind_address << ":" << server.port()
                  << " with " << server.worker_threads() << " worker threads" << std::endl;

        while (!g_stop) std::this_thread::sleep_for(std::chrono::milliseconds(100));

        std::cout << "shutting down..." << std::endl;
        server.stop();
        std::cout << "accepted=" << server.accepted() << " rejected=" << server.rejected()
                  << std::endl;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
