#include <gtest/gtest.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <thread>
#include "sona/calendar.hpp"
#include "sona/graph.hpp"

namespace
{
using namespace sona;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
class LiveSession : public ::testing::Test {
protected:
    fs::path                   dir_;
    std::optional<std::string> previous_;
    ConnectionOptions          options_;
    void
    SetUp () override {
        char path[] = "/tmp/sona-live-XXXXXX";
        ASSERT_TRUE (mkdtemp (path));
        dir_ = path;
        if (auto old = getenv ("XDG_RUNTIME_DIR")) {
            previous_ = old;
        }
        ASSERT_EQ (setenv ("XDG_RUNTIME_DIR", path, 1), 0);
        options_ = { "music", true, (dir_ / "daemon").string(), 255 };
        std::ofstream script (options_.executable);
        script << "#!/bin/sh\necho $$ > \"$XDG_RUNTIME_DIR/pid\"\nexec \"$SONA_TEST_DAEMON\" "
                  "--output \"$XDG_RUNTIME_DIR/out.wav\" \"$@\"\n";
        script.close();
        fs::permissions (options_.executable, fs::perms::owner_all);
    }
    void
    stop () {
        std::ifstream pidfile (dir_ / "pid");
        pid_t         pid = 0;
        if (!(pidfile >> pid)) {
            return;
        }
        ASSERT_GT (pid, 1);
        EXPECT_EQ (kill (pid, SIGTERM), 0);
        for (int i = 0; i < 500 && kill (pid, 0) == 0; ++i) {
            std::this_thread::sleep_for (10ms);
        }
        EXPECT_EQ (kill (pid, 0), -1);
        fs::remove (dir_ / "pid");
    }
    void
    TearDown () override {
        stop();
        if (previous_) {
            setenv ("XDG_RUNTIME_DIR", previous_->c_str(), 1);
        } else {
            unsetenv ("XDG_RUNTIME_DIR");
        }
        fs::remove_all (dir_);
    }
};

Scene
scene () {
    using proto::Rate;
    GraphBuilder voice ("click");
    auto         value = voice.parameter ("level", 0.5F).value();
    auto         bus   = voice.parameter ("bus", 0).value();
    auto         zero  = voice.constant (0).value();
    auto         envelope =
        voice
            .unit (
                "env_perc",
                Rate::ar,
                { zero, voice.constant (0.025F).value(), value, zero, voice.constant (1).value() }
            )
            .value()[0];
    voice.unit ("out", Rate::ar, { bus, envelope }).value();
    GraphBuilder fx ("route");
    auto         input = fx.unit ("in", Rate::ar, { fx.parameter ("bus", 0).value() }).value()[0];
    auto         channel =
        fx.unit ("mul", Rate::ar, { input, fx.parameter ("gain", 1).value() }).value()[0];
    fx.unit ("out", Rate::ar, { fx.constant (0).value(), channel, channel }).value();
    Scene s;
    s.definitions = { voice.finish().value(), fx.finish().value() };
    s.buses       = { { proto::BusKind::audio, 1 } };
    s.buffers     = { proto::BufAlloc{ 128, 1 } };
    s.parents     = { {}, 0 };
    s.effects     = { { 1, 0, { { 0, BusRef{ 0 } } } } };
    return s;
}
Trigger
click (float level) {
    return { 0, 1, { { 0, level }, { 1, BusRef{ 0 } } } };
}
TEST_F (LiveSession, MetronomeThroughSeparateDaemonProducesFourExactStereoOnsets) {
    auto external      = options_;
    external.autostart = false;
    EXPECT_FALSE (Client::connect (external));
    EXPECT_FALSE (fs::exists (dir_ / "pid"));
    Session session (options_, scene());
    auto    ok = session.prepare();
    ASSERT_TRUE (ok) << ok.error();
    ASSERT_EQ (session.client()->welcome().client_id, 255);
    auto     pattern = std::make_shared<Pattern> ([] (Window w) {
        std::vector<TimedEvent> events;
        for (Tick t = w.begin; t < w.end && t < 4; ++t) {
            events.push_back ({ t, click (t % 2 ? 0.25F : 0.5F) });
        }
        return events;
    });
    auto     origin  = monotonic_ns() + 200000000;
    auto     clock   = Calendar::create ({ origin, 1, 125000000, 4, 150000000 }, pattern).value();
    unsigned ended   = 0;
    while (ended < 4 && monotonic_ns() < origin + 3000000000) {
        auto r = clock->tick (session);
        ASSERT_TRUE (r) << r.error();
        for (auto& e : clock->take_events()) {
            EXPECT_EQ (e.missed, 0U);
            ASSERT_FALSE (std::holds_alternative<proto::ErrorEvent> (e.data));
            if (auto l = std::get_if<proto::Late> (&e.data)) {
                EXPECT_EQ (l->dropped, 0U);
            }
            ended += std::holds_alternative<proto::NEnd> (e.data);
        }
        std::this_thread::sleep_for (10ms);
    }
    ASSERT_EQ (ended, 4U);
    stop();
    std::ifstream        in (dir_ / "out.wav", std::ios::binary);
    std::array<char, 44> header;
    ASSERT_TRUE (in.read (header.data(), header.size()));
    EXPECT_EQ (std::string_view (header.data(), 4), "RIFF");
    std::vector<unsigned> starts;
    std::vector<float>    peaks;
    std::array<float, 2>  frame;
    float                 previous = 0;
    unsigned              index    = 0;
    while (in.read (reinterpret_cast<char*> (frame.data()), sizeof (frame))) {
        ASSERT_EQ (frame[0], frame[1]);
        ASSERT_TRUE (std::isfinite (frame[0]));
        if (frame[0] > 0 && !previous) {
            starts.push_back (index);
            peaks.push_back (frame[0]);
        }
        previous = frame[0];
        ++index;
    }
    ASSERT_EQ (starts.size(), 4U);
    for (unsigned i = 0; i < 4; ++i) {
        EXPECT_EQ (starts[i] - starts[0], i * 6000U);
        EXPECT_NEAR (static_cast<double> (peaks[i]), i % 2 ? 0.25 : 0.5, 0.001);
    }
    if (auto output = getenv ("SONA_TEST_WAV")) {
        fs::copy_file (dir_ / "out.wav", output, fs::copy_options::overwrite_existing);
    }
}

TEST_F (LiveSession, RebuildsAfterSocketLossAndDaemonRestartWithoutDuplicatingResources) {
    Session session (options_, scene(), AttachMode::reset_range);
    auto    check = [&] (unsigned extra = 0) {
        auto r = session.prepare();
        ASSERT_TRUE (r) << r.error();
        auto& client = *session.client();
        auto  q1     = client.request (proto::Status{}).value();
        auto  q2     = client.request (proto::Tree{}).value();
        auto  tree   = std::get<proto::TreeInfo> (client.wait (q2).value());
        auto  status = std::get<proto::StatusInfo> (client.wait (q1).value());
        EXPECT_EQ (tree.entries.size(), 4U);
        EXPECT_EQ (status.buffers, 1U + extra);
        EXPECT_EQ (status.defs, 2U + extra);
        EXPECT_FALSE (client.wait (q1));
    };
    ASSERT_NO_FATAL_FAILURE (check());
    // another connection cannot claim the scene's dedicated range.
    Session other (options_, scene(), AttachMode::reset_range);
    EXPECT_FALSE (other.prepare());
    auto old = session.client()->reserve_node().value();
    EXPECT_EQ (old >> 24, 255U);
    proto::Bundle b{ 0, { proto::GroupNew{ old, proto::AddAction::head, 0 } } };
    ASSERT_TRUE (session.client()->send (b));
    EXPECT_FALSE (session.client()->send (b));
    ASSERT_TRUE (session.client()->send ({ 0, { proto::NodeFree{ { old } } } }));
    ASSERT_TRUE (session.client()->call (proto::Sync{}));
    EXPECT_EQ (session.client()->reserve_node().value(), old);
    session.disconnect();
    ASSERT_NO_FATAL_FAILURE (check());
    stop();
    auto foreign             = options_;
    foreign.requested_client = 1;
    auto first               = Client::connect (foreign).value();
    ASSERT_TRUE (first->call (proto::BufAlloc{ 64, 1 }));
    ASSERT_TRUE (first->call (proto::BusAlloc{ proto::BusKind::audio, 1 }));
    ASSERT_TRUE (
        first->call (proto::DefLoad{ proto::encode_graph (scene().definitions[0]).value() })
    );
    ASSERT_NO_FATAL_FAILURE (check (1));
    // use the newly assigned buffer number as a measurable input.
    auto note                = click (0);
    note.parameters[0].value = BufferRef{ 0 };
    std::array<MusicalEvent, 2> events{ Adjust{ 0, { { 1, 0.5F } }, 0 }, note };
    ASSERT_TRUE (session.play (0, events));
    ASSERT_TRUE (session.client()->call (proto::Sync{}));
    bool ended    = false;
    auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!ended && std::chrono::steady_clock::now() < deadline) {
        ASSERT_TRUE (session.client()->poll_events());
        for (auto& event : session.client()->take_events()) {
            ASSERT_FALSE (std::holds_alternative<proto::ErrorEvent> (event.data));
            ended |= std::holds_alternative<proto::NEnd> (event.data);
        }
        std::this_thread::sleep_for (5ms);
    }
    ASSERT_TRUE (ended);
    stop();
    std::ifstream wav (dir_ / "out.wav", std::ios::binary);
    wav.seekg (44);
    std::array<float, 2> frame{};
    float                peak = 0;
    while (wav.read (reinterpret_cast<char*> (frame.data()), sizeof (frame))) {
        peak = std::max (peak, frame[0]);
    }
    EXPECT_NEAR (static_cast<double> (peak), 0.5, 0.001);
}

