#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "bitvm/buses.hpp"
#include "bitvm/graph.hpp"
#include "bitvm/proto/catalog.hpp"
#include "bitvm/proto/text.hpp"

namespace bitvm
{
namespace
{

std::shared_ptr<const CompiledGraph>
compile_text (std::string_view source) {
    auto graph = proto::assemble_graph (source);
    if (!graph) {
        ADD_FAILURE() << proto::to_string (graph.error());
        return {};
    }
    auto compiled = CompiledGraph::compile (*graph);
    if (!compiled) {
        ADD_FAILURE() << compiled.error().message;
        return {};
    }
    return *compiled;
}

TEST (Buses, ClearsAudioAndPreservesControl) {
    Buses buses (2, 2, 4);
    buses.add_audio (1, 3, 0.25F);
    buses.add_audio (1, 3, 0.5F);
    buses.write_control (1, 3.0F);
    EXPECT_FLOAT_EQ (buses.read_audio (1, 3), 0.75F);
    EXPECT_FLOAT_EQ (buses.read_audio (1, 2), 0.0F);
    buses.clear_audio();
    EXPECT_FLOAT_EQ (buses.read_audio (1, 3), 0.0F);
    EXPECT_FLOAT_EQ (buses.read_control (1), 3.0F);
}

TEST (Buses, IgnoresOutOfRangeIndicesAndKeepsFiniteSums) {
    Buses buses (1, 1, 2);
    buses.add_audio (1, 0, 10.0F);
    buses.add_audio (0, 2, 10.0F);
    buses.write_control (1, 10.0F);
    EXPECT_FLOAT_EQ (buses.read_audio (1, 0), 0.0F);
    EXPECT_FLOAT_EQ (buses.read_audio (0, 2), 0.0F);
    EXPECT_FLOAT_EQ (buses.read_control (1), 0.0F);
    buses.add_audio (0, 0, std::numeric_limits<float>::max());
    buses.add_audio (0, 0, std::numeric_limits<float>::max());
    EXPECT_TRUE (std::isfinite (buses.read_audio (0, 0)));
}

TEST (CompiledGraph, RejectsInvalidTopologyAndUnknownUnits) {
    proto::GraphDef graph;
    graph.name  = "invalid";
    graph.types = { "missing" };
    graph.units = { { 0, proto::Rate::ar, 1, {} } };
    EXPECT_FALSE (CompiledGraph::compile (graph));
    graph.types           = { "add" };
    graph.units[0].inputs = { { proto::InputSource::unit, 0, 0 },
                              { proto::InputSource::unit, 0, 0 } };
    EXPECT_FALSE (CompiledGraph::compile (graph));
}

TEST (GraphInstance, ImplementsEveryCatalogEntry) {
    constexpr std::array<std::string_view, 25> definitions = {
        "add.ar 3 2",
        "sub.ar 3 2",
        "mul.ar 3 2",
        "div.ar 3 2",
        "sin_osc.ar",
        "env_perc.ar",
        "env_asr.ar",
        "out.ar 0 1",
        "in.ar 0",
        "saw_osc.ar",
        "tri_osc.ar",
        "pulse_osc.ar",
        "white_noise.ar",
        "env_adsr.ar",
        "lpf.ar 1",
        "hpf.ar 1",
        "delay.ar 1",
        "reverb.ar 1",
        "pan2.ar 1",
        "play_buf.ar 0",
        "sin_pm.ar 440 0",
        "res_lpf.ar 1 440",
        "grains.ar 0 0 0 0.1 10",
        "table_osc.ar 0 2 440",
        "voice_adsr.ar 1 .1 .1 .5 .1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0"
    };
    ASSERT_EQ (proto::catalog().size(), definitions.size());
    for (const auto definition : definitions) {
        SCOPED_TRACE (definition);
        EXPECT_NE (
            compile_text (std::string ("graph entry\n") + std::string (definition)),
            nullptr
        );
    }
}

TEST (GraphInstance, ArithmeticAtEveryRateAndZeroDivision) {
    constexpr std::array<std::string_view, 5> expressions = { "add", "sub", "mul", "div", "div" };
    constexpr std::array<float, 5>            results     = { 5.0F, 1.0F, 6.0F, 1.5F, 0.0F };
    for (const auto rate : { "ir", "kr", "ar" }) {
        for (std::size_t index = 0; index < expressions.size(); ++index) {
            SCOPED_TRACE (std::string (expressions[index]) + "." + rate);
            const auto source   = std::string ("graph arithmetic\n%value = ") +
                                  std::string (expressions[index]) + "." + rate + " 3 " +
                                  (index == 4 ? "0" : "2") + "\nout.ar 0 %value";
            auto       compiled = compile_text (source);
            ASSERT_NE (compiled, nullptr);
            GraphInstance instance (compiled, 48000, 4);
            Buses         buses (1, 0, 4);
            for (std::uint16_t offset = 0; offset < 4; ++offset) {
                EXPECT_FALSE (instance.process (buses, offset));
                EXPECT_FLOAT_EQ (buses.read_audio (0, offset), results[index]);
            }
        }
    }
}

TEST (GraphInstance, InitUnitsUseConstructorParameterValues) {
    auto compiled = compile_text (
        "graph init\nparam value 2\n%a = add.ir $value 1\n"
        "%b = mul.ir %a 2\nout.ar 0 %b"
    );
    ASSERT_NE (compiled, nullptr);
    const std::array<proto::Pair, 1> params = { proto::Pair{ 0, 3.0F } };
    GraphInstance                    instance (compiled, 48000, 4, params);
    EXPECT_EQ (instance.param_count(), 1);
    EXPECT_EQ (compiled->graph().params[0].name, "value");
    instance.set_param (0, 20.0F, 0);
    Buses buses (1, 0, 4);
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 8.0F);
}

TEST (GraphInstance, AudioSineUsesLatchedInitialPhase) {
    auto compiled = compile_text (
        "graph sine\nparam phase 0.25\n"
        "%signal = sin_osc.ar 2 $phase\nout.ar 0 %signal"
    );
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 8, 4);
    instance.set_param (0, 0.0F, 0);
    Buses                          buses (1, 0, 4);
    constexpr std::array<float, 4> expected = { 1, 0, -1, 0 };
    for (std::uint16_t offset = 0; offset < 4; ++offset) {
        EXPECT_FALSE (instance.process (buses, offset));
        EXPECT_NEAR (buses.read_audio (0, offset), expected[offset], 1e-6F);
    }
}

