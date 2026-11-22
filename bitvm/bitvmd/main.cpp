#include <sys/stat.h>
#include <unistd.h>
#include <charconv>
#include <iostream>
#include <system_error>
#include "bitvm/backend.hpp"
#include "server.hpp"

namespace
{
volatile std::sig_atomic_t stopping = 0;
void
stop (int) {
    stopping = 1;
}

int
run (int argc, char** argv) {
    bitvm::EngineConfig config;
    std::string         name, output;
    bool                cleanup = false, trace = false;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg   = argv[i];
        auto             value = [&] () -> std::string_view {
            if (++i >= argc) {
                throw std::invalid_argument ("missing value for " + std::string (arg));
            }
            return argv[i];
        };
        auto number = [&] (auto& dest) {
            auto s         = value();
            auto [end, ec] = std::from_chars (s.data(), s.data() + s.size(), dest);
            if (ec != std::errc{} || end != s.data() + s.size()) {
                throw std::invalid_argument ("invalid " + std::string (arg));
            }
        };
        if (arg == "--name") {
            name = value();
        } else if (arg == "--output") {
            output = value();
        } else if (arg == "--late-tolerance-ns") {
            number (config.late_tolerance_ns);
        } else if (arg == "--buffer-bytes") {
            number (config.buffer_bytes);
        } else if (arg == "--effect-bytes") {
            number (config.effect_bytes);
        } else if (arg == "--free-on-disconnect") {
            cleanup = true;
        } else if (arg == "--trace") {
            trace = true;
        } else if (arg == "--help") {
            std::cout << "bitvmd [--name NAME] [--output WAV] [--free-on-disconnect] [--trace] "
                         "[--late-tolerance-ns NS] [--buffer-bytes BYTES] [--effect-bytes BYTES]\n";
            return 0;
        } else {
            throw std::invalid_argument ("unknown option " + std::string (arg));
        }
    }
    auto path = bitvm::proto::socket_path (name);
    if (!path) {
        throw std::runtime_error (path.error().detail);
    }
    auto listener = bitvm::proto::listen (*path);
    if (!listener) {
        throw std::system_error (
            listener.error().sys_errno,
            std::generic_category(),
            listener.error().detail
        );
    }
    struct stat bound{};
    if (::lstat (path->c_str(), &bound) < 0) {
        throw std::system_error (errno, std::generic_category(), "stat listener");
    }
    struct Cleanup {
        const std::string& path;
        const struct stat& bound;
        ~Cleanup () {
            struct stat current{};
            if (::lstat (path.c_str(), &current) == 0 && current.st_dev == bound.st_dev &&
                current.st_ino == bound.st_ino) {
                ::unlink (path.c_str());
            }
        }
    } socket_cleanup{ *path, bound };
    bitvm::Engine                        engine (config);
    std::unique_ptr<bitvm::AudioBackend> backend;
    if (output.empty()) {
        auto device = bitvm::open_device_output (
            { config.sample_rate, config.out_channels, config.block_size }
        );
        if (!device) {
            throw std::runtime_error (device.error().message);
        }
        backend = std::move (*device);
    } else {
        backend = std::make_unique<bitvm::OfflineBackend> (config, output);
    }
    bitvm::Playback playback (engine, std::move (backend), !output.empty());
    bitvm::serve (*listener, engine, playback, cleanup, trace, stopping);
    playback.stop();
    if (playback.failed()) {
        throw std::runtime_error (playback.error());
    }
    return 0;
}
}  // namespace
int
main (int argc, char** argv) {
    std::signal (SIGINT, stop);
    std::signal (SIGTERM, stop);
    try {
        return run (argc, argv);
    } catch (const std::exception& e) {
        std::cerr << "bitvmd: " << e.what() << '\n';
        return 1;
    }
}
