#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "client.hpp"
#include "config.hpp"
#include "message.hpp"

namespace {

struct Options {
    std::string host = "127.0.0.1";
    uint16_t port = aether::config::kDefaultPort;
    int conns = 4;
    long msgs = 200000;
    int size = 128;
    int pipeline = 1;
    std::string topic = "bench";
};

void usage() {
    std::cerr << "Usage: aether_bench [--host H] [--port P] [--conns N] [--msgs N]"
              << " [--size B] [--pipeline N] [--topic T]\n";
}

bool parse_args(int argc, char** argv, Options& opt) {
    int i = 1;
    while (i < argc) {
        std::string arg = argv[i];
        auto need = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for " << name << "\n";
                return nullptr;
            }
            return argv[i + 1];
        };
        if (arg == "--host") {
            const char* v = need("--host");
            if (!v) return false;
            opt.host = v;
            i += 2;
        } else if (arg == "--port") {
            const char* v = need("--port");
            if (!v) return false;
            try {
                int p = std::stoi(v);
                if (p < 1 || p > 65535) {
                    std::cerr << "Invalid port\n";
                    return false;
                }
                opt.port = static_cast<uint16_t>(p);
            } catch (const std::exception&) {
                std::cerr << "Invalid port\n";
                return false;
            }
            i += 2;
        } else if (arg == "--conns") {
            const char* v = need("--conns");
            if (!v) return false;
            try {
                opt.conns = std::stoi(v);
                if (opt.conns <= 0) {
                    std::cerr << "Invalid conns\n";
                    return false;
                }
            } catch (const std::exception&) {
                std::cerr << "Invalid conns\n";
                return false;
            }
            i += 2;
        } else if (arg == "--msgs") {
            const char* v = need("--msgs");
            if (!v) return false;
            try {
                opt.msgs = std::stol(v);
                if (opt.msgs <= 0) {
                    std::cerr << "Invalid msgs\n";
                    return false;
                }
            } catch (const std::exception&) {
                std::cerr << "Invalid msgs\n";
                return false;
            }
            i += 2;
        } else if (arg == "--size") {
            const char* v = need("--size");
            if (!v) return false;
            try {
                opt.size = std::stoi(v);
                if (opt.size <= 0) {
                    std::cerr << "Invalid size\n";
                    return false;
                }
            } catch (const std::exception&) {
                std::cerr << "Invalid size\n";
                return false;
            }
            i += 2;
        } else if (arg == "--pipeline") {
            const char* v = need("--pipeline");
            if (!v) return false;
            try {
                opt.pipeline = std::stoi(v);
                if (opt.pipeline <= 0) {
                    std::cerr << "Invalid pipeline\n";
                    return false;
                }
            } catch (const std::exception&) {
                std::cerr << "Invalid pipeline\n";
                return false;
            }
            i += 2;
        } else if (arg == "--topic") {
            const char* v = need("--topic");
            if (!v) return false;
            opt.topic = v;
            i += 2;
        } else {
            std::cerr << "Unknown arg: " << arg << "\n";
            return false;
        }
    }
    return true;
}

struct ThreadResult {
    std::vector<int64_t> latencies_us;
    long ok = 0;
    long busy = 0;
    long bad = 0;
    long no_resp = 0;
    bool connect_ok = false;
};