TEST (GraphInstance, ControlSineAdvancesOnlyByActiveFramesAfterMidBlockStart) {
    auto compiled = compile_text ("graph sine\n%signal = sin_osc.kr 1\nout.ar 0 %signal");
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 8, 4);
    Buses         buses (1, 0, 4);
    EXPECT_FALSE (instance.process (buses, 2));
    EXPECT_FALSE (instance.process (buses, 3));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 2), 0.0F);
    EXPECT_FLOAT_EQ (buses.read_audio (0, 3), 0.0F);
    buses.clear_audio();
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_NEAR (buses.read_audio (0, 0), 1.0F, 1e-6F);
    EXPECT_FALSE (instance.process (buses, 1));
    EXPECT_NEAR (buses.read_audio (0, 1), 1.0F, 1e-6F);
}

TEST (GraphInstance, ControlReadsKeepFirstAudioSampleForTheWholeBlock) {
    auto compiled = compile_text (
        "graph rate\n%gate = sin_osc.ar 1 0.25\n"
        "%env = env_asr.ar %gate 0 1 0 0\nout.ar 0 %env"
    );
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 8, 4);
    Buses         buses (1, 0, 4);
    for (std::uint16_t offset = 0; offset < 4; ++offset) {
        EXPECT_FALSE (instance.process (buses, offset));
        EXPECT_FLOAT_EQ (buses.read_audio (0, offset), 1.0F);
    }
    buses.clear_audio();
    for (std::uint16_t offset = 0; offset < 4; ++offset) {
        EXPECT_FALSE (instance.process (buses, offset));
        EXPECT_FLOAT_EQ (buses.read_audio (0, offset), 0.0F);
    }
}

