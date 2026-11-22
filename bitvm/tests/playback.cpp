#include <gtest/gtest.h>

#include "../bitvmd/server.hpp"
#include "bitvm/proto/catalog.hpp"
#include "bitvm/proto/codec.hpp"

#include <sys/socket.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <thread>

namespace
{
using namespace std::chrono_literals;
namespace p = bitvm::proto;

class TestOutput final : public bitvm::AudioBackend {
public:
    std::atomic<std::uint64_t> xruns = 0;
    std::atomic<bool>          fail = false, drained = false;
    bitvm::OutputTiming
    timing () noexcept override {
        return { 10000000, xruns.load() };
    }
    std::expected<void, bitvm::BackendError>
    write (std::span<const float>) override {
        if (fail.load()) {
            return std::unexpected (bitvm::BackendError{ "device disconnected" });
        }
        return {};
    }
    std::expected<void, bitvm::BackendError>
    finish () override {
        drained = true;
        return {};
    }
};

TEST (Playback, ReportsDeviceLossAndDeliversXrunsToSubscribers) {
    char dir[] = "/tmp/bitvm-playback-XXXXXX";
    ASSERT_NE (mkdtemp (dir), nullptr);
    struct Cleanup {
        char* dir;
        ~Cleanup () {
            std::filesystem::remove_all (dir);
        }
    } cleanup{ dir };
    const auto path     = std::string (dir) + "/s.sock";
    auto       listener = p::listen (path);
    ASSERT_TRUE (listener);
    bitvm::Engine   engine;
    auto            backend = std::make_unique<TestOutput>();
    auto&           device  = *backend;
    bitvm::Playback playback (engine, std::move (backend), false);
    std::jthread    server ([&] {
        volatile std::sig_atomic_t stopping = 0;
        bitvm::serve (*listener, engine, playback, false, false, stopping);
    });
    struct FailOnExit {
        TestOutput& output;
        ~FailOnExit () {
            output.fail = true;
        }
    } finish{ device };
    auto fd = p::connect (path);
    ASSERT_TRUE (fd);
    timeval timeout{ 3, 0 };
    ASSERT_EQ (setsockopt (fd->get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof (timeout)), 0);
    p::MessageReader       reader;
    std::vector<std::byte> bytes;
    auto                   send = [&] (const p::Message& m) {
        return p::send_message (fd->get(), p::encode (m).value());
    };
    ASSERT_TRUE (send (
        { 1,
          p::Hello{ p::kVersionMajor,
                    p::kVersionMinor,
                    p::catalog_hash(),
                    0,
                    p::kEventXrun,
                    "test" } }
    ));
    ASSERT_TRUE (reader.receive (fd->get(), bytes));
    EXPECT_TRUE (std::holds_alternative<p::Welcome> (p::decode (bytes)->body));
    device.xruns = 3;
    ASSERT_TRUE (reader.receive (fd->get(), bytes));
    EXPECT_EQ (std::get<p::Xrun> (std::get<p::Event> (p::decode (bytes)->body).data).count, 3U);
    ASSERT_TRUE (send ({ 2, p::Call{ p::Status{} } }));
    ASSERT_TRUE (reader.receive (fd->get(), bytes));
    auto reply = std::get<p::Reply> (p::decode (bytes)->body);
    EXPECT_EQ (std::get<p::StatusInfo> (std::get<p::CallResult> (reply.outcome)).xruns, 3U);
    device.fail = true;
    server.join();
    playback.stop();
    ASSERT_TRUE (playback.failed());
    EXPECT_TRUE (device.drained.load());
    EXPECT_EQ (playback.error(), "device disconnected");
}
}  // namespace
