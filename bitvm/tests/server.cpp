#include <gtest/gtest.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <array>
#include <cmath>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <thread>

#include "bitvm/proto/catalog.hpp"
#include "bitvm/proto/codec.hpp"
#include "bitvm/proto/text.hpp"
#include "bitvm/proto/transport.hpp"

extern char** environ;
namespace
{
using namespace bitvm::proto;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
pid_t
spawn_process (std::vector<std::string> args) {
    std::vector<char*> pointers;
    for (auto& arg : args) {
        pointers.push_back (arg.data());
    }
    pointers.push_back (nullptr);
    pid_t pid   = -1;
    auto  error = posix_spawn (&pid, pointers.front(), nullptr, nullptr, pointers.data(), environ);
    if (error) {
        throw std::system_error (error, std::generic_category(), "spawn");
    }
    return pid;
}
int
wait_exit (pid_t pid) {
    int status = 0;
    while (waitpid (pid, &status, 0) < 0) {
        if (errno != EINTR) {
            throw std::system_error (errno, std::generic_category(), "waitpid");
        }
    }
    return WIFEXITED (status) ? WEXITSTATUS (status) : -1;
}
class Connection {
public:
    explicit Connection (Fd fd) : fd_ (std::move (fd)) {
        timeval timeout{ 7, 0 };
        if (setsockopt (fd_.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof (timeout)) < 0) {
            throw std::system_error (errno, std::generic_category(), "recv timeout");
        }
    }
    void
    send (Message message) {
        auto data = encode (message).value();
        ASSERT_TRUE (send_message (fd_.get(), data));
    }
    Message
    read () {
        std::vector<std::byte> bytes;
        auto                   ok = reader_.receive (fd_.get(), bytes);
        if (!ok) {
            throw std::runtime_error (ok.error().detail);
        }
        return decode (bytes).value();
    }
    std::uint8_t
    hello (unsigned requested = 1) {
        send (
            { 1,
              Hello{ kVersionMajor,
                     kVersionMinor,
                     catalog_hash(),
                     static_cast<std::uint8_t> (requested),
                     kEventMask,
                     "test" } }
        );
        return std::get<Welcome> (read().body).client_id;
    }
    CallResult
    call (CallCommand command) {
        send ({ 2, Call{ command } });
        while (true) {
            auto msg = read();
            if (auto* reply = std::get_if<Reply> (&msg.body)) {
                return std::get<CallResult> (reply->outcome);
            }
            events.push_back (std::get<Event> (msg.body).data);
        }
    }
    Fd                     fd_;
    MessageReader          reader_;
    std::vector<EventData> events;
};

class LiveServer : public ::testing::Test {
protected:
    void
    SetUp () override {
        char dir[] = "/tmp/bitvm-live-XXXXXX";
        ASSERT_TRUE (mkdtemp (dir));
        dir_      = dir;
        auto* old = getenv ("XDG_RUNTIME_DIR");
        if (old) {
            old_ = old;
        }
        ASSERT_EQ (setenv ("XDG_RUNTIME_DIR", dir, 1), 0);
        socket_ = socket_path().value();
    }
    void
    start (bool device = false, bool cleanup = false) {
        std::vector<std::string> args{ DAEMON_PATH };
        if (!device) {
            args.insert (args.end(), { "--output", (dir_ / "out.wav").string() });
        }
        if (cleanup) {
            args.push_back ("--free-on-disconnect");
        }
        pid_ = spawn_process (std::move (args));
        for (int i = 0; i < 500; ++i) {
            if (bitvm::proto::connect (socket_)) {
                return;
            }
            int status;
            if (waitpid (pid_, &status, WNOHANG) == pid_) {
                pid_ = -1;
                FAIL() << "daemon exited during startup";
            }
            std::this_thread::sleep_for (10ms);
        }
        FAIL() << "daemon startup timed out";
    }
    void
    stop () {
        ASSERT_GT (pid_, 0);
        EXPECT_EQ (kill (pid_, SIGTERM), 0);
        EXPECT_EQ (wait_exit (pid_), 0);
        pid_ = -1;
        EXPECT_FALSE (fs::exists (socket_));
    }
    void
    TearDown () override {
        if (pid_ > 0) {
            stop();
        }
        if (old_) {
            setenv ("XDG_RUNTIME_DIR", old_->c_str(), 1);
        } else {
            unsetenv ("XDG_RUNTIME_DIR");
        }
        fs::remove_all (dir_);
    }
    Connection
    connect () {
        return Connection (bitvm::proto::connect (socket_).value());
    }
    int
    ctl (std::initializer_list<std::string> args) {
        std::vector<std::string> command{ CTL_PATH };
        command.insert (command.end(), args.begin(), args.end());
        return wait_exit (spawn_process (std::move (command)));
    }
    fs::path                   dir_;
    std::string                socket_;
    std::optional<std::string> old_;
    pid_t                      pid_ = -1;
};

TEST_F (LiveServer, AuditionWritesStereoSineAndDrainsOnShutdown) {
    ASSERT_NO_FATAL_FAILURE (start());
    ASSERT_EQ (ctl ({ "play", GRAPH_PATH }), 0);
    auto client = connect();
    ASSERT_EQ (client.hello(), 1U);
    auto status = std::get<StatusInfo> (client.call (Status{}));
    EXPECT_EQ (status.nodes, 0U);
    EXPECT_EQ (status.defs, 0U);
    EXPECT_GT (status.cpu_avg, 0.F);
    stop();
    std::ifstream        input (dir_ / "out.wav", std::ios::binary);
    std::array<char, 44> header{};
    ASSERT_TRUE (input.read (header.data(), header.size()));
    ASSERT_EQ (std::string_view (header.data(), 4), "RIFF");
    std::array<float, 2>     frame{};
    std::vector<std::size_t> crossings;
    float                    prev = 0, peak = 0;
    std::size_t              i = 0;
    while (input.read (reinterpret_cast<char*> (frame.data()), sizeof (frame))) {
        ASSERT_EQ (frame[0], frame[1]);
        EXPECT_TRUE (std::isfinite (frame[0]));
        if (prev <= 0 && frame[0] > 0) {
            crossings.push_back (i);
        }
        prev = frame[0];
        peak = std::max (peak, std::abs (prev));
        ++i;
    }
    ASSERT_GT (crossings.size(), 170U);
    EXPECT_LT (crossings.size(), 183U);
    EXPECT_NEAR (
        (crossings.size() - 1) * 48000.0 / (crossings.back() - crossings.front()),
        440.0,
        0.1
    );
    EXPECT_GT (peak, 0.19F);
    EXPECT_LE (peak, 0.2F);
    EXPECT_EQ (prev, 0.F);
}
TEST_F (LiveServer, AbsoluteScheduleProducesExactPulseWidth) {
    ASSERT_NO_FATAL_FAILURE (start());
    auto client = connect();
    client.hello();
    const auto graph = assemble_graph ("graph pulse\nout.ar 0 0.25 0.25\n").value();
    const auto def =
        std::get<DefLoaded> (client.call (DefLoad{ encode_graph (graph).value() })).def;
    const auto begin = std::get<StatusInfo> (client.call (Status{})).now_ns + 200000000;
    client.send (
        { 3, Bundle{ begin, { NodeNew{ 0x01000001, def, AddAction::head, 0, false, {} } } } }
    );
    client.send ({ 4, Bundle{ begin + 125000000, { NodeFree{ { 0x01000001 } } } } });
    client.call (Sync{});
    ASSERT_TRUE (client.events.empty());
    EXPECT_EQ (std::get<NEnd> (std::get<Event> (client.read().body).data).id, 0x01000001U);
    stop();
    std::ifstream input (dir_ / "out.wav", std::ios::binary);
    input.seekg (44);
    std::array<float, 2> sample;
    std::size_t          frames = 0;
    bool                 ended  = false;
    while (input.read (reinterpret_cast<char*> (sample.data()), sizeof (sample))) {
        if (sample[0] != 0) {
            ASSERT_FALSE (ended);
            ASSERT_EQ (sample[0], 0.25F);
            ASSERT_EQ (sample[1], sample[0]);
            ++frames;
        } else if (frames) {
            ended = true;
        }
    }
    EXPECT_EQ (frames, 6000U);
}

TEST_F (LiveServer, AuditionOfSustainedGraphLastsExactlyOneAudioSecond) {
    ASSERT_NO_FATAL_FAILURE (start());
    const auto graph = dir_ / "held.bvg";
    std::ofstream (graph) << "graph held\nout.ar 0 0.25 0.25\n";
    ASSERT_EQ (ctl ({ "play", graph.string() }), 0);
    stop();
    std::ifstream input (dir_ / "out.wav", std::ios::binary);
    input.seekg (44);
    std::array<float, 2> sample;
    std::size_t          frames = 0;
    while (input.read (reinterpret_cast<char*> (sample.data()), sizeof (sample))) {
        ASSERT_EQ (sample[0], sample[1]);
        if (sample[0] != 0) {
            ++frames;
        }
    }
    EXPECT_EQ (frames, 48000U);
}
TEST_F (LiveServer, NativeDevicePlaysGraph) {
    if (!getenv ("BITVM_TEST_AUDIO_DEVICE")) {
        GTEST_SKIP() << "native output not enabled";
    }
    ASSERT_NO_FATAL_FAILURE (start (true));
    ASSERT_EQ (ctl ({ "play", GRAPH_PATH }), 0);
    ASSERT_EQ (ctl ({ "status" }), 0);
    stop();
}
TEST_F (LiveServer, DeviceOrFileFailureExitsAndRemovesSocket) {
    pid_ = spawn_process ({ DAEMON_PATH, "--output", (dir_ / "missing/out.wav").string() });
    EXPECT_NE (wait_exit (pid_), 0);
    pid_ = -1;
    EXPECT_FALSE (fs::exists (socket_));
}
TEST_F (LiveServer, ClientOwnershipReconnectResetAndFutureFence) {
    ASSERT_NO_FATAL_FAILURE (start());
    auto a = connect(), b = connect();
    EXPECT_EQ (a.hello (7), 7);
    EXPECT_EQ (b.hello (7), 1);
    a.call (BusAlloc{ BusKind::control, 2 });
    a.call (BufAlloc{ 32, 1 });
    a.send ({ 42, Bundle{ 0, { GroupNew{ 0x07000001 } } } });
    a.send ({ 43, Bundle{ INT64_MAX, { GroupNew{ 0x07000002 } } } });
    a.call (Sync{});
    b.send ({ 9, Bundle{ 0, { GroupNew{ 0x01000001, AddAction::tail, 0x07000001 } } } });
    b.call (Sync{});
    a.fd_.reset();
    auto again = connect();
    ASSERT_EQ (again.hello (7), 7);
    EXPECT_EQ (std::get<TreeInfo> (again.call (Tree{})).entries.size(), 3U);
    again.call (ClientReset{});
    const auto status = std::get<StatusInfo> (again.call (Status{}));
    EXPECT_EQ (status.groups, 1U);
    EXPECT_EQ (status.rt_queue_used, 0U);
    EXPECT_EQ (status.buffers, 0U);
    EXPECT_EQ (std::get<BusAllocated> (again.call (BusAlloc{ BusKind::control, 2 })).base, 0U);
    b.call (Sync{});
    ASSERT_EQ (b.events.size(), 1U);
    EXPECT_EQ (std::get<NEnd> (b.events.front()).id, 0x01000001U);
}
TEST_F (LiveServer, DisconnectWithCleanupFreesOwnedResources) {
    ASSERT_NO_FATAL_FAILURE (start (false, true));
    auto a = connect();
    a.hello();
    a.call (BufAlloc{ 32, 1 });
    a.send ({ 3, Bundle{ INT64_MAX, { GroupNew{ 0x01000001 } } } });
    a.call (Sync{});
    a.fd_.reset();
    auto b = connect();
    ASSERT_EQ (b.hello(), 1);
    auto status = std::get<StatusInfo> (b.call (Status{}));
    EXPECT_EQ (status.buffers, 0U);
    EXPECT_EQ (status.rt_queue_used, 0U);
}
TEST_F (LiveServer, RejectVersionAndKeepConnectionAfterInvalidCallsAndBundles) {
    ASSERT_NO_FATAL_FAILURE (start());
    auto wrong = connect();
    wrong.send ({ 17, Hello{ kVersionMajor, 1, catalog_hash(), 0, 0, "test" } });
    auto rejected = wrong.read();
    EXPECT_EQ (rejected.seq, 17U);
    EXPECT_EQ (std::get<Reject> (rejected.body).code, ErrorCode::version);
    auto wrong_catalog = connect();
    wrong_catalog.send (
        { 18, Hello{ kVersionMajor, kVersionMinor, catalog_hash() ^ 1U, 0, 0, "test" } }
    );
    EXPECT_EQ (std::get<Reject> (wrong_catalog.read().body).code, ErrorCode::version);
    auto client = connect();
    client.hello();
    auto data = encode (Message{ 19, Call{ Status{} } }).value();
    data[12]  = std::byte{ 0x77 };
    ASSERT_TRUE (send_message (client.fd_.get(), data));
    auto reply = std::get<Reply> (client.read().body);
    EXPECT_EQ (reply.opcode, 0x77);
    EXPECT_EQ (std::get<CallError> (reply.outcome).code, ErrorCode::unsupported);
    client.send ({ 20, Bundle{ 0, { GroupNew{ 0x02000001 } } } });
    auto err = std::get<ErrorEvent> (std::get<Event> (client.read().body).data);
    EXPECT_EQ (err.code, ErrorCode::id_range);
    EXPECT_EQ (err.level, 1);
    client.send ({ 21, Bundle{ 0, { GroupNew{ 0x01000001 }, GroupNew{ 0x01000001 } } } });
    client.call (Sync{});
    ASSERT_EQ (client.events.size(), 2U);
    err = std::get<ErrorEvent> (client.events.back());
    EXPECT_EQ (err.code, ErrorCode::exists);
    EXPECT_EQ (err.level, 2);
    EXPECT_EQ (err.index, 1);
    EXPECT_EQ (err.bundle_seq, 21U);
    client.send ({ 30, Bundle{ 1, { GroupNew{ 0x01000002 } } } });
    auto late = std::get<Late> (std::get<Event> (client.read().body).data);
    EXPECT_EQ (late.dropped, 1U);
    EXPECT_EQ (std::get<StatusInfo> (client.call (Status{})).groups, 1U);
}
TEST_F (LiveServer, AsyncLoadReplyPrecedesSyncAndMissingFileIsRecoverable) {
    ASSERT_NO_FATAL_FAILURE (start());
    auto a = connect();
    a.hello();
    a.send ({ 10, Call{ BufLoad{ (dir_ / "missing.wav").string() } } });
    a.send ({ 11, Call{ Sync{} } });
    auto error = a.read();
    EXPECT_EQ (error.seq, 10U);
    EXPECT_TRUE (std::holds_alternative<CallError> (std::get<Reply> (error.body).outcome));
    EXPECT_EQ (a.read().seq, 11U);
    EXPECT_EQ (std::get<StatusInfo> (a.call (Status{})).buffers, 0U);
}
TEST_F (LiveServer, SampleScoreMatchesOfflineWavAndSourcePcmInBothChannels) {
    if (!TEST_SAMPLE_LOADING) {
        GTEST_SKIP() << "sample loading disabled";
    }
    ASSERT_NO_FATAL_FAILURE (start());
    const fs::path score = fs::path (GRAPH_PATH).parent_path() / "sample.bvs";
    ASSERT_EQ (ctl ({ "--client", "1", "run", score.string() }), 0);
    auto client = connect();
    client.hello();
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::get<StatusInfo> (client.call (Status{})).nodes) {
        ASSERT_LT (std::chrono::steady_clock::now(), deadline);
        std::this_thread::sleep_for (5ms);
    }
    stop();
    const auto offline = dir_ / "offline.wav";
    ASSERT_EQ (
        wait_exit (
            spawn_process ({ RENDER_PATH, "--duration", "0.2", score.string(), offline.string() })
        ),
        0
    );
    std::ifstream source (score.parent_path() / "pluck.wav", std::ios::binary);
    std::ifstream ref (offline, std::ios::binary);
    std::ifstream live (dir_ / "out.wav", std::ios::binary);
    source.seekg (44);
    ref.seekg (44);
    live.seekg (44);
    using Frame = std::array<float, 2>;
    const Frame silence{};
    Frame       heard{};
    do {
        ASSERT_TRUE (live.read (reinterpret_cast<char*> (heard.data()), sizeof (heard)));
    } while (heard == silence);
    std::array<std::int16_t, 2> current, next;
    ASSERT_TRUE (source.read (reinterpret_cast<char*> (current.data()), sizeof (current)));
    for (unsigned i = 0; i < 4800; ++i) {
        if (i + 1 < 4800) {
            ASSERT_TRUE (source.read (reinterpret_cast<char*> (next.data()), sizeof (next)));
        } else {
            next = current;
        }
        for (unsigned half = 0; half < 2; ++half) {
            if (i || half) {
                ASSERT_TRUE (live.read (reinterpret_cast<char*> (heard.data()), sizeof (heard)));
            }
            Frame rendered;
            ASSERT_TRUE (ref.read (reinterpret_cast<char*> (rendered.data()), sizeof (rendered)));
            ASSERT_EQ (heard, rendered);
            for (unsigned ch = 0; ch < 2; ++ch) {
                const float pcm = half ? (current[ch] + next[ch]) / 65536.F : current[ch] / 32768.F;
                ASSERT_EQ (heard[ch], pcm) << i << " channel " << ch;
            }
        }
        current = next;
    }
    EXPECT_EQ (ref.peek(), std::char_traits<char>::eof());
    while (live.read (reinterpret_cast<char*> (heard.data()), sizeof (heard))) {
        ASSERT_EQ (heard, silence);
    }
}