TEST (GraphInstance, BusAddressUsesItsControlReadRate) {
    auto compiled = compile_text (
        "graph bus\nparam bus 0\n%address = add.ar $bus 0\n"
        "out.ar %address 1"
    );
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 48000, 4);
    Buses         buses (2, 0, 4);
    EXPECT_FALSE (instance.process (buses, 0));
    instance.set_param (0, 1.0F, 0);
    for (std::uint16_t offset = 1; offset < 4; ++offset) {
        EXPECT_FALSE (instance.process (buses, offset));
        EXPECT_FLOAT_EQ (buses.read_audio (0, offset), 1.0F);
        EXPECT_FLOAT_EQ (buses.read_audio (1, offset), 0.0F);
    }
    buses.clear_audio();
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_FLOAT_EQ (buses.read_audio (1, 0), 1.0F);
}

TEST (GraphInstance, AudioReadsOfParametersStayConstantWithinTheBlock) {
    auto compiled = compile_text (
        "graph parameter\nparam value 0.25\n%double = mul.ar $value 2\n"
        "out.ar 0 $value %double"
    );
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 48000, 4);
    Buses         buses (2, 0, 4);
    EXPECT_FALSE (instance.process (buses, 0));
    instance.set_param (0, 1.0F, 0);
    for (std::uint16_t offset = 1; offset < 4; ++offset) {
        EXPECT_FALSE (instance.process (buses, offset));
        EXPECT_FLOAT_EQ (buses.read_audio (0, offset), 0.25F);
        EXPECT_FLOAT_EQ (buses.read_audio (1, offset), 0.5F);
    }
    buses.clear_audio();
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 1.0F);
    EXPECT_FLOAT_EQ (buses.read_audio (1, 0), 2.0F);
}

TEST (GraphInstance, ResumingAfterAPausedBlockRefreshesControlWithoutAdvancingPausedTime) {
    auto compiled = compile_text (
        "graph resume\n%control = in.kr 0\n%osc = sin_osc.kr 1\nout.ar 0 %control %osc"
    );
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 8, 4);
    Buses         buses (2, 1, 4);
    buses.write_control (0, 1.0F);
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_FALSE (instance.process (buses, 1));
    buses.clear_audio();
    buses.write_control (0, 3.0F);
    EXPECT_FALSE (instance.process (buses, 2));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 2), 3.0F);
    EXPECT_NEAR (buses.read_audio (1, 2), 1.0F, 1e-6F);
    EXPECT_FALSE (instance.process (buses, 3));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 3), 3.0F);
    EXPECT_NEAR (buses.read_audio (1, 3), 1.0F, 1e-6F);
    buses.clear_audio();
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_NEAR (buses.read_audio (1, 0), 0.0F, 1e-6F);
}

