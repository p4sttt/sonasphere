#include <gtest/gtest.h>

#include <array>
#include <cstdlib>
#include <string_view>
#include <tuple>
#include <vector>

#include "bitvm/audio_output.hpp"

namespace
{
using bitvm::AudioOutputConfig;
using bitvm::open_device_output;

TEST (DeviceOutput, RejectsInvalidFormatsWithoutOpeningHardware) {
    for (const auto config : { AudioOutputConfig{ 0, 2, 64 },
                               AudioOutputConfig{ 48000, 0, 64 },
                               AudioOutputConfig{ 48000, 2, 0 } }) {
        EXPECT_FALSE (open_device_output (config));
    }
}

class DeviceDrain : public ::testing::TestWithParam<std::tuple<unsigned, unsigned>> {};

TEST_P (DeviceDrain, DrainsEveryWriteAndCloses) {
    const char* enabled = std::getenv ("BITVM_TEST_AUDIO_DEVICE");
    if (!enabled || std::string_view (enabled) != "1") {
        GTEST_SKIP() << "set BITVM_TEST_AUDIO_DEVICE=1 to exercise the default playback device";
    }
    const auto [rate, frames] = GetParam();
    auto opened               = open_device_output ({ rate, 2, 64 });
    ASSERT_TRUE (opened) << opened.error().message;
    auto& output = **opened;
    EXPECT_EQ (output.output_config().sample_rate, rate);
    EXPECT_EQ (output.output_config().channels, 2U);
    EXPECT_FALSE (output.write (std::array{ 0.0F }));
    const std::vector<float> silence (frames * 2);
    const auto               samples = std::span (silence);
    const auto               split   = static_cast<std::size_t> (frames / 3) * 2;
    auto                     result  = output.write (samples.first (split));
    ASSERT_TRUE (result) << result.error().message;
    result = output.write (samples.subspan (split));
    ASSERT_TRUE (result) << result.error().message;
    result = output.finish();
    ASSERT_TRUE (result) << result.error().message;
    EXPECT_TRUE (output.finish());
    EXPECT_FALSE (output.write (silence));
}

INSTANTIATE_TEST_SUITE_P (
    Playback,
    DeviceDrain,
    ::testing::Combine (
        ::testing::Values (44100U, 48000U),
        ::testing::Values (0U, 7U, 9600U, 9601U)
    ),
    [] (const auto& test_case) {
        return "Rate" + std::to_string (std::get<0> (test_case.param)) + "Frames" +
               std::to_string (std::get<1> (test_case.param));
    }
);

}  // namespace