int64_t percentile_us(std::vector<int64_t>& sorted, double p) {
    if (sorted.empty()) return 0;
    size_t idx = static_cast<size_t>(p * static_cast<double>(sorted.size() - 1));
    return sorted[idx];
}

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    if (!parse_args(argc, argv, opt)) {
        usage();
        return EXIT_FAILURE;
    }

    if (opt.pipeline != 1) {
        std::cerr << "[WARN] pipeline > 1 not supported yet; using pipeline=1\n";
        opt.pipeline = 1;
    }

    if (opt.msgs < opt.conns) {
        std::cerr << "[ERROR] msgs (" << opt.msgs << ") < conns (" << opt.conns << ")\n";
        return EXIT_FAILURE;
    }

    const long per_thread = opt.msgs / opt.conns;
    const std::vector<uint8_t> payload(static_cast<size_t>(opt.size), static_cast<uint8_t>('x'));

    std::vector<ThreadResult> results(static_cast<size_t>(opt.conns));
    std::vector<std::thread> threads;
    threads.reserve(static_cast<size_t>(opt.conns));

    auto t_start = std::chrono::steady_clock::now();

    for (int c = 0; c < opt.conns; ++c) {
        threads.emplace_back([&, c]() {
            ThreadResult& r = results[static_cast<size_t>(c)];
            aether::AetherClient client;
            if (!client.connect(opt.host, opt.port)) {
                r.connect_ok = false;
                return;
            }
            r.connect_ok = true;
            r.latencies_us.reserve(static_cast<size_t>(per_thread));

            aether::Request req;
            req.cmd = aether::Command::kProduce;
            req.topic = opt.topic;
            req.body = payload;

            for (long i = 0; i < per_thread; ++i) {
                auto t0 = std::chrono::steady_clock::now();
                auto resp = client.call(req);
                auto t1 = std::chrono::steady_clock::now();
                int64_t us = std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
                r.latencies_us.push_back(us);
                if (!resp.has_value()) {
                    r.no_resp++;
                    continue;
                }
                switch (resp->status) {
                    case aether::StatusCode::kOk:
                        r.ok++;
                        break;
                    case aether::StatusCode::kBusy:
                        r.busy++;
                        break;
                    case aether::StatusCode::kBadRequest:
                    default:
                        r.bad++;
                        break;
                }
            }
            client.disconnect();
        });
    }

    for (auto& t : threads) {
        t.join();
    }

    auto t_end = std::chrono::steady_clock::now();
    double elapsed_s = std::chrono::duration<double>(t_end - t_start).count();

    long total_ok = 0, total_busy = 0, total_bad = 0, total_no_resp = 0;
    bool all_connected = true;
    std::vector<int64_t> all_latencies;
    all_latencies.reserve(static_cast<size_t>(opt.msgs));

    for (auto& r : results) {
        total_ok += r.ok;
        total_busy += r.busy;
        total_bad += r.bad;
        total_no_resp += r.no_resp;
        if (!r.connect_ok) all_connected = false;
        all_latencies.insert(all_latencies.end(), r.latencies_us.begin(), r.latencies_us.end());
    }

    if (!all_connected) {
        std::cerr << "[FAIL] Not all connections established\n";
        return EXIT_FAILURE;
    }

    std::sort(all_latencies.begin(), all_latencies.end());
    int64_t p50 = percentile_us(all_latencies, 0.50);
    int64_t p99 = percentile_us(all_latencies, 0.99);
    int64_t max_us = all_latencies.empty() ? 0 : all_latencies.back();

    double msg_per_s = elapsed_s > 0 ? static_cast<double>(total_ok) / elapsed_s : 0.0;
    double mb_per_s = msg_per_s * static_cast<double>(opt.size) / (1024.0 * 1024.0);

    std::cout << "[BENCH] conns=" << opt.conns << " msgs=" << opt.msgs << " size=" << opt.size
              << " pipeline=" << opt.pipeline << " topic=" << opt.topic << "\n";
    std::cout << "[BENCH] elapsed_s=" << elapsed_s << " ok=" << total_ok << " busy=" << total_busy
              << " bad=" << total_bad << " no_resp=" << total_no_resp << "\n";
    std::cout << "[BENCH] msg_per_s=" << msg_per_s << " MB_per_s=" << mb_per_s << "\n";
    std::cout << "[BENCH] latency_us p50=" << p50 << " p99=" << p99 << " max=" << max_us << "\n";

    return EXIT_SUCCESS;
}