TEST_F (LiveSession, AutomaticSessionsPreserveAnOrphanAndReattachTheirOwnScene) {
    auto startup       = ConnectionOptions{};
    startup.executable = options_.executable;
    auto old           = Client::connect (startup).value();
    auto id            = old->reserve_node().value();
    ASSERT_TRUE (old->send ({ 0, { proto::GroupNew{ id, proto::AddAction::tail, 0 } } }));
    ASSERT_TRUE (old->call (proto::BufAlloc{ 16, 1 }));
    ASSERT_TRUE (old->call (proto::Sync{}));
    old.reset();
    pid_t daemon = 0;
    ASSERT_TRUE (std::ifstream (dir_ / "pid") >> daemon);
    EXPECT_EQ (getsid (daemon), daemon);
    EXPECT_NE (getpgrp(), getpgid (daemon));
    Session one ({}, scene()), two ({}, scene());
    auto    ready = one.prepare();
    ASSERT_TRUE (ready) << ready.error();
    auto owner = one.client()->welcome().client_id;
    EXPECT_EQ (owner, id >> 24);
    ASSERT_TRUE (two.prepare());
    EXPECT_NE (two.client()->welcome().client_id, owner);
    auto snapshot = [&] {
        return std::get<proto::TreeInfo> (two.client()->call (proto::Tree{}).value());
    };
    auto before  = snapshot();
    auto buffers = [&] {
        return std::get<proto::StatusInfo> (two.client()->call (proto::Status{}).value()).buffers;
    };
    EXPECT_EQ (buffers(), 3U);
    EXPECT_NE (std::ranges::find (before.entries, id, &proto::TreeEntry::id), before.entries.end());
    one.disconnect();
    ASSERT_TRUE (one.prepare());
    EXPECT_EQ (one.client()->welcome().client_id, owner);
    EXPECT_EQ (snapshot(), before);
    EXPECT_EQ (buffers(), 3U);
    auto broken_scene = scene();
    broken_scene.parents.push_back (999);
    Session broken ({}, broken_scene);
    EXPECT_FALSE (broken.prepare());
    EXPECT_EQ (snapshot(), before);
    EXPECT_EQ (buffers(), 3U);
    stop();
    // a different client gets the original number on the replacement daemon.
    auto taken = Client::connect (startup).value();
    ASSERT_EQ (taken->welcome().client_id, owner);
    auto foreign = taken->reserve_node().value();
    ASSERT_TRUE (taken->send ({ 0, { proto::GroupNew{ foreign, proto::AddAction::tail, 0 } } }));
    ASSERT_TRUE (taken->call (proto::Sync{}));
    ASSERT_TRUE (one.prepare());
    EXPECT_NE (one.client()->welcome().client_id, owner);
    auto subtree = taken->call (proto::Tree{ foreign, 0 });
    ASSERT_TRUE (subtree);
    EXPECT_EQ (std::get<proto::TreeInfo> (*subtree).entries.size(), 1U);
}

