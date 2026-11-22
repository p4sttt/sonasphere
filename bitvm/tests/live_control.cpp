#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <thread>

#include "bitvm/engine.hpp"

namespace
{
namespace proto = bitvm::proto;

TEST (LiveControl, FenceCoversOnlyEarlierImmediateBundlesOfOneClient) {
    bitvm::Engine        engine;
    const auto           initial = engine.sync_fence (1);
    std::array<float, 2> sample{};
    engine.process (sample, 1);
    ASSERT_TRUE (engine.submit (1, 8, { 1000000000, { proto::GroupNew{ 0x01000001 } } }));
    EXPECT_TRUE (engine.sync_ready (engine.sync_fence (1)));

    ASSERT_TRUE (engine.submit (1, 90, { 0, { proto::GroupNew{ 0x01000002 } } }));
    const auto first = engine.sync_fence (1);
    EXPECT_FALSE (engine.sync_ready (first));
    EXPECT_TRUE (engine.sync_ready (initial));
    EXPECT_TRUE (engine.sync_ready (engine.sync_fence (2)));

    std::array<float, 128> block{};
    engine.process (block, 64);
    // a repeated seq is legal and does not identify a fence.
    ASSERT_TRUE (engine.submit (1, 90, { 0, { proto::GroupNew{ 0x01000002 } } }));
    const auto second = engine.sync_fence (1);
    ASSERT_TRUE (engine.submit (2, 1, { 0, { proto::GroupNew{ 0x02000001 } } }));
    EXPECT_TRUE (engine.sync_ready (first));
    EXPECT_FALSE (engine.sync_ready (second));
    engine.process (block, 64);
    EXPECT_TRUE (engine.sync_ready (second));
    EXPECT_TRUE (engine.sync_ready (engine.sync_fence (2)));
    EXPECT_EQ (engine.status().rt_queue_used, 1U);
    bitvm::Notification event;
    ASSERT_TRUE (engine.pop_notification (event));
    EXPECT_EQ (event.code, proto::ErrorCode::exists);
}

TEST (LiveControl, ResetCompletesCancelledWorkAndRefreshesStatus) {
    bitvm::Engine engine;
    ASSERT_TRUE (engine.submit (1, 1, { 0, { proto::GroupNew{ 0x01000001 } } }));
    std::array<float, 2> sample{};
    engine.process (sample, 1);
    ASSERT_EQ (engine.status().groups, 2U);
    ASSERT_TRUE (engine.submit (1, 2, { 0, { proto::GroupNew{ 0x01000002 } } }));
    const auto fence = engine.sync_fence (1);
    ASSERT_FALSE (engine.sync_ready (fence));
    ASSERT_TRUE (engine.call (1, proto::ClientReset{}));
    EXPECT_EQ (engine.status().groups, 1U);
    EXPECT_TRUE (engine.sync_ready (fence));
}

TEST (LiveControl, StatusCountersDescribeOneCompletedCallback) {
    bitvm::EngineConfig config;
    config.sample_rate    = 1000;
    config.queue_capacity = 512;
    bitvm::Engine engine (config);
    for (unsigned i = 1; i <= config.queue_capacity; ++i) {
        ASSERT_TRUE (engine.submit (1, i, { i * 1000000LL, { proto::NodeRun{ 123, true } } }));
    }
    std::atomic<bool> done = false;
    std::thread       audio ([&] {
        std::array<float, 2> sample{};
        for (unsigned i = 0; i <= config.queue_capacity; ++i) {
            engine.process (sample, 1);
            std::this_thread::yield();
        }
        done = true;
    });
    std::int64_t      last = 0;
    do {
        const auto status = engine.call (1, proto::Status{});
        EXPECT_TRUE (status);
        if (!status) {
            break;
        }
        const auto& counters = std::get<proto::StatusInfo> (*status);
        EXPECT_GE (counters.now_ns, last);
        last             = counters.now_ns;
        const auto frame = static_cast<std::uint64_t> (last / 1000000);
        EXPECT_EQ (counters.skipped, frame == 0 ? 0 : frame - 1);
        EXPECT_GE (engine.frame(), frame);
    } while (!done.load());
    audio.join();
    EXPECT_EQ (engine.frame(), 513U);
    EXPECT_EQ (engine.status().skipped, 512U);
}

}  // namespace
