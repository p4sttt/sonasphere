#include <gtest/gtest.h>
#include <thread>
#include "sona/calendar.hpp"
#include "sona/graph.hpp"

namespace
{
using namespace sona;
std::shared_ptr<const Pattern>
notes (std::size_t def) {
    return std::make_shared<Pattern> ([def] (Window w) {
        std::vector<TimedEvent> result;
        for (auto t = w.begin; t < w.end; ++t) {
            result.push_back ({ t, Trigger{ def, {}, {} } });
        }
        return result;
    });
}
TEST (MusicalClock, AdjacentWindowsAndNextAvailableBarAcrossTempoChange) {
    // three ticks per beat, including fractional nanoseconds.
    auto c = Calendar::create ({ 100, 3, 10, 6, 10 }, notes (1)).value();
    std::vector<std::pair<std::int64_t, std::size_t>> heard;
    SendEvents sink = [&] (auto ns, auto events) -> Result<void> {
        heard.emplace_back (ns, std::get<Trigger> (events.front()).definition);
        return {};
    };
    ASSERT_TRUE (c->tick (99, sink));
    EXPECT_EQ (c->horizon(), 3);
    ASSERT_TRUE (c->tick (99, sink));
    std::thread editor ([&] {
        c->publish (notes (2));
    });
    editor.join();
    ASSERT_TRUE (c->tempo (6, 6));
    EXPECT_FALSE (c->tempo (2, 6));
    ASSERT_TRUE (c->tick (110, sink));
    EXPECT_EQ (c->horizon(), 6);
    ASSERT_TRUE (c->tick (116, sink));
    decltype (heard) expected{ { 100, 1 }, { 103, 1 }, { 106, 1 }, { 110, 1 }, { 113, 1 },
                               { 116, 1 }, { 120, 2 }, { 122, 2 }, { 124, 2 } };
    EXPECT_EQ (heard, expected);
}
TEST (MusicalClock, AmbiguousSendIsNotRepeatedAndStallSkipsElapsedOnsets) {
    auto                      c = Calendar::create ({ 100, 1, 10, 4, 40 }, notes (0)).value();
    std::vector<std::int64_t> times;
    SendEvents                sink = [&] (auto time, auto) -> Result<void> {
        times.push_back (time);
        if (time == 110) {
            return std::unexpected ("lost connection");
        }
        return {};
    };
    EXPECT_FALSE (c->tick (100, sink));
    ASSERT_TRUE (c->tick (100, sink));
    ASSERT_TRUE (c->tick (200, sink));
    EXPECT_EQ (times, (std::vector<std::int64_t>{ 100, 110, 120, 130, 200, 210, 220, 230 }));
}
TEST (MusicalClock, RejectsInvalidWindowAndHandlesEndOfTime) {
    auto       invalid = std::make_shared<Pattern> ([] (Window w) {
        return std::vector<TimedEvent>{ { w.end, Trigger{} } };
    });
    auto       c       = Calendar::create ({ 100, 1, 10, 4, 10 }, invalid).value();
    SendEvents sink    = [] (auto, auto) -> Result<void> {
        ADD_FAILURE();
        return {};
    };
    EXPECT_FALSE (c->tick (100, sink));
    EXPECT_EQ (c->horizon(), 0);
    EXPECT_FALSE (c->tick (INT64_MAX, sink));
    EXPECT_FALSE (Calendar::create ({ 100, 0, 10, 4, 10 }, invalid));
}
TEST (InstrumentGraph, CatalogDefaultsAndExplicitStereoWires) {
    using namespace bitvm::proto;
    GraphBuilder g ("tone"), other ("other");
    auto         f          = g.parameter ("freq", 440).value();
    auto         oscillator = g.unit ("sin_osc", Rate::ar, { f }).value().at (0);
    auto         channels   = g.unit ("pan2", Rate::ar, { oscillator }).value();
    ASSERT_EQ (channels.size(), 2U);
    ASSERT_TRUE (g.unit ("out", Rate::ar, { g.constant (0).value(), channels[0], channels[1] }));
    EXPECT_FALSE (other.unit ("pan2", Rate::ar, { oscillator }));
    EXPECT_FALSE (g.unit ("out", Rate::ir, {}));
    EXPECT_FALSE (g.parameter ("freq", 0));
    auto graph = g.finish().value();
    EXPECT_EQ (graph.units[0].inputs.size(), 2U);
    EXPECT_EQ (graph.units[2].inputs[2].output, 1U);
    EXPECT_EQ (load_graph (encode_graph (graph).value()).value(), graph);
}
}  // namespace