TEST_F (LiveSession, DroppedOnsetIncreasesLookaheadAndKeepsUnconfirmedIdUnavailable) {
    Session session (options_, scene());
    ASSERT_TRUE (session.prepare());
    auto empty = std::make_shared<Pattern> ([] (Window) {
        return std::vector<TimedEvent>{};
    });
    auto c     = Calendar::create ({ monotonic_ns() + 1000000000, 1, 100000000, 4 }, empty).value();
    ASSERT_TRUE (c->tick (session));
    auto  before = c->lookahead_ns();
    auto& client = *session.client();
    auto  id     = client.reserve_node().value();
    ASSERT_TRUE (client.send (
        { monotonic_ns() - 1000000000, { proto::GroupNew{ id, proto::AddAction::head, 0 } } }
    ));
    bool late     = false;
    auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!late && std::chrono::steady_clock::now() < deadline) {
        ASSERT_TRUE (c->tick (session));
        for (const auto& event : c->take_events()) {
            if (auto l = std::get_if<proto::Late> (&event.data)) {
                late = l->dropped > 0;
            }
        }
        std::this_thread::sleep_for (10ms);
    }
    EXPECT_TRUE (late);
    EXPECT_GT (c->lookahead_ns(), before);
    EXPECT_NE (client.reserve_node().value(), id);
}

