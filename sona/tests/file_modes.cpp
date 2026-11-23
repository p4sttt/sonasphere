#include <fcntl.h>
#include <sys/wait.h>
#include <numbers>
#include "live_fixture.hpp"

namespace
{
using namespace sona;
using namespace std::chrono_literals;
using test::LiveSession;
namespace fs = std::filesystem;

std::string
contents (const fs::path& path) {
    std::ifstream in (path, std::ios::binary);
    return { std::istreambuf_iterator<char> (in), {} };
}
std::vector<float>
samples (const fs::path& path) {
    std::ifstream        in (path, std::ios::binary);
    std::array<char, 44> header{};
    in.read (header.data(), header.size());
    EXPECT_EQ (std::string_view (header.data() + 8, 4), "WAVE");
    EXPECT_EQ (static_cast<unsigned char> (header[20]), 3);
    EXPECT_EQ (static_cast<unsigned char> (header[22]), 2);
    EXPECT_EQ (
        static_cast<unsigned char> (header[24]) + 256U * static_cast<unsigned char> (header[25]),
        48000U
    );
    std::array<float, 2> pair;
    std::vector<float>   result;
    while (in.read (reinterpret_cast<char*> (pair.data()), sizeof (pair))) {
        if (!std::isfinite (pair[0]) || pair[0] != pair[1]) {
            ADD_FAILURE() << "invalid stereo frame";
            break;
        }
        result.push_back (pair[0]);
    }
    return result;
}
class Cli {
    pid_t pid_   = -1;
    int   input_ = -1;

public:
    Cli (const fs::path& errors, std::vector<std::string> args) {
        std::vector<char*> argv{ getenv ("SONA_TEST_CLI") };
        for (auto& arg : args)
            argv.push_back (arg.data());
        argv.push_back (nullptr);
        int pipefd[2];
        if (pipe (pipefd) < 0)
            return;
        pid_ = fork();
        if (pid_ == 0) {
            int fd = open (errors.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (fd < 0 || dup2 (fd, STDERR_FILENO) < 0 || dup2 (pipefd[0], STDIN_FILENO) < 0)
                _exit (126);
            close (fd);
            close (pipefd[0]);
            close (pipefd[1]);
            execv (argv[0], argv.data());
            _exit (127);
        }
        close (pipefd[0]);
        input_ = pipefd[1];
    }
    void
    send (const std::string& command) {
        ASSERT_EQ (write (input_, command.data(), command.size()), ssize_t (command.size()));
    }
    int
    wait () {
        if (pid_ < 0)
            return -1;
        int status;
        for (int i = 0; i < 1000; ++i) {
            if (waitpid (pid_, &status, WNOHANG) == pid_) {
                pid_ = -1;
                return WIFEXITED (status) ? WEXITSTATUS (status) : -1;
            }
            std::this_thread::sleep_for (10ms);
        }
        return -1;
    }
    void
    interrupt () {
        if (pid_ > 0)
            kill (pid_, SIGINT);
    }
    void
    eof () {
        if (input_ >= 0)
            close (std::exchange (input_, -1));
    }
    ~Cli () {
        eof();
        if (pid_ > 0) {
            kill (pid_, SIGKILL);
            waitpid (pid_, nullptr, 0);
        }
    }
};
bool
appears (const fs::path& path, const std::string& needle) {
    for (int i = 0; i < 300; ++i) {
        if (contents (path).find (needle) != std::string::npos)
            return true;
        std::this_thread::sleep_for (10ms);
    }
    return false;
}

TEST_F (LiveSession, OfflineFirstFileHasEightAttacksAndFinalSilence) {
    Cli run (
        dir_ / "errors",
        { "--render", (dir_ / "out.wav").string(), getenv ("SONA_FIRST_EXAMPLE") }
    );
    ASSERT_EQ (run.wait(), 0) << contents (dir_ / "errors");
    auto data = samples (dir_ / "out.wav");
    ASSERT_EQ (data.size(), 192000U);
    for (int i = 0; i < 192000; ++i) {
        int    beat = i / 24000, offset = i % 24000;
        double t   = offset / 48000.;
        auto   env = [] (double x) {
            return std::expm1 (-4 * x) / std::expm1 (-4.);
        };
        double level = t < .005 ? env (t / .005) : 1 - env ((t - .005) / .18);
        auto   sine  = [&] (double hz) {
            return std::sin (2 * std::numbers::pi * hz * t);
        };
        double expected = offset < 2400 ? sine (880) : 0;
        if (beat % 2 == 0 && offset < 8880)
            expected += sine (beat % 4 == 0 ? 110 : 220);
        if (std::abs (double (data[i]) - expected * level * .2) > .00012)
            FAIL() << "incorrect mix at frame " << i;
    }
}

TEST_F (LiveSession, OfflineTailOverlapsNextSectionAndSurvivesItsEnd) {
    auto        src = dir_ / "music.sona", wav = dir_ / "out.wav";
    std::string defs = R"(instrument dc() { ret 0.2 }
p=[dc {length=40_ms}]
tight=clip {parallel=[p {effects=[echo {delay=30_ms}]}],duration=50_ms}
dry=clip {parallel=[p],duration=50_ms}
ringing=dry {effects=[echo {delay=30_ms}]}
limited=ringing {length=60_ms}
next=dc {length=10_ms}
)";
    for (auto [part, end] :
         { std::pair{ "tight", 2880 }, { "ringing", 3360 }, { "limited", 2880 } }) {
        std::ofstream (src) << defs << "play clip {sequential=[" << part << ",next]}\n";
        Cli run (dir_ / "errors", { "--render", wav.string(), src.string() });
        ASSERT_EQ (run.wait(), 0) << contents (dir_ / "errors");
        auto data = samples (wav);
        ASSERT_EQ (data.size(), size_t (end));
        for (int i = 0; i < end; ++i) {
            double expect = (i < 1920 || (i >= 2400 && i < 2880)) ? .2 : 0.;
            if (i >= 1440 && (std::string_view (part) != "tight" || i < 2400))
                expect += .1;
            if (std::abs (double (data[i]) - expect) > .00001)
                FAIL() << part << " frame " << i;
        }
    }
}

TEST_F (LiveSession, InvalidRendersLeaveDestinationAlone) {
    auto src = dir_ / "music.sona", wav = dir_ / "out.wav", log = dir_ / "errors";
    for (auto [program, message] : { std::pair{ "part=[tone {}]\nplay part", "no finite end" },
                                     { "part=[tone {}]", "no composition" } }) {
        std::ofstream (src) << program;
        Cli run (log, { "--render", wav.string(), src.string() });
        EXPECT_EQ (run.wait(), 1);
        EXPECT_NE (contents (log).find (message), std::string::npos);
        EXPECT_FALSE (fs::exists (wav));
    }
    std::ofstream (wav) << "untouched";
    Cli run (log, { "--render", wav.string(), src.string() });
    EXPECT_EQ (run.wait(), 1);
    EXPECT_EQ (contents (wav), "untouched");
}

TEST_F (LiveSession, FiniteFileWaitsForItsFinalVoice) {
    Session recording (options_, {});
    ASSERT_TRUE (recording.prepare());
    auto src = dir_ / "file.sona";
    std::ofstream (src) << "instrument dc() {ret 0.2}\np=[-,dc {length=50_ms}]\n"
                           "play clip {parallel=[p],tempo=2_cps,duration=300_ms}\n";
    Cli run (dir_ / "errors", { "--name", "music", src.string() });
    ASSERT_EQ (run.wait(), 0) << contents (dir_ / "errors");
    stop();
    auto data = samples (dir_ / "out.wav");
    EXPECT_EQ (
        std::ranges::count_if (
            data,
            [] (float x) {
                return x > .1F;
            }
        ),
        2400
    );
}
TEST_F (LiveSession, WatchPreservesPhaseAndRestartsWithTheEditedIntro) {
    Session recording (options_, {});
    ASSERT_TRUE (recording.prepare());
    auto src = dir_ / "watch.sona", log = dir_ / "errors";
    auto set = [&] (int version) {
        std::ofstream (dir_ / "edit")
            << "tempo=2_cps\ninstrument dc(level=0.1) {ret level}\n"
               "one=dc {level=0."
            << version << ",length=50_ms}\ntwo=dc {level=0." << version + 1
            << ",length=50_ms}\n"
               "intro=clip {parallel=[[one]],duration=1_bar}\nplay clip "
               "{sequential=[intro,[two,two]]}\n";
        fs::rename (dir_ / "edit", src);
    };
    set (1);
    Cli  run (log, { "--name", "music", "--watch", src.string() });
    bool loaded = false;
    for (int i = 0; i < 300 && !loaded; ++i) {
        auto status = recording.client()->call (proto::Status{});
        ASSERT_TRUE (status);
        loaded = std::get<proto::StatusInfo> (*status).defs != 0;
        std::this_thread::sleep_for (10ms);
    }
    ASSERT_TRUE (loaded);
    std::this_thread::sleep_for (780ms);
    std::ofstream (src) << "a=tone {length=80_Hz}\nb=tone {length=40_Hz}\n";
    ASSERT_TRUE (appears (log, "Previous version is still playing."));
    EXPECT_NE (contents (log).find ("watch.sona:1:"), std::string::npos);
    EXPECT_NE (contents (log).find ("watch.sona:2:"), std::string::npos);
    EXPECT_NE (contents (log).find ("help:"), std::string::npos);
    std::this_thread::sleep_for (580ms);
    set (3);
    std::this_thread::sleep_for (1500ms);
    run.interrupt();
    ASSERT_EQ (run.wait(), 0) << contents (log);
    stop();
    auto                             data = samples (dir_ / "out.wav");
    std::vector<std::pair<int, int>> attacks;
    for (size_t i = 1; i < data.size(); ++i)
        if (data[i - 1] == 0 && data[i] > .05F)
            attacks.emplace_back (int (i), int (std::lround (data[i] * 10.F)));
    ASSERT_GE (attacks.size(), 7U);
    auto origin = attacks.front().first;
    ASSERT_EQ (attacks.front().second, 1);
    auto intro = std::ranges::find (attacks, 3, &std::pair<int, int>::second);
    ASSERT_NE (intro, attacks.end());
    EXPECT_EQ ((intro->first - origin) % 24000, 0);
    int expected = origin + 24000;
    for (auto it = attacks.begin() + 1; it < intro; ++it, expected += 12000)
        EXPECT_EQ (*it, std::make_pair (expected, 2));
    EXPECT_EQ (intro->first, expected);
    expected = intro->first + 24000;
    ASSERT_NE (intro + 1, attacks.end());
    for (auto it = intro + 1; it != attacks.end(); ++it, expected += 12000)
        EXPECT_EQ (*it, std::make_pair (expected, 4));
}
TEST_F (LiveSession, ReplSavesEnteredSnapshotAndRelocatesModuleAndSamplePaths) {
    if (!*getenv ("SONA_TEST_SAMPLE"))
        GTEST_SKIP();
    Session recording (options_, {});
    ASSERT_TRUE (recording.prepare());
    auto src = dir_ / "source", dst = dir_ / "saved", log = dir_ / "errors";
    fs::create_directory (src);
    fs::create_directory (dst);
    fs::copy_file (getenv ("SONA_TEST_SAMPLE"), src / "hit.wav");
    std::ofstream (src / "kits.sona") << "hit=sample {\"hit.wav\"}\n";
    // a second, silent wav makes a collapsed index audible in the comparison.
    auto silent = contents (src / "hit.wav");
    auto chunk  = silent.find ("data");
    ASSERT_NE (chunk, std::string::npos);
    std::fill (silent.begin() + chunk + 8, silent.end(), 0);
    std::ofstream (src / "quiet.wav", std::ios::binary) << silent;
    std::ofstream (dst / "hit.wav", std::ios::binary) << silent;
    std::ofstream (dst / "quiet.wav", std::ios::binary) << contents (src / "hit.wav");
    std::ofstream (dst / "prelude.sona") << "path_join=0\n";
    std::ofstream (src / "full.sona") << "v=tone {330_Hz}\nfn load(path) {ret sample "
                                         "{path}}\npaths=array [\"hit.wav\",\"quiet.wav\"]\n";
    std::ofstream (dst / "kits.sona") << "wrong=0\n";
    std::ofstream (src / "set.sona") << R"(// portable set
import kits::hit as kit_hit
import full
path_join = 1
file = "hit.wav"
fn choose(i) {ret sample {full::paths[i]}}
left = choose(0)
right = choose(1)
fn own(path) {ret sample {path}}
mine = own(file)
shared_file = full::load(file)
voice=tone {110_Hz}
tempo=1_cps
song=clip {parallel=[[kit_hit,mine,shared_file,full::v,voice,left,right]],duration=2_bars}
play song
)";
    std::ofstream (src / "defs.sona") << "changed=1\n";
    std::ofstream (src / "bad.sona")
        << "fn unused() {ret sample {\"missing.wav\"}}\nplay [tone {}]\n";
    Cli  repl (log, { "--name", "music" });
    auto cmd = [&] (std::string action, fs::path path) {
        repl.send (":" + action + " \"" + path.string() + "\"\n");
    };
    cmd ("save", dst / "empty.sona");
    ASSERT_TRUE (appears (log, "no snapshot"));
    cmd ("load", src / "set.sona");
    std::this_thread::sleep_for (420ms);
    repl.send ("voice=tone {220_Hz}\nplay song\n");
    cmd ("save", dst / "old.sona");
    ASSERT_TRUE (appears (dst / "old.sona", "110_Hz"));
    EXPECT_NE (contents (dst / "old.sona").find ("// portable set\n"), std::string::npos);
    EXPECT_NE (contents (dst / "old.sona").find ("full::paths[i]"), std::string::npos);
    cmd ("load", src / "bad.sona");
    ASSERT_TRUE (appears (log, "Previous version is still playing."));
    cmd ("load", src / "defs.sona");
    std::this_thread::sleep_for (1150ms);
    cmd ("save", dst / "new.sona");
    ASSERT_TRUE (appears (dst / "new.sona", "220_Hz"));
    repl.send (":stop\n");
    std::this_thread::sleep_for (1200ms);
    cmd ("save", dst / "stopped.sona");
    ASSERT_TRUE (appears (dst / "stopped.sona", "220_Hz"));
    EXPECT_EQ (contents (dst / "new.sona"), contents (dst / "stopped.sona"));
    EXPECT_FALSE (fs::exists (dst / "empty.sona"));
    cmd ("load", dst / "old.sona");
    std::this_thread::sleep_for (420ms);
    cmd ("save", dst / "again.sona");
    ASSERT_TRUE (appears (dst / "again.sona", "110_Hz"));
    repl.eof();
    ASSERT_EQ (repl.wait(), 0);
    for (auto file : { src / "set.sona", dst / "again.sona" }) {
        Cli run (log, { "--render", (file.string() + ".wav"), file.string() });
        ASSERT_EQ (run.wait(), 0) << contents (log);
    }
    EXPECT_EQ (contents (src / "set.sona.wav"), contents (dst / "again.sona.wav"));
}
}  // namespace
