#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "client.hpp"
#include "config.hpp"
#include "message.hpp"

namespace {

uint16_t parse_port(const std::string& s, bool& ok) {
    try {
        int v = std::stoi(s);
        if (v < 1 || v > 65535) {
            ok = false;
            return 0;
        }
        ok = true;
        return static_cast<uint16_t>(v);
    } catch (const std::exception&) {
        ok = false;
        return 0;
    }
}

void usage() {
    std::cerr << "Usage: aether_cli [--host H] [--port P] <command> [args]\n"
              << "Commands:\n"
              << "  ping\n"
              << "  produce <topic> <msg>\n"
              << "  fetch <topic> <group> [max]\n"
              << "  commit <topic> <group> <offset>\n";
}

}  // namespace

namespace aether {

std::vector<uint8_t> make_fetch_body(const std::string& group, uint32_t max_msgs) {
    std::vector<uint8_t> body;
    append_u16_be(body, static_cast<uint16_t>(group.size()));
    append_bytes(body, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(group.data()),
                                                group.size()));
    append_u32_be(body, max_msgs);
    return body;
}

std::vector<uint8_t> make_commit_body(const std::string& group, uint64_t offset) {
    std::vector<uint8_t> body;
    append_u16_be(body, static_cast<uint16_t>(group.size()));
    append_bytes(body, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(group.data()),
                                                group.size()));
    append_u64_be(body, offset);
    return body;
}
}  // namespace aether

int main(int argc, char* argv[]) {
    std::string host = "127.0.0.1";
    uint16_t port = aether::config::kDefaultPort;
    int i = 1;

    while (i < argc) {
        std::string arg = argv[i];
        if (arg == "--host" && i + 1 < argc) {
            host = argv[i + 1];
            i += 2;
        } else if (arg == "--port" && i + 1 < argc) {
            bool ok = false;
            port = parse_port(argv[i + 1], ok);
            if (!ok) {
                std::cerr << "Invalid port\n";
                return EXIT_FAILURE;
            }
            i += 2;
        } else {
            break;
        }
    }

    if (i >= argc) {
        usage();
        return EXIT_FAILURE;
    }

    std::string cmd = argv[i++];
    aether::Request req;

    if (cmd == "ping") {
        req.cmd = aether::Command::kPing;
    } else if (cmd == "produce") {
        if (i + 1 >= argc) {
            usage();
            return EXIT_FAILURE;
        }
        req.cmd = aether::Command::kProduce;
        req.topic = argv[i++];
        std::string msg = argv[i++];
        req.body = std::vector<uint8_t>(msg.begin(), msg.end());
    } else if (cmd == "fetch") {
        if (i + 1 >= argc) {
            usage();
            return EXIT_FAILURE;
        }
        req.cmd = aether::Command::kFetch;
        req.topic = argv[i++];
        std::string group = argv[i++];
        uint32_t max_msgs = 10;
        if (i < argc) {
            try {
                max_msgs = static_cast<uint32_t>(std::stoul(argv[i++]));
            } catch (const std::exception&) {
                std::cerr << "Invalid max\n";
                return EXIT_FAILURE;
            }
        }
        req.body = aether::make_fetch_body(group, max_msgs);
    } else if (cmd == "commit") {
        if (i + 2 >= argc) {
            usage();
            return EXIT_FAILURE;
        }
        req.cmd = aether::Command::kCommit;
        req.topic = argv[i++];
        std::string group = argv[i++];
        uint64_t offset = 0;
        try {
            offset = static_cast<uint64_t>(std::stoull(argv[i++]));
        } catch (const std::exception&) {
            std::cerr << "Invalid offset\n";
            return EXIT_FAILURE;
        }
        req.body = aether::make_commit_body(group, offset);
    } else {
        usage();
        return EXIT_FAILURE;
    }

    aether::AetherClient client;
    if (!client.connect(host, port)) {
        std::cerr << "Connect failed to " << host << ":" << port << "\n";
        return EXIT_FAILURE;
    }

    auto resp = client.call(req);
    if (!resp.has_value()) {
        std::cerr << "No response\n";
        return EXIT_FAILURE;
    }

    if (resp->status != aether::StatusCode::kOk) {
        std::cerr << "Status: " << static_cast<int>(resp->status) << "\n";
        return EXIT_FAILURE;
    }

    if (cmd == "fetch") {
        aether::BodyReader reader(resp->body);
        uint64_t first_offset = 0;
        uint32_t count = 0;
        if (!reader.read_u64(first_offset) || !reader.read_u32(count)) {
            std::cerr << "Malformed fetch response\n";
            return EXIT_FAILURE;
        }
        for (uint32_t k = 0; k < count; ++k) {
            uint32_t msg_len = 0;
            if (!reader.read_u32(msg_len)) {
                std::cerr << "Malformed fetch response\n";
                return EXIT_FAILURE;
            }
            std::span<const uint8_t> msg_bytes;
            if (!reader.read_bytes(msg_len, msg_bytes)) {
                std::cerr << "Malformed fetch response\n";
                return EXIT_FAILURE;
            }
            std::string s(reinterpret_cast<const char*>(msg_bytes.data()), msg_bytes.size());
            std::cout << s << "\n";
        }
    } else {
        std::cout << "OK\n";
    }

    return EXIT_SUCCESS;
}