TEST (GraphInstance, RampsAdvanceOnlyForActiveFramesAndExposeControlSnapshots) {
    auto compiled = compile_text ("graph ramp\nparam value 0\nout.ar 0 $value");
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 48000, 4);
    Buses         buses (1, 0, 4);
    instance.set_param (0, 1.0F, 8);
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_FALSE (instance.process (buses, 1));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 0.125F);
    EXPECT_FLOAT_EQ (buses.read_audio (0, 1), 0.125F);
    buses.clear_audio();
    for (std::uint16_t offset = 0; offset < 4; ++offset) {
        EXPECT_FALSE (instance.process (buses, offset));
        EXPECT_FLOAT_EQ (buses.read_audio (0, offset), 0.375F);
    }
    buses.clear_audio();
    for (std::uint16_t offset = 0; offset < 4; ++offset) {
        EXPECT_FALSE (instance.process (buses, offset));
        EXPECT_FLOAT_EQ (buses.read_audio (0, offset), 0.875F);
    }
    buses.clear_audio();
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 1.0F);
    instance.set_param (0, 0.0F, 8);
    buses.clear_audio();
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 0.875F);
    instance.set_param (0, 0.5F, 2);
    for (std::uint16_t offset = 1; offset < 4; ++offset) {
        EXPECT_FALSE (instance.process (buses, offset));
        EXPECT_FLOAT_EQ (buses.read_audio (0, offset), 0.875F);
    }
    buses.clear_audio();
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 0.5F);
    instance.set_param (99, 20.0F, 0);
}

TEST (GraphInstance, PercussionHasExactEndpointsAndDone) {
    auto compiled = compile_text (
        "graph perc\n%env = env_perc.ar 0.002 0.002 1 0 1\n"
        "out.ar 0 %env"
    );
    ASSERT_NE (compiled, nullptr);
    GraphInstance                  instance (compiled, 1000, 8);
    Buses                          buses (1, 0, 8);
    constexpr std::array<float, 5> expected = { 0, 0.5F, 1, 0.5F, 0 };
    for (std::uint16_t offset = 0; offset < expected.size(); ++offset) {
        EXPECT_EQ (instance.process (buses, offset), offset == 4);
        EXPECT_FLOAT_EQ (buses.read_audio (0, offset), expected[offset]);
    }
}

TEST (GraphInstance, PercussionCurveMatchesTheSpecifiedExponential) {
    auto compiled = compile_text (
        "graph perc\n%env = env_perc.ar 0.002 0.002 1 -4\n"
        "out.ar 0 %env"
    );
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 1000, 8);
    Buses         buses (1, 0, 8);
    for (std::uint16_t offset = 0; offset < 5; ++offset) {
        EXPECT_FALSE (instance.process (buses, offset));
    }
    EXPECT_NEAR (buses.read_audio (0, 1), 0.88079708F, 1e-6F);
    EXPECT_NEAR (buses.read_audio (0, 3), 0.11920292F, 1e-6F);
}

TEST (GraphInstance, EnvelopeInitInputsCannotBeChangedAfterConstruction) {
    auto compiled = compile_text (
        "graph perc\nparam attack 0.002\nparam release 0.002\nparam level 1\nparam done 1\n"
        "%env = env_perc.ar $attack $release $level 0 $done\nout.ar 0 %env"
    );
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 1000, 8);
    instance.set_param (0, 0.0F, 0);
    instance.set_param (1, 0.0F, 0);
    instance.set_param (2, 10.0F, 0);
    instance.set_param (3, 0.0F, 0);
    Buses buses (1, 0, 8);
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 0.0F);
    EXPECT_FALSE (instance.process (buses, 1));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 1), 0.5F);
    EXPECT_FALSE (instance.process (buses, 2));
    EXPECT_FALSE (instance.process (buses, 3));
    EXPECT_TRUE (instance.process (buses, 4));
}