TEST_F (LiveSession, RestoresFileSliceFromItsPathOnCleanDaemon) {
    auto path = getenv ("SONA_TEST_SAMPLE");
    if (!path || !*path) {
        GTEST_SKIP() << "sample loading is disabled";
    }
    auto s    = scene();
    s.buffers = { proto::BufLoad{ path, 1, 8 } };
    Session session (options_, std::move (s));
    ASSERT_TRUE (session.prepare());
    stop();
    ASSERT_TRUE (session.prepare());
    EXPECT_EQ (
        std::get<proto::StatusInfo> (session.client()->call (proto::Status{}).value()).buffers,
        1U
    );
}

TEST_F (LiveSession, FailedRestoreReleasesPartialSceneAndLeavesOtherOwnerIntact) {
    Session one (options_, scene());
    ASSERT_TRUE (one.prepare());
    auto bad = scene();
    bad.parents.push_back (99);
    options_.requested_client = 2;
    Session broken (options_, std::move (bad));
    EXPECT_FALSE (broken.prepare());
    EXPECT_EQ (broken.client(), nullptr);
    auto status = std::get<proto::StatusInfo> (one.client()->call (proto::Status{}).value());
    EXPECT_EQ (status.defs, 2U);
    EXPECT_EQ (status.buffers, 1U);
}
}  // namespace
