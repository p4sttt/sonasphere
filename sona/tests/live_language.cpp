#include <sys/wait.h>
#include <numbers>
#include "live_fixture.hpp"
#include "sona/live.hpp"
namespace
{
using namespace sona;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using test::LiveSession;
using namespace sona::lang;

std::vector<float>
mono_frames (const fs::path& file) {
    std::ifstream        in (file, std::ios::binary);
    std::array<char, 44> hdr{};
    in.read (hdr.data(), hdr.size());
    EXPECT_EQ (std::string_view (hdr.data() + 8, 4), "WAVE");
    std::array<float, 2> frame;
    std::vector<float>   samples;
    while (in.read (reinterpret_cast<char*> (frame.data()), sizeof (frame))) {
        if (frame[0] != frame[1] || !std::isfinite (frame[0])) {
            ADD_FAILURE() << "invalid stereo frame";
            break;
        }
        samples.push_back (frame[0]);
    }
    return samples;
}
TEST_F (LiveSession, ReplStreamsFirstCompositionAtExactSampleOffsets) {
    Session recording (options_, {});
    ASSERT_TRUE (recording.prepare());
    int input[2];
    ASSERT_EQ (pipe (input), 0);
    auto child = fork();
    ASSERT_GE (child, 0);
    if (child == 0) {
        dup2 (input[0], STDIN_FILENO);
        close (input[0]);
        close (input[1]);
        execl (getenv ("SONA_TEST_CLI"), "sona", "--name", "music", nullptr);
        _exit (127);
    }
    close (input[0]);
    std::ifstream file (getenv ("SONA_FIRST_EXAMPLE"));
    std::string   example{ std::istreambuf_iterator<char> (file), {} };
    ASSERT_EQ (
        write (input[1], example.data(), example.size()),
        static_cast<ssize_t> (example.size())
    );
    bool loaded = false, finished = false;
    auto deadline = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < deadline) {
        auto reply = recording.client()->call (proto::Status{});
        if (!reply)
            break;
        auto defs = std::get<proto::StatusInfo> (*reply).defs;
        if (loaded && defs == 0) {
            finished = true;
            break;
        }
        loaded |= defs != 0;
        std::this_thread::sleep_for (25ms);
    }
    EXPECT_TRUE (finished);
    close (input[1]);
    int status = 0;
    ASSERT_EQ (waitpid (child, &status, 0), child);
    ASSERT_TRUE (WIFEXITED (status));
    ASSERT_EQ (WEXITSTATUS (status), 0);
    stop();
    auto samples = mono_frames (dir_ / "out.wav");
    auto first   = std::ranges::find_if (
                       samples,
                       [] (float v) {
                         return v != 0;
                       }
                   ) -
                   samples.begin();
    ASSERT_GT (first, 0);
    ASSERT_LT (size_t (first) + 192000, samples.size());
    // both oscillators start at phase zero. the first nonzero frame follows the onset.
    auto origin = first - 1;
    for (int beat = 0; beat < 8; ++beat) {
        auto start = origin + beat * 24000;
        EXPECT_EQ (samples[start], 0);
        EXPECT_NE (samples[start + 1], 0);
        if (beat)
            EXPECT_EQ (samples[start - 1], 0);
        auto end = start + (beat % 2 ? 2400 : 8880);
        EXPECT_TRUE (
            std::ranges::all_of (
                std::span (samples).subspan (end, start + 24000 - end),
                [] (float v) {
                    return v == 0;
                }
            )
        );
        auto frequency = beat % 4 == 0 ? 110 : 220;
        for (int offset : { 120, 300, 2200 }) {
            auto t    = offset / 48000.;
            auto frac = [] (double pos) {
                return std::expm1 (-4 * pos) / std::expm1 (-4.);
            };
            auto env = t < 0.005 ? frac (t / 0.005) : 1 - frac ((t - 0.005) / 0.18);
            auto osc = std::sin (2 * std::numbers::pi * 880 * t);
            if (beat % 2 == 0)
                osc += std::sin (2 * std::numbers::pi * frequency * t);
            EXPECT_NEAR (double (samples[start + offset]), osc * env * .2, 0.0001);
        }
    }
    EXPECT_TRUE (std::ranges::all_of (std::span (samples).subspan (origin + 192000), [] (float v) {
        return v == 0;
    }));
    if (auto out = getenv ("SONA_REPL_WAV"))
        fs::copy_file (dir_ / "out.wav", out, fs::copy_options::overwrite_existing);
}