TEST (GraphInstance, AsrReleasesAndRetriggersFromItsCurrentValue) {
    auto compiled = compile_text (
        "graph asr\nparam gate 1\n%env = env_asr.ar $gate 0.002 1 0.004 1\nout.ar 0 %env"
    );
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 1000, 1);
    Buses         buses (1, 0, 1);
    const auto    sample = [&] () {
        buses.clear_audio();
        const bool done = instance.process (buses, 0);
        return std::pair{ buses.read_audio (0, 0), done };
    };
    EXPECT_FLOAT_EQ (sample().first, 0.0F);
    EXPECT_FLOAT_EQ (sample().first, 0.5F);
    EXPECT_FLOAT_EQ (sample().first, 1.0F);
    instance.set_param (0, 0.0F, 0);
    EXPECT_FLOAT_EQ (sample().first, 1.0F);
    EXPECT_FLOAT_EQ (sample().first, 0.75F);
    instance.set_param (0, 1.0F, 0);
    EXPECT_FLOAT_EQ (sample().first, 0.5F);
    EXPECT_FLOAT_EQ (sample().first, 0.75F);
    EXPECT_FLOAT_EQ (sample().first, 1.0F);
    instance.set_param (0, 0.0F, 0);
    EXPECT_FALSE (sample().second);
    EXPECT_FALSE (sample().second);
    EXPECT_FALSE (sample().second);
    EXPECT_FALSE (sample().second);
    const auto finished = sample();
    EXPECT_TRUE (finished.second);
    EXPECT_FLOAT_EQ (finished.first, 0.0F);
}

TEST (GraphInstance, NonPositiveInitialAsrGateEndsImmediately) {
    auto compiled = compile_text ("graph asr\n%env = env_asr.ar -1 0.1 1 0.1 1\nout.ar 0 %env");
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 48000, 4);
    Buses         buses (1, 0, 4);
    EXPECT_TRUE (instance.process (buses, 0));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 0.0F);
}

TEST (GraphInstance, ZeroLengthPercussionEndsImmediately) {
    auto compiled = compile_text ("graph empty\n%env = env_perc.ar 0 0 1 0 1\nout.ar 0 %env");
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 48000, 4);
    Buses         buses (1, 0, 4);
    EXPECT_TRUE (instance.process (buses, 0));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 0.0F);
}

TEST (GraphInstance, ControlPercussionHoldsItsOutputAndEndsOnTheNextControlFrame) {
    auto compiled =
        compile_text ("graph perc\n%env = env_perc.kr 0.002 0.002 1 0 1\nout.ar 0 %env");
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 1000, 2);
    Buses         buses (1, 0, 2);
    EXPECT_FALSE (instance.process (buses, 1));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 1), 0.0F);
    buses.clear_audio();
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_FALSE (instance.process (buses, 1));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 0.5F);
    EXPECT_FLOAT_EQ (buses.read_audio (0, 1), 0.5F);
    buses.clear_audio();
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_FALSE (instance.process (buses, 1));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 0.5F);
    EXPECT_FLOAT_EQ (buses.read_audio (0, 1), 0.5F);
    buses.clear_audio();
    EXPECT_TRUE (instance.process (buses, 0));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 0.0F);
}

TEST (GraphInstance, InitReadsLatchAnUpstreamAudioUnitAtTheFirstFrame) {
    auto compiled = compile_text (
        "graph phase\nparam phase 0.25\n%phase = add.ar $phase 0\n"
        "%osc = sin_osc.ar 0 %phase\nout.ar 0 %osc"
    );
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 48000, 4);
    Buses         buses (1, 0, 4);
    EXPECT_FALSE (instance.process (buses, 0));
    instance.set_param (0, 0.0F, 0);
    for (std::uint16_t offset = 1; offset < 4; ++offset) {
        EXPECT_FALSE (instance.process (buses, offset));
        EXPECT_FLOAT_EQ (buses.read_audio (0, offset), 1.0F);
    }
    buses.clear_audio();
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 1.0F);
}

TEST (GraphInstance, RoutesAllSixtyFourChannelsAtTheCatalogBoundary) {
    std::string source = "graph channels\nout.ar 0";
    for (std::size_t channel = 0; channel < 64; ++channel) {
        source += " 0.25";
    }
    source += "\n%read:64 = in.ar 0\nout.ar 64 %read.63";
    auto compiled = compile_text (source);
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 48000, 4);
    Buses         buses (65, 0, 4);
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_FLOAT_EQ (buses.read_audio (63, 0), 0.25F);
    EXPECT_FLOAT_EQ (buses.read_audio (64, 0), 0.25F);
}

