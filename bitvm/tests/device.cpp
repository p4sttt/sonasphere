#include <gtest/gtest.h>

#include <array>
#include <cstdlib>
#include <string_view>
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

TEST (DeviceOutput, DrainsEmptyPartialAndStreamedOutput) {
    const char* enabled = std::getenv ("BITVM_TEST_AUDIO_DEVICE");
    if (!enabled || std::string_view (enabled) != "1") {
        GTEST_SKIP() << "set BITVM_TEST_AUDIO_DEVICE=1 to exercise the default playback device";
    }
    for (const std::size_t frames : { 0U, 7U, 9601U }) {
        auto opened = open_device_output ({ 44100, 2, 64 });
        ASSERT_TRUE (opened) << opened.error().message;
        auto& output = **opened;
        EXPECT_EQ (output.output_config().sample_rate, 44100U);
        EXPECT_EQ (output.output_config().channels, 2U);
        EXPECT_FALSE (output.write (std::array{ 0.0F }));
        const std::vector<float> silence (frames * 2);
        auto                     result = output.write (silence);
        ASSERT_TRUE (result) << result.error().message;
        result = output.finish();
        ASSERT_TRUE (result) << result.error().message;
        EXPECT_TRUE (output.finish());
        EXPECT_FALSE (output.write (silence));
    }
}

}  // namespace
