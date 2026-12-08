#include <cstdint>
#include <exception>
#include <string>

#include "config.hpp"
#include "logger.hpp"
#include "tcp_server.hpp"

int main(int argc, char** argv) {
    uint16_t port = aether::config::kDefaultPort;

    if (argc > 1) {
        try {
            int parsed = std::stoi(argv[1]);
            if (parsed < 1 || parsed > 65535) {
                aether::Logger::log(aether::Logger::Level::Error,
                                    "Invalid port: " + std::string(argv[1]));
                return 1;
            }
            port = static_cast<uint16_t>(parsed);
        } catch (const std::exception&) {
            aether::Logger::log(aether::Logger::Level::Error,
                                "Invalid port: " + std::string(argv[1]));
            return 1;
        }
    }
    try {
        aether::TcpServer server(port);
        server.setup_signals();
        server.run();
    } catch (const std::exception& e) {
        aether::Logger::log(aether::Logger::Level::Error, e.what());
        return 1;
    }
    return 0;
}