TEST (GraphInstance, MultichannelAudioReadsEarlierWritesAndSumsOutputs) {
    auto compiled = compile_text (
        "graph routing\nout.ar 0.6 0.25 0.5\n%read:3 = in.ar 1\n"
        "out.ar 0 %read %read.1 %read.2\nout.ar 0 0.25"
    );
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 48000, 4);
    Buses         buses (3, 0, 4);
    EXPECT_FALSE (instance.process (buses, 0));
    EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 0.5F);
    EXPECT_FLOAT_EQ (buses.read_audio (1, 0), 0.75F);
    EXPECT_FLOAT_EQ (buses.read_audio (2, 0), 0.5F);
}

TEST (GraphInstance, ControlOutputsOverwriteAndPersistBetweenBlocks) {
    auto compiled = compile_text (
        "graph control\nout.kr 0 0.25 0.5\nout.kr 0 0.75\n%read:2 = in.kr 0\n"
        "out.ar 0 %read %read.1"
    );
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 48000, 4);
    Buses         buses (2, 2, 4);
    for (std::uint16_t offset = 0; offset < 4; ++offset) {
        EXPECT_FALSE (instance.process (buses, offset));
        EXPECT_FLOAT_EQ (buses.read_audio (0, offset), 0.75F);
        EXPECT_FLOAT_EQ (buses.read_audio (1, offset), 0.5F);
    }
    buses.clear_audio();
    EXPECT_FLOAT_EQ (buses.read_control (0), 0.75F);
    EXPECT_FLOAT_EQ (buses.read_control (1), 0.5F);
}

TEST (GraphInstance, OutOfRangeBusNumbersReadSilenceAndSkipWrites) {
    for (const auto address : { "-1", "-0.1", "3.4028235e38" }) {
        SCOPED_TRACE (address);
        auto compiled = compile_text (
            std::string ("graph bounds\nout.ar ") + address + " 1\n%read = in.ar " + address +
            "\nout.ar 0 %read"
        );
        ASSERT_NE (compiled, nullptr);
        GraphInstance instance (compiled, 48000, 4);
        Buses         buses (1, 0, 4);
        EXPECT_FALSE (instance.process (buses, 0));
        EXPECT_FLOAT_EQ (buses.read_audio (0, 0), 0.0F);
    }
}

TEST (GraphInstance, ExtremeFiniteInputsCannotProduceNonFiniteOutput) {
    auto compiled = compile_text (
        "graph extreme\n%sum = add.ar 3.4028235e38 3.4028235e38\n"
        "%product = mul.ar %sum %sum\n%quotient = div.ar %product 1.40129846e-45\n"
        "%osc = sin_osc.ar %quotient -3.4028235e38\n"
        "%env = env_perc.ar 0.002 0.002 3.4028235e38 3.4028235e38\n"
        "out.ar 0 %sum %product %quotient %osc %env"
    );
    ASSERT_NE (compiled, nullptr);
    GraphInstance instance (compiled, 1000, 8);
    Buses         buses (5, 0, 8);
    for (std::uint16_t offset = 0; offset < 8; ++offset) {
        EXPECT_FALSE (instance.process (buses, offset));
        for (std::uint32_t bus = 0; bus < 5; ++bus) {
            EXPECT_TRUE (std::isfinite (buses.read_audio (bus, offset)));
        }
    }
}