TEST_F (LiveSession, ReplacesPendingSnapshotPreservesOldOnErrorAndAbortsOnlyThisPlayer) {
    Session other (options_, {});
    ASSERT_TRUE (other.prepare());
    options_.requested_client = 0;
    Player player (options_);
    Editor editor (player);
    auto   apply = [&] (std::string s) {
        return editor.apply (parse ({ "<repl>", std::move (s) }));
    };
    auto good = [&] (std::string s) {
        auto e = apply (s);
        for (auto& d : e)
            ADD_FAILURE() << d.format();
        return e.empty();
    };
    ASSERT_TRUE (good ("tempo=2_cps\nvoice=tone {110_Hz}\np=[voice]\nplay p"));
    std::this_thread::sleep_for (210ms);
    auto a = player.sounding();
    ASSERT_TRUE (a);
    EXPECT_FALSE (apply ("voice=tone {2_ms}").empty());
    EXPECT_EQ (player.sounding(), a);
    ASSERT_TRUE (good ("voice=tone {220_Hz}\nplay p"));
    ASSERT_TRUE (good ("voice=tone {440_Hz}\nplay p"));
    EXPECT_EQ (player.sounding(), a);
    std::this_thread::sleep_for (550ms);
    auto c = player.sounding();
    ASSERT_NE (c, a);
    ASSERT_TRUE (c);
    EXPECT_EQ (c->statements[c->statements.size() - 2].children[0].children.back().text, "440_Hz");
    ASSERT_TRUE (player.stop());
    std::this_thread::sleep_for (590ms);
    EXPECT_FALSE (player.playing());
    EXPECT_EQ (player.sounding(), c);
    ASSERT_TRUE (good ("play p"));
    std::this_thread::sleep_for (200ms);
    ASSERT_TRUE (good ("voice=tone {880_Hz}\nplay p"));
    auto before = player.sounding();
    ASSERT_TRUE (player.abort());
    std::this_thread::sleep_for (530ms);
    EXPECT_FALSE (player.playing());
    EXPECT_EQ (player.sounding(), before);
    for (auto& msg : player.take_errors())
        ADD_FAILURE() << msg;
    auto tree = other.client()->call (proto::Tree{});
    ASSERT_TRUE (tree);
    EXPECT_EQ (std::get<proto::TreeInfo> (*tree).entries.size(), 3U);
}
TEST_F (LiveSession, EffectOrderAndCurvesReachTheAudioThread) {
    options_.requested_client = 0;
    {
        Player player (options_);
        Editor editor (player);
        auto   parsed = parse ({ "<repl>", R"(instrument dc() { ret 0.2 }
effect plus(input) { ret input + 0.1 }
effect times(input, gain=2) { ret input * gain }
a=dc { effects=[plus {},times {}],length=100_ms }
b=dc { effects=[times {},plus {}],length=100_ms }
c=dc { effects=[times {gain=keypoints [(0_s,0),(0.1_s,1,fadein),(0.2_s,0,fadeout)]}], length=200_ms }
d=dc { effects=[times {gain=keypoints [(0_s,0),(5_ms,1,bezier {out=(0.333333333,0),in=(0.666666667,0)})]}],length=5_ms }
play clip { sequential=[a,b,c,d] })" });
        auto   errors = editor.apply (parsed);
        for (auto& d : errors)
            ADD_FAILURE() << d.format();
        ASSERT_TRUE (errors.empty());
        std::this_thread::sleep_for (650ms);
        for (auto& msg : player.take_errors())
            ADD_FAILURE() << msg;
    }
    stop();
    auto samples = mono_frames (dir_ / "out.wav");
    auto first   = std::ranges::find_if (
                       samples,
                       [] (float v) {
                         return v > 0.1F;
                       }
                   ) -
                   samples.begin();
    ASSERT_LT (size_t (first) + 19440, samples.size());
    EXPECT_NEAR (double (samples[first + 100]), .6, .00001);
    EXPECT_NEAR (double (samples[first + 4900]), .5, .00001);
    double max_error = 0;
    for (int i = 0; i < 9600; ++i) {
        double phase = i < 4800 ? i / 4800. : (9600 - i) / 4800.;
        max_error    = std::max (
            max_error,
            std::abs (double (samples[first + 9600 + i]) / .2 - phase * phase)
        );
    }
    for (int i = 0; i < 240; ++i) {
        auto x = i / 240.;
        max_error =
            std::max (max_error, std::abs (double (samples[first + 19200 + i]) / .2 - x * x * x));
    }
    EXPECT_LE (max_error, .001);
}

TEST_F (LiveSession, NestedClipCutsItsInputAndAnOuterEchoRingsOverTheNextSection) {
    options_.requested_client = 0;
    {
        Player player (options_);
        Editor editor (player);
        auto   p      = parse ({ "<repl>", R"(instrument dc() { ret 0.2 }
p=[dc {length=40_ms}]
wet=p {effects=[echo {delay=100_ms,wet=0.5}]}
tight=clip {parallel=[wet],duration=50_ms}
dry=clip {parallel=[p],duration=50_ms}
ringing=dry {effects=[echo {delay=100_ms,wet=0.5}]}
silence=clip {parallel=[[-]],duration=150_ms}
play clip {sequential=[tight,silence,ringing,dry]})" });
        auto   errors = editor.apply (p);
        for (auto& d : errors)
            ADD_FAILURE() << d.format();
        ASSERT_TRUE (errors.empty());
        std::this_thread::sleep_for (650ms);
    }
    stop();
    auto samples = mono_frames (dir_ / "out.wav");
    auto first   = std::ranges::find_if (
                       samples,
                       [] (float v) {
                         return v > 0.1F;
                       }
                   ) -
                   samples.begin();
    ASSERT_LT (size_t (first) + 16800, samples.size());
    for (int i = 0; i < 16800; ++i) {
        float expected = (i < 1920 || (i >= 9600 && i < 11520) || (i >= 12000 && i < 13920)) ? .2F :
                         (i >= 14400 && i < 16320)                                           ? .1F :
                                                                                               0.F;
        if (std::abs (samples[first + i] - expected) > 0.0001F) {
            FAIL() << "frame " << i << " expected " << expected << " got " << samples[first + i];
        }
    }
}
TEST_F (LiveSession, SampleInstancesOverlapAndKeepTheirStereoChannels) {
    if (!*getenv ("SONA_TEST_SAMPLE"))
        GTEST_SKIP();
    auto          sample = dir_ / "note.wav";
    std::ofstream wav (sample, std::ios::binary);
    auto          put = [&] (unsigned n, int count) {
        for (int i = 0; i < count; ++i)
            wav.put (char ((n >> (i * 8)) & 255));
    };
    wav.write ("RIFF", 4);
    put (36 + 4800 * 4, 4);
    wav.write ("WAVEfmt ", 8);
    put (16, 4);
    put (1, 2);
    put (2, 2);
    put (48000, 4);
    put (192000, 4);
    put (4, 2);
    put (16, 2);
    wav.write ("data", 4);
    put (4800 * 4, 4);
    for (int i = 0; i < 4800; ++i) {
        put (4096, 2);
        put (8192, 2);
    }
    wav.close();
    options_.requested_client = 0;
    {
        Player player (options_);
        Editor editor (player);
        auto   p = parse (
            { dir_ / "set.sona",
              "hit=sample {\"note.wav\"}\ntempo=10_cps\np=[hit,hit]\nplay clip "
              "{parallel=[p],length=140_ms,duration=150_ms}" }
        );
        auto errors = editor.apply (p);
        for (auto& d : errors)
            ADD_FAILURE() << d.format();
        ASSERT_TRUE (errors.empty());
        std::this_thread::sleep_for (420ms);
    }
    stop();
    std::ifstream in (dir_ / "out.wav", std::ios::binary);
    in.seekg (44);
    std::array<float, 2> frame;
    int                  offset = -1;
    while (in.read (reinterpret_cast<char*> (frame.data()), sizeof (frame))) {
        if (offset < 0 && frame[0] == 0)
            continue;
        ++offset;
        float gain = offset >= 6720 ? 0.F : offset >= 2400 ? 2.F : 1.F;
        if (frame[0] != gain * .125F || frame[1] != gain * .25F) {
            FAIL() << "incorrect sample mix at frame " << offset;
        }
    }
    EXPECT_GT (offset, 6720);
}

}  // namespace