TEST_F (LiveServer, ScriptLoadsSampleRelativeToItsDirectory) {
    ASSERT_NO_FATAL_FAILURE (start());
    auto script = dir_ / "script.bvs";
    // one frame of mono pcm16 at 48000 hz.
    const unsigned char wave[] = { 'R', 'I', 'F', 'F', 38, 0,   0, 0, 'W', 'A', 'V', 'E',
                                   'f', 'm', 't', ' ', 16, 0,   0, 0, 1,   0,   1,   0,
                                   128, 187, 0,   0,   0,  119, 1, 0, 2,   0,   16,  0,
                                   'd', 'a', 't', 'a', 2,  0,   0, 0, 1,   0 };
    std::ofstream (dir_ / "sample.wav", std::ios::binary)
        .write (reinterpret_cast<const char*> (wave), sizeof (wave));
    std::ofstream (script) << "call buf.load path=sample.wav\n";
    EXPECT_EQ (ctl ({ "run", script.string() }), TEST_SAMPLE_LOADING ? 0 : 1);
    auto client = connect();
    client.hello();
    EXPECT_EQ (
        std::get<StatusInfo> (client.call (Status{})).buffers,
        TEST_SAMPLE_LOADING ? 1U : 0U
    );
}
TEST_F (LiveServer, SilentHandshakeExpiresAndWrongDirectionClosesOnlyThatPeer) {
    ASSERT_NO_FATAL_FAILURE (start());
    auto silent = connect(), wrong = connect();
    wrong.send ({ 22, Call{ Status{} } });
    EXPECT_THROW (wrong.read(), std::runtime_error);
    auto other = connect();
    other.hello();
    other.call (Status{});
    std::vector<std::byte> bytes;
    auto                   closed = silent.reader_.receive (silent.fd_.get(), bytes);
    ASSERT_FALSE (closed);
    EXPECT_EQ (closed.error().kind, TransportErrc::closed);
    other.call (Status{});
}
#ifdef __APPLE__
TEST_F (LiveServer, PartialStreamFramesDoNotBlockOtherClients) {
    ASSERT_NO_FATAL_FAILURE (start());
    auto partial = connect(), other = connect();
    auto data =
        encode (
            Message{ 13, Hello{ kVersionMajor, kVersionMinor, catalog_hash(), 3, 0, "partial" } }
        )
            .value();
    ASSERT_EQ (::send (partial.fd_.get(), data.data(), 1, 0), 1);
    other.hello();
    other.call (Status{});
    ASSERT_EQ (
        ::send (partial.fd_.get(), data.data() + 1, data.size() - 1, 0),
        static_cast<ssize_t> (data.size() - 1)
    );
    EXPECT_EQ (std::get<Welcome> (partial.read().body).client_id, 3U);
    std::array<char, 4> invalid{};
    ASSERT_EQ (::send (partial.fd_.get(), invalid.data(), 4, 0), 4);
    EXPECT_THROW (partial.read(), std::runtime_error);
    other.call (Status{});
}
#endif
}  // namespace