TEST (GraphInstance, OscillatorShapesAndSeededNoiseAreReproducible) {
    auto graph = compile_text (
        "graph waves\n%s = saw_osc.ar 1\n%t = tri_osc.ar 1\n"
        "%p = pulse_osc.ar 1 0 0.25\n%n = white_noise.ar 1\n"
        "%k = white_noise.kr 1\nout.ar 0 %s %t %p %n %k"
    );
    ASSERT_TRUE (graph);
    GraphInstance                          voice (graph, 4, 4);
    Buses                                  buses (5, 0, 4);
    constexpr std::array                   tri{ -1.F, 0.F, 1.F, 0.F };
    constexpr std::array<std::uint32_t, 4> sequence{ 270369, 67634689, 2647435461U, 307599695 };
    for (unsigned i = 0; i < 4; ++i) {
        EXPECT_FALSE (voice.process (buses, i));
        EXPECT_EQ (buses.read_audio (0, i), i * 0.5F - 1.F);
        EXPECT_EQ (buses.read_audio (1, i), tri[i]);
        EXPECT_EQ (buses.read_audio (2, i), i == 0 ? 1.F : -1.F);
        EXPECT_EQ (buses.read_audio (3, i), (sequence[i] >> 8) / 8388608.F - 1.F);
        EXPECT_EQ (buses.read_audio (4, i), buses.read_audio (3, 0));
    }
}

TEST (GraphInstance, AdsrReleasesFromCurrentLevelAndFinishes) {
    auto graph = compile_text (
        "graph env\nparam gate 1\n"
        "%e = env_adsr.ar $gate 0.002 0.002 0.5 0.002 1\nout.ar 0 %e"
    );
    ASSERT_TRUE (graph);
    GraphInstance        voice (graph, 1000, 1);
    Buses                buses (1, 0, 1);
    constexpr std::array expected{ 0.F, 0.5F, 1.F, 0.75F, 0.5F, 0.5F, 0.25F, 0.F };
    for (unsigned i = 0; i < expected.size(); ++i) {
        if (i == 5)
            voice.set_param (0, 0, 0);
        buses.clear_audio();
        EXPECT_EQ (voice.process (buses, 0), i == 7);
        EXPECT_FLOAT_EQ (buses.read_audio (0, 0), expected[i]);
    }
}

TEST (GraphInstance, FiltersReconstructInputAndPanPreservesPower) {
    auto graph = compile_text (
        "graph filters\nparam pos -1\n%l = lpf.ar 1 100\n"
        "%h = hpf.ar 1 100\n%p = pan2.ar 1 $pos\nout.ar 0 %l %h %p %p.1"
    );
    ASSERT_TRUE (graph);
    for (unsigned rate : { 1000U, 2000U }) {
        GraphInstance voice (graph, rate, 1);
        Buses         buses (4, 0, 1);
        for (unsigned i = 0; i < 3; ++i) {
            voice.set_param (0, static_cast<float> (i) - 1.F, 0);
            buses.clear_audio();
            EXPECT_FALSE (voice.process (buses, 0));
            const double low = buses.read_audio (0, 0), high = buses.read_audio (1, 0);
            EXPECT_NEAR (low, 1 - std::exp (-2 * std::numbers::pi * 100 * (i + 1) / rate), 1e-6);
            EXPECT_NEAR (low + high, 1, 1e-6);
            const double l = buses.read_audio (2, 0), r = buses.read_audio (3, 0);
            EXPECT_NEAR (l * l + r * r, 1, 1e-6);
            if (i != 1)
                EXPECT_EQ (i == 0 ? r : l, 0);
            else
                EXPECT_EQ (l, r);
        }
    }
}

