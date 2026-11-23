#include "../src/midi_clock.hpp"
#include <gtest/gtest.h>
#include <chrono>
#include <thread>

namespace
{
using namespace sona;
using namespace sona::lang;
using namespace std::chrono_literals;

TEST (MidiClock, FractionalPulseSurvivesTempoChangeAndSilentRemainder) {
    auto parsed = parse (
        { "clock.sona",
          "a = clip { parallel = [[-]], tempo = 120_bpm, duration = 10_ms }\n"
          "b = clip { parallel = [a], tempo = 60_bpm, duration = 1_s }\n"
          "play b" }
    );
    ASSERT_TRUE (parsed.errors.empty());
    auto e = evaluate (parsed.statements);
    ASSERT_TRUE (e.errors.empty());
    auto& grid = e.composition->pulses;
    EXPECT_EQ (grid.time_at (0), 0);
    EXPECT_NEAR (grid.position_at (10000000), 0.48, 1e-12);
    EXPECT_EQ (grid.time_at (1), 31666667);
    EXPECT_EQ (grid.time_at (2), 73333334);
}

struct DelayedOutput final : MidiOutput {
    std::vector<MidiMessage>& bytes;
    explicit DelayedOutput (std::vector<MidiMessage>& messages) : bytes (messages) {}
    Result<void>
    send (MidiMessage message) override {
        bytes.push_back (message);
        if (bytes.size() == 2)
            std::this_thread::sleep_for (32ms);
        return {};
    }
};
TEST (MidiClock, ShortStallPreservesCountAndFractionalHandover) {
    std::vector<MidiMessage> bytes;
    {
        MidiClock sender (std::make_unique<DelayedOutput> (bytes));
        auto      first         = std::make_shared<Composition>();
        first->pulses.segments  = { { 0, 0, 0.010L } };
        auto second             = std::make_shared<Composition>();
        second->pulses.segments = { { 0, 0, 0.020L } };
        second->musical_end     = 105000000;
        auto at                 = monotonic_ns() + 20000000;
        sender.publish (at, first);
        std::this_thread::sleep_for (80ms);
        sender.publish (at + 115000000, second);
        std::this_thread::sleep_for (230ms);
        EXPECT_FALSE (sender.take_error());
    }
    // 0..11 on the first grid, then 12..16. no additional pulse at 11.5.
    std::vector<MidiMessage> expected (17, MidiMessage::clock);
    expected.insert (expected.begin(), MidiMessage::start);
    expected.push_back (MidiMessage::stop);
    EXPECT_EQ (bytes, expected);
}
}  // namespace
