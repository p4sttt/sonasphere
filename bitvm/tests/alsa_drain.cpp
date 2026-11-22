#include <alsa/asoundlib.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <span>
#include <vector>

#include "bitvm/audio_output.hpp"

namespace
{
namespace fs = std::filesystem;

TEST (AlsaDrain, PreservesEveryFrameAndCompletesOnlyTheLastPartialPeriod) {
    char name[] = "/tmp/sonasphere-drain-XXXXXX";
    ASSERT_NE (mkdtemp (name), nullptr);
    const fs::path directory = name;
    struct Cleanup {
        const fs::path& path;
        ~Cleanup () {
            fs::remove_all (path);
        }
    } cleanup{ directory };
    const auto raw    = directory / "output.raw";
    const auto config = directory / "asound.conf";
    std::ofstream (config) << "pcm.!default { type file slave.pcm { type null } file \""
                           << raw.string() << "\" format raw truncate 1 }\n";
    ASSERT_EQ (setenv ("ALSA_CONFIG_PATH", config.c_str(), 1), 0);

    snd_pcm_t* handle = nullptr;
    ASSERT_EQ (snd_pcm_open (&handle, "default", SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK), 0);
    std::unique_ptr<snd_pcm_t, decltype (&snd_pcm_close)> probe (handle, snd_pcm_close);
    ASSERT_EQ (
        snd_pcm_set_params (
            handle,
            SND_PCM_FORMAT_FLOAT,
            SND_PCM_ACCESS_RW_INTERLEAVED,
            2,
            48000,
            1,
            40000
        ),
        0
    );
    snd_pcm_uframes_t buffer = 0, period = 0;
    ASSERT_EQ (snd_pcm_get_params (handle, &buffer, &period), 0);
    ASSERT_GT (period, 1U);
    probe.reset();

    for (auto frames : { 0UL, 1UL, period - 1, period, period * 5 + 1 }) {
        SCOPED_TRACE (frames);
        auto opened = bitvm::open_device_output ({ 48000, 2, 64 });
        ASSERT_TRUE (opened) << opened.error().message;
        std::vector<float> samples (frames * 2);
        for (std::size_t i = 0; i < samples.size(); ++i) {
            samples[i] = static_cast<float> (1 + i % 127) / 128.F;
        }
        auto split = 2 * (frames / 3);
        ASSERT_TRUE ((*opened)->write (std::span (samples).first (split)));
        ASSERT_TRUE ((*opened)->write (std::span (samples).subspan (split)));
        auto finished = (*opened)->finish();
        ASSERT_TRUE (finished) << finished.error().message;
        const auto padded = (frames + period - 1) / period * period;
        ASSERT_EQ (fs::file_size (raw), padded * 2 * sizeof (float));
        std::vector<float> captured (padded * 2);
        if (!captured.empty()) {
            ASSERT_TRUE (
                std::ifstream (raw, std::ios::binary)
                    .read (
                        reinterpret_cast<char*> (captured.data()),
                        captured.size() * sizeof (float)
                    )
            );
        }
        samples.resize (captured.size(), 0.F);
        EXPECT_EQ (samples, captured);
    }
}
}  // namespace