TEST (GraphInstance, ImpulseProducesTimedEchoesAndDecayingReverbTail) {
    auto graph = compile_text (
        "graph echoes\nparam impulse 1\n%d = delay.ar $impulse 0.01 0.5\n"
        "%r = reverb.ar $impulse 0.5 1\nout.ar 0 %d %r"
    );
    ASSERT_TRUE (graph);
    for (unsigned rate : { 1000U, 2000U }) {
        GraphInstance voice (graph, rate, 1);
        Buses         buses (2, 0, 1);
        const auto    first_reflection = std::lround (rate * 0.0297);
        double        early = 0, late = 0;
        for (unsigned i = 0; i < rate; ++i) {
            if (i == 1)
                voice.set_param (0, 0, 0);
            buses.clear_audio();
            EXPECT_FALSE (voice.process (buses, 0));
            if (i <= rate / 50) {
                EXPECT_EQ (
                    buses.read_audio (0, 0),
                    i == rate / 100 ? 1.F :
                    i == rate / 50  ? 0.5F :
                                      0.F
                );
            }
            const double wet = buses.read_audio (1, 0);
            if (i < first_reflection)
                EXPECT_EQ (wet, 0);
            if (i == first_reflection)
                EXPECT_DOUBLE_EQ (wet, 0.0625);
            (i < rate / 2 ? early : late) += wet * wet;
        }
        EXPECT_GT (early, 0.05);
        EXPECT_GT (late, 0);
        EXPECT_LT (late, early * 0.001);
    }
}

TEST (GraphInstance, PlayerInterpolatesChannelsWrapsAndStopsOnTheFinalFrame) {
    const std::array<float, 6> pcm{ 0, 1, 2, 3, 4, 5 };
    const std::array           tables{ SampleView{ pcm, 3, 2, 24000, 1 } };
    auto                       graph = compile_text (
        "graph sample\nparam speed 1\nparam start 0\nparam loop 0\n"
        "%p:3 = play_buf.ar 0 $speed $start $loop 1\nout.ar 0 %p %p.1 %p.2"
    );
    ASSERT_TRUE (graph);
    const auto check = [&] (float speed, float start, bool loop, std::vector<float> left) {
        const std::array params{ proto::Pair{ 0, speed },
                                 proto::Pair{ 1, start },
                                 proto::Pair{ 2, static_cast<float> (loop) } };
        GraphInstance    voice (graph, 48000, 4, params, tables);
        Buses            buses (3, 0, 4);
        for (std::size_t i = 0; i < left.size(); ++i) {
            const auto offset = static_cast<std::uint16_t> (i % 4);
            if (offset == 0)
                buses.clear_audio();
            EXPECT_EQ (voice.process (buses, offset), !loop && speed != 0 && i == left.size() - 1);
            EXPECT_EQ (buses.read_audio (0, offset), left[i]);
            EXPECT_EQ (buses.read_audio (1, offset), left[i] + 1);
            EXPECT_EQ (buses.read_audio (2, offset), 0);
        }
    };
    check (1, 0, false, { 0, 1, 2, 3, 4, 4 });
    check (-1, 2, false, { 4, 3, 2, 1, 0 });
    check (-1, -0.5F, true, { 2, 4, 3, 2, 1, 0, 2 });
    check (0, 1.25F, false, { 2.5F, 2.5F, 2.5F });
    check (1, 2.5F, true, { 2, 0, 1 });
}

TEST (GraphInstance, MissingBuffersAndInvalidStartsFinishSilently) {
    const std::array pcm{ 0.75F };
    std::array       table{ SampleView{ pcm, 1, 1, 44100, 1 } };
    auto             graph = compile_text (
        "graph missing\nparam buf 0\nparam start 0\nparam done 0\n"
        "%p = play_buf.ar $buf 1 $start 0 $done\nout.ar 0 %p"
    );
    ASSERT_TRUE (graph);
    for (const auto [buf, start] : { std::pair{ -0.1F, 0.F },
                                     std::pair{ 1.F, 0.F },
                                     std::pair{ 0.F, -0.5F },
                                     std::pair{ 0.F, 1.F } }) {
        for (float done : { 0.F, 1.F }) {
            const std::array params{ proto::Pair{ 0, buf },
                                     proto::Pair{ 1, start },
                                     proto::Pair{ 2, done } };
            GraphInstance    voice (graph, 48000, 1, params, table);
            Buses            buses (1, 0, 1);
            EXPECT_EQ (voice.process (buses, 0), done == 1);
            EXPECT_EQ (buses.read_audio (0, 0), 0);
        }
    }
}

}  // namespace
}  // namespace bitvm
